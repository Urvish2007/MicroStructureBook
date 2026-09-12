#pragma once
#include <mutex>
#include <condition_variable>
#include <deque>
#include <cstddef>

// MutexQueue -- the "before" baseline for the concurrency comparison.
//
// This is the textbook mutex + two-condition-variable bounded queue most
// codebases reach for first. It is correct, simple, and (relative to
// SPSCRingBuffer) slow on this project's hot path for two independent
// reasons that the README's OS-concepts table calls out separately:
//   1. Lock acquisition itself: even uncontended, std::mutex lock/unlock
//      is a pair of atomic RMW operations plus (on contention) a futex()
//      syscall that puts the waiting thread to sleep and wakes it via
//      the kernel scheduler -- real context-switch cost, not just a
//      few spun cycles.
//   2. std::deque's node-based storage allocates/deallocates on the heap
//      as it grows and shrinks, which SPSCRingBuffer's fixed backing
//      array never does after construction.
// Header-only (templated) by design, matching SPSCRingBuffer.
namespace lb::concurrency {

template <typename T>
class MutexQueue {
public:
    explicit MutexQueue(std::size_t capacity) : capacity_(capacity) {}

    // Blocks the caller (via condition_variable::wait, i.e. the OS
    // scheduler descheduled this thread) while full.
    void push(const T& item) {
        std::unique_lock<std::mutex> lock(mutex_);
        not_full_.wait(lock, [this] { return queue_.size() < capacity_; });
        queue_.push_back(item);
        lock.unlock();
        not_empty_.notify_one();
    }

    // Blocks while empty.
    T pop() {
        std::unique_lock<std::mutex> lock(mutex_);
        not_empty_.wait(lock, [this] { return !queue_.empty(); });
        T item = queue_.front();
        queue_.pop_front();
        lock.unlock();
        not_full_.notify_one();
        return item;
    }

    // Non-blocking variants -- used by the throughput benchmark so we
    // measure raw push/pop cost without conflating it with blocking time.
    bool try_push(const T& item) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.size() >= capacity_) return false;
        queue_.push_back(item);
        not_empty_.notify_one();
        return true;
    }

    bool try_pop(T& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) return false;
        out = queue_.front();
        queue_.pop_front();
        not_full_.notify_one();
        return true;
    }

    std::size_t size_approx() {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }

private:
    std::size_t capacity_;
    std::mutex mutex_;
    std::condition_variable not_full_;
    std::condition_variable not_empty_;
    std::deque<T> queue_;
};

} // namespace lb::concurrency
