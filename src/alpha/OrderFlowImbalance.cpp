#include "alpha/OrderFlowImbalance.hpp"

namespace lb::alpha {

OrderFlowImbalance::OrderFlowImbalance(std::size_t window_size)
    : window_size_(window_size > 0 ? window_size : 1), window_(window_size_, 0.0) {}

double OrderFlowImbalance::compute(const orderbook::OrderBook& book) noexcept {
    int64_t bid_price, ask_price;
    uint64_t bid_qty, ask_qty;
    if (!book.best_bid(bid_price, bid_qty) || !book.best_ask(ask_price, ask_qty)) {
        return window_sum_; // one-sided book: report last known value rather than resetting
    }

    double e_n = 0.0;
    if (has_prev_) {
        double delta_bid;
        if (bid_price > prev_bid_price_) delta_bid = static_cast<double>(bid_qty);
        else if (bid_price == prev_bid_price_) delta_bid = static_cast<double>(bid_qty) - static_cast<double>(prev_bid_qty_);
        else delta_bid = -static_cast<double>(prev_bid_qty_);

        double delta_ask;
        if (ask_price > prev_ask_price_) delta_ask = -static_cast<double>(prev_ask_qty_);
        else if (ask_price == prev_ask_price_) delta_ask = static_cast<double>(ask_qty) - static_cast<double>(prev_ask_qty_);
        else delta_ask = static_cast<double>(ask_qty);

        e_n = delta_bid - delta_ask;
    }

    has_prev_ = true;
    prev_bid_price_ = bid_price;
    prev_bid_qty_ = bid_qty;
    prev_ask_price_ = ask_price;
    prev_ask_qty_ = ask_qty;

    // Rolling-window sum via circular buffer: subtract the value being
    // evicted, add the new one -- O(1) per event, no allocation.
    window_sum_ -= window_[window_pos_];
    window_[window_pos_] = e_n;
    window_sum_ += e_n;
    window_pos_ = (window_pos_ + 1) % window_size_;

    return window_sum_;
}

} // namespace lb::alpha
