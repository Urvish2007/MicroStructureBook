#include <gtest/gtest.h>
#include "orderbook/OrderBook.hpp"
#include "util/AllocationCounter.hpp"

using lb::orderbook::AddResult;
using lb::orderbook::CancelResult;
using lb::orderbook::ModifyResult;
using lb::orderbook::TradeResult;
using lb::orderbook::OrderBook;
using lb::feed::Side;

namespace {
OrderBook::Config make_config(int64_t center = 1000, std::size_t levels = 100, std::size_t max_orders = 100) {
    OrderBook::Config cfg;
    cfg.center_price_ticks = center;
    cfg.num_levels_each_side = levels;
    cfg.max_orders = max_orders;
    return cfg;
}
} // namespace

TEST(OrderBook, AddCreatesRestingOrderAndUpdatesTopOfBook) {
    OrderBook book(make_config());

    EXPECT_EQ(book.add_order(1, Side::Buy, 995, 10), AddResult::Ok);
    int64_t px; uint64_t qty;
    ASSERT_TRUE(book.best_bid(px, qty));
    EXPECT_EQ(px, 995);
    EXPECT_EQ(qty, 10u);
    EXPECT_FALSE(book.best_ask(px, qty)); // no asks yet

    EXPECT_EQ(book.add_order(2, Side::Sell, 1005, 20), AddResult::Ok);
    ASSERT_TRUE(book.best_ask(px, qty));
    EXPECT_EQ(px, 1005);
    EXPECT_EQ(qty, 20u);
}

TEST(OrderBook, CancelRemovesOrderAndRecomputesTopOfBook) {
    OrderBook book(make_config());
    book.add_order(1, Side::Buy, 995, 10);
    book.add_order(2, Side::Buy, 990, 5);

    int64_t px; uint64_t qty;
    ASSERT_TRUE(book.best_bid(px, qty));
    EXPECT_EQ(px, 995);

    EXPECT_EQ(book.cancel_order(1), CancelResult::Ok);
    ASSERT_TRUE(book.best_bid(px, qty));
    EXPECT_EQ(px, 990); // fell back to the next-best level
    EXPECT_EQ(qty, 5u);

    EXPECT_EQ(book.cancel_order(2), CancelResult::Ok);
    EXPECT_FALSE(book.best_bid(px, qty)); // bid side now empty

    EXPECT_EQ(book.cancel_order(999), CancelResult::NotFound);
}

TEST(OrderBook, ModifyReducesQuantityByDeltaAndKeepsTimePriority) {
    OrderBook book(make_config());
    book.add_order(1, Side::Buy, 995, 10);

    EXPECT_EQ(book.modify_order(1, 4), ModifyResult::Ok); // remove 4 (LOBSTER/ITCH partial-cancel semantics)
    int64_t px; uint64_t qty;
    ASSERT_TRUE(book.best_bid(px, qty));
    EXPECT_EQ(qty, 6u);

    // Removing more than remains fully cancels the order.
    EXPECT_EQ(book.modify_order(1, 100), ModifyResult::Ok);
    EXPECT_FALSE(book.best_bid(px, qty));

    EXPECT_EQ(book.modify_order(42, 1), ModifyResult::NotFound);
}

TEST(OrderBook, TradeExecutesAgainstRestingOrderAndClampsOverfill) {
    OrderBook book(make_config());
    book.add_order(1, Side::Sell, 1005, 10);

    EXPECT_EQ(book.apply_trade(1, 4), TradeResult::Ok);
    int64_t px; uint64_t qty;
    ASSERT_TRUE(book.best_ask(px, qty));
    EXPECT_EQ(qty, 6u);

    // Feed claims more executed than was actually resting -- clamp, don't crash.
    EXPECT_EQ(book.apply_trade(1, 100), TradeResult::ExceedsRestingQuantity);
    EXPECT_FALSE(book.best_ask(px, qty)); // fully consumed and removed

    EXPECT_EQ(book.apply_trade(1, 1), TradeResult::NotFound);
}

