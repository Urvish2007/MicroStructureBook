#pragma once
#include <cstddef>
#include <string>
#include "concurrency/SPSCRingBuffer.hpp"
#include "feed/Message.hpp"

// SharedMemoryChannel -- POSIX shared-memory (shm_open + mmap) transport
// carrying a lock-free SPSC ring buffer of feed::OrderMessage between
// two separate OS PROCESSES (a feed-handler process and a strategy
// process). Only compiled in when built with -DUSE_MULTIPROCESS (see
// CMakeLists.txt's LB_USE_MULTIPROCESS option).
//
// This is the multiprocess counterpart to the thread-based pipeline's
// plain SPSCRingBuffer<T,N>, which lives on one process's heap/stack and
// is shared between threads only because threads already share an
// address space. Two independent processes do NOT share an address
// space, so the ring buffer object itself must be placed inside memory
// both sides explicitly map: a named POSIX shared-memory object
// (shm_open -- a name in a kernel-managed namespace, visible under
// /dev/shm on Linux) sized to hold the ring buffer, mapped by both
// processes via mmap(..., MAP_SHARED, ...).
//
// TRADEOFFS vs the thread-based design (see README's OS-concepts table
// for the measured comparison):
//   + Memory isolation: a crash in the feed-handler process cannot
//     corrupt the strategy process's heap/stack -- they are different
//     address spaces. The shared ring-buffer region is the only shared
//     risk surface, far smaller than "everything" in a multithreaded
//     design.
//   + The strategy process could in principle be restarted
//     independently of the feed handler (not implemented in this demo,
//     but the architecture allows it; two threads in one process
//     cannot be restarted independently of each other).
//   - fork() has fixed overhead (duplicating page tables, though the
//     underlying page *data* is copy-on-write and not actually
//     duplicated until written) that pthread_create() does not pay --
//     see benchmarks/bench_context_switch.cpp for a measured
//     comparison against thread startup cost.
//   - Cross-process signaling that needs to *block* (rather than
//     busy-poll, which is what this implementation does) would need an
//     IPC-aware primitive (a named/pshared semaphore, or a
//     pthread_mutex/condvar built with PTHREAD_PROCESS_SHARED placed in
//     the same shared segment) instead of the plain in-process
//     std::mutex/condition_variable MutexQueue.hpp uses.
namespace lb::multiprocess {

class SharedMemoryChannel {
public:
    using RingBuffer = concurrency::SPSCRingBuffer<feed::OrderMessage, 65536>;

    // `create=true`: creates (and, on destruction, unlinks) a new named
    // shared-memory segment and constructs a fresh RingBuffer inside it
    // -- call this from the side that sets up the channel before the
    // other side attaches (typically the parent, before fork()).
    // `create=false`: attaches to an already-created segment of the
    // same name without re-constructing the RingBuffer inside it.
    SharedMemoryChannel(std::string shm_name, bool create);
    ~SharedMemoryChannel();

    SharedMemoryChannel(const SharedMemoryChannel&) = delete;
    SharedMemoryChannel& operator=(const SharedMemoryChannel&) = delete;

    RingBuffer& ring() noexcept { return *ring_; }
    bool is_valid() const noexcept { return ring_ != nullptr; }

private:
    std::string shm_name_;
    bool owns_creation_;
    int fd_ = -1;
    void* mapped_base_ = nullptr;
    std::size_t mapped_size_ = 0;
    RingBuffer* ring_ = nullptr;
};

} // namespace lb::multiprocess
