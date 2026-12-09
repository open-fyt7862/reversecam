// Linux-only owner-thread loop: epoll over an eventfd (TaskQueue waker), a CLOCK_BOOTTIME timerfd armed at the
// core's next deadline (reverse-service §4.4: all timers are timerfd on CLOCK_BOOTTIME) and extra fds (the GPIO
// line, the TP2850 `signal` POLLPRI fd). Not built on the host.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>

namespace reversecam {

class EpollLoop {
  public:
    using FdHandler = std::function<void(uint32_t events)>;

    EpollLoop() = default;
    ~EpollLoop();
    EpollLoop(const EpollLoop&) = delete;
    EpollLoop& operator=(const EpollLoop&) = delete;

    bool init();
    bool addFd(int fd, uint32_t events, FdHandler handler);
    void removeFd(int fd);

    // Thread-safe: makes the loop run its iteration hook now.
    void wake();
    // Owner thread: absolute CLOCK_BOOTTIME deadline; INT64_MAX disarms.
    void armDeadline(int64_t boottimeNs);

    // Runs until stop(): waits for any fd, the wake eventfd or the timer, dispatches fd handlers, then calls
    // `iteration` (drain the task queue, run the core's timer step, re-arm). `iteration` also runs once at entry.
    void run(const std::function<void()>& iteration);
    void stop();

  private:
    int epfd_ = -1;
    int wakefd_ = -1;
    int timerfd_ = -1;
    std::atomic<bool> stop_{false};
    std::map<int, FdHandler> handlers_;
};

}  // namespace reversecam
