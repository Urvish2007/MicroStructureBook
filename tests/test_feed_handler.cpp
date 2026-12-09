#include <gtest/gtest.h>
#include <fstream>
#include <cstdio>
#include "feed/FeedHandler.hpp"

using lb::feed::FeedHandler;
using lb::feed::MessageType;
using lb::feed::Side;
using lb::feed::OrderMessage;

namespace {
// Writes a small, hand-checked LOBSTER-format message file and returns its path.
std::string write_sample_lobster_csv() {
    const std::string path = "/tmp/lb_test_lobster_sample.csv";
    std::ofstream out(path, std::ios::trunc);
    // Time,EventType,OrderID,Size,Price,Direction
    out << "34200.123456789,1,100,50,2500000,1\n";   // Add, buy, price 2500000, size 50
    out << "34200.223456789,1,101,30,2500100,-1\n";  // Add, sell
    out << "34200.323456789,2,100,10,2500000,1\n";   // Partial cancellation of order 100, 10 shares removed
    out << "34200.423456789,4,101,15,2500100,-1\n";  // Execution against order 101, 15 shares
    out << "34200.523456789,3,100,40,2500000,1\n";   // Total deletion of order 100
    out << "34200.623456789,7,0,0,0,1\n";            // Trading halt indicator -- must be skipped
    out.close();
    return path;
}
} // namespace

TEST(FeedHandler, ParsesLobsterEventTypesAndFieldsCorrectly) {
    const auto path = write_sample_lobster_csv();
    const auto result = FeedHandler::load_lobster_csv(path);

    ASSERT_EQ(result.messages.size(), 5u); // the halt-indicator row is skipped
    EXPECT_EQ(result.skipped_lines, 1u);

    const OrderMessage& add1 = result.messages[0];
    EXPECT_EQ(add1.type, MessageType::Add);
    EXPECT_EQ(add1.order_id, 100u);
    EXPECT_EQ(add1.quantity, 50u);
    EXPECT_EQ(add1.price_ticks, 2500000);
    EXPECT_EQ(add1.side, Side::Buy);
    EXPECT_EQ(add1.timestamp_ns, 34200123456789ull);

    const OrderMessage& add2 = result.messages[1];
    EXPECT_EQ(add2.side, Side::Sell);

    const OrderMessage& modify = result.messages[2];
    EXPECT_EQ(modify.type, MessageType::Modify);
    EXPECT_EQ(modify.order_id, 100u);
    EXPECT_EQ(modify.quantity, 10u); // amount REMOVED, not a new total

    const OrderMessage& trade = result.messages[3];
    EXPECT_EQ(trade.type, MessageType::Trade);
    EXPECT_EQ(trade.order_id, 101u); // resting order executed against
    EXPECT_EQ(trade.quantity, 15u);

    const OrderMessage& del = result.messages[4];
    EXPECT_EQ(del.type, MessageType::Delete);
    EXPECT_EQ(del.order_id, 100u);

    std::remove(path.c_str());
}

TEST(FeedHandler, MissingFileReturnsEmptyResultRatherThanCrashing) {
    const auto result = FeedHandler::load_lobster_csv("/tmp/lb_test_does_not_exist.csv");
    EXPECT_TRUE(result.messages.empty());
}

TEST(FeedHandler, BinaryFormatRoundTripsExactly) {
    std::vector<OrderMessage> original;
    for (uint64_t i = 0; i < 500; ++i) {
        OrderMessage m;
        m.timestamp_ns = i * 1000;
        m.order_id = i + 1;
        m.price_ticks = 1'000'000 + static_cast<int64_t>(i % 7) - 3;
        m.quantity = static_cast<uint32_t>(10 + (i % 5));
        m.type = (i % 4 == 0) ? MessageType::Add
               : (i % 4 == 1) ? MessageType::Cancel
               : (i % 4 == 2) ? MessageType::Modify
                              : MessageType::Trade;
        m.side = (i % 2 == 0) ? Side::Buy : Side::Sell;
        original.push_back(m);
    }

    const std::string path = "/tmp/lb_test_roundtrip.lbbf";
    FeedHandler::write_binary(path, original);
    const auto loaded = FeedHandler::load_binary(path);

    ASSERT_EQ(loaded.size(), original.size());
    for (std::size_t i = 0; i < original.size(); ++i) {
        EXPECT_EQ(loaded[i].timestamp_ns, original[i].timestamp_ns);
        EXPECT_EQ(loaded[i].order_id, original[i].order_id);
        EXPECT_EQ(loaded[i].price_ticks, original[i].price_ticks);
        EXPECT_EQ(loaded[i].quantity, original[i].quantity);
        EXPECT_EQ(loaded[i].type, original[i].type);
        EXPECT_EQ(loaded[i].side, original[i].side);
    }

    std::remove(path.c_str());
}

