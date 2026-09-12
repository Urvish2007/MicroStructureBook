// A ping-pong benchmark: two threads hand a token back and forth via a
// pair of POSIX semaphores. Because sem_wait() actually blocks (parks
// the thread in the kernel) rather than busy-spinning, each round trip
// involves at least two real context switches -- this measures the
// scheduler's wake-up path, not just cache-line ping-pong between
// spinning threads.
//
// Three configurations are compared:
//   1. Unpinned, normal (SCHED_OTHER) scheduling       -- the baseline.
//   2. Pinned to two distinct cores, normal scheduling -- isolates the
//      effect of core pinning / eliminates migration jitter.
//   3. Pinned + SCHED_FIFO on both threads             -- adds real-time
//      scheduling on top, which should tighten tail latency further by
//      removing CFS timeslice/fairness accounting from the picture.
#include <cstdio>
#include <thread>
#include <atomic>
#include <semaphore.h>
#include "os/ThreadAffinity.hpp"
#include "os/RealtimeSched.hpp"
#include "latency/TscClock.hpp"
#include "latency/LatencyRecorder.hpp"

using lb::latency::LatencyHistogram;
using lb::latency::TscClock;

namespace {

struct PingPongConfig {
    bool pin_threads;
    bool use_realtime_scheduling;
    const char* label;
};

void run_ping_pong(int iterations, const PingPongConfig& cfg, LatencyHistogram& hist) {
    sem_t sem_ping, sem_pong;
    sem_init(&sem_ping, 0, 0);
    sem_init(&sem_pong, 0, 0);

    const unsigned n_cpus = lb::os::ThreadAffinity::available_cpu_count();

    std::thread responder([&] {
        if (cfg.pin_threads) lb::os::ThreadAffinity::pin_current_thread_to_cpu(n_cpus > 1 ? 1 : 0);
        if (cfg.use_realtime_scheduling) lb::os::RealtimeSched::set_scheduler_current_thread(lb::os::SchedPolicy::Fifo, 40);
        for (int i = 0; i < iterations; ++i) {
            sem_wait(&sem_ping);
            sem_post(&sem_pong);
        }
    });

    if (cfg.pin_threads) lb::os::ThreadAffinity::pin_current_thread_to_cpu(0);
    if (cfg.use_realtime_scheduling) lb::os::RealtimeSched::set_scheduler_current_thread(lb::os::SchedPolicy::Fifo, 40);

    for (int i = 0; i < iterations; ++i) {
        const uint64_t start = TscClock::read_raw();
        sem_post(&sem_ping);
        sem_wait(&sem_pong);
        const uint64_t end = TscClock::read_raw();
        hist.record(TscClock::elapsed_ns(start, end));
    }

    responder.join();
    // Restore this (the main) thread to normal scheduling so it doesn't
    // stay real-time-prioritized for the rest of the process.
    if (cfg.use_realtime_scheduling) lb::os::RealtimeSched::set_scheduler_current_thread(lb::os::SchedPolicy::Normal, 0);

    sem_destroy(&sem_ping);
    sem_destroy(&sem_pong);
}

void print_summary(const char* label, const LatencyHistogram& hist) {
    const auto s = hist.summarize();
    std::printf("  %-38s n=%-8llu p50=%-8.0fns p90=%-8.0fns p99=%-8.0fns max=%llu ns\n",
                label, static_cast<unsigned long long>(s.count), s.p50, s.p90, s.p99,
                static_cast<unsigned long long>(s.max_ns));
}

} // namespace

int main() {
    TscClock::calibrate();

    const unsigned n_cpus = lb::os::ThreadAffinity::available_cpu_count();
    const bool has_rt = lb::os::RealtimeSched::likely_has_realtime_privilege();

    std::printf("=== Context-switch / scheduling-wakeup ping-pong benchmark ===\n");
    std::printf("Logical CPUs: %u | Real-time scheduling privilege: %s\n\n",
                n_cpus, has_rt ? "yes" : "no (SCHED_FIFO configs will silently fall back to SCHED_OTHER)");
    if (n_cpus < 2) {
        std::printf("NOTE: with a single logical CPU, \"pinned\" places both threads on the\n"
                    "same core (there is no second core to pin to), so the pinned-vs-unpinned\n"
                    "comparison below will show little or no difference here. Re-run on a\n"
                    "multi-core host for the numbers that belong in the README.\n\n");
    }

    constexpr int kIterations = 20000;

    LatencyHistogram unpinned;
    run_ping_pong(kIterations, {false, false, "unpinned"}, unpinned);
    print_summary("Unpinned, SCHED_OTHER", unpinned);

    LatencyHistogram pinned;
    run_ping_pong(kIterations, {true, false, "pinned"}, pinned);
    print_summary("Pinned to 2 cores, SCHED_OTHER", pinned);

    LatencyHistogram pinned_rt;
    run_ping_pong(kIterations, {true, true, "pinned_rt"}, pinned_rt);
    print_summary("Pinned to 2 cores, SCHED_FIFO", pinned_rt);

    std::printf("\nEach round trip is (at least) two context switches (both threads block on\n"
                "a semaphore and are woken by the other); the per-round-trip time above is\n"
                "not itself \"one context switch\" but is directly proportional to it and\n"
                "comparable across the three configurations.\n");
    return 0;
}
