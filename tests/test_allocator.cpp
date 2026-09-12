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

TEST(FixedHashMap, NonEmptyFractionTracksTombstonesInvisibleToSize) {
    FixedHashMap<int> map(100); // rounds capacity up to a power of two
    for (uint64_t i = 0; i < 250; ++i) {
        ASSERT_TRUE(map.insert(i, static_cast<int>(i)));
        ASSERT_TRUE(map.erase(i));
    }
    EXPECT_EQ(map.size(), 0u);                       // looks empty...
    EXPECT_GT(map.non_empty_fraction(), 0.5);         // ...but is mostly tombstones

    map.compact();
    EXPECT_DOUBLE_EQ(map.non_empty_fraction(), 0.0);  // compact() clears them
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
