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
// FIX: replace EVERY global allocation form, not just plain new/delete.
// The first version left nothrow and aligned new to the default
// implementation, which (a) did not count them and (b) under ASan paired
// the library's nothrow operator new with our free()-based delete ->
// alloc-dealloc-mismatch in every test.
namespace {
void count_alloc(std::size_t size) noexcept {
    lb::util::AllocationCounter::allocation_count().fetch_add(1, std::memory_order_relaxed);
    lb::util::AllocationCounter::bytes_allocated().fetch_add(size, std::memory_order_relaxed);
}
void count_free() noexcept {
    lb::util::AllocationCounter::deallocation_count().fetch_add(1, std::memory_order_relaxed);
}
void* checked_malloc(std::size_t size) noexcept {
    return std::malloc(size == 0 ? 1 : size);
}
void* checked_aligned(std::size_t size, std::size_t align) noexcept {
    if (align < sizeof(void*)) align = sizeof(void*);
    void* p = nullptr;
    if (posix_memalign(&p, align, size == 0 ? 1 : size) != 0) return nullptr;
    return p;
}
[[noreturn]] void oom(std::size_t size) {
    std::fprintf(stderr, "LatencyBook: operator new failed (size=%zu)\n", size);
    std::abort();
}
} // namespace

void* operator new(std::size_t size) {
    void* p = checked_malloc(size);
    if (!p) oom(size);
    count_alloc(size);
    return p;
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    void* p = checked_malloc(size);
    if (p) count_alloc(size);
    return p;
}
void* operator new[](std::size_t size, const std::nothrow_t& t) noexcept { return ::operator new(size, t); }
void* operator new(std::size_t size, std::align_val_t al) {
    void* p = checked_aligned(size, static_cast<std::size_t>(al));
    if (!p) oom(size);
    count_alloc(size);
    return p;
}
void* operator new[](std::size_t size, std::align_val_t al) { return ::operator new(size, al); }
void* operator new(std::size_t size, std::align_val_t al, const std::nothrow_t&) noexcept {
    void* p = checked_aligned(size, static_cast<std::size_t>(al));
    if (p) count_alloc(size);
    return p;
}
void* operator new[](std::size_t size, std::align_val_t al, const std::nothrow_t& t) noexcept {
    return ::operator new(size, al, t);
}

void operator delete(void* p) noexcept { if (p) { count_free(); std::free(p); } }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete(void* p, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { ::operator delete(p); }
#endif
