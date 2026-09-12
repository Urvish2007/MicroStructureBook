// Two kinds of measurement live in this file, because they answer two
// different questions and Google Benchmark's per-call timing model only
// fits one of them well:
//
//   1. Google Benchmark micro-benchmarks (BM_* below) measure the raw,
//      single-threaded cost of one push+pop pair -- the cost of the
//      operation itself, uncontended.
//   2. A custom, real two-thread producer/consumer harness (run from
//      main(), printed directly) measures actual cross-thread
//      throughput, including the cache-coherency traffic between a
//      producer and consumer running concurrently -- which is the
//      scenario false sharing and lock contention actually bite in.
//      Forcing that into Google Benchmark's ->Threads(N) model is
//      possible but awkward for a strict producer/consumer (not
//      symmetric-workload) pattern; a plain std::thread harness is more
//      direct and easier to verify as correct.
#include <benchmark/benchmark.h>
#include <thread>
#include <atomic>
#include <chrono>
#include <cstdio>
#include "concurrency/SPSCRingBuffer.hpp"
#include "concurrency/MutexQueue.hpp"
#include "os/ThreadAffinity.hpp"

using lb::concurrency::SPSCRingBuffer;
using lb::concurrency::UnpaddedSPSCRingBuffer;
using lb::concurrency::MutexQueue;

// ---------------------------------------------------------------------
// 1. Google Benchmark: raw, uncontended push+pop cost
// ---------------------------------------------------------------------
static void BM_SPSCRingBuffer_PushPop(benchmark::State& state) {
    SPSCRingBuffer<int, 1024> ring;
    for (auto _ : state) {
        benchmark::DoNotOptimize(ring.try_push(42));
        int out;
        benchmark::DoNotOptimize(ring.try_pop(out));
    }
}
BENCHMARK(BM_SPSCRingBuffer_PushPop);

static void BM_MutexQueue_PushPop(benchmark::State& state) {
    MutexQueue<int> q(1024);
    for (auto _ : state) {
        benchmark::DoNotOptimize(q.try_push(42));
        int out;
        benchmark::DoNotOptimize(q.try_pop(out));
    }
}
BENCHMARK(BM_MutexQueue_PushPop);

// ---------------------------------------------------------------------
// 2. Custom: real cross-thread throughput
// ---------------------------------------------------------------------
namespace {

template <typename QueueT>
double measure_throughput(const char* label, QueueT& queue, std::size_t n_items, bool pin) {
    std::atomic<bool> producer_done{false};
    const unsigned n_cpus = lb::os::ThreadAffinity::available_cpu_count();

    const auto t0 = std::chrono::steady_clock::now();
    std::thread producer([&] {
        if (pin) lb::os::ThreadAffinity::pin_current_thread_to_cpu(0);
        for (std::size_t i = 0; i < n_items; ++i) {
            while (!queue.try_push(static_cast<int>(i))) { /* spin */ }
        }
        producer_done.store(true, std::memory_order_release);
    });
    std::thread consumer([&] {
        if (pin) lb::os::ThreadAffinity::pin_current_thread_to_cpu(n_cpus > 1 ? 1 : 0);
        int value;
        std::size_t consumed = 0;
        while (consumed < n_items) {
            if (queue.try_pop(value)) {
                ++consumed;
                continue;
            }
            if (producer_done.load(std::memory_order_acquire) && queue.try_pop(value)) {
                ++consumed; // final drain after the producer finished
            }
        }
    });
    producer.join();
    consumer.join();
    const auto t1 = std::chrono::steady_clock::now();

    const double seconds = std::chrono::duration<double>(t1 - t0).count();
    const double throughput = static_cast<double>(n_items) / seconds;
    std::printf("  %-42s %14.0f msgs/sec  (%zu items, %.4fs)\n", label, throughput, n_items, seconds);
    return throughput;
}

} // namespace

int main(int argc, char** argv) {
    const unsigned n_cpus = lb::os::ThreadAffinity::available_cpu_count();
    std::printf("=== Real producer/consumer throughput (%u logical CPU%s available) ===\n",
                n_cpus, n_cpus == 1 ? "" : "s");
    if (n_cpus < 2) {
        std::printf("NOTE: with only one logical CPU, producer and consumer threads "
                    "time-share a single core rather than run truly concurrently, so "
                    "these numbers reflect scheduler time-slicing overhead rather than "
                    "the cross-core cache-coherency costs this comparison targets. "
                    "Re-run on a multi-core host for the numbers that belong in the "
                    "README's Key Results table.\n");
    }

    constexpr std::size_t kItems = 2'000'000;
    {
        SPSCRingBuffer<int, 4096> ring;
        measure_throughput("SPSCRingBuffer (lock-free)", ring, kItems, n_cpus > 1);
    }
    {
        MutexQueue<int> q(4096);
        measure_throughput("MutexQueue (mutex + condition_variable)", q, kItems, n_cpus > 1);
    }

    std::printf("\n=== False-sharing before/after (cache-line padding on head_/tail_) ===\n");
    constexpr std::size_t kFalseSharingItems = 4'000'000;
    {
        SPSCRingBuffer<int, 4096> padded_ring;
        measure_throughput("SPSCRingBuffer (alignas(64)-padded)", padded_ring, kFalseSharingItems, n_cpus > 1);
    }
    {
        UnpaddedSPSCRingBuffer<int, 4096> unpadded_ring;
        measure_throughput("UnpaddedSPSCRingBuffer (false-sharing prone)", unpadded_ring, kFalseSharingItems, n_cpus > 1);
    }
    std::printf("\n");

    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
    std::printf("=== Google Benchmark: raw uncontended push+pop cost ===\n");
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}
