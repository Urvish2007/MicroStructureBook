#include <gtest/gtest.h>
#include "oms/RiskEngine.hpp"
#include "oms/SimulatedExchange.hpp"

using lb::oms::RiskEngine;
using lb::oms::RiskCheckResult;
using lb::oms::SimulatedExchange;
using lb::oms::OrderStatus;
using lb::feed::Side;

TEST(RiskEngine, ApprovesOrdersWithinPositionAndRateLimits) {
    RiskEngine::Config cfg;
    cfg.max_abs_position = 100;
    cfg.max_orders_per_window = 10;
    cfg.rate_window_ns = 1'000'000'000;
    RiskEngine risk(cfg);

    EXPECT_EQ(risk.check_new_order(Side::Buy, 50, 0), RiskCheckResult::Approved);
    risk.on_fill(Side::Buy, 50);
    EXPECT_EQ(risk.net_position(), 50);
}

TEST(RiskEngine, RejectsWhenProspectivePositionExceedsLimit) {
    RiskEngine::Config cfg;
    cfg.max_abs_position = 100;
    RiskEngine risk(cfg);

    risk.on_fill(Side::Buy, 80); // net position now 80
    EXPECT_EQ(risk.check_new_order(Side::Buy, 30, 0), RiskCheckResult::RejectedMaxPosition); // 80+30 > 100
    EXPECT_EQ(risk.check_new_order(Side::Sell, 30, 0), RiskCheckResult::Approved); // 80-30 = 50, fine
}

TEST(RiskEngine, RejectsWhenOrderRateExceedsWindowLimit) {
    RiskEngine::Config cfg;
    cfg.max_abs_position = 1'000'000;
    cfg.max_orders_per_window = 3;
    cfg.rate_window_ns = 1000; // a tiny 1000ns window for a fast test
    RiskEngine risk(cfg);

    EXPECT_EQ(risk.check_new_order(Side::Buy, 1, 0), RiskCheckResult::Approved);
    EXPECT_EQ(risk.check_new_order(Side::Buy, 1, 100), RiskCheckResult::Approved);
    EXPECT_EQ(risk.check_new_order(Side::Buy, 1, 200), RiskCheckResult::Approved);
    EXPECT_EQ(risk.check_new_order(Side::Buy, 1, 300), RiskCheckResult::RejectedMaxOrderRate);

    // Once enough time has passed for the earliest order to fall outside
    // the window, capacity should free up again.
    EXPECT_EQ(risk.check_new_order(Side::Buy, 1, 1500), RiskCheckResult::Approved);
}

TEST(SimulatedExchange, OrderFillsOnlyAfterQueueAheadIsFullyConsumed) {
    SimulatedExchange exchange;
    // 100 shares were already resting ahead of us at this price when we submitted.
    const uint64_t id = exchange.submit_limit_order(Side::Buy, 1000, 50, /*queue_ahead=*/100);

    exchange.on_market_trade(1000, 60); // consumes 60 of the 100 ahead of us
    const auto* order = exchange.get_order(id);
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(order->status, OrderStatus::Working);
    EXPECT_EQ(order->filled_quantity, 0u);

    exchange.on_market_trade(1000, 60); // consumes the remaining 40 ahead, then 20 of ours
    const auto* order2 = exchange.get_order(id);
    ASSERT_NE(order2, nullptr);
    EXPECT_EQ(order2->status, OrderStatus::PartiallyFilled);
    EXPECT_EQ(order2->filled_quantity, 20u);

    exchange.on_market_trade(1000, 30); // fills the remaining 30
    ASSERT_EQ(exchange.last_fills().size(), 1u);
    EXPECT_EQ(exchange.last_fills()[0].quantity, 30u);
    EXPECT_TRUE(exchange.last_fills()[0].order_complete);
    // Finished orders leave the working set (they are only counted in stats).
    EXPECT_EQ(exchange.get_order(id), nullptr);
    EXPECT_EQ(exchange.fill_stats().filled, 1u);
    EXPECT_EQ(exchange.fill_stats().total_filled_quantity, 50u);
}

TEST(SimulatedExchange, TradesAtADifferentPriceDoNotAffectTheOrder) {
    SimulatedExchange exchange;
    const uint64_t id = exchange.submit_limit_order(Side::Sell, 1005, 20, 0);
    exchange.on_market_trade(1010, 500); // a different price level entirely
    const auto* order = exchange.get_order(id);
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(order->status, OrderStatus::Working);
    EXPECT_EQ(order->filled_quantity, 0u);
}

TEST(SimulatedExchange, CancelRemovesTheOrder) {
    SimulatedExchange exchange;
    const uint64_t id = exchange.submit_limit_order(Side::Buy, 1000, 10, 0);
    EXPECT_NE(exchange.get_order(id), nullptr);
    exchange.cancel_order(id);
    EXPECT_EQ(exchange.get_order(id), nullptr);
}

TEST(SimulatedExchange, FillStatsTabulatesByStatus) {
    SimulatedExchange exchange;
    const uint64_t filled_id = exchange.submit_limit_order(Side::Buy, 1000, 10, 0);
    const uint64_t working_id = exchange.submit_limit_order(Side::Buy, 999, 10, 50);
    (void)working_id;

    exchange.on_market_trade(1000, 10); // fully fills the first order

    const auto stats = exchange.fill_stats();
    EXPECT_EQ(stats.filled, 1u);
    EXPECT_EQ(stats.working, 1u);
    EXPECT_EQ(stats.total_filled_quantity, 10u);
    (void)filled_id;
}

// ---- Regression tests for the fixes ------------------------------------

