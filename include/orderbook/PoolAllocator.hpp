#pragma once
#include <cstddef>
#include <new>
#include <cstdint>

// PoolAllocator<T> -- fixed-capacity, intrusive-freelist pool allocator.
//
// Allocates one contiguous arena via a single ::operator new call at
// construction (the only heap allocation this type ever performs across
// its entire lifetime), then hands out and reclaims T-sized blocks via
// an O(1) freelist threaded through the free blocks' own memory -- no
// per-block bookkeeping structure, no syscalls, no heap traffic after
// warmup. This backs OrderBook's L3 order nodes and is compared against
// raw malloc/new in benchmarks/bench_allocator.cpp.
namespace lb::orderbook {

template <typename T>
class PoolAllocator {
public:
    explicit PoolAllocator(std::size_t block_count)
        : block_count_(block_count), free_count_(block_count) {
        static_assert(sizeof(T) >= sizeof(void*),
                      "T must be at least pointer-sized to host the intrusive freelist link");
        arena_ = static_cast<std::byte*>(
            ::operator new(sizeof(T) * block_count, std::align_val_t{alignof(T)}));
        free_list_ = nullptr;
        for (std::size_t i = 0; i < block_count; ++i) {
            void* block = arena_ + i * sizeof(T);
            *reinterpret_cast<void**>(block) = free_list_;
            free_list_ = block;
        }
    }

    ~PoolAllocator() {
        ::operator delete(arena_, std::align_val_t{alignof(T)});
    }

    PoolAllocator(const PoolAllocator&) = delete;
    PoolAllocator& operator=(const PoolAllocator&) = delete;

    // Returns nullptr if the pool is exhausted. Hot-path callers are
    // expected to size block_count generously up front (matching the
    // maximum number of concurrently-resting orders they intend to
    // support) and treat exhaustion as a reportable capacity error, not
    // something to silently paper over with a malloc fallback -- that
    // would quietly reintroduce the exact heap traffic this class exists
    // to remove.
    [[nodiscard]] T* allocate() noexcept {
        if (!free_list_) return nullptr;
        void* block = free_list_;
        free_list_ = *reinterpret_cast<void**>(block);
        --free_count_;
        return reinterpret_cast<T*>(block);
    }

    void deallocate(T* ptr) noexcept {
        if (!ptr) return;
        *reinterpret_cast<void**>(ptr) = free_list_;
        free_list_ = ptr;
        ++free_count_;
    }

    std::size_t capacity() const noexcept { return block_count_; }
    std::size_t free_count() const noexcept { return free_count_; }
    std::size_t in_use() const noexcept { return block_count_ - free_count_; }

    bool owns(const T* ptr) const noexcept {
        const auto* p = reinterpret_cast<const std::byte*>(ptr);
        return p >= arena_ && p < arena_ + block_count_ * sizeof(T);
    }

private:
    std::byte* arena_;
    void* free_list_;
    std::size_t block_count_;
    std::size_t free_count_;
};

} // namespace lb::orderbook