TEST(FeedHandler, BinaryFormatRejectsBadMagic) {
    const std::string path = "/tmp/lb_test_bad_magic.lbbf";
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << "NOPE";
    out.close();

    const auto loaded = FeedHandler::load_binary(path);
    EXPECT_TRUE(loaded.empty());
    std::remove(path.c_str());
}

// ---- Regression tests for the fixes ------------------------------------

TEST(FeedHandler, MalformedLobsterRowsAreSkippedNotTurnedIntoZeros) {
    const std::string path = "/tmp/lb_test_lobster_malformed.csv";
    {
        std::ofstream out(path, std::ios::trunc);
        out << "34200.1,1,100,50,2500000,1\r\n";   // good (Windows line ending)
        out << "34200.2,1,abc,50,2500000,1\n";     // order id not a number
        out << "34200.3,1,101,5x,2500000,1\n";     // trailing garbage in size
        out << "34200.4,1,102,50,2500000,0\n";     // direction must be +1/-1
        out << "34200.5,1,103,50,,1\n";            // empty price
        out << "34200.6,1,104,50,2500000,-1,9\n";  // too many fields
        out << "34200.7,4,100,10,2500000,1\n";     // good
    }
    const auto r = FeedHandler::load_lobster_csv(path);
    ASSERT_EQ(r.messages.size(), 2u);
    EXPECT_EQ(r.malformed_lines, 5u);
    EXPECT_EQ(r.messages[0].timestamp_ns, 34200100000000ull);
    std::remove(path.c_str());
}

TEST(FeedHandler, SuggestedBookWindowCoversRealLobsterPrices) {
    // Prices like real LOBSTER data ($500.00 == 5,000,000). The demo's old
    // fixed window (1,000,000 +/- 50,000) rejected every one of these.
    std::vector<OrderMessage> msgs;
    for (int i = 0; i < 1000; ++i) {
        OrderMessage m;
        m.type = MessageType::Add;
        m.price_ticks = 4'990'000 + i * 20;
        msgs.push_back(m);
    }
    const auto w = FeedHandler::suggest_book_window(msgs);
    ASSERT_TRUE(w.valid);
    EXPECT_LE(static_cast<int64_t>(w.center_price_ticks - static_cast<int64_t>(w.levels_each_side)), 4'990'000);
    EXPECT_GE(static_cast<int64_t>(w.center_price_ticks + static_cast<int64_t>(w.levels_each_side)), 5'009'980);
}

TEST(FeedHandler, BinaryFormatRejectsTruncatedOrInflatedFiles) {
    const std::string path = "/tmp/lb_test_binary_truncated.lbbf";
    std::vector<OrderMessage> msgs(10);
    FeedHandler::write_binary(path, msgs);
    // Corrupt the count field to claim 1e12 messages.
    {
        std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(8);
        const uint64_t huge = 1'000'000'000'000ull;
        f.write(reinterpret_cast<const char*>(&huge), sizeof(huge));
    }
    EXPECT_TRUE(FeedHandler::load_binary(path).empty());
    // Truncate the payload: header says 10, file holds 9.5 messages.
    FeedHandler::write_binary(path, msgs);
    {
        std::ifstream in(path, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        bytes.resize(bytes.size() - 16);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    EXPECT_TRUE(FeedHandler::load_binary(path).empty());
    std::remove(path.c_str());
}
