#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include "feed/Message.hpp"

// FeedHandler -- turns historical tick data on disk into a normalized
// std::vector<feed::OrderMessage>. Two input formats are supported:
//
//   1. LOBSTER (https://lobsterdata.com) message-file CSV format: the
//      de facto standard research dataset for reconstructing a NASDAQ
//      limit order book from public ITCH data. Columns (no header row):
//        Time [s.ns], Event Type, Order ID, Size, Price, Direction
//      Event Type: 1=submission, 2=partial cancellation, 3=total
//      deletion, 4=execution (visible), 5=execution (hidden),
//      6=cross-trade execution, 7=trading halt indicator (skipped).
//      Price is an integer in units of $0.0001 (LOBSTER's own
//      convention) -- used directly as price_ticks, so "1 tick" in this
//      project equals LOBSTER's native $0.0001 unit unless the CSV was
//      generated with a different --tickSize.
//      Direction: 1=buy limit order, -1=sell limit order (the resting
//      order's own side, per the LOBSTER documentation -- not the
//      aggressor's side).
//
//   2. A minimal custom binary format ("LBBF"): an 16-byte header
//      (4-byte magic "LBBF", 4-byte version, 8-byte message count)
//      followed by that many raw, memcpy'd feed::OrderMessage records.
//      This is not meant to compete with a real exchange binary
//      protocol (ITCH/OUCH) -- it exists so the project can round-trip
//      its own synthetic data without re-parsing CSV text every run,
//      and to demonstrate defining and parsing a simple fixed-layout
//      binary wire format end to end.
namespace lb::feed {

struct LobsterLoadResult {
    std::vector<OrderMessage> messages;
    std::size_t skipped_lines = 0;   // malformed rows + trading-halt indicators (type 7)
    std::size_t malformed_lines = 0; // subset of skipped_lines that failed strict parsing
};

// Price window an OrderBook needs to hold a message stream: centre and
// half-width, from the 0.5th..99.5th percentile of Add prices (so a few
// absurd outlier prices cannot blow up the ladder size) plus a margin.
struct BookWindow {
    bool valid = false;
    int64_t center_price_ticks = 0;
    std::size_t levels_each_side = 0;
};

class FeedHandler {
public:
    // Parses a LOBSTER-format message CSV. Malformed/unrecognized lines
    // are skipped and counted rather than thrown on. tick_size_price_divisor
    // lets you rescale LOBSTER's raw $0.0001 price units if you want
    // coarser ticks (1 = no rescaling, the common case).
    static LobsterLoadResult load_lobster_csv(const std::string& path,
                                               int64_t tick_size_price_divisor = 1);

    // FIX: the demo used a fixed 1,000,000 +/- 50,000 window, so real
    // LOBSTER prices (~5,000,000 for $500 stocks) were ALL rejected as
    // PriceOutOfRange and the book stayed empty. Use this to size the book.
    static BookWindow suggest_book_window(const std::vector<OrderMessage>& messages,
                                          std::size_t margin_levels = 1'000,
                                          std::size_t max_levels_each_side = 1'000'000);

    static void write_binary(const std::string& path, const std::vector<OrderMessage>& messages);
    // Validates header, version and that the file size matches the stored
    // message count exactly; returns an empty vector on any mismatch.
    static std::vector<OrderMessage> load_binary(const std::string& path);
};

} // namespace lb::feed
