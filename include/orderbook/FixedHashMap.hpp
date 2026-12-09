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
// Deletion uses BACKWARD-SHIFT deletion (no tombstones). The earlier
// version marked erased slots as tombstones; insert() reused them, so
// Empty slots were never re-created and, after a few million add/cancel
// cycles, every lookup MISS (which OrderBook::add_order does on every
// add, to reject duplicate IDs) had to walk the whole table: measured
// 47 ns -> 50,000 ns per add+cancel. Backward-shift deletion keeps every
// probe chain contiguous, so lookup cost depends only on the live load
// factor (<= 50% by construction), never on history.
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

    // Inserts, or updates the value if the key already exists.
    // Returns false only if the table is completely full.
    [[nodiscard]] bool insert(uint64_t key, V value) noexcept {
        std::size_t idx = hash(key) & mask_;
        for (std::size_t probes = 0; probes <= mask_; ++probes) {
            Slot& s = slots_[idx];
            if (!s.occupied) {
                // No tombstones exist, so the first empty slot ends the
                // probe chain: the key is definitely not present.
                s.key = key;
                s.value = value;
                s.occupied = true;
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
            if (!s.occupied) return nullptr;
            if (s.key == key) return &s.value;
            idx = (idx + 1) & mask_;
        }
        return nullptr;
    }

    bool erase(uint64_t key) noexcept {
        std::size_t idx = hash(key) & mask_;
        for (std::size_t probes = 0; probes <= mask_; ++probes) {
            Slot& s = slots_[idx];
            if (!s.occupied) return false;
            if (s.key == key) {
                remove_at(idx);
                --size_;
                return true;
            }
            idx = (idx + 1) & mask_;
        }
        return false;
    }

    // Kept for API compatibility. With backward-shift deletion there is
    // nothing to clean up, so this is a no-op.
    void compact() noexcept {}

    std::size_t size() const noexcept { return size_; }
    std::size_t capacity() const noexcept { return slots_.size(); }
    double load_factor() const noexcept {
        return static_cast<double>(size_) / static_cast<double>(slots_.size());
    }
    // Fraction of slots that are non-empty. With no tombstones this is
    // exactly load_factor(); kept for API compatibility.
    double non_empty_fraction() const noexcept { return load_factor(); }

private:
    struct Slot {
        uint64_t key = 0;
        V value{};
        bool occupied = false;
    };

    // Backward-shift deletion for linear probing: empty slot `hole`, then
    // walk forward and pull back any entry whose home slot means it would
    // no longer be reachable across the hole.
    void remove_at(std::size_t hole) noexcept {
        std::size_t j = hole;
        // Bounded: a completely full table has no empty slot to stop at.
        for (std::size_t step = 0; step < mask_; ++step) {
            j = (j + 1) & mask_;
            Slot& next = slots_[j];
            if (!next.occupied) break;
            const std::size_t home = hash(next.key) & mask_;
            // Distance from home to j vs. home to hole (cyclic): the entry
            // may move into the hole only if the hole lies on its probe path.
            const std::size_t dist_j = (j - home) & mask_;
            const std::size_t dist_hole = (hole - home) & mask_;
            if (dist_hole <= dist_j) {
                slots_[hole] = next;
                hole = j;
            }
        }
        slots_[hole].occupied = false;
    }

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
};

} // namespace lb::orderbook
