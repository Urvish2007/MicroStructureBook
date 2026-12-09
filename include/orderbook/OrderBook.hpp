#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>
#include <limits>

#include "feed/Message.hpp"
#include "orderbook/PoolAllocator.hpp"
#include "orderbook/FixedHashMap.hpp"
#include "orderbook/LevelBitmap.hpp"
#include "os/HugePageArena.hpp"
#include <memory>

// OrderBook -- the core L2 (aggregated) / L3 (order-by-order) limit order
// book, reconstructed from a stream of add/cancel/modify/trade messages.
//
// DESIGN: a direct-indexed price ladder, not a balanced tree.
//   Real order books for a single instrument trade within a bounded price
//   range over any given session; if that range is known up front (it
//   is -- see Config::num_levels_each_side), each price level can be
//   addressed by a simple array index (`price_ticks - min_price_ticks_`)
//   instead of a key lookup in a std::map/std::set. That buys:
//     - O(1) best-bid/best-ask *reads* (a field access, not a tree
//       traversal or hash lookup).
//     - O(1) *writes* to add liquidity at an arbitrary level.
//     - O(1) amortized top-of-book *update* on cancel/trade: the best
//       index only needs to be recomputed when the level that WAS best
//       becomes fully empty, which is far rarer than order arrivals --
//       and even then the next occupied level is found through a
//       two-level occupancy bitmap (LevelBitmap) with clz/ctz, not by
//       walking the ladder level by level. (The first version walked the
//       ladder; a side with few levels made that O(50,000).)
//   The tradeoff, made explicit rather than hidden: this requires a
//   bounded price window decided at construction time (Config)  --
//   unlike a std::map-based book, prices outside that window are
//   rejected (AddResult::PriceOutOfRange) rather than silently
//   accommodated. For a single, liquid instrument over one session this
//   is a realistic and very common real-world design choice (and one
//   that many production matching engines actually make); a book meant
//   to span an unbounded or highly volatile price range would need a
//   different structure (or periodic re-centering, noted in README
//   Future Work).
//
// Every order object (the L3 nodes forming each level's FIFO queue) is
// allocated from a PoolAllocator<Order> sized once at construction;
// order_id -> Order* lookups go through a FixedHashMap, also sized once
// at construction. Combined with the direct-indexed ladder, add/cancel/
// modify/trade on an already-warm book touch zero heap allocations --
// verified in tests/test_orderbook.cpp with LB_TRACK_ALLOCATIONS builds.
namespace lb::orderbook {

using feed::Side;

enum class AddResult { Ok, DuplicateOrderId, PriceOutOfRange, PoolExhausted, InvalidQuantity };
enum class CancelResult { Ok, NotFound };
enum class ModifyResult { Ok, NotFound };
enum class TradeResult { Ok, NotFound, ExceedsRestingQuantity };

// One resting order -- an L3 node, intrusively linked into its price
// level's FIFO (time-priority) queue.
struct Order {
    uint64_t order_id = 0;
    int64_t price_ticks = 0;
    uint32_t quantity = 0;
    Side side = Side::Buy;
    int64_t level_index = -1;
    Order* prev = nullptr;
    Order* next = nullptr;
};

// One price level: an aggregate (L2) quantity plus the FIFO (L3) queue of
// individual resting orders backing it, in strict time priority.
struct PriceLevel {
    Order* head = nullptr;
    Order* tail = nullptr;
    uint64_t aggregate_qty = 0;
    uint32_t order_count = 0;
};

class OrderBook {
public:
    struct Config {
        int64_t center_price_ticks = 0;         // the price the ladder is built around
        std::size_t num_levels_each_side = 50'000; // ladder half-width, in ticks
        std::size_t max_orders = 1'000'000;     // L3 order-pool / hash-map capacity
        // FIX: back the order pool with a MAP_HUGETLB arena (falls back to
        // 4 KB pages if none are reserved) and pre-fault it. Before, the
        // HugePageArena existed only as a standalone demo and the book
        // never used it.
        bool use_huge_pages = false;
    };

    struct L2Level {
        int64_t price_ticks = 0;
        uint64_t quantity = 0;
    };

    explicit OrderBook(const Config& cfg);

    // --- Mutators (the hot path) --------------------------------------
    AddResult add_order(uint64_t order_id, Side side, int64_t price_ticks, uint32_t quantity) noexcept;
    CancelResult cancel_order(uint64_t order_id) noexcept;
    // Partial cancellation: reduces a resting order's quantity by
    // `quantity_removed`, keeping its time priority. This matches how
    // real feeds actually report partial cancels -- LOBSTER's type-2
    // "partial cancellation" and NASDAQ ITCH's "Order Cancel" message
    // both give the amount removed, not a resulting new total. If
    // quantity_removed >= the order's remaining size, the order is
    // fully removed (equivalent to cancel_order). A price-changing
    // modify is, on every venue this project models, equivalent to
    // cancel+add and is expected to arrive pre-split into those two
    // messages by the feed handler.
    ModifyResult modify_order(uint64_t order_id, uint32_t quantity_removed) noexcept;
    // Executes `executed_quantity` against a specific resting order
    // (identified by order_id, matching the LOBSTER "execution of
    // visible limit order" message semantics). Clamps to the order's
    // remaining quantity and reports TradeResult::ExceedsRestingQuantity
    // if the feed claims more than was actually resting -- a defensive
    // choice, since real-world tick data occasionally has this kind of
    // inconsistency around iceberg/hidden orders.
    TradeResult apply_trade(uint64_t resting_order_id, uint32_t executed_quantity) noexcept;

    // Convenience dispatcher used by the feed/backtest pipeline; routes
    // to the appropriate method above based on msg.type. See
    // feed/Message.hpp for the field convention used by Trade messages.
    void process_message(const feed::OrderMessage& msg) noexcept;

