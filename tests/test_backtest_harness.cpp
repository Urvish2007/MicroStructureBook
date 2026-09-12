#include <gtest/gtest.h>
#include <fstream>
#include <string>
#include "backtest/BacktestHarness.hpp"

using lb::backtest::BacktestHarness;

TEST(BacktestHarness, PerfectSignalScoresPerfectHitRateAndStronglyPositiveIC) {
    BacktestHarness bt(1); // forward horizon of 1 sample
    double price = 100.0;
    for (int i = 0; i < 50; ++i) {
        const double signal = (i % 2 == 0) ? 1.0 : -1.0;
        bt.record(static_cast<uint64_t>(i), signal, price);
        price += (signal > 0.0) ? 1.0 : -1.0; // price always moves the way the signal "predicted"
    }

    const auto result = bt.evaluate("PerfectToy");
    EXPECT_GT(result.num_samples, 0u);
    EXPECT_DOUBLE_EQ(result.hit_rate, 1.0);
    EXPECT_GT(result.information_coefficient, 0.9);
    EXPECT_GT(result.total_pnl_ticks, 0.0);
}

TEST(BacktestHarness, InsufficientSamplesForHorizonReturnsEmptyResult) {
    BacktestHarness bt(20);
    bt.record(0, 1.0, 100.0);
    const auto result = bt.evaluate("TooShort");
    EXPECT_EQ(result.num_samples, 0u);
    EXPECT_EQ(result.hit_rate, 0.0);
}

TEST(BacktestHarness, WriteCsvProducesExpectedRowCount) {
    BacktestHarness bt(2);
    for (int i = 0; i < 5; ++i) bt.record(static_cast<uint64_t>(i), 1.0, 100.0 + i);
    const std::string path = "/tmp/lb_test_backtest_output.csv";
    bt.write_csv(path);

    std::ifstream in(path);
    ASSERT_TRUE(in.is_open());
    std::string line;
    std::size_t line_count = 0;
    while (std::getline(in, line)) ++line_count;
    // header + (5 samples - horizon 2) = header + 3
    EXPECT_EQ(line_count, 4u);
}