TEST(OrderBook, RejectsInvalidAdds) {
    OrderBook book(make_config(1000, 10, 100)); // valid range is [990, 1010]

    EXPECT_EQ(book.add_order(1, Side::Buy, 1000, 0), AddResult::InvalidQuantity);
    EXPECT_EQ(book.add_order(1, Side::Buy, 5000, 1), AddResult::PriceOutOfRange);
    EXPECT_EQ(book.add_order(1, Side::Buy, 995, 5), AddResult::Ok);
    EXPECT_EQ(book.add_order(1, Side::Sell, 1005, 5), AddResult::DuplicateOrderId);
}

TEST(OrderBook, PoolExhaustionIsReportedNotSilentlyDropped) {
    OrderBook book(make_config(1000, 1000, /*max_orders=*/2));
    EXPECT_EQ(book.add_order(1, Side::Buy, 990, 1), AddResult::Ok);
    EXPECT_EQ(book.add_order(2, Side::Buy, 991, 1), AddResult::Ok);
    EXPECT_EQ(book.add_order(3, Side::Buy, 992, 1), AddResult::PoolExhausted);
}

TEST(OrderBook, MidPriceAndMicropriceComputeCorrectly) {
    OrderBook book(make_config());
    double v;
    EXPECT_FALSE(book.mid_price(v)); // empty / one-sided book

    book.add_order(1, Side::Buy, 998, 100);
    book.add_order(2, Side::Sell, 1002, 100);
    ASSERT_TRUE(book.mid_price(v));
    EXPECT_DOUBLE_EQ(v, 1000.0);
    ASSERT_TRUE(book.microprice(v));
    EXPECT_DOUBLE_EQ(v, 1000.0); // symmetric resting size => microprice == mid

    // Heavier ask size should pull microprice toward the bid.
    book.add_order(3, Side::Sell, 1002, 300); // ask qty now 400 vs bid 100
    ASSERT_TRUE(book.microprice(v));
    EXPECT_LT(v, 1000.0);
}

TEST(OrderBook, SnapshotsReturnLevelsInPriorityOrder) {
    OrderBook book(make_config());
    book.add_order(1, Side::Buy, 998, 5);
    book.add_order(2, Side::Buy, 999, 7);
    book.add_order(3, Side::Buy, 995, 2);

    OrderBook::L2Level levels[8];
    const std::size_t n = book.snapshot_bids(levels, 8);
    ASSERT_EQ(n, 3u);
    EXPECT_EQ(levels[0].price_ticks, 999); // best (highest bid) first
    EXPECT_EQ(levels[1].price_ticks, 998);
    EXPECT_EQ(levels[2].price_ticks, 995);
}

#if defined(LB_TRACK_ALLOCATIONS)
// The isolated, precisely-scoped proof of this project's central claim:
// once an OrderBook is warmed up, add/cancel processing touches zero
// heap allocations. Everything before ScopedAllocationGuard is
// construction/warmup and is explicitly allowed to allocate.
TEST(OrderBook, ProcessingIsAllocationFreeAfterWarmup) {
    OrderBook book(make_config(1'000'000, 5000, 5000));

    for (uint64_t i = 1; i <= 100; ++i) {
        book.add_order(i, (i % 2 == 0) ? Side::Buy : Side::Sell,
                       1'000'000 + static_cast<int64_t>(i % 50) - 25, 10);
    }

    lb::util::AllocationCounter::reset();
    const lb::util::ScopedAllocationGuard guard;

    uint64_t next_id = 100'000;
    for (int iter = 0; iter < 5000; ++iter) {
        const uint64_t id = next_id++;
        book.add_order(id, (iter % 2 == 0) ? Side::Buy : Side::Sell,
                       1'000'000 + (iter % 50) - 25, 10);
        book.cancel_order(id);
    }

    EXPECT_EQ(guard.allocations_since_start(), 0u);
}
#endif

