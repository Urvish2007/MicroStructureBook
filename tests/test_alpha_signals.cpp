#include <gtest/gtest.h>
#include "orderbook/OrderBook.hpp"
#include "alpha/OrderFlowImbalance.hpp"
#include "alpha/BookImbalance.hpp"
#include "alpha/MicropriceMomentum.hpp"

using lb::orderbook::OrderBook;
using lb::feed::Side;

namespace {
OrderBook::Config make_config() {
    OrderBook::Config cfg;
    cfg.center_price_ticks = 1000;
    cfg.num_levels_each_side = 200;
    cfg.max_orders = 100;
    return cfg;
}
} // namespace

TEST(BookImbalance, SymmetricBookIsZeroSkewedBookIsSigned) {
    OrderBook book(make_config());
    lb::alpha::BookImbalance sig;

    book.add_order(1, Side::Buy, 999, 100);
    book.add_order(2, Side::Sell, 1001, 100);
    EXPECT_NEAR(sig.on_book_update(book), 0.0, 1e-9);

    book.add_order(3, Side::Buy, 998, 300); // now heavily bid-skewed
    EXPECT_GT(sig.on_book_update(book), 0.0);
}

TEST(OrderFlowImbalance, FirstObservationIsZeroThenPositiveWhenBidSizeGrows) {
    OrderBook book(make_config());
    lb::alpha::OrderFlowImbalance sig(10);

    book.add_order(1, Side::Buy, 999, 100);
    book.add_order(2, Side::Sell, 1001, 100);
    EXPECT_DOUBLE_EQ(sig.on_book_update(book), 0.0); // no previous snapshot yet

    book.add_order(3, Side::Buy, 999, 50); // bid size at the touch grows: 100 -> 150
    EXPECT_GT(sig.on_book_update(book), 0.0);
}

TEST(OrderFlowImbalance, NegativeWhenBestBidStepsDown) {
    OrderBook book(make_config());
    lb::alpha::OrderFlowImbalance sig(10);

    book.add_order(1, Side::Buy, 999, 100);  // will become the touch, then get cancelled
    book.add_order(2, Side::Buy, 997, 80);   // stays resting behind it
    book.add_order(3, Side::Sell, 1001, 100);
    EXPECT_DOUBLE_EQ(sig.on_book_update(book), 0.0); // no previous snapshot yet

    book.cancel_order(1); // best bid steps down from 999 to 997; ask side unchanged
    EXPECT_LT(sig.on_book_update(book), 0.0);
}

TEST(MicropriceMomentum, ZeroDuringWarmupThenPositiveAfterUpwardShift) {
    OrderBook book(make_config());
    lb::alpha::MicropriceMomentum sig(3);

    book.add_order(1, Side::Buy, 999, 100);
    book.add_order(2, Side::Sell, 1001, 100);

    EXPECT_DOUBLE_EQ(sig.on_book_update(book), 0.0); // warmup sample 1/3
    EXPECT_DOUBLE_EQ(sig.on_book_update(book), 0.0); // warmup sample 2/3
    EXPECT_DOUBLE_EQ(sig.on_book_update(book), 0.0); // warmup sample 3/3

    book.cancel_order(1);
    book.cancel_order(2);
    book.add_order(3, Side::Buy, 1009, 100);
    book.add_order(4, Side::Sell, 1011, 100);

    EXPECT_GT(sig.on_book_update(book), 0.0); // compares against the pre-shift sample
}
