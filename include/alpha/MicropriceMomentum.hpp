#pragma once
#include <vector>
#include <cstddef>
#include "alpha/IAlphaSignal.hpp"

// MicropriceMomentum -- short-horizon microprice deviation/momentum.
//
// The microprice (see OrderBook::microprice(), a quantity-weighted mid
// that leans toward whichever side of the book carries less resting
// size) is a better short-term fair-value estimate than the naive mid,
// since it already reacts to book imbalance. This signal tracks its
// own short-term rate of change: the difference between the current
// microprice and the microprice observed `lookback` book events ago,
// via a fixed-size circular buffer (no allocation on the hot path).
//
// A positive value means the microprice has been drifting up over the
// lookback window (momentum continuing upward); a negative value the
// mirror image. Returns 0.0 during warmup (fewer than `lookback` events
// observed so far) or whenever the book is one-sided.
namespace lb::alpha {

class MicropriceMomentum : public IAlphaSignal<MicropriceMomentum> {
public:
    explicit MicropriceMomentum(std::size_t lookback = 20);

    double compute(const orderbook::OrderBook& book) noexcept;
    const char* name_impl() const noexcept { return "MicropriceMomentum"; }

private:
    std::size_t lookback_;
    std::vector<double> history_; // circular buffer of past microprices
    std::size_t pos_ = 0;
    std::size_t samples_seen_ = 0;
};

} // namespace lb::alpha
