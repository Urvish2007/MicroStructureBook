#include "multiprocess/SharedMemoryIpc.hpp"
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <cstdlib>
#include <new>

namespace lb::multiprocess {

SharedMemoryChannel::SharedMemoryChannel(std::string shm_name, bool create)
    : shm_name_(std::move(shm_name)), owns_creation_(create) {
    mapped_size_ = sizeof(RingBuffer);

    const int open_flags = create ? (O_CREAT | O_RDWR | O_EXCL) : O_RDWR;
    fd_ = shm_open(shm_name_.c_str(), open_flags, 0600);
    if (fd_ < 0 && create && errno == EEXIST) {
        // A stale segment from a previous crashed run -- unlink and retry once.
        shm_unlink(shm_name_.c_str());
        fd_ = shm_open(shm_name_.c_str(), open_flags, 0600);
    }
    if (fd_ < 0) {
        std::fprintf(stderr, "SharedMemoryChannel: shm_open('%s') failed: %s\n",
                     shm_name_.c_str(), std::strerror(errno));
        return;
    }

    if (create) {
        if (ftruncate(fd_, static_cast<off_t>(mapped_size_)) != 0) {
            std::fprintf(stderr, "SharedMemoryChannel: ftruncate failed: %s\n", std::strerror(errno));
            close(fd_);
            fd_ = -1;
            return;
        }
    }

    mapped_base_ = mmap(nullptr, mapped_size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (mapped_base_ == MAP_FAILED) {
        std::fprintf(stderr, "SharedMemoryChannel: mmap failed: %s\n", std::strerror(errno));
        mapped_base_ = nullptr;
        return;
    }

    if (create) {
        // Placement-new the ring buffer directly into shared memory; the
        // attaching side (create=false) must NOT do this, since it would
        // reset a buffer another process may already be reading/writing.
        ring_ = new (mapped_base_) RingBuffer();
    } else {
        ring_ = reinterpret_cast<RingBuffer*>(mapped_base_);
    }
}

SharedMemoryChannel::~SharedMemoryChannel() {
    if (mapped_base_) {
        munmap(mapped_base_, mapped_size_);
    }
    if (fd_ >= 0) {
        close(fd_);
    }
    if (owns_creation_) {
        shm_unlink(shm_name_.c_str());
    }
}

} // namespace lb::multiprocess
