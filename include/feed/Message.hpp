#pragma once
#include <cstdint>
#include <type_traits>

// Message.hpp -- the single fixed-size, trivially-copyable event type that
// flows through the entire hot path: feed handler -> SPSC ring buffer ->
// order book -> alpha signals -> OMS. No strings, no variable-length
// fields, no heap-owning members -- by construction, nothing in this
// struct can trigger an allocation no matter how it's copied or stored.
namespace lb::feed {

enum class MessageType : uint8_t {
    Add    = 0, // new resting order
    Cancel = 1, // full cancellation of a resting order
    Modify = 2, // quantity change on a resting order (see OrderBook::modify_order)
    Trade  = 3, // execution against a resting order
    Delete = 4, // exchange "delete" (treated identically to Cancel)
};

enum class Side : uint8_t { Buy = 0, Sell = 1 };

// Field convention by message type:
//   Add            : order_id = new order's ID, price_ticks/quantity/side as given
//   Cancel/Delete  : order_id = order being removed; other fields unused
//   Modify         : order_id = order being resized; quantity = amount
//                    REMOVED (partial cancellation), matching LOBSTER's
//                    type-2 message and NASDAQ ITCH's Order Cancel message
//   Trade          : order_id = RESTING order being executed against;
//                    quantity = EXECUTED quantity (may be a partial fill);
//                    price_ticks = trade price (kept for logging/backtest
//                    use -- OrderBook::apply_trade itself only needs the
//                    resting order_id and executed quantity, since the
//                    resting order already knows its own price).
struct OrderMessage {
    uint64_t timestamp_ns = 0;   // exchange (or synthetic) event time
    uint64_t order_id = 0;
    int64_t  price_ticks = 0;    // integer price in ticks -- never a float on the hot path
    uint32_t quantity = 0;
    MessageType type = MessageType::Add;
    Side side = Side::Buy;
    // No explicit padding needed: 30 bytes of fields above, and the
    // struct's 8-byte alignment (driven by the uint64_t/int64_t members)
    // already rounds the total size up to a cache-friendly 32 bytes via
    // 2 bytes of trailing compiler-inserted padding.
};

static_assert(std::is_trivially_copyable_v<OrderMessage>,
              "OrderMessage must stay trivially copyable to flow through SPSCRingBuffer");
static_assert(sizeof(OrderMessage) == 32,
              "OrderMessage size drifted from the documented 32 bytes -- check padding");

} // namespace lb::feed
