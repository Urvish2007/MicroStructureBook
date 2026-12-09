#include <gtest/gtest.h>
#include "orderbook/PoolAllocator.hpp"
#include "orderbook/FixedHashMap.hpp"

using lb::orderbook::PoolAllocator;
using lb::orderbook::FixedHashMap;

namespace {
// Must be at least pointer-sized, per PoolAllocator<T>'s static_assert.
struct Block {
    void* link;
    int payload;
};
} // namespace

TEST(PoolAllocator, AllocatesUpToCapacityThenReportsExhaustion) {
    PoolAllocator<Block> pool(4);
    EXPECT_EQ(pool.capacity(), 4u);

    Block* a = pool.allocate(); ASSERT_NE(a, nullptr);
    Block* b = pool.allocate(); ASSERT_NE(b, nullptr);
    Block* c = pool.allocate(); ASSERT_NE(c, nullptr);
    Block* d = pool.allocate(); ASSERT_NE(d, nullptr);
    EXPECT_EQ(pool.in_use(), 4u);
    EXPECT_EQ(pool.free_count(), 0u);
    EXPECT_EQ(pool.allocate(), nullptr); // exhausted -- not a malloc fallback

    pool.deallocate(b);
    EXPECT_EQ(pool.in_use(), 3u);
    Block* e = pool.allocate();
    EXPECT_EQ(e, b); // freelist reuses the just-freed block (LIFO)

    EXPECT_TRUE(pool.owns(a));
    EXPECT_TRUE(pool.owns(c));
    EXPECT_TRUE(pool.owns(d));

    pool.deallocate(a);
    pool.deallocate(c);
    pool.deallocate(d);
    pool.deallocate(e);
    EXPECT_EQ(pool.in_use(), 0u);
}

TEST(FixedHashMap, InsertFindEraseRoundTrip) {
    FixedHashMap<int> map(16);
    EXPECT_TRUE(map.insert(42, 100));
    EXPECT_TRUE(map.insert(7, 200));
    EXPECT_EQ(map.size(), 2u);

    int* v = map.find(42);
    ASSERT_NE(v, nullptr);
    EXPECT_EQ(*v, 100);
    EXPECT_EQ(map.find(999), nullptr);

    EXPECT_TRUE(map.erase(42));
    EXPECT_EQ(map.find(42), nullptr);
    EXPECT_FALSE(map.erase(42)); // already gone
    EXPECT_EQ(map.size(), 1u);
}

TEST(FixedHashMap, SurvivesLinearProbingCollisionsAcrossManyKeys) {
    FixedHashMap<uint64_t> map(1000);
    for (uint64_t i = 0; i < 1000; ++i) {
        EXPECT_TRUE(map.insert(i, i * 2));
    }
    for (uint64_t i = 0; i < 1000; ++i) {
        uint64_t* v = map.find(i);
        ASSERT_NE(v, nullptr) << "missing key " << i;
        EXPECT_EQ(*v, i * 2);
    }
}

TEST(FixedHashMap, NonEmptyFractionNeverExceedsOneAndEqualsLoadFactor) {
    FixedHashMap<int> map(100);
    for (uint64_t i = 0; i < 250; ++i) {
        ASSERT_TRUE(map.insert(i, static_cast<int>(i)));
        if (i >= 50) {
            ASSERT_TRUE(map.erase(i - 50));
        }
    }
    EXPECT_EQ(map.size(), 50u);
    EXPECT_LE(map.non_empty_fraction(), 1.0);
    EXPECT_DOUBLE_EQ(map.non_empty_fraction(), map.load_factor());
}

// Regression: with tombstones, insert() of an existing key whose probe
// chain passed an erased slot wrote a SECOND copy into that slot.
TEST(FixedHashMap, UpdatingAKeyAfterAnEraseInItsChainDoesNotDuplicateIt) {
    FixedHashMap<int> map(4);
    const std::size_t mask = map.capacity() - 1;
    auto home = [&](uint64_t k) {
        k ^= k >> 33; k *= 0xff51afd7ed558ccdULL; k ^= k >> 33; k *= 0xc4ceb9fe1a85ec53ULL; k ^= k >> 33;
        return static_cast<std::size_t>(k) & mask;
    };
    const uint64_t a = 1;
    uint64_t b = 2;
    while (home(b) != home(a)) ++b;          // b collides with a
    ASSERT_TRUE(map.insert(a, 1));
    ASSERT_TRUE(map.insert(b, 2));
    ASSERT_TRUE(map.erase(a));
    ASSERT_TRUE(map.insert(b, 99));          // update, not a second copy
    EXPECT_EQ(map.size(), 1u);
    ASSERT_NE(map.find(b), nullptr);
    EXPECT_EQ(*map.find(b), 99);
    ASSERT_TRUE(map.erase(b));
    EXPECT_EQ(map.find(b), nullptr);
}

// Regression: lookups stay correct and cheap after heavy churn, and every
// surviving key is still reachable after many backward shifts.
TEST(FixedHashMap, HeavyChurnKeepsAllLiveKeysReachable) {
    FixedHashMap<uint64_t> map(256);
    uint64_t next = 1, oldest = 1;
    for (int i = 0; i < 200; ++i) {
        ASSERT_TRUE(map.insert(next, next));
        ++next;
    }
    for (int i = 0; i < 200000; ++i) {
        ASSERT_TRUE(map.insert(next, next)); ++next;
        ASSERT_TRUE(map.erase(oldest)); ++oldest;
    }
    EXPECT_EQ(map.size(), 200u);
    for (uint64_t k = oldest; k < next; ++k) {
        ASSERT_NE(map.find(k), nullptr) << k;
        EXPECT_EQ(*map.find(k), k);
    }
    for (uint64_t k = 1; k < oldest; k += 997) EXPECT_EQ(map.find(k), nullptr);
}

TEST(FixedHashMap, CompactRebuildsWithoutLosingSurvivingEntries) {
    FixedHashMap<int> map(8);
    for (uint64_t i = 0; i < 8; ++i) EXPECT_TRUE(map.insert(i, static_cast<int>(i)));
    for (uint64_t i = 0; i < 6; ++i) map.erase(i);
    EXPECT_EQ(map.size(), 2u);

    map.compact();
    EXPECT_EQ(map.size(), 2u);
    EXPECT_NE(map.find(6), nullptr);
    EXPECT_NE(map.find(7), nullptr);
    EXPECT_EQ(map.find(3), nullptr); // was erased before compaction
}

TEST(FixedHashMap, EraseFromACompletelyFullTableTerminates) {
    FixedHashMap<int> map(4); // capacity 16
    uint64_t k = 1;
    while (map.insert(k, 1) && map.size() < map.capacity()) ++k;
    ASSERT_EQ(map.size(), map.capacity());
    for (uint64_t i = 1; i <= k; ++i) ASSERT_TRUE(map.erase(i));
    EXPECT_EQ(map.size(), 0u);
}
