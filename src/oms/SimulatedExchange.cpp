#include "oms/SimulatedExchange.hpp"
#include <algorithm>

namespace lb::oms {

uint64_t SimulatedExchange::submit_limit_order(feed::Side side, int64_t price_ticks, uint32_t quantity,
                                                uint64_t queue_ahead) noexcept {
    const uint64_t id = next_order_id_++;
    SimulatedOrder order;
    order.order_id = id;
    order.side = side;
    order.price_ticks = price_ticks;
    order.original_quantity = quantity;
    order.queue_ahead = queue_ahead;
    order.status = OrderStatus::Working;
    orders_.emplace(id, order);
    return id;
}

void SimulatedExchange::cancel_order(uint64_t order_id) noexcept {
    orders_.erase(order_id);
}

std::size_t SimulatedExchange::on_market_trade(int64_t price_ticks, uint32_t traded_quantity) noexcept {
    std::size_t touched = 0;
    for (auto& [id, order] : orders_) {
        (void)id;
        if (order.price_ticks != price_ticks) continue;
        if (order.status != OrderStatus::Working && order.status != OrderStatus::PartiallyFilled) continue;

        uint64_t remaining_trade = traded_quantity;
        if (order.queue_ahead > 0) {
            const uint64_t consumed = std::min<uint64_t>(order.queue_ahead, remaining_trade);
            order.queue_ahead -= consumed;
            remaining_trade -= consumed;
        }
        if (order.queue_ahead == 0 && remaining_trade > 0) {
            const uint32_t order_remaining = order.original_quantity - order.filled_quantity;
            const uint32_t fill_amount = std::min<uint32_t>(order_remaining, static_cast<uint32_t>(remaining_trade));
            if (fill_amount > 0) {
                order.filled_quantity += fill_amount;
                order.status = (order.filled_quantity == order.original_quantity)
                                    ? OrderStatus::Filled
                                    : OrderStatus::PartiallyFilled;
                ++touched;
            }
        }
    }
    return touched;
}

const SimulatedOrder* SimulatedExchange::get_order(uint64_t order_id) const noexcept {
    auto it = orders_.find(order_id);
    return (it == orders_.end()) ? nullptr : &it->second;
}

SimulatedExchange::FillStats SimulatedExchange::fill_stats() const noexcept {
    FillStats stats;
    for (const auto& [id, order] : orders_) {
        (void)id;
        switch (order.status) {
            case OrderStatus::Working: ++stats.working; break;
            case OrderStatus::PartiallyFilled: ++stats.partially_filled; break;
            case OrderStatus::Filled: ++stats.filled; break;
            case OrderStatus::Cancelled: break; // cancelled orders are erased, not tallied here
        }
        stats.total_filled_quantity += order.filled_quantity;
    }
    return stats;
}

} // namespace lb::oms
