#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>
#include <random>
#include <unordered_map>
#include <map>
#include <deque>
#include "feed/Message.hpp"

// SyntheticGenerator -- a self-contained, zero-external-dependency
// synthetic order flow generator, used as the fallback data source when
// no real LOBSTER dataset is supplied (and by the benchmarks/backtest,
// which need a deterministic, arbitrarily-long stream on demand).
//
// MODEL: a simplified "zero-intelligence" Poisson order flow model in
// the spirit of Cont, Stoikov & Talreja (2010), "A stochastic model for
// order book dynamics": three independent Poisson processes --
// limit-order arrivals, cancellations, and market orders -- are
// superposed into a single combined arrival process (a standard,
// provably-correct construction: the superposition of independent
// Poisson processes with rates lambda_1..lambda_n is itself Poisson
// with rate sum(lambda_i), and conditional on an arrival occurring, the
// event's type is an independent categorical draw weighted by the
// individual rates). Limit order prices are placed at an
// exponentially-distributed offset from the current touch; sizes are
// exponentially distributed; cancellations and market orders act on a
// uniformly-random currently-resting order.
//
// This is a simplification (real order flow is not memoryless, has
// intraday seasonality, and reacts to its own recent history) --
// documented here rather than oversold; it exists to make the project
// runnable with zero external data, not to be a validated market
// simulator.
//
// NOTE ON ALLOCATION: this class is a data-preparation utility that
// typically runs once (or is used to prime a demo run), not part of the
// project's hot-path latency measurements -- so, unlike OrderBook, it is
// free to use ordinary STL containers (std::unordered_map, std::vector)
// without violating the "zero heap allocation on the hot path" claim,
// which applies to the message-processing pipeline downstream of this
// generator, not to data generation itself.
namespace lb::feed {

class SyntheticGenerator {
public:
    struct Config {
        uint64_t seed = 42;
        int64_t initial_mid_price_ticks = 1'000'000; // e.g. $100.0000 at LOBSTER-style 1e-4 ticks
        double limit_order_rate_hz = 500.0;  // Poisson rate of new limit-order arrivals
        double cancel_rate_hz = 350.0;       // Poisson rate of cancellations
        double market_order_rate_hz = 60.0;  // Poisson rate of aggressive market orders (=> trades)
        double mean_quantity = 100.0;        // mean order size (exponential distribution)
        double mean_price_offset_ticks = 25.0; // mean distance from touch for new limit orders
    };

    explicit SyntheticGenerator(const Config& cfg);

    // Generates exactly `count` messages in chronological order,
    // advancing the generator's internal simulated clock and resting-
    // order book state. Calling generate() repeatedly on the same
    // instance continues the same simulated session (useful for
    // streaming generation in the benchmark harness).
    std::vector<OrderMessage> generate(std::size_t count);

private:
    enum class EventKind { LimitAdd, Cancel, MarketOrder };

    struct LiveOrder {
        int64_t price_ticks;
        uint32_t quantity;
        Side side;
        std::size_t pos; // index in live_buy_ids_/live_sell_ids_ (for O(1) removal)
    };

    EventKind draw_event_kind();
    OrderMessage make_limit_add();
    // Returns false (leaving `out` untouched) if there is nothing to act on.
    bool make_cancel(OrderMessage& out);
    bool make_market_order(OrderMessage& out);
    void remove_live(uint64_t id) noexcept;
    void refresh_best() noexcept;

    Config cfg_;
    std::mt19937_64 rng_;
    std::exponential_distribution<double> quantity_dist_;
    std::exponential_distribution<double> price_offset_dist_;
    std::uniform_real_distribution<double> unit_dist_;
    std::exponential_distribution<double> inter_arrival_dist_; // combined-rate Poisson process

    uint64_t next_order_id_ = 1;
    uint64_t current_time_ns_ = 0;

    int64_t best_bid_ticks_;
    int64_t best_ask_ticks_;

    std::unordered_map<uint64_t, LiveOrder> live_orders_;
    std::vector<uint64_t> live_buy_ids_;
    std::vector<uint64_t> live_sell_ids_;

    // FIX: per-price FIFO queues, so market orders execute against the
    // BEST price and the OLDEST order there (price-time priority). The
    // first version hit a uniformly random resting order anywhere in the
    // book: 95.9% of trades happened away from the touch.
    std::map<int64_t, std::deque<uint64_t>> bid_queues_; // best = rbegin
    std::map<int64_t, std::deque<uint64_t>> ask_queues_; // best = begin
};

} // namespace lb::feed
