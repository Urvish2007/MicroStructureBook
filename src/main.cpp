// LatencyBook demo driver.
//
// Wires the whole pipeline together end to end: a feed-handler thread
// (real LOBSTER data, or the synthetic Poisson generator as a
// zero-dependency fallback) pushes fixed-size OrderMessage records into
// a lock-free SPSC ring buffer; a strategy thread pops them, updates the
// order book, evaluates all three alpha signals, records per-stage
// latency via TscClock/LatencyRecorder, and runs a toy signal-driven
// strategy through RiskEngine + SimulatedExchange. At the end it prints
// a summary report and (optionally) exercises the fork()+shared-memory
// multiprocess variant.
//
// This file intentionally keeps the "pipeline" at two OS threads (feed,
// and strategy+OMS combined) rather than three separate ones: risk
// checks and fills are commonly kept inline with the strategy for
// latency reasons in real systems too. MutexQueue.hpp is available and
// used by benchmarks/bench_ring_buffer.cpp for the mutex-vs-lock-free
// comparison; a third dedicated OMS thread could be added by wiring it
// in the same way as the existing ring buffer.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <functional>
#include <algorithm>
#include <chrono>
#include <cerrno>
#include <memory>

#include "feed/Message.hpp"
#include "feed/FeedHandler.hpp"
#include "feed/SyntheticGenerator.hpp"
#include "orderbook/OrderBook.hpp"
#include "alpha/OrderFlowImbalance.hpp"
#include "alpha/BookImbalance.hpp"
#include "alpha/MicropriceMomentum.hpp"
#include "concurrency/SPSCRingBuffer.hpp"
#include "concurrency/CpuRelax.hpp"
#include "os/ThreadAffinity.hpp"
#include "os/RealtimeSched.hpp"
#include "os/HugePageArena.hpp"
#include "os/NumaInfo.hpp"
#include "latency/TscClock.hpp"
#include "latency/LatencyRecorder.hpp"
#include "oms/RiskEngine.hpp"
#include "oms/SimulatedExchange.hpp"
#include "backtest/BacktestHarness.hpp"
#include "util/AllocationCounter.hpp"

#if defined(USE_MULTIPROCESS)
#include "multiprocess/SharedMemoryIpc.hpp"
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace lb;

namespace {

constexpr std::size_t kRingCapacity = 1u << 16; // 65536, power of two

// FIX: each message carries the TSC reading taken when the feed thread
// published it, so latency includes the time spent waiting in the ring.
// Before, the clock started only AFTER the pop, so "tick->trade" left out
// queueing entirely.
struct TimedMessage {
    feed::OrderMessage msg;
    uint64_t enqueue_tsc = 0;
};
using MessageRing = concurrency::SPSCRingBuffer<TimedMessage, kRingCapacity>;

// Latency stages recorded by the strategy thread.
enum Stage : std::size_t { kQueueWait = 0, kBook, kSignal, kOms, kProcess, kTickToTrade, kNumStages };

struct Args {
    std::size_t num_messages = 200'000;
    std::string lobster_path;
    int64_t lobster_price_divisor = 1;
    double feed_rate_msgs_per_sec = 0.0; // 0 = replay as fast as possible
    bool huge_pages = true;
    bool force_fifo = false;
    bool run_multiprocess = false;
};

// Linux RT throttling: by default a SCHED_FIFO thread may use only
// sched_rt_runtime_us (950,000) of every sched_rt_period_us (1,000,000).
// A busy-polling FIFO thread uses 100%, so the kernel stops it for ~50 ms
// every second -- measured here as a 36-44 ms p99 queue wait. Returns the
// runtime value, or -1 if throttling is disabled.
long read_rt_runtime_us() {
    std::FILE* f = std::fopen("/proc/sys/kernel/sched_rt_runtime_us", "r");
    if (!f) return 950000;
    long v = 950000;
    if (std::fscanf(f, "%ld", &v) != 1) v = 950000;
    std::fclose(f);
    return v;
}

Args parse_args(int argc, char** argv) {
    Args args;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--messages" && i + 1 < argc) {
            args.num_messages = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (a == "--lobster" && i + 1 < argc) {
            args.lobster_path = argv[++i];
        } else if (a == "--price-divisor" && i + 1 < argc) {
            args.lobster_price_divisor = std::strtoll(argv[++i], nullptr, 10);
        } else if (a == "--rate" && i + 1 < argc) {
            args.feed_rate_msgs_per_sec = std::strtod(argv[++i], nullptr);
        } else if (a == "--force-fifo") {
            args.force_fifo = true;
        } else if (a == "--no-huge-pages") {
            args.huge_pages = false;
        } else if (a == "--multiprocess") {
            args.run_multiprocess = true;
        } else if (a == "--help") {
            std::printf("Usage: %s [--messages N] [--lobster path.csv] [--price-divisor D]\n"
                        "          [--rate MSGS_PER_SEC] [--no-huge-pages] [--force-fifo] [--multiprocess]\n"
                        "  --rate   pace the feed (e.g. 200000); default replays as fast as possible,\n"
                        "           which measures a saturated queue, not per-tick latency\n", argv[0]);
            std::exit(0);
        }
    }
    return args;
}

