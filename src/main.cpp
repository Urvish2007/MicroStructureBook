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

#include "feed/Message.hpp"
#include "feed/FeedHandler.hpp"
#include "feed/SyntheticGenerator.hpp"
#include "orderbook/OrderBook.hpp"
#include "alpha/OrderFlowImbalance.hpp"
#include "alpha/BookImbalance.hpp"
#include "alpha/MicropriceMomentum.hpp"
#include "concurrency/SPSCRingBuffer.hpp"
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
using MessageRing = concurrency::SPSCRingBuffer<feed::OrderMessage, kRingCapacity>;

struct Args {
    std::size_t num_messages = 200'000;
    std::string lobster_path;
    bool run_multiprocess = false;
};

Args parse_args(int argc, char** argv) {
    Args args;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--messages" && i + 1 < argc) {
            args.num_messages = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (a == "--lobster" && i + 1 < argc) {
            args.lobster_path = argv[++i];
        } else if (a == "--multiprocess") {
            args.run_multiprocess = true;
        } else if (a == "--help") {
            std::printf("Usage: %s [--messages N] [--lobster path.csv] [--multiprocess]\n", argv[0]);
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

    os::HugePageArena arena(4ull * 1024 * 1024); // 4MB demo arena
    std::printf("Huge-page arena requested (4MB): backed by %s pages (mapped size %zu bytes)\n",
                 arena.is_huge_page_backed() ? "2MB HUGE" : "regular 4KB (fallback)", arena.size());
    std::printf("\n");
}

struct PipelineStats {
    std::size_t messages_processed = 0;
    std::size_t risk_rejections = 0;
    std::size_t orders_submitted = 0;
    oms::SimulatedExchange::FillStats fill_stats;
    uint64_t allocations_during_loop = 0;
};

void run_feed_side(MessageRing& ring, std::atomic<bool>& feed_done,
                    const std::vector<feed::OrderMessage>& messages) {
    for (const auto& msg : messages) {
        while (!ring.try_push(msg)) {
            // Busy-poll rather than block: the ring's 65536-slot capacity
            // comfortably absorbs bursts at these message rates, so this
            // only spins briefly, if ever, under normal load.
        }
    }
    feed_done.store(true, std::memory_order_release);
}

PipelineStats run_strategy_side(MessageRing& ring, std::atomic<bool>& feed_done,
                                 latency::LatencyRecorder& latency_recorder,
                                 backtest::BacktestHarness& ofi_bt,
                                 backtest::BacktestHarness& bi_bt,
                                 backtest::BacktestHarness& mpm_bt,
                                 orderbook::OrderBook& book) {
    alpha::OrderFlowImbalance ofi;
    alpha::BookImbalance bi;
    alpha::MicropriceMomentum mpm;
    oms::RiskEngine risk;
    oms::SimulatedExchange exchange;

    PipelineStats stats;
    feed::OrderMessage msg;

    // Scope the zero-allocation verification tightly around the
    // steady-state loop below -- warmup (the signal objects' vector
    // allocations just above, thread creation in main(), etc.) is
    // explicitly excluded, matching "zero allocations on the hot path
    // AFTER warmup", not "the process never calls malloc at all".
    util::AllocationCounter::reset();
    const util::ScopedAllocationGuard alloc_guard;

    for (;;) {
        if (!ring.try_pop(msg)) {
            if (feed_done.load(std::memory_order_acquire) && !ring.try_pop(msg)) {
                break; // feed is done and the ring is drained
            }
            if (feed_done.load(std::memory_order_acquire)) {
                // A message arrived in the race window above; fall through and process it.
            } else {
                continue; // busy-poll for the next message
            }
        }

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

        // Toy signal-driven strategy: on a sufficiently strong rolling
        // OFI reading, attempt a small order in the implied direction,
        // gated by RiskEngine and handed to the queue-position-aware
        // SimulatedExchange. This exists to exercise RiskEngine +
        // SimulatedExchange end to end, not as a tuned/validated
        // trading strategy.
        if (ofi_val > 200.0 || ofi_val < -200.0) {
            const feed::Side side = (ofi_val > 0.0) ? feed::Side::Buy : feed::Side::Sell;
            const auto risk_result = risk.check_new_order(side, 10, msg.timestamp_ns);
            if (risk_result == oms::RiskCheckResult::Approved) {
                int64_t px;
                uint64_t resting_qty;
                const bool have_px = (side == feed::Side::Buy) ? book.best_bid(px, resting_qty)
                                                                 : book.best_ask(px, resting_qty);
                if (have_px) {
                    exchange.submit_limit_order(side, px, 10, resting_qty);
                    ++stats.orders_submitted;
                }
            } else {
                ++stats.risk_rejections;
            }
        }
        if (msg.type == feed::MessageType::Trade) {
            exchange.on_market_trade(msg.price_ticks, msg.quantity);
        }

        const uint64_t t_end = latency::TscClock::read_raw();
        latency_recorder.record(0, latency::TscClock::elapsed_ns(t_start, t_book));  // feed->book
        latency_recorder.record(1, latency::TscClock::elapsed_ns(t_book, t_signal)); // book->signal
        latency_recorder.record(2, latency::TscClock::elapsed_ns(t_signal, t_end));  // signal->oms
        latency_recorder.record(3, latency::TscClock::elapsed_ns(t_start, t_end));   // tick->trade (end to end)

        ++stats.messages_processed;
    }
    stats.fill_stats = exchange.fill_stats();
    stats.allocations_during_loop = alloc_guard.allocations_since_start();
    return stats;
}

void print_stage(const latency::LatencyRecorder& rec, const char* label, std::size_t idx) {
    const auto s = rec.stage(idx).summarize();
    std::printf("  %-14s n=%-9llu p50=%-8.0fns p90=%-8.0fns p99=%-8.0fns p99.9=%-9.0fns max=%llu ns\n",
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
        auto result = feed::FeedHandler::load_lobster_csv(args.lobster_path);
        messages = std::move(result.messages);
        std::printf("Loaded %zu messages from LOBSTER file '%s' (%zu lines skipped)\n\n",
                     messages.size(), args.lobster_path.c_str(), result.skipped_lines);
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
    orderbook::OrderBook book(book_cfg);

    MessageRing ring;
    std::atomic<bool> feed_done{false};
    latency::LatencyRecorder latency_recorder(4);
    backtest::BacktestHarness ofi_bt(20), bi_bt(20), mpm_bt(20);

    std::thread feed_thread(run_feed_side, std::ref(ring), std::ref(feed_done), std::cref(messages));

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
        rt_ok = os::RealtimeSched::set_scheduler_current_thread(os::SchedPolicy::Fifo, 50);
    } else {
        std::printf("Single logical CPU detected: skipping core pinning and SCHED_FIFO "
                     "(see comment in main.cpp -- this is a correctness guard, not just caution).\n\n");
    }

    const auto t0 = std::chrono::steady_clock::now();
    const PipelineStats stats =
        run_strategy_side(ring, feed_done, latency_recorder, ofi_bt, bi_bt, mpm_bt, book);
    const auto t1 = std::chrono::steady_clock::now();

    feed_thread.join();

    const double wall_seconds = std::chrono::duration<double>(t1 - t0).count();
    std::printf("Processed %zu messages in %.3f s (%.0f msgs/sec)\n",
                 stats.messages_processed, wall_seconds,
                 wall_seconds > 0.0 ? static_cast<double>(stats.messages_processed) / wall_seconds : 0.0);
    std::printf("Strategy thread ran with SCHED_FIFO: %s\n\n", rt_ok ? "yes" : "no (SCHED_OTHER)");

    std::printf("OrderBook: %zu resting orders, pool %zu/%zu slots in use\n\n",
                 book.order_count(), book.pool_in_use(), book.pool_capacity());

    [[maybe_unused]] const uint64_t allocs_during_loop = stats.allocations_during_loop;
#if defined(LB_TRACK_ALLOCATIONS)
    std::printf("Heap allocations across the full strategy loop (order book + all 3 signals\n"
                 "+ RiskEngine + SimulatedExchange + BacktestHarness bookkeeping): %llu\n"
                 "  Note: RiskEngine (std::deque rate window), SimulatedExchange\n"
                 "  (std::unordered_map of working orders) and BacktestHarness\n"
                 "  (std::vector<SignalSample>, grows for the life of the run) intentionally\n"
                 "  use heap-allocating STL containers -- see their header comments for why\n"
                 "  that's outside the project's zero-allocation claim, which is specifically\n"
                 "  about OrderBook processing raw market-data events. That narrower claim is\n"
                 "  verified in isolation by tests/test_orderbook.cpp's AllocationFree test.\n\n",
                 static_cast<unsigned long long>(allocs_during_loop));
#else
    std::printf("Heap allocation tracking disabled in this build "
                 "(configure with -DLB_TRACK_ALLOCATIONS=ON; see tests/test_orderbook.cpp for "
                 "the isolated OrderBook zero-allocation verification).\n\n");
#endif

    std::printf("Latency by pipeline stage (wall-clock, via RDTSCP):\n");
    print_stage(latency_recorder, "feed->book", 0);
    print_stage(latency_recorder, "book->signal", 1);
    print_stage(latency_recorder, "signal->oms", 2);
    print_stage(latency_recorder, "tick->trade", 3);
    std::printf("\n");

    std::printf("Signal evaluation (walk-forward, horizon=20 events, PnL in price ticks):\n");
    print_eval(ofi_bt.evaluate("OrderFlowImbalance"));
    print_eval(bi_bt.evaluate("BookImbalance"));
    print_eval(mpm_bt.evaluate("MicropriceMomentum"));
    std::printf("\n");

    std::printf("Toy signal-driven strategy: %zu orders submitted, %zu risk-rejected\n"
                 "  fill breakdown -- filled=%zu partially_filled=%zu still_working=%zu "
                 "(total filled qty=%llu)\n\n",
                 stats.orders_submitted, stats.risk_rejections,
                 stats.fill_stats.filled, stats.fill_stats.partially_filled, stats.fill_stats.working,
                 static_cast<unsigned long long>(stats.fill_stats.total_filled_quantity));

    ofi_bt.write_csv("ofi_backtest.csv");
    bi_bt.write_csv("book_imbalance_backtest.csv");
    mpm_bt.write_csv("microprice_momentum_backtest.csv");
    latency_recorder.stage(3).write_csv("tick_to_trade_latency_histogram.csv"); // stage 3 = tick->trade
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
            multiprocess::SharedMemoryChannel child_channel("/latencybook_demo_shm", false);
            orderbook::OrderBook child_book(book_cfg);
            alpha::OrderFlowImbalance child_ofi;
            std::size_t processed = 0;
            feed::OrderMessage m;
            while (processed < to_send) {
                if (child_channel.ring().try_pop(m)) {
                    child_book.process_message(m);
                    child_ofi.on_book_update(child_book);
                    ++processed;
                }
            }
            std::printf("[child]  processed %zu messages via the shared-memory ring buffer\n", processed);
            std::_Exit(0);
        } else if (pid > 0) {
            for (std::size_t i = 0; i < to_send; ++i) {
                while (!parent_channel.ring().try_push(messages[i])) { /* spin */ }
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
