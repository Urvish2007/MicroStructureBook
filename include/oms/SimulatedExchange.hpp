#pragma once
#include <cstdint>
#include <cstddef>
#include <unordered_map>
#include "feed/Message.hpp"

// SimulatedExchange -- a queue-position-aware fill simulator for orders
// this project's own strategy submits into the (real or synthetic)
// reconstructed limit order book.
//
// A NAIVE fill model ("the order fills the instant it's resting at the
// touch") badly overstates a passive strategy's realized edge: a resting
// limit order only fills once the market actually trades through its
// price level AND enough volume trades there to consume every order
// that was ahead of it in time priority. This class tracks, per working
// order, a `queue_ahead` counter -- the aggregate quantity that was
// already resting at that price level at submission time -- and drains
// it as subsequent market trades at that level are observed via
// on_market_trade(); only once queue_ahead reaches zero does further
// traded volume at the level start filling THIS order, partially or in
// full.
//
// SIMPLIFYING ASSUMPTION (stated explicitly, not modeled away): this
// treats each of the strategy's own working orders independently. If
// two of the strategy's own orders were resting at the *same* price
// level at the same time, each would independently decrement its own
// queue_ahead against the *full* observed trade volume at that level,
// which slightly overstates fill likelihood for the later of the two.
// In the single-strategy, single-instrument demo this project ships,
// that situation does not arise; a multi-order-per-level strategy would
// need shared, ordered queue accounting instead.
//
// SCOPE NOTE (same as RiskEngine): std::unordered_map here does
// allocate; this operates at "our own order" frequency, not raw
// market-data frequency, so it sits outside the zero-heap-allocation
// claim that applies specifically to OrderBook's message processing.
namespace lb::oms {

enum class OrderStatus { Working, PartiallyFilled, Filled, Cancelled };

struct SimulatedOrder {
    uint64_t order_id = 0;
    feed::Side side = feed::Side::Buy;
    int64_t price_ticks = 0;
    uint32_t original_quantity = 0;
    uint32_t filled_quantity = 0;
    uint64_t queue_ahead = 0;
    OrderStatus status = OrderStatus::Working;
};

class SimulatedExchange {
public:
    // `queue_ahead` should be read from the live book's aggregate resting
    // quantity at `price_ticks` at the moment of submission -- everything
    // already there will trade before this order does.
    uint64_t submit_limit_order(feed::Side side, int64_t price_ticks, uint32_t quantity,
                                 uint64_t queue_ahead) noexcept;

    void cancel_order(uint64_t order_id) noexcept;

    // Feeds an observed market trade at `price_ticks` for `traded_quantity`
    // into the queue-position model for every matching working order.
    // Returns how many of the strategy's own orders were touched
    // (filled or partially filled) by this trade.
    std::size_t on_market_trade(int64_t price_ticks, uint32_t traded_quantity) noexcept;

    const SimulatedOrder* get_order(uint64_t order_id) const noexcept;
    std::size_t working_order_count() const noexcept { return orders_.size(); }

    struct FillStats {
        std::size_t working = 0;
        std::size_t partially_filled = 0;
        std::size_t filled = 0;
        uint64_t total_filled_quantity = 0;
    };
    // Non-hot-path reporting helper: tabulates every tracked order by
    // status. Called once at the end of a run, not per-message.
    FillStats fill_stats() const noexcept;

private:
    std::unordered_map<uint64_t, SimulatedOrder> orders_;
    uint64_t next_order_id_ = 1;
};

} // namespace lb::oms
