#include "feed/FeedHandler.hpp"
#include <fstream>
#include <sstream>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace lb::feed {

namespace {

// Splits a comma-delimited line into up to `max_fields` trimmed tokens.
// LOBSTER's CSVs are plain numeric fields with no quoting, so a simple
// split is sufficient (and much cheaper than a general CSV parser).
std::size_t split_csv(const std::string& line, std::string* out, std::size_t max_fields) {
    std::size_t count = 0;
    std::size_t start = 0;
    while (count < max_fields) {
        const std::size_t comma = line.find(',', start);
        if (comma == std::string::npos) {
            out[count++] = line.substr(start);
            break;
        }
        out[count++] = line.substr(start, comma - start);
        start = comma + 1;
    }
    return count;
}

// LOBSTER's Time column is seconds-since-midnight with a fractional part
// carrying nanosecond precision (e.g. "34200.189302853"). Parsing via
// double is numerically exact here: seconds-in-a-day * 1e9 (~8.64e13)
// comfortably fits within a double's ~2^52 (~4.5e15) exact-integer range.
uint64_t parse_lobster_time_ns(const std::string& field) {
    const double seconds = std::strtod(field.c_str(), nullptr);
    return static_cast<uint64_t>(std::llround(seconds * 1e9));
}

} // namespace

LobsterLoadResult FeedHandler::load_lobster_csv(const std::string& path, int64_t tick_size_price_divisor) {
    LobsterLoadResult result;
    std::ifstream in(path);
    if (!in.is_open()) {
        std::fprintf(stderr, "FeedHandler: could not open LOBSTER file '%s'\n", path.c_str());
        return result;
    }

    std::string line;
    std::string fields[6];
    uint64_t synthetic_order_id_for_trades = 0; // fallback if a Trade references order_id 0

    while (std::getline(in, line)) {
        if (line.empty()) continue;
        const std::size_t n = split_csv(line, fields, 6);
        if (n != 6) { ++result.skipped_lines; continue; }

        const int event_type = std::atoi(fields[1].c_str());
        if (event_type == 7) { ++result.skipped_lines; continue; } // trading halt indicator

        OrderMessage msg;
        msg.timestamp_ns = parse_lobster_time_ns(fields[0]);
        msg.order_id = static_cast<uint64_t>(std::strtoll(fields[2].c_str(), nullptr, 10));
        msg.quantity = static_cast<uint32_t>(std::strtoul(fields[3].c_str(), nullptr, 10));
        int64_t raw_price = std::strtoll(fields[4].c_str(), nullptr, 10);
        msg.price_ticks = (tick_size_price_divisor > 1) ? raw_price / tick_size_price_divisor : raw_price;
        const int direction = std::atoi(fields[5].c_str());
        msg.side = (direction >= 0) ? Side::Buy : Side::Sell;

        switch (event_type) {
            case 1: msg.type = MessageType::Add; break;
            case 2: msg.type = MessageType::Modify; break;    // partial cancellation (amount removed)
            case 3: msg.type = MessageType::Delete; break;    // total deletion
            case 4: msg.type = MessageType::Trade; break;     // execution, visible order
            case 5: msg.type = MessageType::Trade; break;     // execution, hidden order (order_id
                                                                // typically won't match a known
                                                                // resting order; OrderBook::apply_trade
                                                                // handles that gracefully via NotFound,
                                                                // since this project reconstructs the
                                                                // *visible* book only)
            case 6: msg.type = MessageType::Trade; break;     // cross-trade execution
            default:
                ++result.skipped_lines;
                continue;
        }
        (void)synthetic_order_id_for_trades;
        result.messages.push_back(msg);
    }
    return result;
}

namespace {
constexpr char kBinaryMagic[4] = {'L', 'B', 'B', 'F'};
constexpr uint32_t kBinaryVersion = 1;
} // namespace

void FeedHandler::write_binary(const std::string& path, const std::vector<OrderMessage>& messages) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        std::fprintf(stderr, "FeedHandler: could not open '%s' for writing\n", path.c_str());
        return;
    }
    out.write(kBinaryMagic, sizeof(kBinaryMagic));
    out.write(reinterpret_cast<const char*>(&kBinaryVersion), sizeof(kBinaryVersion));
    const uint64_t count = messages.size();
    out.write(reinterpret_cast<const char*>(&count), sizeof(count));
    if (count > 0) {
        out.write(reinterpret_cast<const char*>(messages.data()),
                   static_cast<std::streamsize>(count * sizeof(OrderMessage)));
    }
}

std::vector<OrderMessage> FeedHandler::load_binary(const std::string& path) {
    std::vector<OrderMessage> messages;
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        std::fprintf(stderr, "FeedHandler: could not open '%s' for reading\n", path.c_str());
        return messages;
    }
    char magic[4];
    in.read(magic, sizeof(magic));
    if (std::memcmp(magic, kBinaryMagic, sizeof(magic)) != 0) {
        std::fprintf(stderr, "FeedHandler: '%s' is not a LBBF file (bad magic)\n", path.c_str());
        return messages;
    }
    uint32_t version = 0;
    in.read(reinterpret_cast<char*>(&version), sizeof(version));
    if (version != kBinaryVersion) {
        std::fprintf(stderr, "FeedHandler: '%s' has unsupported LBBF version %u\n", path.c_str(), version);
        return messages;
    }
    uint64_t count = 0;
    in.read(reinterpret_cast<char*>(&count), sizeof(count));
    messages.resize(count);
    if (count > 0) {
        in.read(reinterpret_cast<char*>(messages.data()),
                static_cast<std::streamsize>(count * sizeof(OrderMessage)));
    }
    return messages;
}

} // namespace lb::feed
