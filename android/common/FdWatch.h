// Keeps one fd registered with an event loop across re-opens. Registration follows a generation number supplied by
// the fd's owner, not the fd number: closing an fd silently drops it from epoll, and the kernel normally gives the
// replacement the same number, so "same number" does not mean "still registered" (review finding: lost GPIO edges
// after every INIT that re-requested the line).
//
// sync(fd, gen): fd < 0 → unregister; a new generation or a new number → remove the old registration (harmless if
// the kernel already dropped it) and add the fd again. Owner thread only.
#pragma once

#include <cstdint>
#include <functional>

namespace reversecam {

class FdWatch {
  public:
    using Add = std::function<bool(int fd)>;
    using Remove = std::function<void(int fd)>;

    FdWatch(Add add, Remove remove) : add_(std::move(add)), remove_(std::move(remove)) {}

    void sync(int fd, uint64_t generation);

    int watchedFd() const { return fd_; }
    uint64_t watchedGeneration() const { return gen_; }
    uint64_t registrations() const { return registrations_; }

  private:
    Add add_;
    Remove remove_;
    int fd_ = -1;
    uint64_t gen_ = 0;
    uint64_t registrations_ = 0;
};

}  // namespace reversecam
