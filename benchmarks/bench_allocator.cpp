// Compares PoolAllocator<T> against the two obvious "before" baselines:
// raw malloc/free and new/delete, for a fixed-size, order-node-sized
// object. This is the number that backs the README's "Allocations per
// message (hot path): N -> 0" row -- what this benchmark actually
// measures is the PER-CALL COST difference that motivates eliminating
// those N allocations in the first place.
#include <benchmark/benchmark.h>
#include <cstdlib>
#include "orderbook/PoolAllocator.hpp"

namespace {
// Representative of orderbook::Order's size class -- large enough to be
// realistic, and >= sizeof(void*) as PoolAllocator<T> requires.
struct Node {
    void* link;
    uint64_t a, b, c, d;
};
} // namespace

static void BM_Malloc_AllocFree(benchmark::State& state) {
    for (auto _ : state) {
        Node* p = static_cast<Node*>(std::malloc(sizeof(Node)));
        benchmark::DoNotOptimize(p);
        std::free(p);
    }
}
BENCHMARK(BM_Malloc_AllocFree);

static void BM_NewDelete_AllocFree(benchmark::State& state) {
    for (auto _ : state) {
        Node* p = new Node();
        benchmark::DoNotOptimize(p);
        delete p;
    }
}
BENCHMARK(BM_NewDelete_AllocFree);

static void BM_PoolAllocator_AllocFree(benchmark::State& state) {
    lb::orderbook::PoolAllocator<Node> pool(4096);
    for (auto _ : state) {
        Node* p = pool.allocate();
        benchmark::DoNotOptimize(p);
        pool.deallocate(p);
    }
}
BENCHMARK(BM_PoolAllocator_AllocFree);

// A more realistic pattern: allocate a batch, then free them in the
// opposite (LIFO) order the freelist favors -- exercises the same
// alloc/free pair count as above but with less "friendly" locality.
static void BM_PoolAllocator_BatchAllocThenFreeLIFO(benchmark::State& state) {
    constexpr int kBatch = 64;
    lb::orderbook::PoolAllocator<Node> pool(kBatch);
    Node* batch[kBatch];
    for (auto _ : state) {
        for (int i = 0; i < kBatch; ++i) batch[i] = pool.allocate();
        for (int i = kBatch - 1; i >= 0; --i) pool.deallocate(batch[i]);
    }
    state.SetItemsProcessed(state.iterations() * kBatch);
}
BENCHMARK(BM_PoolAllocator_BatchAllocThenFreeLIFO);

BENCHMARK_MAIN();
