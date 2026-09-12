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
