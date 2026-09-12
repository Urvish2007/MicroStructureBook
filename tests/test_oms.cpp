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
    const auto* order3 = exchange.get_order(id);
    ASSERT_NE(order3, nullptr);
    EXPECT_EQ(order3->status, OrderStatus::Filled);
    EXPECT_EQ(order3->filled_quantity, 50u);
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
