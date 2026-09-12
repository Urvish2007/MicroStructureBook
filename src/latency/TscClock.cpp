#include "latency/TscClock.hpp"
#include <vector>
#include <cmath>
#include <thread>

namespace lb::latency {

void TscClock::calibrate(unsigned calibration_ms) {
    using clock = std::chrono::steady_clock;

    // Collect (elapsed_cycles, elapsed_ns) sample pairs at ~1ms spacing
    // over the calibration window, then fit cycles = slope * ns via
    // ordinary least squares through the origin (both series start at 0
    // by construction, since we subtract the first sample).
    const auto t0 = clock::now();
    const uint64_t c0 = read_raw();

    std::vector<double> xs_ns;
    std::vector<double> ys_cycles;
    xs_ns.reserve(calibration_ms + 1);
    ys_cycles.reserve(calibration_ms + 1);

    for (unsigned i = 0; i < calibration_ms; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto t = clock::now();
        const uint64_t c = read_raw();
        const double ns = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t - t0).count());
        const double cycles = static_cast<double>(c - c0);
        xs_ns.push_back(ns);
        ys_cycles.push_back(cycles);
    }

    // Least squares slope through the origin: slope = sum(x*y) / sum(x*x)
    double sum_xy = 0.0, sum_xx = 0.0;
    for (std::size_t i = 0; i < xs_ns.size(); ++i) {
        sum_xy += xs_ns[i] * ys_cycles[i];
        sum_xx += xs_ns[i] * xs_ns[i];
    }

    if (sum_xx > 0.0) {
        cycles_per_ns_ = sum_xy / sum_xx;
    } else {
        cycles_per_ns_ = 1.0; // degenerate fallback, should not happen in practice
    }
    calibrated_ = true;
}

} // namespace lb::latency
