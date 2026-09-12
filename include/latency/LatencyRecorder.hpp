#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <vector>
#include <string>
#include "latency/TscClock.hpp"

// LatencyHistogram / LatencyRecorder -- the instrumentation backbone used
// to report p50/p90/p99/p99.9/max tick-to-trade latency.
//
// Design goals, in priority order:
//   1. record() must be hot-path safe: O(1), no allocation, no locks.
//   2. Fixed memory footprint (no growth => no allocation surprises).
//   3. Reasonable percentile accuracy across a huge dynamic range
//      (single-digit nanoseconds up to multi-second outliers) without
//      needing HdrHistogram's full auto-resizing machinery.
//
// We use a simplified log-scale histogram: values are bucketed by their
// power-of-two "decade" (i.e. by the position of the highest set bit),
// with kSubBuckets linear subdivisions inside each decade. This gives
// roughly constant *relative* precision (~1/kSubBuckets, i.e. ~3% with
// 32 sub-buckets) across the full range using a small, fixed-size array
// -- the same core idea as HdrHistogram, intentionally simplified for an
// educational codebase.
namespace lb::latency {

class LatencyHistogram {
public:
    static constexpr int kMaxDecades = 34;  // up to ~2^34 ns =~ 4.6 hours
    static constexpr int kSubBuckets = 32;  // linear subdivisions per decade
    static constexpr int kNumBuckets = kMaxDecades * kSubBuckets;

    LatencyHistogram() noexcept { reset(); }

    // Not copyable/movable: contains std::atomic members. Every user of
    // this class (LatencyRecorder, benchmarks) constructs it in place
    // (e.g. via std::vector<T>(n), which default-constructs without
    // needing move/copy) rather than copying or reassigning instances.
    LatencyHistogram(const LatencyHistogram&) = delete;
    LatencyHistogram& operator=(const LatencyHistogram&) = delete;

    void reset() noexcept {
        for (auto& b : buckets_) b.store(0, std::memory_order_relaxed);
        count_.store(0, std::memory_order_relaxed);
        max_ns_.store(0, std::memory_order_relaxed);
    }

    // Hot-path safe: one branchless-ish bucket computation + one atomic
    // fetch_add + a CAS loop to update max (extremely rarely contended,
    // since a new max is by definition a rare event).
    inline void record(uint64_t value_ns) noexcept {
        const std::size_t idx = bucket_index(value_ns);
        buckets_[idx].fetch_add(1, std::memory_order_relaxed);
        count_.fetch_add(1, std::memory_order_relaxed);
        uint64_t prev_max = max_ns_.load(std::memory_order_relaxed);
        while (value_ns > prev_max &&
               !max_ns_.compare_exchange_weak(prev_max, value_ns, std::memory_order_relaxed)) {
            // retry with updated prev_max
        }
    }

    uint64_t count() const noexcept { return count_.load(std::memory_order_relaxed); }
    uint64_t max_ns() const noexcept { return max_ns_.load(std::memory_order_relaxed); }

    // Approximate value at the given percentile (0.0-100.0]. Linear scan
    // over the (small, fixed-size) bucket array -- a reporting-time
    // operation only, never called from the hot path.
    double percentile(double pct) const noexcept;

    struct Summary {
        uint64_t count = 0;
        double p50 = 0, p90 = 0, p99 = 0, p999 = 0, p9999 = 0;
        uint64_t max_ns = 0;
    };
    Summary summarize() const noexcept;

    // Writes non-empty (bucket_lower_bound_ns, count) pairs to CSV for
    // scripts/plot_latency_histogram.py. Not hot-path; call once at the
    // end of a run.
    void write_csv(const std::string& path) const;

    // Raw bucket counts + the nanosecond value each bucket's lower edge
    // represents, exposed for the CSV/plotting script and tests.
    uint64_t bucket_count(std::size_t bucket_index) const noexcept {
        return buckets_[bucket_index].load(std::memory_order_relaxed);
    }
    static uint64_t bucket_lower_bound_ns(std::size_t bucket_index) noexcept;

private:
    static std::size_t bucket_index(uint64_t value_ns) noexcept;

    std::array<std::atomic<uint64_t>, kNumBuckets> buckets_;
    std::atomic<uint64_t> count_;
    std::atomic<uint64_t> max_ns_;
};

// RAII stopwatch: records elapsed wall time (via TscClock) into a
// histogram when the guard goes out of scope. Typical hot-path usage:
//
//     { ScopedLatencyTimer t(recorder.stage(kFeedToBook)); process(msg); }
//
class ScopedLatencyTimer {
public:
    explicit ScopedLatencyTimer(LatencyHistogram& hist) noexcept
        : hist_(hist), start_cycles_(TscClock::read_raw()) {}

    ~ScopedLatencyTimer() {
        const uint64_t end_cycles = TscClock::read_raw();
        hist_.record(TscClock::elapsed_ns(start_cycles_, end_cycles));
    }

    ScopedLatencyTimer(const ScopedLatencyTimer&) = delete;
    ScopedLatencyTimer& operator=(const ScopedLatencyTimer&) = delete;

private:
    LatencyHistogram& hist_;
    uint64_t start_cycles_;
};

// A named set of per-stage histograms covering one pipeline, e.g.
// {feed_to_book, book_to_signal, signal_to_risk, risk_to_exchange}, plus a
// dedicated end-to-end "tick_to_trade" stage.
class LatencyRecorder {
public:
    explicit LatencyRecorder(std::size_t num_stages) : stages_(num_stages) {}

    inline void record(std::size_t stage, uint64_t value_ns) noexcept {
        stages_[stage].record(value_ns);
    }

    const LatencyHistogram& stage(std::size_t idx) const noexcept { return stages_[idx]; }
    LatencyHistogram& stage(std::size_t idx) noexcept { return stages_[idx]; }
    std::size_t num_stages() const noexcept { return stages_.size(); }

    // Measures LatencyRecorder's own instrumentation overhead: the average
    // wall-clock cost of a single record() call, isolated from any real
    // pipeline work. The README reports this number honestly so the
    // latency histograms can be read net of measurement overhead.
    static double measure_self_overhead_ns(std::size_t iterations = 1'000'000);

private:
    std::vector<LatencyHistogram> stages_;
};

} // namespace lb::latency
