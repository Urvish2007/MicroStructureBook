#include "util/AllocationCounter.hpp"
#include <cstdlib>
#include <cstdio>
#include <new>

namespace lb::util {
namespace {
std::atomic<uint64_t> g_alloc_count{0};
std::atomic<uint64_t> g_dealloc_count{0};
std::atomic<uint64_t> g_bytes_allocated{0};
} // namespace

std::atomic<uint64_t>& AllocationCounter::allocation_count() noexcept { return g_alloc_count; }
std::atomic<uint64_t>& AllocationCounter::deallocation_count() noexcept { return g_dealloc_count; }
std::atomic<uint64_t>& AllocationCounter::bytes_allocated() noexcept { return g_bytes_allocated; }

void AllocationCounter::reset() noexcept {
    g_alloc_count.store(0, std::memory_order_relaxed);
    g_dealloc_count.store(0, std::memory_order_relaxed);
    g_bytes_allocated.store(0, std::memory_order_relaxed);
}

ScopedAllocationGuard::ScopedAllocationGuard() noexcept
    : start_count_(g_alloc_count.load(std::memory_order_relaxed)) {}

uint64_t ScopedAllocationGuard::allocations_since_start() const noexcept {
    return g_alloc_count.load(std::memory_order_relaxed) - start_count_;
}

} // namespace lb::util

#if defined(LB_TRACK_ALLOCATIONS)
// Global operator new/delete overrides -- process-wide, opt-in only.
// We deliberately avoid throwing on failure (the rest of the codebase is
// exception-free); a heap exhaustion here is fatal enough to abort() on,
// which also keeps this file consistent with the "no exceptions" rule
// followed everywhere else in LatencyBook.
void* operator new(std::size_t size) {
    void* ptr = std::malloc(size == 0 ? 1 : size);
    if (!ptr) {
        std::fprintf(stderr, "LatencyBook: operator new failed (size=%zu)\n", size);
        std::abort();
    }
    lb::util::AllocationCounter::allocation_count().fetch_add(1, std::memory_order_relaxed);
    lb::util::AllocationCounter::bytes_allocated().fetch_add(size, std::memory_order_relaxed);
    return ptr;
}

void operator delete(void* ptr) noexcept {
    lb::util::AllocationCounter::deallocation_count().fetch_add(1, std::memory_order_relaxed);
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
    lb::util::AllocationCounter::deallocation_count().fetch_add(1, std::memory_order_relaxed);
    std::free(ptr);
}
#endif
