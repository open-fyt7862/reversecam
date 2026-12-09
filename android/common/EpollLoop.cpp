// Linux-only (Android build). See EpollLoop.h.
#include "EpollLoop.h"

#include <errno.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <climits>
#include <ctime>

namespace reversecam {

EpollLoop::~EpollLoop() {
    if (timerfd_ >= 0) ::close(timerfd_);
    if (wakefd_ >= 0) ::close(wakefd_);
    if (epfd_ >= 0) ::close(epfd_);
}

bool EpollLoop::init() {
    epfd_ = ::epoll_create1(EPOLL_CLOEXEC);
    wakefd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    timerfd_ = ::timerfd_create(CLOCK_BOOTTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    if (epfd_ < 0 || wakefd_ < 0 || timerfd_ < 0) return false;
    const auto drain = [](int fd) {
        uint64_t v;
        while (::read(fd, &v, sizeof(v)) == static_cast<ssize_t>(sizeof(v))) {
        }
    };
    return addFd(wakefd_, EPOLLIN, [this, drain](uint32_t) { drain(wakefd_); }) &&
           addFd(timerfd_, EPOLLIN, [this, drain](uint32_t) { drain(timerfd_); });
}

bool EpollLoop::addFd(int fd, uint32_t events, FdHandler handler) {
    epoll_event ev{};
    ev.events = events;
    ev.data.fd = fd;
    if (::epoll_ctl(epfd_, EPOLL_CTL_ADD, fd, &ev) != 0) {
        // A reused fd number that is somehow still registered: replace its interest set.
        if (errno != EEXIST || ::epoll_ctl(epfd_, EPOLL_CTL_MOD, fd, &ev) != 0) return false;
    }
    handlers_[fd] = std::move(handler);
    return true;
}

void EpollLoop::removeFd(int fd) {
    // ENOENT/EBADF are expected when the fd was already closed (the kernel dropped it from the set).
    ::epoll_ctl(epfd_, EPOLL_CTL_DEL, fd, nullptr);
    handlers_.erase(fd);
}

void EpollLoop::wake() {
    const uint64_t one = 1;
    (void)!::write(wakefd_, &one, sizeof(one));
}

void EpollLoop::armDeadline(int64_t ns) {
    itimerspec its{};
    if (ns != INT64_MAX) {
        if (ns <= 0) ns = 1;  // an absolute 0 would disarm
        its.it_value.tv_sec = static_cast<time_t>(ns / 1'000'000'000);
        its.it_value.tv_nsec = static_cast<long>(ns % 1'000'000'000);
    }
    ::timerfd_settime(timerfd_, TFD_TIMER_ABSTIME, &its, nullptr);
}

void EpollLoop::run(const std::function<void()>& iteration) {
    iteration();
    epoll_event evs[8];
    while (!stop_) {
        const int n = ::epoll_wait(epfd_, evs, 8, -1);
        if (n < 0) {
            if (errno == EINTR) continue;
            return;
        }
        for (int i = 0; i < n; ++i) {
            const auto it = handlers_.find(evs[i].data.fd);
            if (it != handlers_.end()) {
                FdHandler h = it->second;  // a handler may remove itself
                h(evs[i].events);
            }
        }
        iteration();
    }
}

void EpollLoop::stop() {
    stop_ = true;
    wake();
}

}  // namespace reversecam
