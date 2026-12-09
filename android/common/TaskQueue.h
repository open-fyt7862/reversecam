// A queue of closures run on one owner thread (the HAL control thread, or reverseview's present thread). Binder
// threads, the capture thread and SurfaceFlinger/PowerManager callbacks never call the single-threaded cores
// directly; they post here. post() never blocks on the owner. The waker (an eventfd write on Android) runs after
// every post and on nudge(); it must only signal.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>

namespace reversecam {

class TaskQueue {
  public:
    using Task = std::function<void()>;

    // Set once, before other threads use the queue.
    void setWaker(std::function<void()> waker);

    void post(Task t);
    // Wake the owner without a task (FramePath's waker: "re-evaluate now").
    void nudge();

    // Owner thread. Runs the tasks that were queued when it was called, in order; tasks they post run on the next
    // call, so a task that re-posts itself cannot starve the timers. Returns the number run.
    size_t runPending();

    // For owners without an event loop (host thread tests): wait until a post/nudge or the timeout.
    void waitFor(int64_t timeoutNs);

    size_t pending() const;

  private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Task> q_;
    bool signalled_ = false;
    std::function<void()> waker_;
};

}  // namespace reversecam
