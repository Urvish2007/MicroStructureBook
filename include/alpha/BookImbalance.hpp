#pragma once
#include <vector>
#include <cstddef>
#include "alpha/IAlphaSignal.hpp"

// BookImbalance -- multi-level weighted order book imbalance.
//
// A common practitioner signal that generalizes top-of-book imbalance
// ((bid_qty - ask_qty) / (bid_qty + ask_qty)) to the first `num_levels`
// price levels on each side, with the touch weighted most heavily and
// deeper levels geometrically discounted (weight_i = level_decay^i for
// i = 0 at the touch): deeper resting liquidity is real, but is less
// informative about imminent price movement than what's sitting right
// at the best bid/ask, since it can be pulled or re-priced before ever
// being reached.
//
//   weighted_bid = sum_i  level_decay^i * bid_qty_i
//   weighted_ask = sum_i  level_decay^i * ask_qty_i
//   imbalance    = (weighted_bid - weighted_ask) / (weighted_bid + weighted_ask)
//
// Output is bounded in [-1, +1]: +1 means all weighted depth is on the
// bid side (strong buy pressure), -1 the mirror image, 0.0 a balanced
// or (during warmup / a one-sided book) indeterminate book.
namespace lb::alpha {

class BookImbalance : public IAlphaSignal<BookImbalance> {
public:
    struct Config {
        std::size_t num_levels = 5;
        double level_decay = 0.7; // weight multiplier per level moving away from the touch
    };

    static constexpr std::size_t kMaxLevels = 32; // stack-buffer cap for snapshot_bids/asks

    explicit BookImbalance(Config cfg);
    BookImbalance() : BookImbalance(Config()) {}

    double compute(const orderbook::OrderBook& book) noexcept;
    const char* name_impl() const noexcept { return "BookImbalance"; }

private:
    Config cfg_;
    std::vector<double> weights_; // precomputed once at construction, not on the hot path
};

} // namespace lb::alpha