// ---- Regression tests for the fixes ------------------------------------
#include <chrono>
#include <random>
#include <map>
#include "orderbook/LevelBitmap.hpp"

TEST(LevelBitmap, MatchesANaiveScanOnRandomOperations) {
    constexpr std::size_t N = 10'001;
    lb::orderbook::LevelBitmap bits(N);
    std::vector<bool> ref(N, false);
    std::mt19937_64 rng(7);
    for (int step = 0; step < 50'000; ++step) {
        const std::size_t i = rng() % N;
        if (rng() % 2) { bits.set(i); ref[i] = true; } else { bits.clear(i); ref[i] = false; }
        const int64_t q = static_cast<int64_t>(rng() % N);
        int64_t below = -1, above = -1;
        for (int64_t k = q; k >= 0; --k) if (ref[static_cast<std::size_t>(k)]) { below = k; break; }
        for (int64_t k = q; k < static_cast<int64_t>(N); ++k) if (ref[static_cast<std::size_t>(k)]) { above = k; break; }
        ASSERT_EQ(bits.highest_at_or_below(q), below) << "step " << step;
        ASSERT_EQ(bits.lowest_at_or_above(q), above) << "step " << step;
        if (step % 97 == 0) {
            std::vector<int64_t> got, want;
            bits.visit_descending(q, 7, [&](int64_t k) { got.push_back(k); });
            for (int64_t k = q; k >= 0 && want.size() < 7; --k) if (ref[static_cast<std::size_t>(k)]) want.push_back(k);
            ASSERT_EQ(got, want) << "descending, step " << step;
            got.clear(); want.clear();
            bits.visit_ascending(q, 7, [&](int64_t k) { got.push_back(k); });
            for (int64_t k = q; k < static_cast<int64_t>(N) && want.size() < 7; ++k) if (ref[static_cast<std::size_t>(k)]) want.push_back(k);
            ASSERT_EQ(got, want) << "ascending, step " << step;
        }
    }
}