    // --- Top-of-book (hot path, O(1)) ----------------------------------
    inline bool best_bid(int64_t& price_ticks, uint64_t& aggregate_qty) const noexcept {
        if (best_bid_index_ < 0) return false;
        price_ticks = min_price_ticks_ + best_bid_index_;
        aggregate_qty = bid_levels_[static_cast<std::size_t>(best_bid_index_)].aggregate_qty;
        return true;
    }
    inline bool best_ask(int64_t& price_ticks, uint64_t& aggregate_qty) const noexcept {
        if (best_ask_index_ < 0) return false;
        price_ticks = min_price_ticks_ + best_ask_index_;
        aggregate_qty = ask_levels_[static_cast<std::size_t>(best_ask_index_)].aggregate_qty;
        return true;
    }
    inline bool mid_price(double& out) const noexcept {
        int64_t bp, ap; uint64_t bq, aq;
        if (!best_bid(bp, bq) || !best_ask(ap, aq)) return false;
        out = 0.5 * static_cast<double>(bp + ap);
        return true;
    }
    // Quantity-weighted "microprice" (Stoikov): weights toward the side
    // carrying LESS resting size, since a thinner side is more easily
    // consumed and the fair-value estimate should lean toward it.
    inline bool microprice(double& out) const noexcept {
        int64_t bp, ap; uint64_t bq, aq;
        if (!best_bid(bp, bq) || !best_ask(ap, aq)) return false;
        const double total = static_cast<double>(bq + aq);
        if (total <= 0.0) return false;
        out = (static_cast<double>(bp) * static_cast<double>(aq) +
               static_cast<double>(ap) * static_cast<double>(bq)) / total;
        return true;
    }

    // --- L2 depth snapshots ---------------------------------------------
    // Fills `out[0..depth)` with up to `depth` occupied levels walking
    // outward from the touch; returns the number actually filled.
    std::size_t snapshot_bids(L2Level* out, std::size_t depth) const noexcept;
    std::size_t snapshot_asks(L2Level* out, std::size_t depth) const noexcept;

    // Total resting quantity at one price level (0 if empty or out of range).
    uint64_t level_quantity(Side side, int64_t price_ticks) const noexcept {
        const int64_t idx = index_for_price(price_ticks);
        if (!index_in_range(idx)) return 0;
        return level_at(side, idx).aggregate_qty;
    }

    // Counters for rejected messages, so a misconfigured price window or a
    // bad feed is visible instead of silently producing an empty book.
    struct RejectStats {
        uint64_t price_out_of_range = 0;
        uint64_t duplicate_order_id = 0;
        uint64_t pool_exhausted = 0;
        uint64_t invalid_quantity = 0;
        uint64_t unknown_order_id = 0;   // cancel/modify/trade for an order not in the book
    };
    const RejectStats& reject_stats() const noexcept { return rejects_; }

    // --- Introspection / test & benchmark support ------------------------
    std::size_t order_count() const noexcept { return order_index_.size(); }
    std::size_t pool_in_use() const noexcept { return order_pool_.in_use(); }
    std::size_t pool_capacity() const noexcept { return order_pool_.capacity(); }
    // True when the order pool lives in 2 MB huge pages.
    bool pool_is_huge_page_backed() const noexcept { return pool_arena_ && pool_arena_->is_huge_page_backed(); }
    int64_t min_price_ticks() const noexcept { return min_price_ticks_; }
    int64_t max_price_ticks() const noexcept { return max_price_ticks_; }

    // Kept for API compatibility: FixedHashMap now uses backward-shift
    // deletion, so there are no tombstones to clear and this is a no-op.
    void compact_order_index() { order_index_.compact(); }
    double order_index_load_factor() const noexcept { return order_index_.load_factor(); }
    double order_index_non_empty_fraction() const noexcept { return order_index_.non_empty_fraction(); }

private:
    PriceLevel& level_at(Side side, int64_t idx) noexcept {
        return side == Side::Buy ? bid_levels_[static_cast<std::size_t>(idx)]
                                  : ask_levels_[static_cast<std::size_t>(idx)];
    }
    const PriceLevel& level_at(Side side, int64_t idx) const noexcept {
        return side == Side::Buy ? bid_levels_[static_cast<std::size_t>(idx)]
                                  : ask_levels_[static_cast<std::size_t>(idx)];
    }

    inline int64_t index_for_price(int64_t price_ticks) const noexcept {
        return price_ticks - min_price_ticks_;
    }
    inline bool index_in_range(int64_t idx) const noexcept {
        return idx >= 0 && idx < static_cast<int64_t>(num_levels_total_);
    }

    void unlink_from_level(Side side, PriceLevel& level, Order* order) noexcept;
    void append_to_level(Side side, PriceLevel& level, Order* order) noexcept;
    void update_best_on_add(Side side, int64_t idx) noexcept;
    void recompute_best_if_needed(Side side, int64_t emptied_idx) noexcept;

    int64_t min_price_ticks_;
    int64_t max_price_ticks_;
    std::size_t num_levels_total_;

    std::vector<PriceLevel> bid_levels_;
    std::vector<PriceLevel> ask_levels_;

    int64_t best_bid_index_ = -1; // -1 == no resting bids
    int64_t best_ask_index_ = -1; // -1 == no resting asks

    LevelBitmap bid_bits_;
    LevelBitmap ask_bits_;
    RejectStats rejects_;

    std::unique_ptr<os::HugePageArena> pool_arena_; // must be declared before order_pool_
    PoolAllocator<Order> order_pool_;
    FixedHashMap<Order*> order_index_;
};

} // namespace lb::orderbook
