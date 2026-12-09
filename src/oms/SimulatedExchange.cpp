#include "oms/SimulatedExchange.hpp"
#include <algorithm>
#include <cstdint>

namespace lb::oms {

namespace {
constexpr std::size_t kNotFound = static_cast<std::size_t>(-1);
}

SimulatedExchange::SimulatedExchange(std::size_t expected_working_orders) {
    working_.reserve(expected_working_orders);
    fills_.reserve(expected_working_orders);
    cancels_.reserve(expected_working_orders);
}

uint64_t SimulatedExchange::submit_limit_order(feed::Side side, int64_t price_ticks, uint32_t quantity,
                                                uint64_t queue_ahead, uint64_t submit_time_ns) noexcept {
    SimulatedOrder order;
    order.order_id = next_order_id_++;
    order.side = side;
    order.price_ticks = price_ticks;
    order.original_quantity = quantity;
    order.queue_ahead = queue_ahead;
    order.submit_time_ns = submit_time_ns;
    if (working_.empty() || submit_time_ns < oldest_submit_ns_) oldest_submit_ns_ = submit_time_ns;
    working_.push_back(order);
    return order.order_id;
}

std::size_t SimulatedExchange::index_of(uint64_t order_id) const noexcept {
    for (std::size_t i = 0; i < working_.size(); ++i) {
        if (working_[i].order_id == order_id) return i;
    }
    return kNotFound;
}

void SimulatedExchange::remove_at(std::size_t idx) noexcept {
    working_[idx] = working_.back();
    working_.pop_back();
}

uint32_t SimulatedExchange::cancel_order(uint64_t order_id) noexcept {
    const std::size_t idx = index_of(order_id);
    if (idx == kNotFound) return 0;
    const uint32_t unfilled = working_[idx].original_quantity - working_[idx].filled_quantity;
    remove_at(idx);
    ++cancelled_count_;
    return unfilled;
}

std::size_t SimulatedExchange::cancel_orders_older_than(uint64_t cutoff_ns) noexcept {
    cancels_.clear();
    // Fast path: nothing is old enough (oldest_submit_ns_ is a lower
    // bound on every working order's submit time).
    if (working_.empty() || cutoff_ns <= oldest_submit_ns_) return 0;
    uint64_t oldest = UINT64_MAX;
    for (std::size_t i = 0; i < working_.size();) {
        const SimulatedOrder& o = working_[i];
        if (o.submit_time_ns >= cutoff_ns) oldest = std::min(oldest, o.submit_time_ns);
        if (o.submit_time_ns < cutoff_ns) {
            cancels_.push_back(CancelEvent{o.order_id, o.side, o.original_quantity - o.filled_quantity});
            remove_at(i);
            ++cancelled_count_;
        } else {
            ++i;
        }
    }
    oldest_submit_ns_ = oldest;
    return cancels_.size();
}

void SimulatedExchange::fill(std::size_t idx, uint32_t quantity) noexcept {
    SimulatedOrder& o = working_[idx];
    o.filled_quantity += quantity;
    total_filled_quantity_ += quantity;
    const bool complete = (o.filled_quantity == o.original_quantity);
    o.status = complete ? OrderStatus::Filled : OrderStatus::PartiallyFilled;
    fills_.push_back(FillEvent{o.order_id, o.side, o.price_ticks, quantity, complete});
}

std::size_t SimulatedExchange::match(bool check_side, feed::Side resting_side, int64_t price_ticks,
                                     uint32_t traded_quantity, bool allow_trade_through) noexcept {
    fills_.clear();
    for (std::size_t i = 0; i < working_.size(); ++i) {
        SimulatedOrder& o = working_[i];
        if (check_side && o.side != resting_side) continue;
        const uint32_t remaining = o.original_quantity - o.filled_quantity;

        // Trade-through: resting buys traded BELOW our bid, or resting
        // sells traded ABOVE our ask -> we had price priority, fill fully.
        const bool traded_through = allow_trade_through &&
            ((o.side == feed::Side::Buy && price_ticks < o.price_ticks) ||
             (o.side == feed::Side::Sell && price_ticks > o.price_ticks));
        if (traded_through) {
            o.queue_ahead = 0;
            fill(i, remaining);
            continue;
        }
        if (o.price_ticks != price_ticks) continue;

        uint64_t trade_left = traded_quantity;
        const uint64_t consumed = std::min<uint64_t>(o.queue_ahead, trade_left);
        o.queue_ahead -= consumed;
        trade_left -= consumed;
        if (o.queue_ahead == 0 && trade_left > 0) {
            fill(i, static_cast<uint32_t>(std::min<uint64_t>(remaining, trade_left)));
        }
    }
    // Drop completed orders from the working set (stats keep the count).
    for (std::size_t i = 0; i < working_.size();) {
        if (working_[i].status == OrderStatus::Filled) {
            remove_at(i);
            ++filled_count_;
        } else {
            ++i;
        }
    }
    return fills_.size();
}

std::size_t SimulatedExchange::on_market_trade(feed::Side resting_side, int64_t price_ticks,
                                                uint32_t traded_quantity) noexcept {
    return match(true, resting_side, price_ticks, traded_quantity, true);
}

std::size_t SimulatedExchange::on_market_trade(int64_t price_ticks, uint32_t traded_quantity) noexcept {
    return match(false, feed::Side::Buy, price_ticks, traded_quantity, false);
}

void SimulatedExchange::on_level_update(feed::Side side, int64_t price_ticks, uint64_t level_quantity) noexcept {
    for (SimulatedOrder& o : working_) {
        if (o.side == side && o.price_ticks == price_ticks && o.queue_ahead > level_quantity) {
            o.queue_ahead = level_quantity;
        }
    }
}

const SimulatedOrder* SimulatedExchange::get_order(uint64_t order_id) const noexcept {
    const std::size_t idx = index_of(order_id);
    return (idx == kNotFound) ? nullptr : &working_[idx];
}

SimulatedExchange::FillStats SimulatedExchange::fill_stats() const noexcept {
    FillStats s;
    for (const SimulatedOrder& o : working_) {
        if (o.filled_quantity > 0) ++s.partially_filled; else ++s.working;
    }
    s.filled = filled_count_;
    s.cancelled = cancelled_count_;
    s.total_filled_quantity = total_filled_quantity_;
    return s;
}

} // namespace lb::oms
