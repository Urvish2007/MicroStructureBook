#include "alpha/BookImbalance.hpp"
#include <cmath>
#include <algorithm>

namespace lb::alpha {

BookImbalance::BookImbalance(Config cfg) : cfg_(cfg) {
    cfg_.num_levels = std::min(cfg_.num_levels, kMaxLevels);
    if (cfg_.num_levels == 0) cfg_.num_levels = 1;
    weights_.resize(cfg_.num_levels);
    double w = 1.0;
    for (std::size_t i = 0; i < cfg_.num_levels; ++i) {
        weights_[i] = w;
        w *= cfg_.level_decay;
    }
}

double BookImbalance::compute(const orderbook::OrderBook& book) noexcept {
    orderbook::OrderBook::L2Level bid_buf[kMaxLevels];
    orderbook::OrderBook::L2Level ask_buf[kMaxLevels];

    const std::size_t nb = book.snapshot_bids(bid_buf, cfg_.num_levels);
    const std::size_t na = book.snapshot_asks(ask_buf, cfg_.num_levels);

    double weighted_bid = 0.0;
    double weighted_ask = 0.0;
    for (std::size_t i = 0; i < nb; ++i) weighted_bid += weights_[i] * static_cast<double>(bid_buf[i].quantity);
    for (std::size_t i = 0; i < na; ++i) weighted_ask += weights_[i] * static_cast<double>(ask_buf[i].quantity);

    const double denom = weighted_bid + weighted_ask;
    if (denom <= 0.0) return 0.0;
    return (weighted_bid - weighted_ask) / denom;
}

} // namespace lb::alpha
