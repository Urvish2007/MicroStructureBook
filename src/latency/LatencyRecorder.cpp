#include "latency/LatencyRecorder.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <cstdio>

namespace lb::latency {

std::size_t LatencyHistogram::bucket_index(uint64_t value_ns) noexcept {
    if (value_ns < 1) {
        return 0;
    }
    // decade = floor(log2(value_ns)): position of the highest set bit.
    int decade = 63 - __builtin_clzll(value_ns);
    if (decade >= kMaxDecades) decade = kMaxDecades - 1;

    const uint64_t decade_start = (uint64_t{1} << decade);
    const uint64_t decade_width = decade_start; // range is [2^d, 2^(d+1))
    const uint64_t offset = value_ns - decade_start;
    int sub = static_cast<int>((offset * static_cast<uint64_t>(kSubBuckets)) / decade_width);
    if (sub >= kSubBuckets) sub = kSubBuckets - 1;

    return static_cast<std::size_t>(decade) * static_cast<std::size_t>(kSubBuckets) +
           static_cast<std::size_t>(sub);
}

uint64_t LatencyHistogram::bucket_lower_bound_ns(std::size_t bucket_index) noexcept {
    const int decade = static_cast<int>(bucket_index / static_cast<std::size_t>(kSubBuckets));
    const int sub = static_cast<int>(bucket_index % static_cast<std::size_t>(kSubBuckets));
    const uint64_t decade_start = (uint64_t{1} << decade);
    const uint64_t decade_width = decade_start;
    return decade_start + (static_cast<uint64_t>(sub) * decade_width) / static_cast<uint64_t>(kSubBuckets);
}

double LatencyHistogram::percentile(double pct) const noexcept {
    const uint64_t total = count();
    if (total == 0) return 0.0;

    const uint64_t target = static_cast<uint64_t>(
        std::ceil((pct / 100.0) * static_cast<double>(total)));

    uint64_t running = 0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(kNumBuckets); ++i) {
        running += buckets_[i].load(std::memory_order_relaxed);
        if (running >= std::max<uint64_t>(target, 1)) {
            // FIX: report the bucket's UPPER edge (capped at the true max).
            // The lower edge under-reported every percentile by up to one
            // bucket width (~3%); latency budgets need the conservative side.
            const uint64_t upper = (i + 1 < static_cast<std::size_t>(kNumBuckets))
                                       ? bucket_lower_bound_ns(i + 1) - 1
                                       : max_ns();
            return static_cast<double>(std::min(upper, max_ns()));
        }
    }
    return static_cast<double>(max_ns());
}

LatencyHistogram::Summary LatencyHistogram::summarize() const noexcept {
    Summary s;
    s.count = count();
    s.max_ns = max_ns();
    if (s.count == 0) return s;
    s.p50 = percentile(50.0);
    s.p90 = percentile(90.0);
    s.p99 = percentile(99.0);
    s.p999 = percentile(99.9);
    s.p9999 = percentile(99.99);
    return s;
}

void LatencyHistogram::write_csv(const std::string& path) const {
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) {
        std::fprintf(stderr, "LatencyHistogram: could not open '%s' for writing\n", path.c_str());
        return;
    }
    out << "bucket_lower_bound_ns,count\n";
    for (std::size_t i = 0; i < static_cast<std::size_t>(kNumBuckets); ++i) {
        const uint64_t c = buckets_[i].load(std::memory_order_relaxed);
        if (c > 0) {
            out << bucket_lower_bound_ns(i) << ',' << c << '\n';
        }
    }
}

double LatencyRecorder::measure_self_overhead_ns(std::size_t iterations) {
    LatencyHistogram scratch;
    const auto t0 = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < iterations; ++i) {
        scratch.record(1234); // representative fixed value; content doesn't matter
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double total_ns = static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    return total_ns / static_cast<double>(iterations);
}

} // namespace lb::latency
