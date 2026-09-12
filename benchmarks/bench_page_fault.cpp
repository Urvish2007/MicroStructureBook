// Compares the cost of touching a freshly-mapped memory arena for the
// first time (which the kernel must resolve via a page fault per page,
// on demand) against touching the same size of memory AFTER it has
// already been pre-faulted (HugePageArena::pre_fault(), called outside
// the timed region) -- and does the same comparison for regular 4KB
// pages vs 2MB huge pages, to surface the TLB-miss-reduction benefit
// huge pages provide independently of the page-fault-count benefit.
#include <benchmark/benchmark.h>
#include <cstdio>
#include "os/HugePageArena.hpp"

using lb::os::HugePageArena;

namespace {
constexpr std::size_t kArenaSize = 16ull * 1024 * 1024; // 16MB
constexpr std::size_t kStride = 4096; // touch once per regular page
} // namespace

static void BM_PageFault_ColdFirstTouch(benchmark::State& state, bool huge) {
    for (auto _ : state) {
        state.PauseTiming();
        HugePageArena arena(kArenaSize, huge);
        state.ResumeTiming();

        // First touch happens HERE, inside the timed region: the kernel
        // resolves one page fault per (regular or huge) page as we go.
        auto* bytes = static_cast<volatile unsigned char*>(arena.data());
        for (std::size_t off = 0; off < arena.size(); off += kStride) {
            bytes[off] = 1;
        }
        benchmark::ClobberMemory();
    }
    state.counters["huge_page_backed"] = huge ? 1.0 : 0.0;
}
BENCHMARK_CAPTURE(BM_PageFault_ColdFirstTouch, RegularPages, false);
BENCHMARK_CAPTURE(BM_PageFault_ColdFirstTouch, HugePages, true);

static void BM_PageFault_PreFaulted(benchmark::State& state, bool huge) {
    for (auto _ : state) {
        state.PauseTiming();
        HugePageArena arena(kArenaSize, huge);
        arena.pre_fault(); // resolve every page fault BEFORE timing starts
        state.ResumeTiming();

        auto* bytes = static_cast<volatile unsigned char*>(arena.data());
        for (std::size_t off = 0; off < arena.size(); off += kStride) {
            bytes[off] = 1; // already resident: no page faults, TLB behavior only
        }
        benchmark::ClobberMemory();
    }
    state.counters["huge_page_backed"] = huge ? 1.0 : 0.0;
}
BENCHMARK_CAPTURE(BM_PageFault_PreFaulted, RegularPages, false);
BENCHMARK_CAPTURE(BM_PageFault_PreFaulted, HugePages, true);

int main(int argc, char** argv) {
    {
        // Report once, up front, whether huge pages actually backed the
        // mapping on this host -- if not (no hugepages reserved / no
        // permission), the "HugePages" benchmark variants above are
        // silently running on the regular-page fallback path, and the
        // numbers should be read as "RegularPages, twice" rather than a
        // real regular-vs-huge comparison.
        HugePageArena probe(2ull * 1024 * 1024, true);
        std::printf("Huge-page availability probe: %s\n\n",
                    probe.is_huge_page_backed()
                        ? "huge pages ARE backing mappings on this host"
                        : "huge pages NOT available on this host (falling back to regular "
                          "pages -- reserve some via 'echo N > /proc/sys/vm/nr_hugepages' as "
                          "root to get a real comparison)");
    }
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}
