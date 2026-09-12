#include "backtest/BacktestHarness.hpp"
#include <fstream>
#include <cmath>
#include <cstdio>
#include <algorithm>

namespace lb::backtest {

namespace {
int sign(double x) noexcept {
    if (x > 0.0) return 1;
    if (x < 0.0) return -1;
    return 0;
}
} // namespace

void BacktestHarness::record(uint64_t timestamp_ns, double signal_value, double reference_price) {
    samples_.push_back(SignalSample{timestamp_ns, signal_value, reference_price});
}

EvaluationResult BacktestHarness::evaluate(const std::string& signal_name) const {
    EvaluationResult result;
    result.signal_name = signal_name;

    if (samples_.size() <= horizon_) return result; // not enough data for even one forward-looking pair

    const std::size_t n = samples_.size() - horizon_;

    std::size_t hit_eligible = 0, hits = 0;
    double sum_signal = 0.0, sum_return = 0.0;
    double sum_signal_sq = 0.0, sum_return_sq = 0.0, sum_signal_return = 0.0;
    double pnl = 0.0;

    for (std::size_t i = 0; i < n; ++i) {
        const double forward_return = samples_[i + horizon_].reference_price - samples_[i].reference_price;
        const double s = samples_[i].signal_value;

        sum_signal += s;
        sum_return += forward_return;
        sum_signal_sq += s * s;
        sum_return_sq += forward_return * forward_return;
        sum_signal_return += s * forward_return;

        pnl += static_cast<double>(sign(s)) * forward_return;

        if (forward_return != 0.0) {
            ++hit_eligible;
            if (sign(s) == sign(forward_return)) ++hits;
        }
    }

    result.num_samples = n;
    result.total_pnl_ticks = pnl;
    result.mean_forward_return_ticks = sum_return / static_cast<double>(n);
    result.hit_rate = (hit_eligible > 0) ? static_cast<double>(hits) / static_cast<double>(hit_eligible) : 0.0;

    // Pearson correlation coefficient (information coefficient).
    const double nd = static_cast<double>(n);
    const double cov = sum_signal_return / nd - (sum_signal / nd) * (sum_return / nd);
    const double var_signal = sum_signal_sq / nd - (sum_signal / nd) * (sum_signal / nd);
    const double var_return = sum_return_sq / nd - (sum_return / nd) * (sum_return / nd);
    const double denom = std::sqrt(std::max(var_signal, 0.0)) * std::sqrt(std::max(var_return, 0.0));
    result.information_coefficient = (denom > 1e-12) ? (cov / denom) : 0.0;

    return result;
}

void BacktestHarness::write_csv(const std::string& path) const {
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) {
        std::fprintf(stderr, "BacktestHarness: could not open '%s' for writing\n", path.c_str());
        return;
    }
    out << "timestamp_ns,signal_value,reference_price,forward_return\n";
    if (samples_.size() <= horizon_) return;
    const std::size_t n = samples_.size() - horizon_;
    for (std::size_t i = 0; i < n; ++i) {
        const double forward_return = samples_[i + horizon_].reference_price - samples_[i].reference_price;
        out << samples_[i].timestamp_ns << ','
            << samples_[i].signal_value << ','
            << samples_[i].reference_price << ','
            << forward_return << '\n';
    }
}

} // namespace lb::backtest
