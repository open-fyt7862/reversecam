#include "TaskQueue.h"

#include <chrono>

namespace reversecam {

void TaskQueue::setWaker(std::function<void()> waker) {
    std::lock_guard<std::mutex> lock(mu_);
    waker_ = std::move(waker);
}

void TaskQueue::post(Task t) {
    std::function<void()> w;
    {
        std::lock_guard<std::mutex> lock(mu_);
        q_.push_back(std::move(t));
        signalled_ = true;
        w = waker_;
    }
    cv_.notify_one();
    if (w) w();
}

void TaskQueue::nudge() {
    std::function<void()> w;
    {
        std::lock_guard<std::mutex> lock(mu_);
        signalled_ = true;
        w = waker_;
    }
    cv_.notify_one();
    if (w) w();
}

size_t TaskQueue::runPending() {
    std::deque<Task> batch;
    {
        std::lock_guard<std::mutex> lock(mu_);
        batch.swap(q_);
        signalled_ = false;
    }
    for (Task& t : batch) t();
    return batch.size();
}

void TaskQueue::waitFor(int64_t timeoutNs) {
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait_for(lock, std::chrono::nanoseconds(timeoutNs > 0 ? timeoutNs : 0), [this] { return signalled_; });
}

size_t TaskQueue::pending() const {
    std::lock_guard<std::mutex> lock(mu_);
    return q_.size();
}

}  // namespace reversecam
