#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>
#include "feed/Message.hpp"

// RiskEngine -- pre-trade risk checks: a maximum absolute position limit
// and a sliding-window maximum order rate.
//
// FIXES vs. the first version:
//  * The position check now uses WORST-CASE exposure: current position
//    plus every still-open (approved, not yet filled or cancelled) order
//    on the same side. Before, only filled position counted, so any
//    number of working orders could be approved.
//  * The owner must report outcomes back: on_fill() when shares fill and
//    on_cancel() when an approved order's remainder is cancelled. (The
//    demo now does this; before, on_fill() was never called and the
//    position limit could never trigger.)
//  * The rate window is a fixed-size ring sized once at construction, so
//    check_new_order() no longer allocates (it used std::deque).
//  * Timestamps that go backwards no longer underflow the window math.
namespace lb::oms {

enum class RiskCheckResult { Approved, RejectedMaxPosition, RejectedMaxOrderRate };

class RiskEngine {
public:
    struct Config {
        int64_t max_abs_position = 10'000;        // shares/contracts
        std::size_t max_orders_per_window = 100;  // rate limit
        uint64_t rate_window_ns = 1'000'000'000;  // 1 second
    };

    explicit RiskEngine(Config cfg);
    RiskEngine() : RiskEngine(Config()) {}

    // On approval the quantity is RESERVED as open exposure on that side
    // until on_fill()/on_cancel() release it.
    RiskCheckResult check_new_order(feed::Side side, uint32_t quantity, uint64_t timestamp_ns) noexcept;

    // Shares filled: moves them from open exposure into net position.
    void on_fill(feed::Side side, uint32_t filled_quantity) noexcept;
    // Unfilled remainder of an approved order was cancelled.
    void on_cancel(feed::Side side, uint32_t cancelled_quantity) noexcept;

    int64_t net_position() const noexcept { return net_position_; }
    uint64_t open_buy_quantity() const noexcept { return open_buy_qty_; }
    uint64_t open_sell_quantity() const noexcept { return open_sell_qty_; }
    std::size_t orders_in_current_window() const noexcept { return window_count_; }

private:
    void purge_window(uint64_t now_ns) noexcept;

    Config cfg_;
    int64_t net_position_ = 0;
    uint64_t open_buy_qty_ = 0;
    uint64_t open_sell_qty_ = 0;

    std::vector<uint64_t> window_; // ring of order timestamps, capacity = max_orders_per_window
    std::size_t window_head_ = 0;  // oldest
    std::size_t window_count_ = 0;
};

} // namespace lb::oms