void print_os_capability_banner() {
    std::printf("=== OS capability banner (this host) ===\n");
    std::printf("Logical CPUs available to this process : %u\n", os::ThreadAffinity::available_cpu_count());
    std::printf("Real-time scheduling privilege (euid==0): %s\n",
                 os::RealtimeSched::likely_has_realtime_privilege()
                     ? "yes" : "no (SCHED_FIFO calls will fail and fall back silently)");

    const auto numa = os::NumaInfo::query();
    std::printf("NUMA: %s\n", numa.summary.c_str());

    std::printf("Invariant TSC: %s\n", latency::TscClock::has_invariant_tsc()
                    ? "yes" : "NO -- cycle-based latency numbers may be unreliable on this host");
    std::printf("\n");
}

struct PipelineStats {
    std::size_t messages_processed = 0;
    std::size_t risk_rejections = 0;
    std::size_t orders_submitted = 0;
    std::size_t orders_expired = 0;
    int64_t final_position = 0;
    oms::SimulatedExchange::FillStats fill_stats;
    uint64_t allocations_during_loop = 0;
};

void run_feed_side(MessageRing& ring, std::atomic<bool>& feed_done, const std::atomic<bool>& consumer_ready,
                    const std::vector<feed::OrderMessage>& messages, double rate_msgs_per_sec) {
    // Wait until the strategy thread is pinned, scheduled and polling;
    // otherwise its start-up time shows up as a backlog in the first
    // messages' queue latency.
    while (!consumer_ready.load(std::memory_order_acquire)) concurrency::cpu_relax();
    const double cycles_per_msg = rate_msgs_per_sec > 0.0
        ? latency::TscClock::cycles_per_ns() * 1e9 / rate_msgs_per_sec : 0.0;
    const uint64_t start = latency::TscClock::read_raw();
    std::size_t n = 0;
    TimedMessage env;
    for (const auto& msg : messages) {
        if (cycles_per_msg > 0.0) {
            const uint64_t due = start + static_cast<uint64_t>(cycles_per_msg * static_cast<double>(n));
            while (latency::TscClock::read_raw() < due) concurrency::cpu_relax();
        }
        env.msg = msg;
        env.enqueue_tsc = latency::TscClock::read_raw();
        while (!ring.try_push(env)) concurrency::cpu_relax();
        ++n;
    }
    feed_done.store(true, std::memory_order_release);
}

