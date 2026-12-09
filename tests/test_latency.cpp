#include <gtest/gtest.h>
#include "latency/LatencyRecorder.hpp"
#include "latency/TscClock.hpp"
#include <thread>
#include <chrono>

using lb::latency::LatencyHistogram;

// Regression: percentiles used to return the bucket's LOWER edge, so a
// histogram holding only 1000 ns reported p50 = 992 ns (below every sample).
TEST(LatencyHistogram, PercentilesNeverUnderReportTheRecordedValues) {
    LatencyHistogram h;
    for (int i = 0; i < 1000; ++i) h.record(1000);
    EXPECT_GE(h.percentile(50.0), 1000.0);
    EXPECT_LE(h.percentile(50.0), 1000.0 * 1.04); // within one ~3% bucket
    EXPECT_EQ(h.percentile(100.0), 1000.0);       // capped at the true max
}

TEST(LatencyHistogram, TailPercentileReflectsTheSlowOutlier) {
    LatencyHistogram h;
    for (int i = 0; i < 999; ++i) h.record(100);
    h.record(50'000);
    EXPECT_LT(h.percentile(99.0), 200.0);
    EXPECT_GE(h.percentile(99.99), 50'000.0 * 0.97);
    EXPECT_EQ(h.max_ns(), 50'000u);
}

TEST(TscClock, CalibratedClockMeasuresASleepRoughlyCorrectly) {
    lb::latency::TscClock::calibrate(50);
    const uint64_t a = lb::latency::TscClock::read_raw();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const uint64_t b = lb::latency::TscClock::read_raw();
    const double ms = static_cast<double>(lb::latency::TscClock::elapsed_ns(a, b)) / 1e6;
    EXPECT_GT(ms, 15.0);
    EXPECT_LT(ms, 200.0);
}
