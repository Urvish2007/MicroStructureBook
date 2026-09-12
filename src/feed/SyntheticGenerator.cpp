#include "feed/SyntheticGenerator.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace lb::feed {

SyntheticGenerator::SyntheticGenerator(const Config& cfg)
    : cfg_(cfg),
      rng_(cfg.seed),
      quantity_dist_(1.0 / cfg.mean_quantity),
      price_offset_dist_(1.0 / cfg.mean_price_offset_ticks),
      unit_dist_(0.0, 1.0),
      inter_arrival_dist_(cfg.limit_order_rate_hz + cfg.cancel_rate_hz + cfg.market_order_rate_hz),
      best_bid_ticks_(cfg.initial_mid_price_ticks - 50),
      best_ask_ticks_(cfg.initial_mid_price_ticks + 50) {}

SyntheticGenerator::EventKind SyntheticGenerator::draw_event_kind() {
    const double total = cfg_.limit_order_rate_hz + cfg_.cancel_rate_hz + cfg_.market_order_rate_hz;
    const double u = unit_dist_(rng_) * total;
    if (u < cfg_.limit_order_rate_hz) return EventKind::LimitAdd;
    if (u < cfg_.limit_order_rate_hz + cfg_.cancel_rate_hz) return EventKind::Cancel;
    return EventKind::MarketOrder;
}

int64_t SyntheticGenerator::recompute_best_buy_price() const noexcept {
    if (live_buy_ids_.empty()) return best_bid_ticks_; // keep stale anchor; overwritten on next Add
    int64_t best = std::numeric_limits<int64_t>::min();
    for (const uint64_t id : live_buy_ids_) {
        best = std::max(best, live_orders_.at(id).price_ticks);
    }
    return best;
}

int64_t SyntheticGenerator::recompute_best_sell_price() const noexcept {
    if (live_sell_ids_.empty()) return best_ask_ticks_;
    int64_t best = std::numeric_limits<int64_t>::max();
    for (const uint64_t id : live_sell_ids_) {
        best = std::min(best, live_orders_.at(id).price_ticks);
    }
    return best;
}

OrderMessage SyntheticGenerator::make_limit_add() {
    OrderMessage msg;
    const bool is_buy = unit_dist_(rng_) < 0.5;
    const double mid = 0.5 * static_cast<double>(best_bid_ticks_ + best_ask_ticks_);
    const double offset = price_offset_dist_(rng_);

    int64_t price = is_buy ? static_cast<int64_t>(std::llround(mid - offset))
                            : static_cast<int64_t>(std::llround(mid + offset));
    if (price < 1) price = 1; // guard against pathological negative prices at extreme offsets

    const uint32_t qty = std::max<uint32_t>(1, static_cast<uint32_t>(std::llround(quantity_dist_(rng_))));
    const uint64_t id = next_order_id_++;

    msg.order_id = id;
    msg.type = MessageType::Add;
    msg.side = is_buy ? Side::Buy : Side::Sell;
    msg.price_ticks = price;
    msg.quantity = qty;

    live_orders_[id] = LiveOrder{price, qty, msg.side};
    if (is_buy) {
        live_buy_ids_.push_back(id);
        if (price > best_bid_ticks_) best_bid_ticks_ = price;
    } else {
        live_sell_ids_.push_back(id);
        if (price < best_ask_ticks_) best_ask_ticks_ = price;
    }
    return msg;
}

bool SyntheticGenerator::make_cancel(OrderMessage& out) {
    const bool have_buys = !live_buy_ids_.empty();
    const bool have_sells = !live_sell_ids_.empty();
    if (!have_buys && !have_sells) return false;

    const bool pick_buy = have_buys && (!have_sells || unit_dist_(rng_) < 0.5);
    std::vector<uint64_t>& ids = pick_buy ? live_buy_ids_ : live_sell_ids_;

    std::uniform_int_distribution<std::size_t> idx_dist(0, ids.size() - 1);
    const std::size_t idx = idx_dist(rng_);
    const uint64_t id = ids[idx];
    const LiveOrder info = live_orders_.at(id);

    ids[idx] = ids.back();
    ids.pop_back();
    live_orders_.erase(id);

    out.order_id = id;
    out.type = MessageType::Cancel;
    out.side = info.side;
    out.price_ticks = info.price_ticks;
    out.quantity = info.quantity;

    if (pick_buy && info.price_ticks == best_bid_ticks_) {
        best_bid_ticks_ = recompute_best_buy_price();
    } else if (!pick_buy && info.price_ticks == best_ask_ticks_) {
        best_ask_ticks_ = recompute_best_sell_price();
    }
    return true;
}

bool SyntheticGenerator::make_market_order(OrderMessage& out) {
    // Simplification, documented in the class header: the aggressor
    // hits a UNIFORMLY RANDOM resting order on the targeted side rather
    // than strictly the best price -- sufficient to exercise the
    // Add/Cancel/Trade pipeline end to end without a full matching
    // engine inside the data generator itself.
    const bool hit_asks = unit_dist_(rng_) < 0.5; // true: simulated buy market order hits resting asks
    std::vector<uint64_t>& ids = hit_asks ? live_sell_ids_ : live_buy_ids_;
    if (ids.empty()) return false;

    std::uniform_int_distribution<std::size_t> idx_dist(0, ids.size() - 1);
    const std::size_t idx = idx_dist(rng_);
    const uint64_t id = ids[idx];
    LiveOrder& info = live_orders_.at(id);

    uint32_t exec_qty = std::max<uint32_t>(1, static_cast<uint32_t>(std::llround(quantity_dist_(rng_))));
    exec_qty = std::min(exec_qty, info.quantity);

    out.order_id = id;
    out.type = MessageType::Trade;
    out.side = info.side;
    out.price_ticks = info.price_ticks;
    out.quantity = exec_qty;

    info.quantity -= exec_qty;
    if (info.quantity == 0) {
        const int64_t price = info.price_ticks;
        const Side side = info.side;
        ids[idx] = ids.back();
        ids.pop_back();
        live_orders_.erase(id);
        if (side == Side::Buy && price == best_bid_ticks_) best_bid_ticks_ = recompute_best_buy_price();
        if (side == Side::Sell && price == best_ask_ticks_) best_ask_ticks_ = recompute_best_sell_price();
    }
    return true;
}

std::vector<OrderMessage> SyntheticGenerator::generate(std::size_t count) {
    std::vector<OrderMessage> out;
    out.reserve(count);

    for (std::size_t i = 0; i < count; ++i) {
        const double dt_seconds = inter_arrival_dist_(rng_);
        current_time_ns_ += static_cast<uint64_t>(std::llround(dt_seconds * 1e9));

        OrderMessage msg{};
        bool produced = false;
        switch (draw_event_kind()) {
            case EventKind::LimitAdd:
                msg = make_limit_add();
                produced = true;
                break;
            case EventKind::Cancel:
                produced = make_cancel(msg);
                if (!produced) { msg = make_limit_add(); produced = true; }
                break;
            case EventKind::MarketOrder:
                produced = make_market_order(msg);
                if (!produced) { msg = make_limit_add(); produced = true; }
                break;
        }
        msg.timestamp_ns = current_time_ns_;
        out.push_back(msg);
    }
    return out;
}

} // namespace lb::feed
