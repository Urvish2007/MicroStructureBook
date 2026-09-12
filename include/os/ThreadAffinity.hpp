#pragma once
#include <thread>

// ThreadAffinity -- wrappers around sched_setaffinity()/pthread_setaffinity_np().
//
// Pinning a latency-sensitive thread to a single logical CPU prevents the
// scheduler from migrating it mid-run. Migration has two costs: the direct
// cost of loading a new core's scheduling state, and the indirect (usually
// larger) cost of a cold cache -- the thread's working set has to be
// re-fetched from a shared cache level or DRAM on the new core instead of
// being warm in that core's L1/L2. benchmarks/bench_context_switch.cpp
// quantifies both via a pinned vs unpinned ping-pong benchmark.
namespace lb::os {

class ThreadAffinity {
public:
    // Pins `t` to a single logical CPU. Returns false (leaving affinity
    // unchanged) on failure -- e.g. insufficient permission or an
    // out-of-range CPU index. Never throws.
    static bool pin_to_cpu(std::thread& t, unsigned cpu_index) noexcept;

    // Pins the calling thread itself.
    static bool pin_current_thread_to_cpu(unsigned cpu_index) noexcept;

    // Logical CPUs available to this process (respects cgroup/container
    // CPU quotas, unlike std::thread::hardware_concurrency() on some
    // platforms).
    static unsigned available_cpu_count() noexcept;

    // The CPU the calling thread is running on right now (sched_getcpu()).
    // Used by the jitter benchmark to detect mid-run migration when NOT
    // pinned.
    static int current_cpu() noexcept;
};

} // namespace lb::os