TEST(OrderBook, SnapshotOnAThinBookIsFastAndCorrect) {
    OrderBook::Config cfg;
    cfg.center_price_ticks = 1'000'000;
    cfg.num_levels_each_side = 50'000;
    cfg.max_orders = 1000;
    OrderBook book(cfg);
    ASSERT_EQ(book.add_order(1, Side::Buy, 999'999, 10), AddResult::Ok);
    ASSERT_EQ(book.add_order(2, Side::Buy, 960'000, 7), AddResult::Ok);
    ASSERT_EQ(book.add_order(3, Side::Sell, 1'000'001, 5), AddResult::Ok);

    OrderBook::L2Level lv[5];
    const auto t0 = std::chrono::steady_clock::now();
    std::size_t n = 0;
    for (int i = 0; i < 1000; ++i) n = book.snapshot_bids(lv, 5);
    const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 1000;
    ASSERT_EQ(n, 2u);
    EXPECT_EQ(lv[0].price_ticks, 999'999);
    EXPECT_EQ(lv[1].price_ticks, 960'000);
    EXPECT_EQ(book.snapshot_asks(lv, 5), 1u);
    // The old ladder walk took ~127,000 ns here; generous bound for slow CI/sanitizers.
    EXPECT_LT(ns, 20'000.0);
}

TEST(OrderBook, BestPriceRecomputationAcrossLargeGapsMatchesAReferenceBook) {
    OrderBook::Config cfg;
    cfg.center_price_ticks = 100'000;
    cfg.num_levels_each_side = 50'000;
    cfg.max_orders = 5000;
    OrderBook book(cfg);
    std::map<int64_t, int> bids, asks; // price -> live order count
    std::map<uint64_t, std::pair<Side, int64_t>> live;
    std::mt19937_64 rng(11);
    uint64_t next_id = 1;
    for (int step = 0; step < 20'000; ++step) {
        if (live.empty() || rng() % 3 != 0) {
            const Side side = (rng() % 2) ? Side::Buy : Side::Sell;
            const int64_t px = side == Side::Buy ? 100'000 - static_cast<int64_t>(rng() % 40'000)
                                                 : 100'001 + static_cast<int64_t>(rng() % 40'000);
            if (book.add_order(next_id, side, px, 1) == AddResult::Ok) {
                live[next_id] = {side, px};
                (side == Side::Buy ? bids : asks)[px]++;
            }
            ++next_id;
        } else {
            auto it = live.begin();
            std::advance(it, static_cast<long>(rng() % live.size()));
            auto& m = it->second.first == Side::Buy ? bids : asks;
            if (--m[it->second.second] == 0) m.erase(it->second.second);
            ASSERT_EQ(book.cancel_order(it->first), CancelResult::Ok);
            live.erase(it);
        }
        int64_t p; uint64_t q;
        if (bids.empty()) EXPECT_FALSE(book.best_bid(p, q));
        else { ASSERT_TRUE(book.best_bid(p, q)); ASSERT_EQ(p, bids.rbegin()->first); }
        if (asks.empty()) EXPECT_FALSE(book.best_ask(p, q));
        else { ASSERT_TRUE(book.best_ask(p, q)); ASSERT_EQ(p, asks.begin()->first); }
    }
}

TEST(OrderBook, RejectedMessagesAreCountedNotSilentlyDropped) {
    OrderBook::Config cfg;
    cfg.center_price_ticks = 1'000;
    cfg.num_levels_each_side = 10;
    cfg.max_orders = 10;
    OrderBook book(cfg);
    EXPECT_EQ(book.add_order(1, Side::Buy, 5'000'000, 10), AddResult::PriceOutOfRange);
    EXPECT_EQ(book.cancel_order(42), CancelResult::NotFound);
    EXPECT_EQ(book.reject_stats().price_out_of_range, 1u);
    EXPECT_EQ(book.reject_stats().unknown_order_id, 1u);
}

TEST(OrderBook, AddCancelCostDoesNotGrowWithChurn) {
    // Before the FixedHashMap fix this went from ~50 ns to ~50,000 ns per
    // add+cancel after a few million cycles (tombstones filled the table).
    OrderBook::Config cfg;
    cfg.center_price_ticks = 1'000'000;
    cfg.num_levels_each_side = 1'000;
    cfg.max_orders = 20'000;
    OrderBook book(cfg);
    uint64_t id = 1, oldest = 1;
    for (int i = 0; i < 1000; ++i) ASSERT_EQ(book.add_order(id++, Side::Buy, 999'500 + i % 400, 10), AddResult::Ok);
    auto run = [&](int n) {
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i) {
            (void)book.add_order(id, Side::Buy, 999'500 + static_cast<int64_t>(id % 400), 10); ++id;
            (void)book.cancel_order(oldest++);
        }
        return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / n;
    };
    const double early = run(100'000);
    (void)run(1'500'000);
    const double late = run(100'000);
    EXPECT_LT(late, early * 5 + 500) << "early=" << early << "ns late=" << late << "ns";
    EXPECT_LE(book.order_index_non_empty_fraction(), 1.0);
}

TEST(OrderBook, HugePageBackedPoolWorksAndFallsBackGracefully) {
    OrderBook::Config cfg;
    cfg.center_price_ticks = 1000;
    cfg.num_levels_each_side = 100;
    cfg.max_orders = 10'000;
    cfg.use_huge_pages = true; // falls back to 4 KB pages if none are reserved
    OrderBook book(cfg);
    for (uint64_t id = 1; id <= 10'000; ++id) {
        ASSERT_EQ(book.add_order(id, Side::Buy, 950 + static_cast<int64_t>(id % 50), 1), AddResult::Ok);
    }
    EXPECT_EQ(book.add_order(10'001, Side::Buy, 990, 1), AddResult::PoolExhausted);
    for (uint64_t id = 1; id <= 10'000; ++id) ASSERT_EQ(book.cancel_order(id), CancelResult::Ok);
    EXPECT_EQ(book.pool_in_use(), 0u);
}
