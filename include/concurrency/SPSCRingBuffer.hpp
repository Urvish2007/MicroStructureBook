#pragma once
#include <atomic>
#include <cstddef>
#include <new>
#include <type_traits>

// SPSCRingBuffer -- lock-free single-producer/single-consumer ring buffer.
//
// This is the "after" half of the concurrency comparison in this project;
// MutexQueue.hpp is the "before" baseline. See benchmarks/bench_ring_buffer.cpp
// for the measured throughput/latency delta between the two, and for a
// dedicated false-sharing before/after comparison using
// UnpaddedSPSCRingBuffer below.
namespace lb::concurrency {

// We deliberately do NOT use std::hardware_destructive_interference_size
// here: GCC warns (-Winterference-size) that its value can change between
// compiler versions/tuning flags, which would make this padding silently
// inconsistent between a benchmark binary and a differently-compiled
// caller. 64 bytes is the correct L1 cache line size for every
// mainstream x86_64 and ARM64 CPU this project targets, so we pin it
// explicitly instead of relying on a value that could drift.
inline constexpr std::size_t kCacheLineSize = 64;

// Capacity must be a power of two so index wraparound is a bitmask
// (`& kMask`) instead of a modulo/division on the hot path.
//
// False-sharing note: head_ is written only by the consumer (read by the
// producer to check "is it full"), and tail_ is written only by the
// producer (read by the consumer to check "is it empty"). Without the
// alignas(kCacheLineSize) padding below, these two independently-hot
// variables would typically land in the same 64-byte cache line, so
// every push AND every pop would invalidate the *other* thread's cached
// copy of that line via MESI coherency traffic -- a "false sharing"
// stall despite the two threads never touching the same logical field.
template <typename T, std::size_t Capacity>
class SPSCRingBuffer {
    static_assert(Capacity > 0 && (Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of two");
    static_assert(std::is_trivially_copyable_v<T>,
                  "SPSCRingBuffer targets POD/trivially-copyable hot-path "
                  "message types (no per-element ctor/dtor work in push/pop)");

public:
    SPSCRingBuffer() noexcept : head_(0), tail_(0) {}

    SPSCRingBuffer(const SPSCRingBuffer&) = delete;
    SPSCRingBuffer& operator=(const SPSCRingBuffer&) = delete;

    // Producer-only, never blocks. Returns false if full.
    [[nodiscard]] bool try_push(const T& item) noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        const std::size_t next_tail = (tail + 1) & kMask;
        if (next_tail == head_.load(std::memory_order_acquire)) {
            return false; // full
        }
        buffer_[tail] = item;
        tail_.store(next_tail, std::memory_order_release);
        return true;
    }

    // Consumer-only, never blocks. Returns false if empty.
    [[nodiscard]] bool try_pop(T& out) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head == tail_.load(std::memory_order_acquire)) {
            return false; // empty
        }
        out = buffer_[head];
        head_.store((head + 1) & kMask, std::memory_order_release);
        return true;
    }

    // Racy w.r.t. the other thread -- for monitoring/metrics only, never
    // used for control flow.
    [[nodiscard]] std::size_t size_approx() const noexcept {
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        const std::size_t head = head_.load(std::memory_order_acquire);
        return (tail - head) & kMask;
    }

    static constexpr std::size_t capacity() noexcept { return Capacity; }

private:
    static constexpr std::size_t kMask = Capacity - 1;

    T buffer_[Capacity];

    alignas(kCacheLineSize) std::atomic<std::size_t> head_; // consumer-owned
    alignas(kCacheLineSize) std::atomic<std::size_t> tail_; // producer-owned
};

// Intentionally false-sharing-prone twin of SPSCRingBuffer, used ONLY by
// benchmarks/bench_ring_buffer.cpp to quantify the cost the alignas()
// padding above eliminates. Never use this in real pipeline code.
template <typename T, std::size_t Capacity>
class UnpaddedSPSCRingBuffer {
    static_assert(Capacity > 0 && (Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of two");

public:
    UnpaddedSPSCRingBuffer() noexcept : head_(0), tail_(0) {}

    [[nodiscard]] bool try_push(const T& item) noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        const std::size_t next_tail = (tail + 1) & kMask;
        if (next_tail == head_.load(std::memory_order_acquire)) return false;
        buffer_[tail] = item;
        tail_.store(next_tail, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool try_pop(T& out) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head == tail_.load(std::memory_order_acquire)) return false;
        out = buffer_[head];
        head_.store((head + 1) & kMask, std::memory_order_release);
        return true;
    }

private:
    static constexpr std::size_t kMask = Capacity - 1;
    T buffer_[Capacity];
    // Deliberately NOT padded: these two atomics (16 bytes) sit next to
    // each other and will typically share a 64-byte cache line.
    std::atomic<std::size_t> head_;
    std::atomic<std::size_t> tail_;
};

} // namespace lb::concurrency
