// The frame path between DCAM and reverseview (§4.4): validation, the gralloc pool, the send gate the state
// machine controls, and the counters the state machine's watchdogs read. Thread-safe:
//   capture thread  onStreamOn/onStreamOff/noteProgress/onDcamFrame
//   control thread  openGate/closeGate/snapshot
//   binder pool     setClient/doneWithFrame/onClientDied
// Invariant: once closeGate() returns, no frame is sent until the next openGate(), because the send itself
// happens under the same mutex after a final gate and age check.
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>

#include "FramePool.h"
#include "FrameValidator.h"
#include "Settings.h"

namespace reversecam {

class Clock;

struct FrameOut {
    int32_t id = 0;
    int32_t streamGen = 0;
    int64_t captureNs = 0;
    int64_t frameCounter = -1;
    int32_t slot = 0;  // gralloc buffer index
    int32_t width = 0;
    int32_t height = 0;
    int32_t transform = 0;
    bool fill = false;
};

// IReverseFrameCallback::onFrame. Called with FramePath's mutex held: must not block and must not call back
// into FramePath (the binder adapter queues a oneway call).
class FrameSink {
  public:
    virtual ~FrameSink() = default;
    virtual void send(const FrameOut& frame) = 0;
};

// The DCAM → gralloc copy (with deinterlace and the YUV422 → NV21 conversion if C-2 requires it).
class FrameCopier {
  public:
    virtual ~FrameCopier() = default;
    virtual bool copy(int32_t dcamSlot, int32_t grallocSlot, const Settings& settings) = 0;
};

class FramePath {
  public:
    enum class Outcome { SENT, VALID_NO_CLIENT, STALE, GATED, DROPPED, COPY_FAILED };

    struct Snapshot {
        int32_t gateGen = 0;
        uint64_t validInGate = 0;     // frames that passed every rule since openGate
        int64_t lastValidNs = 0;      // send time of the latest such frame
        int64_t firstValidNs = 0;     // first such frame since openGate
        int64_t dropRunStartNs = 0;   // start of the current run of "no free buffer" drops, 0 if none
        int32_t framesStale = 0;
        int32_t framesDropped = 0;
        uint64_t progress = 0;
        size_t held = 0;
    };

    FramePath(const Clock& clock, FrameSink& sink, FrameCopier& copier, const SettingsService& settings,
              int64_t maxFrameAgeNs, size_t poolSize = 4, int32_t firstFrameId = 1);

    // control thread
    void openGate(int32_t gen);
    void closeGate();
    Snapshot snapshot() const;

    // capture thread
    void onStreamOn(int32_t gen, int64_t streamOnNs, uint32_t width, uint32_t height);
    void onStreamOff();
    void noteProgress();  // after every ioctl return (§4.4)
    Outcome onDcamFrame(const DcamFrame& f);

    // Set once before the threads start. Called (with the mutex held, so it must only signal, e.g. an eventfd
    // write) after every valid frame and at the start of a drop run, so the control thread re-evaluates at once.
    void setWaker(std::function<void()> waker);

    // binder pool
    void setClient(bool connected);
    bool doneWithFrame(int32_t frameId);
    void onClientDied();

  private:
    const Clock& clock_;
    FrameSink& sink_;
    FrameCopier& copier_;
    const SettingsService& settings_;

    mutable std::mutex mu_;
    FrameValidator validator_;
    FramePool pool_;
    int32_t gateGen_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    bool client_ = false;
    std::function<void()> waker_;
    Snapshot snap_;
};

}  // namespace reversecam
