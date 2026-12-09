#include <gtest/gtest.h>
#include "feed/SyntheticGenerator.hpp"

using lb::feed::SyntheticGenerator;
using lb::feed::MessageType;

TEST(SyntheticGenerator, SameSeedProducesIdenticalStream) {
    SyntheticGenerator::Config cfg;
    cfg.seed = 123;

    SyntheticGenerator gen_a(cfg);
    SyntheticGenerator gen_b(cfg);
    const auto stream_a = gen_a.generate(5000);
    const auto stream_b = gen_b.generate(5000);

    ASSERT_EQ(stream_a.size(), stream_b.size());
    for (std::size_t i = 0; i < stream_a.size(); ++i) {
        EXPECT_EQ(stream_a[i].order_id, stream_b[i].order_id) << "at index " << i;
        EXPECT_EQ(stream_a[i].price_ticks, stream_b[i].price_ticks) << "at index " << i;
        EXPECT_EQ(stream_a[i].quantity, stream_b[i].quantity) << "at index " << i;
        EXPECT_EQ(stream_a[i].type, stream_b[i].type) << "at index " << i;
        EXPECT_EQ(stream_a[i].timestamp_ns, stream_b[i].timestamp_ns) << "at index " << i;
    }
}

TEST(SyntheticGenerator, DifferentSeedsProduceDifferentStreams) {
    SyntheticGenerator::Config cfg_a;
    cfg_a.seed = 1;
    SyntheticGenerator::Config cfg_b;
    cfg_b.seed = 2;

    SyntheticGenerator gen_a(cfg_a);
    SyntheticGenerator gen_b(cfg_b);
    const auto stream_a = gen_a.generate(1000);
    const auto stream_b = gen_b.generate(1000);

    int differences = 0;
    for (std::size_t i = 0; i < stream_a.size(); ++i) {
        if (stream_a[i].price_ticks != stream_b[i].price_ticks) ++differences;
    }
    EXPECT_GT(differences, 0);
}

TEST(SyntheticGenerator, TimestampsAreMonotonicallyNonDecreasing) {
    SyntheticGenerator::Config cfg;
    cfg.seed = 7;
    SyntheticGenerator gen(cfg);
    const auto stream = gen.generate(10000);

    for (std::size_t i = 1; i < stream.size(); ++i) {
        EXPECT_GE(stream[i].timestamp_ns, stream[i - 1].timestamp_ns) << "at index " << i;
    }
}

TEST(SyntheticGenerator, OnlyEmitsAddCancelAndTradeMessageTypes) {
    // The generator's own header documents this simplification: it never
    // emits Modify or Delete (those only arise from real LOBSTER data).
    SyntheticGenerator::Config cfg;
    cfg.seed = 99;
    SyntheticGenerator gen(cfg);
    const auto stream = gen.generate(20000);

    for (const auto& msg : stream) {
        EXPECT_TRUE(msg.type == MessageType::Add || msg.type == MessageType::Cancel ||
                    msg.type == MessageType::Trade)
            << "unexpected message type " << static_cast<int>(msg.type);
    }
}

TEST(SyntheticGenerator, GeneratesRequestedMessageCountAndPositivePrices) {
    SyntheticGenerator::Config cfg;
    cfg.seed = 5;
    cfg.initial_mid_price_ticks = 100; // deliberately small, to check the price floor guard
    SyntheticGenerator gen(cfg);
    const auto stream = gen.generate(3000);

    EXPECT_EQ(stream.size(), 3000u);
    for (const auto& msg : stream) {
        EXPECT_GE(msg.price_ticks, 1); // add_order's price-floor guard against pathological offsets
        EXPECT_GT(msg.quantity, 0u);
    }
}

// ---- Regression test for the price-time-priority fix -------------------
#include <map>
#include <deque>
#include <algorithm>
#include "orderbook/OrderBook.hpp"

TEST(SyntheticGenerator, TradesHitTheBestPriceAndTheOldestOrderThere) {
    lb::feed::SyntheticGenerator::Config cfg;
    lb::feed::SyntheticGenerator gen(cfg);
    const auto msgs = gen.generate(100'000);

    lb::orderbook::OrderBook::Config bc;
    bc.center_price_ticks = cfg.initial_mid_price_ticks;
    bc.num_levels_each_side = 50'000;
    bc.max_orders = 100'000;
    lb::orderbook::OrderBook book(bc);
    std::map<int64_t, std::deque<uint64_t>> fifo[2]; // [0]=buy [1]=sell

    std::map<uint64_t, uint32_t> remaining;
    std::size_t trades = 0;
    for (const auto& m : msgs) {
        const int s = (m.side == lb::feed::Side::Buy) ? 0 : 1;
        if (m.type == lb::feed::MessageType::Trade) {
            ++trades;
            int64_t best = 0; uint64_t q = 0;
            ASSERT_TRUE(s == 0 ? book.best_bid(best, q) : book.best_ask(best, q));
            ASSERT_EQ(m.price_ticks, best) << "trade away from the touch";
            ASSERT_EQ(fifo[s][m.price_ticks].front(), m.order_id) << "not the oldest order at the level";
        }
        book.process_message(m);
        auto drop = [&] {
            auto& dq = fifo[s][m.price_ticks];
            dq.erase(std::find(dq.begin(), dq.end(), m.order_id));
            if (dq.empty()) fifo[s].erase(m.price_ticks);
            remaining.erase(m.order_id);
        };
        if (m.type == lb::feed::MessageType::Add) {
            fifo[s][m.price_ticks].push_back(m.order_id);
            remaining[m.order_id] = m.quantity;
        } else if (m.type == lb::feed::MessageType::Cancel) {
            drop();
        } else if (m.type == lb::feed::MessageType::Trade) {
            if ((remaining[m.order_id] -= m.quantity) == 0) drop();
        }
        int64_t bp, ap; uint64_t bq, aq;
        if (book.best_bid(bp, bq) && book.best_ask(ap, aq)) {
            ASSERT_LT(bp, ap) << "locked/crossed book";
        }
    }
    EXPECT_GT(trades, 1000u);
}
