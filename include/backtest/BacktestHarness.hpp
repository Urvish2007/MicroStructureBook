#pragma once
#include <vector>
#include <string>
#include <cstdint>

// BacktestHarness -- walk-forward evaluation of an alpha signal against
// its own forward price movement.
//
// "Walk-forward" here means: for each recorded (timestamp, signal_value,
// reference_price) sample, the harness looks `horizon` samples AHEAD in
// the same recorded sequence to compute the realized forward return.
// Nothing about the signal's own computation is allowed to see that
// future value -- callers record signal_value using only information
// available at or before its own timestamp (that's simply how the
// signal classes in alpha/ are written: compute() only ever reads the
// current OrderBook state). The harness's only job is to pair each
// already-computed signal value with what actually happened next.
//
// PnL MODEL: naive execution AT the recorded reference price (mid or
// microprice), i.e. this deliberately does NOT model the queue-
// position/partial-fill realism of oms::SimulatedExchange. That's by
// design: this harness answers "does the signal have predictive content
// at all", which is a prior question to "how much of that content
// survives realistic execution" -- the latter is what wiring
// SimulatedExchange + RiskEngine together (done in src/main.cpp) is for.
namespace lb::backtest {

struct SignalSample {
    uint64_t timestamp_ns = 0;
    double signal_value = 0.0;
    double reference_price = 0.0; // mid or microprice at the time the signal was observed
};

struct EvaluationResult {
    std::string signal_name;
    std::size_t num_samples = 0;          // samples with a valid forward return
    double hit_rate = 0.0;                // P(sign(signal) == sign(forward_return) | forward_return != 0)
    double information_coefficient = 0.0; // Pearson correlation of signal_value vs forward_return
    double total_pnl_ticks = 0.0;         // sum of sign(signal) * forward_return, in price ticks
    double mean_forward_return_ticks = 0.0;
};

class BacktestHarness {
public:
    explicit BacktestHarness(std::size_t forward_horizon_samples = 20)
        : horizon_(forward_horizon_samples > 0 ? forward_horizon_samples : 1) {}

    void record(uint64_t timestamp_ns, double signal_value, double reference_price);

    // Pre-size the sample buffer so record() does not reallocate inside a
    // latency-measured loop (vector growth showed up as tail spikes).
    void reserve(std::size_t samples) { samples_.reserve(samples); }

    EvaluationResult evaluate(const std::string& signal_name) const;

    // Writes timestamp,signal_value,reference_price,forward_return for
    // every sample with a valid forward return, for
    // scripts/plot_backtest_results.py.
    void write_csv(const std::string& path) const;

    std::size_t sample_count() const noexcept { return samples_.size(); }

private:
    std::size_t horizon_;
    std::vector<SignalSample> samples_;
};

} // namespace lb::backtest
