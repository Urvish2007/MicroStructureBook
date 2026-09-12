#include "os/RealtimeSched.hpp"
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

namespace lb::os {
namespace {
int to_native_policy(SchedPolicy p) noexcept {
    switch (p) {
        case SchedPolicy::Fifo:       return SCHED_FIFO;
        case SchedPolicy::RoundRobin: return SCHED_RR;
        case SchedPolicy::Normal:     return SCHED_OTHER;
    }
    return SCHED_OTHER;
}
} // namespace

bool RealtimeSched::set_scheduler(std::thread& t, SchedPolicy policy, int priority) noexcept {
    sched_param param{};
    param.sched_priority = (policy == SchedPolicy::Normal) ? 0 : priority;
    return pthread_setschedparam(t.native_handle(), to_native_policy(policy), &param) == 0;
}

bool RealtimeSched::set_scheduler_current_thread(SchedPolicy policy, int priority) noexcept {
    sched_param param{};
    param.sched_priority = (policy == SchedPolicy::Normal) ? 0 : priority;
    return sched_setscheduler(0, to_native_policy(policy), &param) == 0;
}

bool RealtimeSched::likely_has_realtime_privilege() noexcept {
    return geteuid() == 0;
}

int RealtimeSched::min_fifo_priority() noexcept { return sched_get_priority_min(SCHED_FIFO); }
int RealtimeSched::max_fifo_priority() noexcept { return sched_get_priority_max(SCHED_FIFO); }

} // namespace lb::os
