#include <gtest/gtest.h>
#include <thread>
#include <atomic>
#include "concurrency/SPSCRingBuffer.hpp"
#include "concurrency/MutexQueue.hpp"

using lb::concurrency::SPSCRingBuffer;
using lb::concurrency::MutexQueue;

TEST(SPSCRingBuffer, SingleThreadedFifoOrderAndCapacityLimits) {
    SPSCRingBuffer<int, 4> ring; // usable capacity is Capacity-1 = 3 (one slot always kept empty)
    EXPECT_TRUE(ring.try_push(1));
    EXPECT_TRUE(ring.try_push(2));
    EXPECT_TRUE(ring.try_push(3));
    EXPECT_FALSE(ring.try_push(4)); // full

    int out = 0;
    ASSERT_TRUE(ring.try_pop(out)); EXPECT_EQ(out, 1);
    ASSERT_TRUE(ring.try_pop(out)); EXPECT_EQ(out, 2);
    EXPECT_TRUE(ring.try_push(4)); // room again after two pops
    ASSERT_TRUE(ring.try_pop(out)); EXPECT_EQ(out, 3);
    ASSERT_TRUE(ring.try_pop(out)); EXPECT_EQ(out, 4);
    EXPECT_FALSE(ring.try_pop(out)); // empty
}

// Real concurrent producer/consumer threads: this is the test
// ThreadSanitizer (-fsanitize=thread; see CMakeLists.txt's LB_ENABLE_TSAN
// option and .github/workflows/ci.yml) is run against to check the
// acquire/release memory ordering in SPSCRingBuffer is actually correct,
// not just correct-looking.
TEST(SPSCRingBuffer, ConcurrentProducerConsumerStressPreservesEveryItem) {
    constexpr int kCount = 200000;
    SPSCRingBuffer<int, 1024> ring;
    std::atomic<bool> producer_done{false};
    long long consumed_sum = 0;
    int consumed_count = 0;

    std::thread producer([&] {
        for (int i = 1; i <= kCount; ++i) {
            while (!ring.try_push(i)) {
                std::this_thread::yield();
            }
        }
        producer_done.store(true, std::memory_order_release);
    });

    std::thread consumer([&] {
        int value = 0;
        for (;;) {
            if (ring.try_pop(value)) {
                consumed_sum += value;
                ++consumed_count;
                continue;
            }
            if (producer_done.load(std::memory_order_acquire)) {
                if (!ring.try_pop(value)) break; // drained
                consumed_sum += value;
                ++consumed_count;
            }
        }
    });

    producer.join();
    consumer.join();

    EXPECT_EQ(consumed_count, kCount);
    const long long expected_sum = static_cast<long long>(kCount) * (kCount + 1) / 2;
    EXPECT_EQ(consumed_sum, expected_sum);
}

TEST(MutexQueue, BlockingPushPopPreservesFifoOrder) {
    MutexQueue<int> q(4);
    q.push(1);
    q.push(2);
    q.push(3);
    EXPECT_EQ(q.pop(), 1);
    EXPECT_EQ(q.pop(), 2);
    EXPECT_EQ(q.pop(), 3);
}

TEST(MutexQueue, TryPushRespectsCapacity) {
    MutexQueue<int> q(2);
    EXPECT_TRUE(q.try_push(1));
    EXPECT_TRUE(q.try_push(2));
    EXPECT_FALSE(q.try_push(3)); // full
    int out = 0;
    EXPECT_TRUE(q.try_pop(out));
    EXPECT_EQ(out, 1);
}