PipelineStats run_strategy_side(MessageRing& ring, std::atomic<bool>& feed_done,
                                 std::atomic<bool>& consumer_ready,
                                 latency::LatencyRecorder& latency_recorder,
                                 backtest::BacktestHarness& ofi_bt,
                                 backtest::BacktestHarness& bi_bt,
                                 backtest::BacktestHarness& mpm_bt,
                                 orderbook::OrderBook& book) {
    alpha::OrderFlowImbalance ofi;
    alpha::BookImbalance bi;
    alpha::MicropriceMomentum mpm;

    // Position limit small enough that worst-case open exposure keeps the
    // simulated exchange's working set to a few hundred orders.
    oms::RiskEngine::Config risk_cfg;
    risk_cfg.max_abs_position = 1'000;
    risk_cfg.max_orders_per_window = 100;
    risk_cfg.rate_window_ns = 1'000'000'000;
    oms::RiskEngine risk(risk_cfg);
    oms::SimulatedExchange exchange(512);
    constexpr uint64_t kOrderLifetimeNs = 50'000'000; // cancel working orders after 50 ms of feed time

    PipelineStats stats;
    TimedMessage env;

    util::AllocationCounter::reset();
    const util::ScopedAllocationGuard alloc_guard;
    consumer_ready.store(true, std::memory_order_release);

    for (;;) {
        // FIX (race): the old loop could fall through after a FAILED pop
        // and re-process the previous message (if feed_done flipped to
        // true between its two loads). Now we only proceed with a message
        // we actually popped. feed_done is stored with release AFTER the
        // last push, so once we observe it, one more pop either returns
        // a real message or the ring is truly drained.
        if (!ring.try_pop(env)) {
            if (!feed_done.load(std::memory_order_acquire)) {
                concurrency::cpu_relax();
                continue;
            }
            if (!ring.try_pop(env)) break; // feed finished and ring drained
        }
        const feed::OrderMessage& msg = env.msg;

        const uint64_t t_start = latency::TscClock::read_raw();
        book.process_message(msg);
        const uint64_t t_book = latency::TscClock::read_raw();

        const double ofi_val = ofi.on_book_update(book);
        const double bi_val = bi.on_book_update(book);
        const double mpm_val = mpm.on_book_update(book);
        const uint64_t t_signal = latency::TscClock::read_raw();

        double mid;
        if (book.mid_price(mid)) {
            ofi_bt.record(msg.timestamp_ns, ofi_val, mid);
            bi_bt.record(msg.timestamp_ns, bi_val, mid);
            mpm_bt.record(msg.timestamp_ns, mpm_val, mid);
        }

        // --- OMS: feed market events into the fill simulator, and every
        // fill/cancel back into the RiskEngine (FIX: it never saw fills).
        if (msg.type == feed::MessageType::Trade) {
            exchange.on_market_trade(msg.side, msg.price_ticks, msg.quantity);
            for (const auto& f : exchange.last_fills()) risk.on_fill(f.side, f.quantity);
        }
        if (msg.type != feed::MessageType::Add) {
            // Level shrank (cancel/modify/trade): nothing ahead of our
            // orders there can exceed what is left in the level.
            exchange.on_level_update(msg.side, msg.price_ticks, book.level_quantity(msg.side, msg.price_ticks));
        }
        if (msg.timestamp_ns > kOrderLifetimeNs &&
            exchange.cancel_orders_older_than(msg.timestamp_ns - kOrderLifetimeNs) > 0) {
            for (const auto& c : exchange.last_cancels()) risk.on_cancel(c.side, c.unfilled_quantity);
            stats.orders_expired += exchange.last_cancels().size();
        }

        // Toy signal-driven strategy (exercises RiskEngine + exchange end
        // to end; not a tuned strategy): join the touch on strong OFI.
        if (ofi_val > 200.0 || ofi_val < -200.0) {
            const feed::Side side = (ofi_val > 0.0) ? feed::Side::Buy : feed::Side::Sell;
            int64_t px;
            uint64_t resting_qty;
            const bool have_px = (side == feed::Side::Buy) ? book.best_bid(px, resting_qty)
                                                             : book.best_ask(px, resting_qty);
            if (have_px) {
                const auto risk_result = risk.check_new_order(side, 10, msg.timestamp_ns);
                if (risk_result == oms::RiskCheckResult::Approved) {
                    exchange.submit_limit_order(side, px, 10, resting_qty, msg.timestamp_ns);
                    ++stats.orders_submitted;
                } else {
                    ++stats.risk_rejections;
                }
            }
        }

        const uint64_t t_end = latency::TscClock::read_raw();
        latency_recorder.record(kQueueWait, latency::TscClock::elapsed_ns(env.enqueue_tsc, t_start));
        latency_recorder.record(kBook, latency::TscClock::elapsed_ns(t_start, t_book));
        latency_recorder.record(kSignal, latency::TscClock::elapsed_ns(t_book, t_signal));
        latency_recorder.record(kOms, latency::TscClock::elapsed_ns(t_signal, t_end));
        latency_recorder.record(kProcess, latency::TscClock::elapsed_ns(t_start, t_end));
        latency_recorder.record(kTickToTrade, latency::TscClock::elapsed_ns(env.enqueue_tsc, t_end));

        ++stats.messages_processed;
    }
    stats.fill_stats = exchange.fill_stats();
    stats.final_position = risk.net_position();
    stats.allocations_during_loop = alloc_guard.allocations_since_start();
    return stats;
}

void print_stage(const latency::LatencyRecorder& rec, const char* label, std::size_t idx) {
    const auto s = rec.stage(idx).summarize();
    std::printf("  %-16s n=%-9llu p50=%-8.0fns p90=%-8.0fns p99=%-8.0fns p99.9=%-9.0fns max=%llu ns\n",
                label, static_cast<unsigned long long>(s.count), s.p50, s.p90, s.p99, s.p999,
                static_cast<unsigned long long>(s.max_ns));
}

