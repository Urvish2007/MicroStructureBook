#pragma once
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#include <immintrin.h>
#endif

namespace lb::concurrency {

// Spin-wait hint for busy-poll loops. On x86 PAUSE stops the loop from
// flooding the pipeline with speculative loads (and saves power / gives
// the sibling hyper-thread its execution resources); on ARM YIELD does
// the same job. The original busy-poll loops spun with no hint at all.
inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
    _mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
    asm volatile("yield" ::: "memory");
#endif
}

} // namespace lb::concurrency
