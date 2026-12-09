// The capture thread of reverse-service §4.4: runs the StateMachine's queued CaptureCommands in FIFO order against a
// CaptureBackend, posts progress to FramePath after every backend return, feeds completed DCAM buffers through
// FramePath (the only frame path, so the K2 producer checks always apply), and answers with CaptureResults posted
// to the control thread. It makes no state decisions.
//
// submit() only queues (the control thread never waits on DCAM). The frame wait is bounded (kFrameWaitNs), and a
// timeout still counts as progress, so "decoder locked but DCAM delivers nothing" reads as STALE, not
// CAPTURE_STUCK (core README decision 2).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

#include "CaptureBackend.h"
#include "FramePath.h"
#include "Interfaces.h"

namespace reversecam {
namespace svc {

class CaptureWorker : public CaptureControl {
  public:
    static constexpr int64_t kFrameWaitNs = 100'000'000;  // 100 ms
    static constexpr int64_t kIdleWaitNs = 100'000'000;

    using ResultSink = std::function<void(const CaptureResult&)>;  // posts to the control thread

    CaptureWorker(const Clock& clock, CaptureBackend& backend, FramePath& frames, ResultSink results);
    ~CaptureWorker() override;

    void submit(const CaptureCommand& cmd) override;

    // Thread control. `onThreadStart` runs first on the new thread (SCHED_FIFO 2 on Android).
    void start(std::function<void()> onThreadStart = nullptr);
    void stop();

    // One iteration, also used by host tests without a thread: run the oldest command if there is one, otherwise
    // wait for a frame while a stream runs, otherwise wait up to `idleWaitNs` for a command. Returns true if it
    // ran a command or handled a frame.
    bool step(int64_t idleWaitNs = kIdleWaitNs);

    bool streaming() const;
    size_t queued() const;

  private:
    void run(const CaptureCommand& c);

    const Clock& clock_;
    CaptureBackend& backend_;
    FramePath& frames_;
    ResultSink results_;

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<CaptureCommand> q_;
    bool stop_ = false;
    std::thread thread_;

    // capture thread only (atomic copy for streaming())
    bool streaming_ = false;
    int32_t gen_ = 0;
    std::atomic<bool> streamingPub_{false};
};

}  // namespace svc
}  // namespace reversecam
