#include "orderbook/OrderBook.hpp"

namespace lb::orderbook {

OrderBook::OrderBook(const Config& cfg)
    : min_price_ticks_(cfg.center_price_ticks - static_cast<int64_t>(cfg.num_levels_each_side)),
      max_price_ticks_(cfg.center_price_ticks + static_cast<int64_t>(cfg.num_levels_each_side)),
      num_levels_total_(2 * cfg.num_levels_each_side + 1),
      bid_levels_(num_levels_total_),
      ask_levels_(num_levels_total_),
      order_pool_(cfg.max_orders),
      order_index_(cfg.max_orders) {}

void OrderBook::append_to_level(PriceLevel& level, Order* order) noexcept {
    order->prev = level.tail;
    order->next = nullptr;
    if (level.tail) {
        level.tail->next = order;
    } else {
        level.head = order;
    }
    level.tail = order;
    level.aggregate_qty += order->quantity;
    ++level.order_count;
}

void OrderBook::unlink_from_level(PriceLevel& level, Order* order) noexcept {
    if (order->prev) order->prev->next = order->next; else level.head = order->next;
    if (order->next) order->next->prev = order->prev; else level.tail = order->prev;
    order->prev = order->next = nullptr;
    level.aggregate_qty -= order->quantity;
    --level.order_count;
}

void OrderBook::update_best_on_add(Side side, int64_t idx) noexcept {
    if (side == Side::Buy) {
        if (best_bid_index_ < 0 || idx > best_bid_index_) best_bid_index_ = idx;
    } else {
        if (best_ask_index_ < 0 || idx < best_ask_index_) best_ask_index_ = idx;
    }
}

void OrderBook::recompute_best_if_needed(Side side, int64_t emptied_idx) noexcept {
    int64_t& best = (side == Side::Buy) ? best_bid_index_ : best_ask_index_;
    if (best != emptied_idx) return; // the emptied level wasn't the touch; nothing to do

    if (side == Side::Buy) {
        // Bids: best = highest occupied index. Scan downward.
        int64_t idx = emptied_idx - 1;
        while (idx >= 0 && bid_levels_[static_cast<std::size_t>(idx)].order_count == 0) --idx;
        best_bid_index_ = idx; // -1 if the book side is now fully empty
    } else {
        // Asks: best = lowest occupied index. Scan upward.
        int64_t idx = emptied_idx + 1;
        const int64_t total = static_cast<int64_t>(num_levels_total_);
        while (idx < total && ask_levels_[static_cast<std::size_t>(idx)].order_count == 0) ++idx;
        best_ask_index_ = (idx < total) ? idx : -1;
    }
}

AddResult OrderBook::add_order(uint64_t order_id, Side side, int64_t price_ticks, uint32_t quantity) noexcept {
    if (quantity == 0) return AddResult::InvalidQuantity;
    const int64_t idx = index_for_price(price_ticks);
    if (!index_in_range(idx)) return AddResult::PriceOutOfRange;
    if (order_index_.find(order_id) != nullptr) return AddResult::DuplicateOrderId;

    Order* order = order_pool_.allocate();
    if (!order) return AddResult::PoolExhausted;

    order->order_id = order_id;
    order->price_ticks = price_ticks;
    order->quantity = quantity;
    order->side = side;
    order->level_index = idx;
    order->prev = order->next = nullptr;

    if (!order_index_.insert(order_id, order)) {
        order_pool_.deallocate(order); // roll back; should be unreachable given 2x headroom sizing
        return AddResult::PoolExhausted;
    }

    append_to_level(level_at(side, idx), order);
    update_best_on_add(side, idx);
    return AddResult::Ok;
}

CancelResult OrderBook::cancel_order(uint64_t order_id) noexcept {
    Order** slot = order_index_.find(order_id);
    if (!slot) return CancelResult::NotFound;
    Order* order = *slot;
    const Side side = order->side;
    const int64_t idx = order->level_index;

    PriceLevel& level = level_at(side, idx);
    unlink_from_level(level, order);
    order_index_.erase(order_id);
    order_pool_.deallocate(order);

    if (level.order_count == 0) recompute_best_if_needed(side, idx);
    return CancelResult::Ok;
}

ModifyResult OrderBook::modify_order(uint64_t order_id, uint32_t quantity_removed) noexcept {
    Order** slot = order_index_.find(order_id);
    if (!slot) return ModifyResult::NotFound;
    Order* order = *slot;

    if (quantity_removed >= order->quantity) {
        // Removing the full remaining size is equivalent to a cancel.
        cancel_order(order_id);
        return ModifyResult::Ok;
    }

    // Partial cancellation keeps time priority: just shrink the level's
    // aggregate and the order's own remaining quantity in place.
    PriceLevel& level = level_at(order->side, order->level_index);
    level.aggregate_qty -= quantity_removed;
    order->quantity -= quantity_removed;
    return ModifyResult::Ok;
}

TradeResult OrderBook::apply_trade(uint64_t resting_order_id, uint32_t executed_quantity) noexcept {
    Order** slot = order_index_.find(resting_order_id);
    if (!slot) return TradeResult::NotFound;
    Order* order = *slot;

    const bool exceeds = executed_quantity > order->quantity;
    const uint32_t applied = exceeds ? order->quantity : executed_quantity;

    PriceLevel& level = level_at(order->side, order->level_index);
    level.aggregate_qty -= applied;
    order->quantity -= applied;

    if (order->quantity == 0) {
        const Side side = order->side;
        const int64_t idx = order->level_index;
        unlink_from_level(level, order);
        order_index_.erase(resting_order_id);
        order_pool_.deallocate(order);
        if (level.order_count == 0) recompute_best_if_needed(side, idx);
    }

    return exceeds ? TradeResult::ExceedsRestingQuantity : TradeResult::Ok;
}

void OrderBook::process_message(const feed::OrderMessage& msg) noexcept {
    switch (msg.type) {
        case feed::MessageType::Add:
            add_order(msg.order_id, msg.side, msg.price_ticks, msg.quantity);
            break;
        case feed::MessageType::Cancel:
        case feed::MessageType::Delete:
            cancel_order(msg.order_id);
            break;
        case feed::MessageType::Modify:
            modify_order(msg.order_id, msg.quantity);
            break;
        case feed::MessageType::Trade:
            // Convention (see feed/Message.hpp): order_id is the resting
            // order being executed against, quantity is the executed size.
            apply_trade(msg.order_id, msg.quantity);
            break;
    }
}

std::size_t OrderBook::snapshot_bids(L2Level* out, std::size_t depth) const noexcept {
    std::size_t filled = 0;
    int64_t idx = best_bid_index_;
    while (idx >= 0 && filled < depth) {
        const PriceLevel& level = bid_levels_[static_cast<std::size_t>(idx)];
        if (level.order_count > 0) {
            out[filled].price_ticks = min_price_ticks_ + idx;
            out[filled].quantity = level.aggregate_qty;
            ++filled;
        }
        --idx;
    }
    return filled;
}

std::size_t OrderBook::snapshot_asks(L2Level* out, std::size_t depth) const noexcept {
    std::size_t filled = 0;
    int64_t idx = best_ask_index_;
    const int64_t total = static_cast<int64_t>(num_levels_total_);
    while (idx >= 0 && idx < total && filled < depth) {
        const PriceLevel& level = ask_levels_[static_cast<std::size_t>(idx)];
        if (level.order_count > 0) {
            out[filled].price_ticks = min_price_ticks_ + idx;
            out[filled].quantity = level.aggregate_qty;
            ++filled;
        }
        ++idx;
    }
    return filled;
}

} // namespace lb::orderbook
