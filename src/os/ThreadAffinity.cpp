#include "os/ThreadAffinity.hpp"
#include <pthread.h>
#include <sched.h>

namespace lb::os {

bool ThreadAffinity::pin_to_cpu(std::thread& t, unsigned cpu_index) noexcept {
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(cpu_index, &cpuset);
    return pthread_setaffinity_np(t.native_handle(), sizeof(cpu_set_t), &cpuset) == 0;
}

bool ThreadAffinity::pin_current_thread_to_cpu(unsigned cpu_index) noexcept {
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(cpu_index, &cpuset);
    return sched_setaffinity(0, sizeof(cpu_set_t), &cpuset) == 0;
}

unsigned ThreadAffinity::available_cpu_count() noexcept {
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    if (sched_getaffinity(0, sizeof(cpu_set_t), &cpuset) != 0) {
        return 1;
    }
    return static_cast<unsigned>(CPU_COUNT(&cpuset));
}

int ThreadAffinity::current_cpu() noexcept {
    return sched_getcpu();
}

} // namespace lb::os
