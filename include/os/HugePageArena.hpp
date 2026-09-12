#pragma once
#include <cstddef>

// HugePageArena -- an mmap()-backed memory arena, optionally using
// MAP_HUGETLB (2MB huge pages on x86_64) instead of regular 4KB pages.
//
// WHY THIS MATTERS: the CPU's TLB caches virtual->physical page-table
// translations; a TLB miss costs a page-table walk (multiple extra
// memory accesses) before the real access can even begin. A 4KB page
// covers 4KB of memory per TLB entry; a 2MB huge page covers 512x more
// memory per entry, so a working set that would blow through the L1
// dTLB's few dozen entries under 4KB paging can fit comfortably under
// 2MB paging -- fewer TLB misses, lower and more consistent access
// latency for a large, randomly-accessed structure like an order-book
// node arena.
//
// Huge pages must be reserved by the kernel ahead of time (root-only:
// `echo N > /proc/sys/vm/nr_hugepages`) and enough contiguous physical
// memory has to actually be available. Both can fail for reasons
// entirely outside this code's control, so HugePageArena fails softly:
// if MAP_HUGETLB mmap() fails, it logs why and transparently falls back
// to a regular mmap() (still malloc-free, just without the TLB benefit)
// so callers never have to special-case "huge pages weren't available
// today".
namespace lb::os {

class HugePageArena {
public:
    explicit HugePageArena(std::size_t size_bytes, bool prefer_huge_pages = true);
    ~HugePageArena();

    HugePageArena(const HugePageArena&) = delete;
    HugePageArena& operator=(const HugePageArena&) = delete;

    void* data() noexcept { return base_; }
    const void* data() const noexcept { return base_; }
    std::size_t size() const noexcept { return size_; }

    // True only if the mapping actually ended up huge-page backed (i.e.
    // MAP_HUGETLB succeeded) -- not merely requested.
    bool is_huge_page_backed() const noexcept { return huge_page_backed_; }

    // Touches every page in the arena once, forcing the kernel to resolve
    // every page fault up front. Used by the page-fault benchmark to
    // compare "cold" (first touch happens inside the timed region) vs
    // "pre-faulted" (touched here, before timing starts) access cost.
    void pre_fault() noexcept;

private:
    void* base_;
    std::size_t size_;
    bool huge_page_backed_;
};

} // namespace lb::os
