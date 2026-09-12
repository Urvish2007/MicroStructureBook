#pragma once
#include <atomic>
#include <cstdint>

// AllocationCounter -- verification-only global heap allocation tracker.
//
// The project's core claim is "zero heap allocations on the hot path after
// warmup". Claiming that in a README is easy; proving it is not. This class
// backs a global operator new/delete override (see AllocationCounter.cpp,
// compiled only when LB_TRACK_ALLOCATIONS is defined) that increments an
// atomic counter on every heap allocation in the *entire process*. Tests and
// benchmarks then wrap the steady-state loop in a ScopedAllocationGuard and
// assert allocations_since_start() == 0.
//
// This is deliberately NOT enabled by default (LB_TRACK_ALLOCATIONS is an
// opt-in CMake option): intercepting every operator new/delete call in the
// process has measurable overhead we don't want silently present in release
// or benchmark builds.
namespace lb::util {

class AllocationCounter {
public:
    static std::atomic<uint64_t>& allocation_count() noexcept;
    static std::atomic<uint64_t>& deallocation_count() noexcept;
    static std::atomic<uint64_t>& bytes_allocated() noexcept;

    static void reset() noexcept;
};

// RAII scope guard: snapshot the allocation counter at construction, query
// the delta at any point afterward (typically at the end of a benchmark
// iteration or test body).
class ScopedAllocationGuard {
public:
    ScopedAllocationGuard() noexcept;
    [[nodiscard]] uint64_t allocations_since_start() const noexcept;

private:
    uint64_t start_count_;
};

} // namespace lb::util
