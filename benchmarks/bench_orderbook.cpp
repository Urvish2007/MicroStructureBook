#include <benchmark/benchmark.h>
#include <cstdio>
#include "orderbook/OrderBook.hpp"
#include "util/AllocationCounter.hpp"

using lb::orderbook::OrderBook;
using lb::feed::Side;

namespace {
OrderBook::Config make_config() {
    OrderBook::Config cfg;
    cfg.center_price_ticks = 1'000'000;
    cfg.num_levels_each_side = 50'000;
    cfg.max_orders = 20'000;
    return cfg;
}
} // namespace

static void BM_OrderBook_AddCancelCycle(benchmark::State& state) {
    OrderBook book(make_config());

    // Populate a realistically "full" book: many resting orders spread
    // across a wide price range on both sides. Without this, a naive
    // warmup (a single order added then immediately cancelled, repeated)
    // would leave the book completely empty between iterations, and
    // every cancel would hit OrderBook's documented worst case -- the
    // O(range) rescan that only triggers when the current best level
    // empties out with nothing else resting nearby. A real order book is
    // never in that state during normal operation, so this benchmark
    // keeps every touched level backed by a permanently-resting order,
    // which is the representative case.
    constexpr int kDepth = 2000;
    for (int i = 0; i < kDepth; ++i) {
        book.add_order(static_cast<uint64_t>(i) + 1, Side::Buy, 1'000'000 - 1 - i, 10);
        book.add_order(static_cast<uint64_t>(i) + 1'000'000, Side::Sell, 1'000'000 + 1 + i, 10);
    }

    uint64_t next_id = 2'000'000;
    int since_compact = 0;
    for (auto _ : state) {
        const uint64_t id = next_id++;
        const int64_t price = 1'000'000 - 1 - static_cast<int64_t>(id % kDepth);
        benchmark::DoNotOptimize(book.add_order(id, Side::Buy, price, 10));
        benchmark::DoNotOptimize(book.cancel_order(id));

        // Every new id is never reused, so cancel_order above leaves a
        // tombstone in the order-id hash map each iteration (see
        // FixedHashMap's header comment). Left unbounded across a
        // benchmark run of many more iterations than the table's
        // capacity, tombstones would eventually saturate the table and
        // this benchmark would end up measuring FixedHashMap's
        // documented worst case instead of steady-state operation.
        // Real usage compacts periodically (e.g. between trading
        // sessions); this benchmark does the same, outside the timed
        // region, every 20,000 iterations.
        if (++since_compact >= 20000) {
            state.PauseTiming();
            book.compact_order_index();
            since_compact = 0;
            state.ResumeTiming();
        }
    }
    state.SetItemsProcessed(state.iterations() * 2); // 1 add + 1 cancel per iteration
}
BENCHMARK(BM_OrderBook_AddCancelCycle);

static void BM_OrderBook_ApplyTradePartialFill(benchmark::State& state) {
    OrderBook book(make_config());
    book.add_order(1, Side::Sell, 1'000'010, 1'000'000'000u); // effectively never fully drains
    for (auto _ : state) {
        benchmark::DoNotOptimize(book.apply_trade(1, 1));
    }
}
BENCHMARK(BM_OrderBook_ApplyTradePartialFill);

static void BM_OrderBook_BestBidAskRead(benchmark::State& state) {
    OrderBook book(make_config());
    book.add_order(1, Side::Buy, 999'990, 100);
    book.add_order(2, Side::Sell, 1'000'010, 100);
    for (auto _ : state) {
        int64_t px;
        uint64_t qty;
        benchmark::DoNotOptimize(book.best_bid(px, qty));
        benchmark::DoNotOptimize(book.best_ask(px, qty));
    }
}
BENCHMARK(BM_OrderBook_BestBidAskRead);

static void BM_OrderBook_L2SnapshotDepth10(benchmark::State& state) {
    OrderBook book(make_config());
    for (int i = 0; i < 10; ++i) {
        book.add_order(static_cast<uint64_t>(i) + 1, Side::Buy, 999'990 - i, 10);
        book.add_order(static_cast<uint64_t>(i) + 100, Side::Sell, 1'000'010 + i, 10);
    }
    OrderBook::L2Level buf[10];
    for (auto _ : state) {
        benchmark::DoNotOptimize(book.snapshot_bids(buf, 10));
        benchmark::DoNotOptimize(book.snapshot_asks(buf, 10));
    }
}
BENCHMARK(BM_OrderBook_L2SnapshotDepth10);

int main(int argc, char** argv) {
#if defined(LB_TRACK_ALLOCATIONS)
    {
        // One-shot allocation-free spot check alongside the throughput
        // numbers below -- the rigorous, assertion-backed version of
        // this same claim lives in tests/test_orderbook.cpp.
        OrderBook book(make_config());
        for (uint64_t i = 1; i <= 100; ++i) book.add_order(i, Side::Buy, 1'000'000, 1);

        lb::util::AllocationCounter::reset();
        const lb::util::ScopedAllocationGuard guard;
        uint64_t next_id = 500'000;
        for (int i = 0; i < 5000; ++i) {
            const uint64_t id = next_id++;
            book.add_order(id, Side::Buy, 1'000'000, 1);
            book.cancel_order(id);
        }
        std::printf("[alloc-check] 5000 add/cancel cycles on a warmed-up OrderBook: "
                    "%llu heap allocations\n\n",
                    static_cast<unsigned long long>(guard.allocations_since_start()));
    }
#else
    std::printf("[alloc-check] built without LB_TRACK_ALLOCATIONS -- skipping "
                "(see tests/test_orderbook.cpp for the assertion-backed version)\n\n");
#endif

    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}
