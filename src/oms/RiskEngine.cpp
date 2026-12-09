#include "oms/RiskEngine.hpp"

namespace lb::oms {

RiskEngine::RiskEngine(Config cfg) : cfg_(cfg), window_(cfg.max_orders_per_window > 0 ? cfg.max_orders_per_window : 1) {}

void RiskEngine::purge_window(uint64_t now_ns) noexcept {
    while (window_count_ > 0) {
        const uint64_t oldest = window_[window_head_];
        // A timestamp earlier than the oldest entry (out-of-order feed)
        // counts as zero elapsed time instead of wrapping around.
        const uint64_t age = (now_ns > oldest) ? now_ns - oldest : 0;
        if (age <= cfg_.rate_window_ns) break;
        window_head_ = (window_head_ + 1) % window_.size();
        --window_count_;
    }
}

RiskCheckResult RiskEngine::check_new_order(feed::Side side, uint32_t quantity, uint64_t timestamp_ns) noexcept {
    purge_window(timestamp_ns);
    if (window_count_ >= cfg_.max_orders_per_window) {
        return RiskCheckResult::RejectedMaxOrderRate;
    }

    // Worst case: every open order on this side fills, plus this one.
    if (side == feed::Side::Buy) {
        const int64_t worst = net_position_ + static_cast<int64_t>(open_buy_qty_) + static_cast<int64_t>(quantity);
        if (worst > cfg_.max_abs_position) return RiskCheckResult::RejectedMaxPosition;
        open_buy_qty_ += quantity;
    } else {
        const int64_t worst = net_position_ - static_cast<int64_t>(open_sell_qty_) - static_cast<int64_t>(quantity);
        if (worst < -cfg_.max_abs_position) return RiskCheckResult::RejectedMaxPosition;
        open_sell_qty_ += quantity;
    }

    const std::size_t slot = (window_head_ + window_count_) % window_.size();
    window_[slot] = timestamp_ns;
    ++window_count_;
    return RiskCheckResult::Approved;
}

void RiskEngine::on_fill(feed::Side side, uint32_t filled_quantity) noexcept {
    uint64_t& open = (side == feed::Side::Buy) ? open_buy_qty_ : open_sell_qty_;
    open -= (filled_quantity < open) ? filled_quantity : open;
    net_position_ += (side == feed::Side::Buy) ? static_cast<int64_t>(filled_quantity)
                                                : -static_cast<int64_t>(filled_quantity);
}

void RiskEngine::on_cancel(feed::Side side, uint32_t cancelled_quantity) noexcept {
    uint64_t& open = (side == feed::Side::Buy) ? open_buy_qty_ : open_sell_qty_;
    open -= (cancelled_quantity < open) ? cancelled_quantity : open;
}

} // namespace lb::oms
