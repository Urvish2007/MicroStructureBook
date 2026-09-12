#pragma once
#include <vector>
#include <cstddef>
#include <cstdint>
#include "alpha/IAlphaSignal.hpp"

// OrderFlowImbalance -- the primary alpha signal, based on the order
// flow imbalance measure introduced in Cont, Kukanov & Stoikov (2014),
// "The Price Impact of Order Book Events", Journal of Financial
// Econometrics. The paper shows that a simple linear combination of
// same-side-of-book quote changes at each event explains same-period
// price impact far better than trade-sign-based measures alone.
//
// At each event n, define the bid- and ask-side contributions from the
// change in the best quote (price P, size q) versus the previous event:
//
//   delta_bid_n = q_bid_n                       if P_bid_n  > P_bid_{n-1}
//               = q_bid_n - q_bid_{n-1}         if P_bid_n == P_bid_{n-1}
//               = -q_bid_{n-1}                  if P_bid_n  < P_bid_{n-1}
//
//   delta_ask_n = -q_ask_{n-1}                  if P_ask_n  > P_ask_{n-1}
//               = q_ask_n - q_ask_{n-1}         if P_ask_n == P_ask_{n-1}
//               = q_ask_n                       if P_ask_n  < P_ask_{n-1}
//
//   e_n = delta_bid_n - delta_ask_n
//
// e_n is positive when buy-side pressure increases (bid price/size up)
// or sell-side pressure decreases (ask price up / ask size down), and
// negative in the mirror cases -- consistent with "OFI > 0 => expect
// upward price pressure". This class reports a rolling sum of e_n over
// a configurable event window, which is the form typically used as a
// short-horizon predictive feature.
namespace lb::alpha {

class OrderFlowImbalance : public IAlphaSignal<OrderFlowImbalance> {
public:
    explicit OrderFlowImbalance(std::size_t window_size = 50);

    double compute(const orderbook::OrderBook& book) noexcept;
    const char* name_impl() const noexcept { return "OrderFlowImbalance"; }

private:
    std::size_t window_size_;
    std::vector<double> window_; // circular buffer of per-event e_n contributions
    std::size_t window_pos_ = 0;
    double window_sum_ = 0.0;

    bool has_prev_ = false;
    int64_t prev_bid_price_ = 0;
    uint64_t prev_bid_qty_ = 0;
    int64_t prev_ask_price_ = 0;
    uint64_t prev_ask_qty_ = 0;
};

} // namespace lb::alpha
