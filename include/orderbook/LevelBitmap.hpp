#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>

// LevelBitmap -- two-level occupancy bitmap over the price ladder.
//
// One bit per price level says "this level has resting orders"; a second,
// 64x smaller summary bitmap says "this 64-level word has any bit set".
// Finding the next occupied level above/below an index is then a couple
// of count-leading/trailing-zero instructions plus, in the worst case, a
// scan of the summary (100,001 levels -> 1,563 words -> 25 summary words).
//
// Why it exists: the first OrderBook found the next best level and built
// L2 snapshots by walking the ladder one level at a time. On a thin book
// (fewer levels than requested) BookImbalance's 5-level snapshot walked
// all ~50,000 levels on that side: measured 127 us per call.
namespace lb::orderbook {

class LevelBitmap {
public:
    explicit LevelBitmap(std::size_t num_levels)
        : num_levels_(num_levels),
          words_((num_levels + 63) / 64, 0),
          summary_((words_.size() + 63) / 64, 0) {}

    void set(std::size_t i) noexcept {
        const std::size_t w = i >> 6;
        words_[w] |= bit(i);
        summary_[w >> 6] |= bit(w);
    }

    void clear(std::size_t i) noexcept {
        const std::size_t w = i >> 6;
        words_[w] &= ~bit(i);
        if (words_[w] == 0) summary_[w >> 6] &= ~bit(w);
    }

    bool test(std::size_t i) const noexcept { return (words_[i >> 6] & bit(i)) != 0; }

    // Highest set index <= i, or -1.
    int64_t highest_at_or_below(int64_t i) const noexcept {
        if (i < 0) return -1;
        if (static_cast<std::size_t>(i) >= num_levels_) i = static_cast<int64_t>(num_levels_) - 1;
        const std::size_t idx = static_cast<std::size_t>(i);
        const std::size_t w = idx >> 6;
        const uint64_t m = words_[w] & up_to(idx & 63);
        if (m) return static_cast<int64_t>(w * 64 + 63 - static_cast<std::size_t>(__builtin_clzll(m)));
        if (w == 0) return -1;
        const int64_t word = highest_word_at_or_below(w - 1);
        if (word < 0) return -1;
        const uint64_t bits = words_[static_cast<std::size_t>(word)];
        return word * 64 + 63 - __builtin_clzll(bits);
    }

    // Lowest set index >= i, or -1.
    int64_t lowest_at_or_above(int64_t i) const noexcept {
        if (i < 0) i = 0;
        if (static_cast<std::size_t>(i) >= num_levels_) return -1;
        const std::size_t idx = static_cast<std::size_t>(i);
        const std::size_t w = idx >> 6;
        const uint64_t m = words_[w] & from(idx & 63);
        if (m) return static_cast<int64_t>(w * 64 + static_cast<std::size_t>(__builtin_ctzll(m)));
        const int64_t word = lowest_word_at_or_above(w + 1);
        if (word < 0) return -1;
        const uint64_t bits = words_[static_cast<std::size_t>(word)];
        return word * 64 + __builtin_ctzll(bits);
    }

    // Calls f(index) for up to `max_count` set indices <= start, highest
    // first. Walks set bits word by word (one clz per level), which is
    // what L2 snapshots need; much cheaper than repeated point queries.
    template <typename F>
    std::size_t visit_descending(int64_t start, std::size_t max_count, F&& f) const noexcept {
        std::size_t visited = 0;
        int64_t idx = highest_at_or_below(start);
        while (idx >= 0 && visited < max_count) {
            std::size_t w = static_cast<std::size_t>(idx) >> 6;
            uint64_t m = words_[w] & up_to(static_cast<std::size_t>(idx) & 63);
            while (m && visited < max_count) {
                const std::size_t b = 63 - static_cast<std::size_t>(__builtin_clzll(m));
                f(static_cast<int64_t>(w * 64 + b));
                ++visited;
                m &= ~(uint64_t{1} << b);
            }
            if (visited >= max_count || w == 0) break;
            const int64_t next_word = highest_word_at_or_below(w - 1);
            if (next_word < 0) break;
            idx = next_word * 64 + 63;
        }
        return visited;
    }

    // Same, for set indices >= start, lowest first.
    template <typename F>
    std::size_t visit_ascending(int64_t start, std::size_t max_count, F&& f) const noexcept {
        std::size_t visited = 0;
        int64_t idx = lowest_at_or_above(start);
        while (idx >= 0 && visited < max_count) {
            const std::size_t w = static_cast<std::size_t>(idx) >> 6;
            uint64_t m = words_[w] & from(static_cast<std::size_t>(idx) & 63);
            while (m && visited < max_count) {
                const std::size_t b = static_cast<std::size_t>(__builtin_ctzll(m));
                f(static_cast<int64_t>(w * 64 + b));
                ++visited;
                m &= m - 1;
            }
            if (visited >= max_count) break;
            const int64_t next_word = lowest_word_at_or_above(w + 1);
            if (next_word < 0) break;
            idx = next_word * 64;
        }
        return visited;
    }

private:
    static uint64_t bit(std::size_t i) noexcept { return uint64_t{1} << (i & 63); }
    static uint64_t up_to(std::size_t b) noexcept { return (b == 63) ? ~uint64_t{0} : ((uint64_t{1} << (b + 1)) - 1); }
    static uint64_t from(std::size_t b) noexcept { return ~uint64_t{0} << b; }

    int64_t highest_word_at_or_below(std::size_t w) const noexcept {
        std::size_t s = w >> 6;
        uint64_t m = summary_[s] & up_to(w & 63);
        for (;;) {
            if (m) return static_cast<int64_t>(s * 64 + 63 - static_cast<std::size_t>(__builtin_clzll(m)));
            if (s == 0) return -1;
            m = summary_[--s];
        }
    }

    int64_t lowest_word_at_or_above(std::size_t w) const noexcept {
        if (w >= words_.size()) return -1;
        std::size_t s = w >> 6;
        uint64_t m = summary_[s] & from(w & 63);
        for (;;) {
            if (m) return static_cast<int64_t>(s * 64 + static_cast<std::size_t>(__builtin_ctzll(m)));
            if (++s >= summary_.size()) return -1;
            m = summary_[s];
        }
    }

    std::size_t num_levels_;
    std::vector<uint64_t> words_;
    std::vector<uint64_t> summary_;
};

} // namespace lb::orderbook
