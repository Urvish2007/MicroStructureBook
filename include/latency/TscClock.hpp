#pragma once
#include <cstdint>
#include <chrono>
#if defined(__x86_64__) || defined(_M_X64)
#include <x86intrin.h>
#include <cpuid.h>
#endif

// TscClock -- nanosecond-resolution timestamping via the CPU's timestamp
// counter (TSC), calibrated against wall-clock time.
//
// WHY TSC INSTEAD OF clock_gettime()/std::chrono ON THE HOT PATH:
//   clock_gettime(CLOCK_MONOTONIC) on Linux is a vDSO call: cheap (~20ns)
//   compared to a real syscall, but still involves a function call, a
//   vDSO indirection, and (on some kernels/configs) a check of the
//   clocksource in use. RDTSC[P] is 1-2 instructions the CPU can often
//   pipeline, typically 7-30 cycles (~2-10ns) depending on microarch.
//   On every modern x86_64 CPU (constant_tsc + nonstop_tsc feature bits,
//   universal since ~Nehalem/2008) the TSC increments at a fixed rate
//   regardless of CPU frequency scaling (SpeedStep/Turbo) or C-states,
//   so it is safe to use as a monotonic, comparable-across-cores clock
//   source on a single machine -- which is exactly what a tick-to-trade
//   latency pipeline needs.
//
// RDTSC is a non-serializing instruction: the out-of-order CPU can
// execute it before earlier instructions have retired, which would
// make a naive "start = rdtsc(); do_work(); end = rdtsc();" measurement
// occasionally include or exclude a few cycles of surrounding work.
// RDTSCP is a *partially* serializing variant (it waits for all prior
// instructions to retire before reading the counter, though later
// instructions can still be reordered ahead of it) and is the standard
// choice for "start" timestamps in latency-sensitive code; a LFENCE
// before a plain RDTSC is the equivalent construction for "end"
// timestamps. We use RDTSCP throughout for simplicity -- correct and a
// few cycles more expensive than the LFENCE+RDTSC pattern, which is an
// acceptable tradeoff for an educational/portfolio project (documented
// here rather than silently glossed over).
namespace lb::latency {

class TscClock {
public:
    // Raw TSC read via RDTSCP. ~7-30 cycles depending on microarchitecture.
    static inline uint64_t read_raw() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
        unsigned int aux;
        const uint64_t t = __rdtscp(&aux);
        // FIX: RDTSCP waits for EARLIER instructions, but LATER ones can
        // start before it reads the counter; LFENCE stops that, so the
        // measured interval cannot leak work out of (or into) the window.
        _mm_lfence();
        return t;
#else
        // Non-x86 fallback (e.g. developing on Apple Silicon): correctness
        // over performance. steady_clock is not a TSC, so latency numbers
        // measured on such a host are not comparable to x86 TSC numbers --
        // this path exists so the project still builds and runs, not to
        // produce publishable benchmark results.
        return static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#endif
    }

    // Runs a short calibration loop (default 200ms) that samples RDTSC
    // against CLOCK_MONOTONIC via std::chrono::steady_clock and fits a
    // cycles-per-nanosecond ratio via least-squares over many samples
    // (more robust to scheduling jitter than a single two-point measurement).
    // Must be called once, near process startup, before to_nanoseconds() is
    // used for any cross-run-comparable reporting. Not on the hot path.
    static void calibrate(unsigned calibration_ms = 200);

    // True if the CPU reports an invariant TSC (constant rate across
    // P-/C-states, CPUID 0x80000007 EDX bit 8). Without it, cycle counts
    // do not map to wall time reliably and latency numbers are suspect.
    static bool has_invariant_tsc() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
        unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
        if (!__get_cpuid(0x80000007u, &eax, &ebx, &ecx, &edx)) return false;
        return (edx & (1u << 8)) != 0;
#else
        return true; // steady_clock fallback is already wall time
#endif
    }

    static inline double cycles_per_ns() noexcept { return cycles_per_ns_; }
    static inline bool is_calibrated() noexcept { return calibrated_; }

    static inline uint64_t to_nanoseconds(uint64_t cycles) noexcept {
        return static_cast<uint64_t>(static_cast<double>(cycles) / cycles_per_ns_);
    }

    // Convenience: nanoseconds elapsed between two raw TSC reads.
    static inline uint64_t elapsed_ns(uint64_t start_cycles, uint64_t end_cycles) noexcept {
        return to_nanoseconds(end_cycles - start_cycles);
    }

private:
    static inline double cycles_per_ns_ = 1.0;
    static inline bool calibrated_ = false;
};

} // namespace lb::latency
