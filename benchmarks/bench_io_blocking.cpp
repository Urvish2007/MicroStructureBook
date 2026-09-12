// Compares blocking I/O -- read() on a pipe, which parks the calling
// thread in the kernel until data arrives, resumed via the same
// interrupt/scheduler wakeup path bench_context_switch.cpp measures
// directly via semaphores -- against a busy-poll loop reading from a
// lock-free SPSC ring buffer, for a simple one-message-at-a-time
// producer/consumer pipeline.
//
// This is the literal "blocking read() vs busy-poll" comparison: the
// mutex-vs-lock-free comparison in bench_ring_buffer.cpp is about queue
// *mechanism* (locking vs lock-free), while this one is about the I/O
// *wait strategy* (block-and-be-woken vs spin-and-check) -- the same
// tradeoff this project's own feed-handler-to-strategy pipeline makes
// in src/main.cpp by choosing to busy-poll the ring buffer rather than
// block on it.
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <thread>
#include <unistd.h>
#include "concurrency/SPSCRingBuffer.hpp"
#include "latency/TscClock.hpp"
#include "latency/LatencyRecorder.hpp"

using lb::latency::LatencyHistogram;
using lb::latency::TscClock;

namespace {

void run_blocking_pipe(int iterations, LatencyHistogram& hist) {
    int fds[2];
    if (pipe(fds) != 0) {
        std::fprintf(stderr, "pipe() failed: %s\n", std::strerror(errno));
        return;
    }

    std::thread writer([&] {
        for (int i = 0; i < iterations; ++i) {
            const char byte = 1;
            [[maybe_unused]] const ssize_t n = write(fds[1], &byte, 1);
        }
    });

    for (int i = 0; i < iterations; ++i) {
        char byte;
        const uint64_t start = TscClock::read_raw();
        [[maybe_unused]] const ssize_t n = read(fds[0], &byte, 1); // blocks until a byte arrives
        const uint64_t end = TscClock::read_raw();
        hist.record(TscClock::elapsed_ns(start, end));
    }

    writer.join();
    close(fds[0]);
    close(fds[1]);
}

void run_busy_poll_ring(int iterations, LatencyHistogram& hist) {
    lb::concurrency::SPSCRingBuffer<char, 4096> ring;

    std::thread writer([&] {
        for (int i = 0; i < iterations; ++i) {
            while (!ring.try_push(1)) { /* spin */ }
        }
    });

    for (int i = 0; i < iterations; ++i) {
        char byte;
        const uint64_t start = TscClock::read_raw();
        while (!ring.try_pop(byte)) { /* busy-poll */ }
        const uint64_t end = TscClock::read_raw();
        hist.record(TscClock::elapsed_ns(start, end));
    }

    writer.join();
}

void print_summary(const char* label, const LatencyHistogram& hist) {
    const auto s = hist.summarize();
    std::printf("  %-32s n=%-8llu p50=%-8.0fns p90=%-8.0fns p99=%-8.0fns max=%llu ns\n",
                label, static_cast<unsigned long long>(s.count), s.p50, s.p90, s.p99,
                static_cast<unsigned long long>(s.max_ns));
}

} // namespace

int main() {
    TscClock::calibrate();
    constexpr int kIterations = 20000;

    std::printf("=== Blocking read() vs busy-poll lock-free queue ===\n\n");

    LatencyHistogram blocking_hist;
    run_blocking_pipe(kIterations, blocking_hist);
    print_summary("Blocking read() on a pipe", blocking_hist);

    LatencyHistogram poll_hist;
    run_busy_poll_ring(kIterations, poll_hist);
    print_summary("Busy-poll SPSCRingBuffer", poll_hist);

    std::printf(
        "\nBlocking read() pays the kernel wakeup path on every message: write()\n"
        "marks the descheduled reader thread runnable, then the scheduler still has to\n"
        "actually run it. Busy-polling skips that latency entirely by keeping a full CPU\n"
        "core spinning -- trading CPU occupancy for lower, more consistent per-message\n"
        "latency, exactly the tradeoff this project's feed->strategy pipeline makes.\n");
    return 0;
}
