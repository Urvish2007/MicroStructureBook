#include "feed/FeedHandler.hpp"
#include <fstream>
#include <sstream>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <charconv>
#include <string_view>
#include <algorithm>
#include <climits>
#include <cstdint>

namespace lb::feed {

namespace {

// Splits on commas without allocating (views into `line`).
std::size_t split_csv(std::string_view line, std::string_view* out, std::size_t max_fields) {
    std::size_t count = 0;
    std::size_t start = 0;
    while (count < max_fields) {
        const std::size_t comma = line.find(',', start);
        if (comma == std::string_view::npos) {
            out[count++] = line.substr(start);
            return count;
        }
        out[count++] = line.substr(start, comma - start);
        start = comma + 1;
    }
    return count + (start <= line.size() ? 1 : 0); // more fields than expected
}

// Strict integer parse: the WHOLE field must be a number (the old code used
// strtoll/atoi, which turn "abc" or "12x" into 0/12 without complaint).
template <typename T>
bool parse_int(std::string_view f, T& out) {
    if (f.empty()) return false;
    const char* end = f.data() + f.size();
    auto [ptr, ec] = std::from_chars(f.data(), end, out);
    return ec == std::errc() && ptr == end;
}

// "34200.189302853" -> 34200189302853 ns, exactly, without going through
// a double. Accepts 0..9 fractional digits.
bool parse_lobster_time_ns(std::string_view f, uint64_t& out) {
    const std::size_t dot = f.find('.');
    const std::string_view whole = f.substr(0, dot);
    uint64_t sec = 0;
    if (!parse_int(whole, sec)) return false;
    uint64_t frac = 0;
    if (dot != std::string_view::npos) {
        std::string_view digits = f.substr(dot + 1);
        if (digits.empty() || digits.size() > 9) return false;
        if (!parse_int(digits, frac)) return false;
        for (std::size_t k = digits.size(); k < 9; ++k) frac *= 10;
    }
    if (sec > 18'000'000'000ull) return false; // > 570 years: corrupt
    out = sec * 1'000'000'000ull + frac;
    return true;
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
    std::string_view f[7];
    while (std::getline(in, line)) {
        std::string_view sv(line);
        if (!sv.empty() && sv.back() == '\r') sv.remove_suffix(1); // Windows line endings
        if (sv.empty() || sv.front() == '#') continue;
        const std::size_t n = split_csv(sv, f, 6);
        auto bad = [&] { ++result.skipped_lines; ++result.malformed_lines; };
        if (n != 6) { bad(); continue; }

        int event_type = 0;
        if (!parse_int(f[1], event_type)) { bad(); continue; }
        if (event_type == 7) { ++result.skipped_lines; continue; } // trading halt indicator

        OrderMessage msg;
        int64_t order_id = 0, raw_price = 0;
        uint64_t qty = 0;
        int direction = 0;
        if (!parse_lobster_time_ns(f[0], msg.timestamp_ns) || !parse_int(f[2], order_id) || order_id < 0 ||
            !parse_int(f[3], qty) || qty > UINT32_MAX || !parse_int(f[4], raw_price) || raw_price < 0 ||
            !parse_int(f[5], direction) || (direction != 1 && direction != -1)) {
            bad();
            continue;
        }
        msg.order_id = static_cast<uint64_t>(order_id);
        msg.quantity = static_cast<uint32_t>(qty);
        msg.price_ticks = (tick_size_price_divisor > 1) ? raw_price / tick_size_price_divisor : raw_price;
        msg.side = (direction == 1) ? Side::Buy : Side::Sell;

        switch (event_type) {
            case 1: msg.type = MessageType::Add; break;
            case 2: msg.type = MessageType::Modify; break;    // partial cancellation (amount removed)
            case 3: msg.type = MessageType::Delete; break;    // total deletion
            case 4: msg.type = MessageType::Trade; break;     // execution, visible order
            // 5: hidden-order execution and 6: cross trade have no visible
            // resting order in the book; they are still trades for signal
            // and fill-simulation purposes (the book returns NotFound).
            case 5: msg.type = MessageType::Trade; break;
            case 6: msg.type = MessageType::Trade; break;
            default: bad(); continue;
        }
        result.messages.push_back(msg);
    }
    return result;
}

BookWindow FeedHandler::suggest_book_window(const std::vector<OrderMessage>& messages,
                                            std::size_t margin_levels, std::size_t max_levels_each_side) {
    std::vector<int64_t> prices;
    for (const auto& m : messages) {
        if (m.type == MessageType::Add) prices.push_back(m.price_ticks);
    }
    BookWindow w;
    if (prices.empty()) return w;
    std::sort(prices.begin(), prices.end());
    const std::size_t lo_i = prices.size() / 200;                      // 0.5th percentile
    const std::size_t hi_i = prices.size() - 1 - prices.size() / 200;  // 99.5th percentile
    const int64_t lo = prices[lo_i], hi = prices[hi_i];
    w.center_price_ticks = lo + (hi - lo) / 2;
    std::size_t half = static_cast<std::size_t>((hi - lo) / 2) + margin_levels;
    if (half > max_levels_each_side) half = max_levels_each_side;
    w.levels_each_side = half;
    w.valid = true;
    return w;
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
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        std::fprintf(stderr, "FeedHandler: could not open '%s' for reading\n", path.c_str());
        return messages;
    }
    const std::streamoff file_size = in.tellg();
    in.seekg(0);
    constexpr std::streamoff kHeader = sizeof(kBinaryMagic) + sizeof(uint32_t) + sizeof(uint64_t);
    if (file_size < kHeader) {
        std::fprintf(stderr, "FeedHandler: '%s' is too short to be an LBBF file\n", path.c_str());
        return messages;
    }
    char magic[4];
    in.read(magic, sizeof(magic));
    if (!in || std::memcmp(magic, kBinaryMagic, sizeof(magic)) != 0) {
        std::fprintf(stderr, "FeedHandler: '%s' is not a LBBF file (bad magic)\n", path.c_str());
        return messages;
    }
    uint32_t version = 0;
    in.read(reinterpret_cast<char*>(&version), sizeof(version));
    if (!in || version != kBinaryVersion) {
        std::fprintf(stderr, "FeedHandler: '%s' has unsupported LBBF version %u\n", path.c_str(), version);
        return messages;
    }
    uint64_t count = 0;
    in.read(reinterpret_cast<char*>(&count), sizeof(count));
    // FIX: `count` comes from the file. Before, a corrupt count went
    // straight into resize() (huge allocation) and a truncated file was
    // silently padded with zero-filled messages.
    const uint64_t payload = static_cast<uint64_t>(file_size - kHeader);
    if (!in || payload % sizeof(OrderMessage) != 0 || count != payload / sizeof(OrderMessage)) {
        std::fprintf(stderr, "FeedHandler: '%s' header says %llu messages but the file holds %llu bytes of payload\n",
                     path.c_str(), static_cast<unsigned long long>(count), static_cast<unsigned long long>(payload));
        return messages;
    }
    messages.resize(count);
    if (count > 0) {
        in.read(reinterpret_cast<char*>(messages.data()),
                static_cast<std::streamsize>(count * sizeof(OrderMessage)));
        if (!in) {
            std::fprintf(stderr, "FeedHandler: short read from '%s'\n", path.c_str());
            messages.clear();
        }
    }
    return messages;
}

} // namespace lb::feed
