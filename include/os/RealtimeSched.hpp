#pragma once
#include <thread>

// RealtimeSched -- wrappers around sched_setscheduler()/pthread_setschedparam().
//
// SCHED_FIFO/SCHED_RR are Linux's real-time scheduling classes: a
// real-time thread preempts any normal (SCHED_OTHER/CFS) thread
// immediately and is never subject to CFS's fairness/timeslice
// accounting -- removing one source of scheduling-induced latency
// jitter for the strategy thread. Setting a real-time policy requires
// CAP_SYS_NICE (root, or an explicit capability grant); set_scheduler()
// reports failure rather than crashing when the privilege is missing,
// so the pipeline degrades to normal scheduling instead of aborting.
namespace lb::os {

enum class SchedPolicy {
    Normal,     // SCHED_OTHER: default CFS time-sharing
    Fifo,       // SCHED_FIFO: fixed priority, runs to completion/block/yield
    RoundRobin, // SCHED_RR:   fixed priority with a time quantum
};

class RealtimeSched {
public:
    // `priority` is scheduler-defined; for SCHED_FIFO/SCHED_RR on Linux
    // this is typically [1, 99] (higher = more urgent). Ignored for
    // SchedPolicy::Normal.
    static bool set_scheduler(std::thread& t, SchedPolicy policy, int priority) noexcept;
    static bool set_scheduler_current_thread(SchedPolicy policy, int priority) noexcept;

    // Cheap heuristic ("are we root?") for whether CAP_SYS_NICE is
    // plausibly available, used to decide whether to attempt real-time
    // scheduling and to annotate benchmark output honestly rather than
    // silently reporting numbers gathered at normal priority.
    static bool likely_has_realtime_privilege() noexcept;

    static int min_fifo_priority() noexcept;
    static int max_fifo_priority() noexcept;
};

} // namespace lb::os
