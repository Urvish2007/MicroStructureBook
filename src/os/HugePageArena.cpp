#include "os/HugePageArena.hpp"
#include <sys/mman.h>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <cstdlib>

#ifndef MAP_HUGETLB
#define MAP_HUGETLB 0x40000 // Linux value, defined defensively for older headers
#endif

namespace lb::os {
namespace {
constexpr std::size_t kHugePageSize = 2ull * 1024 * 1024; // 2MB: the common x86_64 huge page size
constexpr std::size_t kRegularPageSize = 4096;

[[maybe_unused]] std::size_t round_up(std::size_t value, std::size_t multiple) noexcept {
    return ((value + multiple - 1) / multiple) * multiple;
}
} // namespace

HugePageArena::HugePageArena(std::size_t size_bytes, bool prefer_huge_pages)
    : base_(nullptr), size_(size_bytes), huge_page_backed_(false) {
#if defined(LB_HUGEPAGES_ENABLED)
    if (prefer_huge_pages) {
        const std::size_t huge_size = round_up(size_bytes, kHugePageSize);
        void* p = mmap(nullptr, huge_size, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
        if (p != MAP_FAILED) {
            base_ = p;
            size_ = huge_size;
            huge_page_backed_ = true;
            return;
        }
        std::fprintf(stderr,
            "HugePageArena: MAP_HUGETLB mmap failed (%s) -- are huge pages "
            "reserved? (echo N > /proc/sys/vm/nr_hugepages, needs root). "
            "Falling back to regular pages.\n", std::strerror(errno));
    }
#else
    (void)prefer_huge_pages;
#endif
    void* p = mmap(nullptr, size_bytes, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        std::fprintf(stderr, "HugePageArena: regular mmap failed (%s)\n", std::strerror(errno));
        std::abort();
    }
    base_ = p;
    size_ = size_bytes;
    huge_page_backed_ = false;
}

HugePageArena::~HugePageArena() {
    if (base_) {
        munmap(base_, size_);
    }
}

void HugePageArena::pre_fault() noexcept {
    auto* bytes = static_cast<volatile unsigned char*>(base_);
    const std::size_t stride = huge_page_backed_ ? kHugePageSize : kRegularPageSize;
    for (std::size_t offset = 0; offset < size_; offset += stride) {
        bytes[offset] = 0;
    }
}

} // namespace lb::os
