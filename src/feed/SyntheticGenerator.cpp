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

void SyntheticGenerator::refresh_best() noexcept {
    // Empty side: keep the last price as the anchor for new orders.
    if (!bid_queues_.empty()) best_bid_ticks_ = bid_queues_.rbegin()->first;
    if (!ask_queues_.empty()) best_ask_ticks_ = ask_queues_.begin()->first;
}

void SyntheticGenerator::remove_live(uint64_t id) noexcept {
    const auto it = live_orders_.find(id);
    if (it == live_orders_.end()) return;
    const LiveOrder info = it->second;
    std::vector<uint64_t>& ids = (info.side == Side::Buy) ? live_buy_ids_ : live_sell_ids_;
    const uint64_t moved = ids.back();
    ids[info.pos] = moved;
    ids.pop_back();
    if (moved != id) live_orders_.at(moved).pos = info.pos;

    auto& queues = (info.side == Side::Buy) ? bid_queues_ : ask_queues_;
    const auto q = queues.find(info.price_ticks);
    if (q != queues.end()) {
        auto& dq = q->second;
        const auto pos = std::find(dq.begin(), dq.end(), id);
        if (pos != dq.end()) dq.erase(pos);
        if (dq.empty()) queues.erase(q);
    }
    live_orders_.erase(it);
}

OrderMessage SyntheticGenerator::make_limit_add() {
    OrderMessage msg;
    const bool is_buy = unit_dist_(rng_) < 0.5;
    const double mid = 0.5 * static_cast<double>(best_bid_ticks_ + best_ask_ticks_);
    const double offset = price_offset_dist_(rng_);

    int64_t price = is_buy ? static_cast<int64_t>(std::llround(mid - offset))
                            : static_cast<int64_t>(std::llround(mid + offset));
    // FIX: a passive limit order must not lock/cross the book (this
    // generator has no matching engine). Rounding near the mid could put
    // a buy AT the best ask.
    if (is_buy && !ask_queues_.empty()) price = std::min(price, ask_queues_.begin()->first - 1);
    if (!is_buy && !bid_queues_.empty()) price = std::max(price, bid_queues_.rbegin()->first + 1);
    if (price < 1) price = 1; // guard against pathological negative prices at extreme offsets

    const uint32_t qty = std::max<uint32_t>(1, static_cast<uint32_t>(std::llround(quantity_dist_(rng_))));
    const uint64_t id = next_order_id_++;

    msg.order_id = id;
    msg.type = MessageType::Add;
    msg.side = is_buy ? Side::Buy : Side::Sell;
    msg.price_ticks = price;
    msg.quantity = qty;

    std::vector<uint64_t>& ids = is_buy ? live_buy_ids_ : live_sell_ids_;
    live_orders_[id] = LiveOrder{price, qty, msg.side, ids.size()};
    ids.push_back(id);
    (is_buy ? bid_queues_ : ask_queues_)[price].push_back(id);
    refresh_best();
    return msg;
}

bool SyntheticGenerator::make_cancel(OrderMessage& out) {
    const bool have_buys = !live_buy_ids_.empty();
    const bool have_sells = !live_sell_ids_.empty();
    if (!have_buys && !have_sells) return false;

    const bool pick_buy = have_buys && (!have_sells || unit_dist_(rng_) < 0.5);
    const std::vector<uint64_t>& ids = pick_buy ? live_buy_ids_ : live_sell_ids_;

    std::uniform_int_distribution<std::size_t> idx_dist(0, ids.size() - 1);
    const uint64_t id = ids[idx_dist(rng_)];
    const LiveOrder info = live_orders_.at(id);

    out.order_id = id;
    out.type = MessageType::Cancel;
    out.side = info.side;
    out.price_ticks = info.price_ticks;
    out.quantity = info.quantity;

    remove_live(id);
    refresh_best();
    return true;
}

bool SyntheticGenerator::make_market_order(OrderMessage& out) {
    // A buy market order hits the best ask; a sell market order hits the
    // best bid. Within the level, the oldest order trades first (FIFO).
    const bool hit_asks = unit_dist_(rng_) < 0.5;
    auto& queues = hit_asks ? ask_queues_ : bid_queues_;
    if (queues.empty()) return false;

    auto& level = hit_asks ? queues.begin()->second : queues.rbegin()->second;
    const uint64_t id = level.front();
    LiveOrder& info = live_orders_.at(id);

    uint32_t exec_qty = std::max<uint32_t>(1, static_cast<uint32_t>(std::llround(quantity_dist_(rng_))));
    exec_qty = std::min(exec_qty, info.quantity);

    out.order_id = id;
    out.type = MessageType::Trade;
    out.side = info.side;  // side of the RESTING order that was hit
    out.price_ticks = info.price_ticks;
    out.quantity = exec_qty;

    info.quantity -= exec_qty;
    if (info.quantity == 0) {
        remove_live(id);
        refresh_best();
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
