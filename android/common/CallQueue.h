// A bounded, non-blocking outbox of calls run on a dedicated worker thread. reverseview makes every outgoing
// IReverseCamera call (registration, doneWithFrame, reportPresented; none are oneway) through one, so a stopped or
// hung HAL blocks only this worker, never the present thread that runs the V1-V5 watchdog (review finding 2).
//
// tryPost() takes a short mutex, never waits on the worker, and returns false when the queue is full or stopped;
// the caller decides what a dropped call means. The worker never holds the mutex while a call runs.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace reversecam {

class CallQueue {
  public:
    using Call = std::function<void()>;
    static constexpr size_t kDefaultCapacity = 32;

    explicit CallQueue(size_t capacity = kDefaultCapacity) : capacity_(capacity) {}
    ~CallQueue();
    CallQueue(const CallQueue&) = delete;
    CallQueue& operator=(const CallQueue&) = delete;

    bool tryPost(Call c);

    void start();
    // Joins the worker. A worker blocked inside a call is joined only when that call returns.
    void stop();

    // Host tests without a worker: run the oldest call. Returns false when empty.
    bool runOne();

    size_t queued() const;
    size_t capacity() const { return capacity_; }
    uint64_t dropped() const;

  private:
    const size_t capacity_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Call> q_;
    bool stop_ = false;
    uint64_t dropped_ = 0;
    std::thread thread_;
};

}  // namespace reversecam
