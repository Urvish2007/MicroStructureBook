#include "oms/RiskEngine.hpp"
#include <cstdlib>

namespace lb::oms {

RiskCheckResult RiskEngine::check_new_order(feed::Side side, uint32_t quantity, uint64_t timestamp_ns) noexcept {
    // Purge rate-window entries older than [timestamp_ns - rate_window_ns].
    while (!recent_order_times_ns_.empty() &&
           timestamp_ns - recent_order_times_ns_.front() > cfg_.rate_window_ns) {
        recent_order_times_ns_.pop_front();
    }
    if (recent_order_times_ns_.size() >= cfg_.max_orders_per_window) {
        return RiskCheckResult::RejectedMaxOrderRate;
    }

    const int64_t signed_qty = (side == feed::Side::Buy) ? static_cast<int64_t>(quantity)
                                                           : -static_cast<int64_t>(quantity);
    const int64_t prospective_position = net_position_ + signed_qty;
    if (std::llabs(static_cast<long long>(prospective_position)) > cfg_.max_abs_position) {
        return RiskCheckResult::RejectedMaxPosition;
    }

    recent_order_times_ns_.push_back(timestamp_ns);
    return RiskCheckResult::Approved;
}

void RiskEngine::on_fill(feed::Side side, uint32_t filled_quantity) noexcept {
    net_position_ += (side == feed::Side::Buy) ? static_cast<int64_t>(filled_quantity)
                                                : -static_cast<int64_t>(filled_quantity);
}

} // namespace lb::oms
