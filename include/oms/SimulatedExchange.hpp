#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>
#include "feed/Message.hpp"

// SimulatedExchange -- a queue-position-aware fill simulator for orders
// this project's own strategy submits into the reconstructed book.
//
// Each working order remembers `queue_ahead`: the quantity already
// resting at its price when it was submitted. Market trades at that
// price drain queue_ahead first; only then do they fill this order.
//
// FIXES vs. the first version:
//  * Finished orders (filled or cancelled) are REMOVED from the working
//    set and only counted in cumulative stats. Before, every order ever
//    submitted stayed in an unordered_map that on_market_trade() walked
//    on every trade: 136 ns with 100 orders, 395 us with 100k.
//  * Trades are matched by SIDE. A trade reports the side of the resting
//    order that was hit; only our orders on that same side can fill.
//  * Trade-through: if the market trades at a price WORSE than ours on
//    our side (e.g. resting sells hit at 1006 while our sell rests at
//    1005), we would have been ahead in price priority, so our order
//    fills completely.
//  * Cancels ahead of us: on_level_update() clamps queue_ahead to the
//    level's current total size -- everything ahead of us must still be
//    in that level, so queue_ahead can never exceed it.
//  * Every fill is reported through last_fills() so the caller can
//    update its RiskEngine position.
//
// Simplifying assumption still in place: two of our own orders at the
// same price each track their own queue independently.
namespace lb::oms {

enum class OrderStatus { Working, PartiallyFilled, Filled, Cancelled };

struct SimulatedOrder {
    uint64_t order_id = 0;
    feed::Side side = feed::Side::Buy;
    int64_t price_ticks = 0;
    uint32_t original_quantity = 0;
    uint32_t filled_quantity = 0;
    uint64_t queue_ahead = 0;
    uint64_t submit_time_ns = 0;
    OrderStatus status = OrderStatus::Working;
};

struct FillEvent {
    uint64_t order_id = 0;
    feed::Side side = feed::Side::Buy;
    int64_t price_ticks = 0;
    uint32_t quantity = 0;
    bool order_complete = false;
};

struct CancelEvent {
    uint64_t order_id = 0;
    feed::Side side = feed::Side::Buy;
    uint32_t unfilled_quantity = 0;
};

class SimulatedExchange {
public:
    explicit SimulatedExchange(std::size_t expected_working_orders = 1024);

    uint64_t submit_limit_order(feed::Side side, int64_t price_ticks, uint32_t quantity,
                                 uint64_t queue_ahead, uint64_t submit_time_ns = 0) noexcept;

    // Removes a working order. Returns its unfilled quantity (0 if unknown).
    uint32_t cancel_order(uint64_t order_id) noexcept;

    // Cancels every working order submitted before `cutoff_ns`; the
    // cancelled orders are available via last_cancels().
    std::size_t cancel_orders_older_than(uint64_t cutoff_ns) noexcept;

    // A market trade hit resting orders on `resting_side` at `price_ticks`.
    // Returns how many of our orders filled (see last_fills()).
    std::size_t on_market_trade(feed::Side resting_side, int64_t price_ticks, uint32_t traded_quantity) noexcept;

    // Legacy, side-agnostic form kept for older callers: same-price queue
    // logic only, no trade-through.
    std::size_t on_market_trade(int64_t price_ticks, uint32_t traded_quantity) noexcept;

    // The book level (side, price) now holds `level_quantity` in total.
    void on_level_update(feed::Side side, int64_t price_ticks, uint64_t level_quantity) noexcept;

    const std::vector<FillEvent>& last_fills() const noexcept { return fills_; }
    const std::vector<CancelEvent>& last_cancels() const noexcept { return cancels_; }

    // Only WORKING orders can be looked up; finished orders are removed.
    const SimulatedOrder* get_order(uint64_t order_id) const noexcept;
    std::size_t working_order_count() const noexcept { return working_.size(); }

    struct FillStats {
        std::size_t working = 0;           // open, nothing filled yet
        std::size_t partially_filled = 0;  // open, some filled
        std::size_t filled = 0;            // completed (cumulative)
        std::size_t cancelled = 0;         // cancelled (cumulative)
        uint64_t total_filled_quantity = 0;
    };
    FillStats fill_stats() const noexcept;

private:
    void fill(std::size_t idx, uint32_t quantity) noexcept;
    void remove_at(std::size_t idx) noexcept;
    std::size_t index_of(uint64_t order_id) const noexcept;
    std::size_t match(bool check_side, feed::Side resting_side, int64_t price_ticks,
                      uint32_t traded_quantity, bool allow_trade_through) noexcept;

    std::vector<SimulatedOrder> working_; // small: bounded by RiskEngine exposure
    std::vector<FillEvent> fills_;
    std::vector<CancelEvent> cancels_;
    uint64_t next_order_id_ = 1;
    std::size_t filled_count_ = 0;
    std::size_t cancelled_count_ = 0;
    uint64_t total_filled_quantity_ = 0;
    uint64_t oldest_submit_ns_ = 0; // lower bound on working orders' submit times
};

} // namespace lb::oms