void print_eval(const backtest::EvaluationResult& r) {
    std::printf("  %-20s n=%-8zu hit_rate=%6.2f%%  IC=%7.4f  total_pnl=%10.1f ticks\n",
                r.signal_name.c_str(), r.num_samples, r.hit_rate * 100.0,
                r.information_coefficient, r.total_pnl_ticks);
}

} // namespace

int main(int argc, char** argv) {
    const Args args = parse_args(argc, argv);

    std::printf("========================================================\n");
    std::printf(" LatencyBook -- low-latency order book + alpha signals\n");
    std::printf("========================================================\n\n");

    latency::TscClock::calibrate();
    std::printf("TscClock calibrated: %.4f cycles/ns\n", latency::TscClock::cycles_per_ns());
    const double overhead_ns = latency::LatencyRecorder::measure_self_overhead_ns();
    std::printf("LatencyRecorder self-overhead: %.2f ns per record() call\n\n", overhead_ns);

    print_os_capability_banner();

    std::vector<feed::OrderMessage> messages;
    if (!args.lobster_path.empty()) {
        auto result = feed::FeedHandler::load_lobster_csv(args.lobster_path, args.lobster_price_divisor);
        messages = std::move(result.messages);
        std::printf("Loaded %zu messages from LOBSTER file '%s' (%zu lines skipped, %zu malformed)\n\n",
                     messages.size(), args.lobster_path.c_str(), result.skipped_lines, result.malformed_lines);
    } else {
        feed::SyntheticGenerator::Config gen_cfg;
        feed::SyntheticGenerator generator(gen_cfg);
        messages = generator.generate(args.num_messages);
        std::printf("Generated %zu synthetic messages (superposed-Poisson order flow, seed=%llu)\n\n",
                     messages.size(), static_cast<unsigned long long>(gen_cfg.seed));
    }

    orderbook::OrderBook::Config book_cfg;
    book_cfg.center_price_ticks = 1'000'000;
    book_cfg.num_levels_each_side = 50'000;
    book_cfg.max_orders = 200'000;
    book_cfg.use_huge_pages = args.huge_pages;
    if (!args.lobster_path.empty()) {
        // FIX: size the price window from the data. The fixed
        // 1,000,000 +/- 50,000 window rejected every real LOBSTER price.
        const auto w = feed::FeedHandler::suggest_book_window(messages);
        if (w.valid) {
            book_cfg.center_price_ticks = w.center_price_ticks;
            book_cfg.num_levels_each_side = w.levels_each_side;
        }
        std::printf("Book price window from data: %lld +/- %zu ticks\n\n",
                    static_cast<long long>(book_cfg.center_price_ticks), book_cfg.num_levels_each_side);
    }
    orderbook::OrderBook book(book_cfg);

    // Heap-allocate the 2.5 MB ring rather than putting it on main's stack.
    auto ring_ptr = std::make_unique<MessageRing>();
    MessageRing& ring = *ring_ptr;
    std::atomic<bool> feed_done{false};
    std::atomic<bool> consumer_ready{false};
    latency::LatencyRecorder latency_recorder(kNumStages);
    backtest::BacktestHarness ofi_bt(20), bi_bt(20), mpm_bt(20);
    ofi_bt.reserve(messages.size());
    bi_bt.reserve(messages.size());
    mpm_bt.reserve(messages.size());

    std::thread feed_thread(run_feed_side, std::ref(ring), std::ref(feed_done), std::cref(consumer_ready),
                            std::cref(messages),
                            args.feed_rate_msgs_per_sec);

    // Core pinning + real-time scheduling are only attempted with more
    // than one logical CPU available. On a single-core host, giving the
    // busy-polling strategy loop SCHED_FIFO priority would starve the
    // (normal-priority) feed thread of any CPU time at all -- there is
    // no second core for it to run on -- hanging the whole pipeline
    // rather than speeding it up. This guard is a correctness
    // requirement on such a host, not just an optimization choice.
    const unsigned n_cpus = os::ThreadAffinity::available_cpu_count();
    bool rt_ok = false;
    if (n_cpus > 1) {
        os::ThreadAffinity::pin_to_cpu(feed_thread, 0);
        os::ThreadAffinity::pin_current_thread_to_cpu(1);
        // FIX: only use SCHED_FIFO for the busy-poll loop when RT
        // throttling is off (or explicitly forced); otherwise it costs a
        // ~50 ms stall every second instead of helping.
        const long rt_runtime = read_rt_runtime_us();
        if (rt_runtime == -1 || args.force_fifo) {
            rt_ok = os::RealtimeSched::set_scheduler_current_thread(os::SchedPolicy::Fifo, 50);
        } else {
            std::printf("RT throttling is ON (sched_rt_runtime_us=%ld): a busy-polling SCHED_FIFO thread\n"
                        "would be paused ~%ld ms every second, so the strategy thread stays SCHED_OTHER.\n"
                        "To use SCHED_FIFO: echo -1 | sudo tee /proc/sys/kernel/sched_rt_runtime_us\n"
                        "(dedicated, isolated core only) or pass --force-fifo.\n\n",
                        rt_runtime, (1'000'000 - rt_runtime) / 1000);
        }
    } else {
        std::printf("Single logical CPU detected: skipping core pinning and SCHED_FIFO "
                     "(see comment in main.cpp -- this is a correctness guard, not just caution).\n\n");
    }

    const auto t0 = std::chrono::steady_clock::now();
    const PipelineStats stats =
        run_strategy_side(ring, feed_done, consumer_ready, latency_recorder, ofi_bt, bi_bt, mpm_bt, book);
    const auto t1 = std::chrono::steady_clock::now();

    feed_thread.join();

    const double wall_seconds = std::chrono::duration<double>(t1 - t0).count();
    std::printf("Processed %zu messages in %.3f s (%.0f msgs/sec)\n",
                 stats.messages_processed, wall_seconds,
                 wall_seconds > 0.0 ? static_cast<double>(stats.messages_processed) / wall_seconds : 0.0);
    std::printf("Strategy thread ran with SCHED_FIFO: %s\n\n", rt_ok ? "yes" : "no (SCHED_OTHER)");

    // The strategy loop is finished: give the main thread back normal
    // scheduling and all CPUs (FIX: it used to stay SCHED_FIFO pinned to
    // CPU 1, and a forked child inherited that, putting parent and child
    // on the same core in the multiprocess demo).
    if (rt_ok) os::RealtimeSched::set_scheduler_current_thread(os::SchedPolicy::Normal, 0);

    std::printf("OrderBook: %zu resting orders, pool %zu/%zu slots in use (%s pages)\n",
                 book.order_count(), book.pool_in_use(), book.pool_capacity(),
                 book.pool_is_huge_page_backed() ? "2MB huge" : "regular 4KB");
    const auto& rj = book.reject_stats();
    std::printf("Rejected messages: price_out_of_range=%llu duplicate_id=%llu pool_exhausted=%llu "
                "unknown_order_id=%llu\n\n",
                static_cast<unsigned long long>(rj.price_out_of_range),
                static_cast<unsigned long long>(rj.duplicate_order_id),
                static_cast<unsigned long long>(rj.pool_exhausted),
                static_cast<unsigned long long>(rj.unknown_order_id));
    if (rj.price_out_of_range > 0) {
        std::printf("WARNING: %llu adds fell outside the book's price window.\n\n",
                    static_cast<unsigned long long>(rj.price_out_of_range));
    }

    [[maybe_unused]] const uint64_t allocs_during_loop = stats.allocations_during_loop;
#if defined(LB_TRACK_ALLOCATIONS)
    std::printf("Heap allocations across the full strategy loop (order book + all 3 signals\n"
                 "+ RiskEngine + SimulatedExchange + BacktestHarness bookkeeping): %llu\n"
                 "  RiskEngine (fixed ring), SimulatedExchange (pre-reserved vectors) and\n"
                 "  BacktestHarness (reserved up front) are pre-sized; any remaining count\n"
                 "  comes from a container outgrowing its reservation.\n\n",
                 static_cast<unsigned long long>(allocs_during_loop));
#else
    std::printf("Heap allocation tracking disabled in this build "
                 "(configure with -DLB_TRACK_ALLOCATIONS=ON; see tests/test_orderbook.cpp for "
                 "the isolated OrderBook zero-allocation verification).\n\n");
#endif

    std::printf("Latency by pipeline stage (wall-clock, via RDTSCP; percentiles are bucket upper edges):\n");
    print_stage(latency_recorder, "queue wait", kQueueWait);
    print_stage(latency_recorder, "book update", kBook);
    print_stage(latency_recorder, "signals", kSignal);
    print_stage(latency_recorder, "risk+oms", kOms);
    print_stage(latency_recorder, "processing", kProcess);
    print_stage(latency_recorder, "tick->trade", kTickToTrade);
    if (args.feed_rate_msgs_per_sec <= 0.0) {
        std::printf("  (feed replayed unpaced: 'queue wait' and 'tick->trade' measure a saturated\n"
                    "   queue; use --rate N for per-tick latency at a realistic message rate)\n");
    }
    std::printf("\n");

    std::printf("Signal evaluation (walk-forward, horizon=20 events, PnL in price ticks):\n");
    print_eval(ofi_bt.evaluate("OrderFlowImbalance"));
    print_eval(bi_bt.evaluate("BookImbalance"));
    print_eval(mpm_bt.evaluate("MicropriceMomentum"));
    std::printf("\n");

    std::printf("Toy signal-driven strategy: %zu orders submitted, %zu risk-rejected, %zu expired (50 ms)\n"
                 "  fill breakdown -- filled=%zu partially_filled=%zu still_working=%zu cancelled=%zu "
                 "(total filled qty=%llu)\n"
                 "  final net position (from fills, via RiskEngine): %lld\n\n",
                 stats.orders_submitted, stats.risk_rejections, stats.orders_expired,
                 stats.fill_stats.filled, stats.fill_stats.partially_filled, stats.fill_stats.working,
                 stats.fill_stats.cancelled,
                 static_cast<unsigned long long>(stats.fill_stats.total_filled_quantity),
                 static_cast<long long>(stats.final_position));

    ofi_bt.write_csv("ofi_backtest.csv");
    bi_bt.write_csv("book_imbalance_backtest.csv");
    mpm_bt.write_csv("microprice_momentum_backtest.csv");
    latency_recorder.stage(kTickToTrade).write_csv("tick_to_trade_latency_histogram.csv");
    std::printf("Wrote *_backtest.csv and tick_to_trade_latency_histogram.csv "
                "(see scripts/plot_backtest_results.py and scripts/plot_latency_histogram.py)\n\n");

#if defined(USE_MULTIPROCESS)
    if (args.run_multiprocess) {
        std::printf("=== Multiprocess (fork + POSIX shared memory) demo ===\n");
        multiprocess::SharedMemoryChannel parent_channel("/latencybook_demo_shm", true);
        if (!parent_channel.is_valid()) {
            std::fprintf(stderr, "Failed to create shared memory channel\n");
            return 1;
        }
        const std::size_t to_send = std::min<std::size_t>(messages.size(), 20000);

        const pid_t pid = fork();
        if (pid == 0) {
            if (n_cpus > 1) os::ThreadAffinity::pin_current_thread_to_cpu(1);
            multiprocess::SharedMemoryChannel child_channel("/latencybook_demo_shm", false);
            orderbook::OrderBook child_book(book_cfg);
            alpha::OrderFlowImbalance child_ofi;
            std::size_t processed = 0;
            feed::OrderMessage m;
            uint64_t idle_spins = 0;
            while (processed < to_send) {
                if (child_channel.ring().try_pop(m)) {
                    child_book.process_message(m);
                    child_ofi.on_book_update(child_book);
                    ++processed;
                    idle_spins = 0;
                } else {
                    concurrency::cpu_relax();
                    // FIX: don't spin forever if the parent died.
                    if (++idle_spins % (1u << 20) == 0 && getppid() == 1) break;
                }
            }
            std::printf("[child]  processed %zu messages via the shared-memory ring buffer\n", processed);
            std::fflush(stdout); // FIX: _Exit() skips stdio flushing, so this line was lost when piped
            std::_Exit(0);
        } else if (pid > 0) {
            if (n_cpus > 1) os::ThreadAffinity::pin_current_thread_to_cpu(0);
            for (std::size_t i = 0; i < to_send; ++i) {
                while (!parent_channel.ring().try_push(messages[i])) concurrency::cpu_relax();
            }
            int status = 0;
            waitpid(pid, &status, 0);
            std::printf("[parent] sent %zu messages via the shared-memory ring buffer; "
                        "child exited with status %d\n", to_send, status);
        } else {
            std::fprintf(stderr, "fork() failed: %s\n", std::strerror(errno));
        }
        std::printf("\n");
    }
#else
    if (args.run_multiprocess) {
        std::fprintf(stderr, "--multiprocess was requested but this binary was built without "
                              "-DLB_USE_MULTIPROCESS=ON\n");
    }
#endif

    return 0;
}
