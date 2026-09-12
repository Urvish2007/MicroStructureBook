#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>

// FixedHashMap -- open-addressing (linear probing), fixed-capacity hash
// map from a 64-bit key (order ID) to a value (an Order*, in OrderBook).
//
// WHY NOT std::unordered_map: even with reserve() called up front,
// std::unordered_map's node-based buckets mean every insert allocates a
// node on the heap and every erase frees one -- exactly the per-message
// heap churn this project is built to eliminate. FixedHashMap allocates
// its single backing vector once at construction (warmup) and never
// again: insert/find/erase only ever touch that fixed array.
//
// Deletion uses tombstones rather than backward-shift deletion: simpler
// and far less error-prone to implement correctly, at the cost that a
// very long-running session with heavy insert/erase churn will
// eventually degrade probe-sequence length as tombstones accumulate.
// compact() rebuilds the table with tombstones cleared; callers are
// expected to invoke it during a quiet period (e.g. end of trading
// session / between backtest runs), not on the hot path. This tradeoff
// is called out explicitly rather than left implicit.
namespace lb::orderbook {

template <typename V>
class FixedHashMap {
public:
    explicit FixedHashMap(std::size_t capacity_hint) {
        std::size_t cap = 16;
        while (cap < capacity_hint * 2) cap <<= 1; // keep load factor <= ~50%
        mask_ = cap - 1;
        slots_.resize(cap);
    }

    // Returns false only if the table is saturated with occupied slots
    // and/or tombstones (should not happen under normal operation given
    // the 2x headroom baked into the constructor -- if it does, call
    // compact() or grow capacity_hint).
    [[nodiscard]] bool insert(uint64_t key, V value) noexcept {
        std::size_t idx = hash(key) & mask_;
        for (std::size_t probes = 0; probes <= mask_; ++probes) {
            Slot& s = slots_[idx];
            if (s.state != State::Occupied) {
                s.key = key;
                s.value = value;
                s.state = State::Occupied;
                ++size_;
                return true;
            }
            if (s.key == key) {
                s.value = value;
                return true;
            }
            idx = (idx + 1) & mask_;
        }
        return false;
    }

    [[nodiscard]] V* find(uint64_t key) noexcept {
        std::size_t idx = hash(key) & mask_;
        for (std::size_t probes = 0; probes <= mask_; ++probes) {
            Slot& s = slots_[idx];
            if (s.state == State::Empty) return nullptr;
            if (s.state == State::Occupied && s.key == key) return &s.value;
            idx = (idx + 1) & mask_;
        }
        return nullptr;
    }

    bool erase(uint64_t key) noexcept {
        std::size_t idx = hash(key) & mask_;
        for (std::size_t probes = 0; probes <= mask_; ++probes) {
            Slot& s = slots_[idx];
            if (s.state == State::Empty) return false;
            if (s.state == State::Occupied && s.key == key) {
                s.state = State::Tombstone;
                --size_;
                ++tombstone_count_;
                return true;
            }
            idx = (idx + 1) & mask_;
        }
        return false;
    }

    // Not hot-path: rebuilds the table from scratch, dropping tombstones.
    void compact() {
        std::vector<Slot> fresh(slots_.size());
        std::vector<Slot> old = std::move(slots_);
        slots_ = std::move(fresh);
        size_ = 0;
        tombstone_count_ = 0;
        for (auto& s : old) {
            if (s.state == State::Occupied) {
                [[maybe_unused]] const bool inserted = insert(s.key, s.value);
            }
        }
    }

    std::size_t size() const noexcept { return size_; }
    std::size_t capacity() const noexcept { return slots_.size(); }
    double load_factor() const noexcept {
        return static_cast<double>(size_) / static_cast<double>(slots_.size());
    }
    // size()/load_factor() only count LIVE entries and can look
    // reassuringly low even when the table is actually saturated with
    // tombstones (which insert() reclaims cheaply, but find()/erase()
    // must still probe past on their way to a real Empty slot). This
    // reports the fraction of slots that are non-Empty (occupied OR
    // tombstoned) -- the number that actually predicts probe length for
    // a lookup MISS, and the signal that it's time to call compact().
    double non_empty_fraction() const noexcept {
        return static_cast<double>(size_ + tombstone_count_) / static_cast<double>(slots_.size());
    }

private:
    enum class State : uint8_t { Empty, Occupied, Tombstone };
    struct Slot {
        uint64_t key = 0;
        V value{};
        State state = State::Empty;
    };

    // splitmix64 finalizer: fast, good avalanche even for the small
    // sequential-ish order IDs typical of exchange feeds.
    static std::size_t hash(uint64_t key) noexcept {
        key ^= key >> 33;
        key *= 0xff51afd7ed558ccdULL;
        key ^= key >> 33;
        key *= 0xc4ceb9fe1a85ec53ULL;
        key ^= key >> 33;
        return static_cast<std::size_t>(key);
    }

    std::vector<Slot> slots_;
    std::size_t mask_;
    std::size_t size_ = 0;
    std::size_t tombstone_count_ = 0;
};

} // namespace lb::orderbook
