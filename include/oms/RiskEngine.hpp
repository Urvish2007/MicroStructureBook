#pragma once
#include <cstdint>
#include <cstddef>
#include <deque>
#include "feed/Message.hpp"

// RiskEngine -- simple pre-trade risk checks: a maximum absolute net
// position limit and a sliding-window maximum order rate, the two
// checks essentially every real OMS applies before an order is allowed
// to leave the building.
//
// SCOPE NOTE: this class uses std::deque for the sliding rate-limit
// window, which does allocate. That's a deliberate choice, not an
// oversight: the project's "zero heap allocation on the hot path"
// claim is specifically about OrderBook::add_order/cancel_order/
// modify_order/apply_trade processing raw market-data events (which
// can arrive at line rate); pre-trade risk checks run once per order
// THIS strategy submits, which is orders of magnitude lower frequency,
// and prioritizing simple/obviously-correct code there over allocation
// purity is a reasonable engineering tradeoff, made explicit here
// rather than silently extending the zero-alloc claim further than it
// was actually verified.
namespace lb::oms {

enum class RiskCheckResult { Approved, RejectedMaxPosition, RejectedMaxOrderRate };

class RiskEngine {
public:
    struct Config {
        int64_t max_abs_position = 10'000;        // shares/contracts
        std::size_t max_orders_per_window = 100;  // rate limit
        uint64_t rate_window_ns = 1'000'000'000;  // 1 second
    };

    explicit RiskEngine(Config cfg) : cfg_(cfg) {}
    RiskEngine() : RiskEngine(Config()) {}

    // Pre-trade check: does NOT itself update position (an order being
    // approved doesn't mean it will fill) -- see on_fill().
    RiskCheckResult check_new_order(feed::Side side, uint32_t quantity, uint64_t timestamp_ns) noexcept;

    // Called once a fill is confirmed, to keep net position current.
    void on_fill(feed::Side side, uint32_t filled_quantity) noexcept;

    int64_t net_position() const noexcept { return net_position_; }
    std::size_t orders_in_current_window() const noexcept { return recent_order_times_ns_.size(); }

private:
    Config cfg_;
    int64_t net_position_ = 0;
    std::deque<uint64_t> recent_order_times_ns_;
};

} // namespace lb::oms