TEST(RiskEngine, OpenOrdersCountTowardThePositionLimit) {
    RiskEngine::Config cfg;
    cfg.max_abs_position = 100;
    RiskEngine risk(cfg);
    // Before the fix, unfilled approved orders never counted, so all of
    // these were approved even though together they could reach 150.
    EXPECT_EQ(risk.check_new_order(Side::Buy, 50, 0), RiskCheckResult::Approved);
    EXPECT_EQ(risk.check_new_order(Side::Buy, 50, 1), RiskCheckResult::Approved);
    EXPECT_EQ(risk.check_new_order(Side::Buy, 50, 2), RiskCheckResult::RejectedMaxPosition);
    EXPECT_EQ(risk.open_buy_quantity(), 100u);
}

TEST(RiskEngine, CancelReleasesOpenExposureAndFillMovesItToPosition) {
    RiskEngine::Config cfg;
    cfg.max_abs_position = 100;
    RiskEngine risk(cfg);
    ASSERT_EQ(risk.check_new_order(Side::Sell, 100, 0), RiskCheckResult::Approved);
    EXPECT_EQ(risk.check_new_order(Side::Sell, 1, 1), RiskCheckResult::RejectedMaxPosition);
    risk.on_fill(Side::Sell, 40);
    risk.on_cancel(Side::Sell, 60);
    EXPECT_EQ(risk.net_position(), -40);
    EXPECT_EQ(risk.open_sell_quantity(), 0u);
    EXPECT_EQ(risk.check_new_order(Side::Sell, 60, 2), RiskCheckResult::Approved);
    EXPECT_EQ(risk.check_new_order(Side::Sell, 1, 3), RiskCheckResult::RejectedMaxPosition);
}

TEST(RiskEngine, OutOfOrderTimestampDoesNotClearTheRateWindow) {
    RiskEngine::Config cfg;
    cfg.max_abs_position = 1'000'000;
    cfg.max_orders_per_window = 2;
    cfg.rate_window_ns = 1000;
    RiskEngine risk(cfg);
    EXPECT_EQ(risk.check_new_order(Side::Buy, 1, 5000), RiskCheckResult::Approved);
    EXPECT_EQ(risk.check_new_order(Side::Buy, 1, 5100), RiskCheckResult::Approved);
    // Earlier timestamp: unsigned subtraction used to wrap to a huge age
    // and purge the window, letting this through.
    EXPECT_EQ(risk.check_new_order(Side::Buy, 1, 4000), RiskCheckResult::RejectedMaxOrderRate);
}

TEST(SimulatedExchange, TradesOnTheOtherSideDoNotFillUs) {
    SimulatedExchange exchange;
    const uint64_t id = exchange.submit_limit_order(Side::Buy, 1000, 10, 0);
    exchange.on_market_trade(Side::Sell, 1000, 50); // resting SELL at 1000 was hit
    ASSERT_NE(exchange.get_order(id), nullptr);
    EXPECT_EQ(exchange.get_order(id)->filled_quantity, 0u);
    exchange.on_market_trade(Side::Buy, 1000, 50);  // resting BUY at 1000 was hit
    EXPECT_EQ(exchange.get_order(id), nullptr);
    EXPECT_EQ(exchange.fill_stats().filled, 1u);
}

TEST(SimulatedExchange, TradeThroughOurPriceFillsUsCompletely) {
    SimulatedExchange exchange;
    const uint64_t sell = exchange.submit_limit_order(Side::Sell, 1005, 20, /*queue_ahead=*/500);
    exchange.on_market_trade(Side::Sell, 1006, 1); // sells traded ABOVE our ask
    ASSERT_EQ(exchange.last_fills().size(), 1u);
    EXPECT_EQ(exchange.last_fills()[0].order_id, sell);
    EXPECT_EQ(exchange.last_fills()[0].quantity, 20u);
    EXPECT_EQ(exchange.working_order_count(), 0u);
}

TEST(SimulatedExchange, LevelShrinkingClampsQueueAhead) {
    SimulatedExchange exchange;
    const uint64_t id = exchange.submit_limit_order(Side::Buy, 1000, 10, /*queue_ahead=*/100);
    exchange.on_level_update(Side::Buy, 1000, 30); // 70 ahead of us were cancelled
    ASSERT_NE(exchange.get_order(id), nullptr);
    EXPECT_EQ(exchange.get_order(id)->queue_ahead, 30u);
    exchange.on_market_trade(Side::Buy, 1000, 40);
    EXPECT_EQ(exchange.fill_stats().filled, 1u);
}

TEST(SimulatedExchange, WorkingSetStaysSmallAfterManyFills) {
    SimulatedExchange exchange;
    for (int i = 0; i < 100000; ++i) {
        exchange.submit_limit_order(Side::Buy, 1000, 1, 0);
        exchange.on_market_trade(Side::Buy, 1000, 1);
    }
    EXPECT_EQ(exchange.working_order_count(), 0u); // was 100000 before the fix
    EXPECT_EQ(exchange.fill_stats().filled, 100000u);
}

TEST(SimulatedExchange, CancelOlderThanReportsUnfilledQuantity) {
    SimulatedExchange exchange;
    exchange.submit_limit_order(Side::Buy, 1000, 10, 0, /*submit_time_ns=*/100);
    exchange.submit_limit_order(Side::Sell, 1010, 7, 0, /*submit_time_ns=*/900);
    EXPECT_EQ(exchange.cancel_orders_older_than(500), 1u);
    ASSERT_EQ(exchange.last_cancels().size(), 1u);
    EXPECT_EQ(exchange.last_cancels()[0].unfilled_quantity, 10u);
    EXPECT_EQ(exchange.working_order_count(), 1u);
    EXPECT_EQ(exchange.fill_stats().cancelled, 1u);
}
