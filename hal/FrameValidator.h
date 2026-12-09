// Producer-side frame validity (§4.4, K2, RC-H3). Not thread-safe; FramePath owns one under its mutex.
#pragma once

#include <cstdint>

namespace reversecam {

struct DcamFrame {
    int64_t captureNs = 0;   // CLOCK_BOOTTIME of DCAM completion
    int64_t counter = -1;    // DCAM frame counter (field named by RC-S1), -1 if DCAM has none
    int32_t dcamSlot = 0;
};

class FrameValidator {
  public:
    enum class Verdict { VALID, NO_STREAM, BEFORE_STREAM_ON, NOT_ADVANCED };

    explicit FrameValidator(int64_t maxAgeNs) : maxAgeNs_(maxAgeNs) {}

    // A new stream generation: frames are valid only after `streamOnNs`, and the advance check restarts.
    void onStreamOn(int32_t gen, int64_t streamOnNs);
    void onStreamOff();

    // Rules (a) and (b): completion after the latest STREAM_ON, and the DCAM counter advanced since the previous
    // frame (strictly increasing completion time if the counter is -1). A frame that passes becomes the previous
    // frame, even if it is later dropped or too old to send.
    Verdict checkCompletion(const DcamFrame& f);

    // Rule (c), at send time: now − captureNs ≤ max age (and the capture time is not in the future).
    bool freshAt(int64_t captureNs, int64_t nowNs) const;

    int32_t gen() const { return gen_; }

  private:
    const int64_t maxAgeNs_;
    int32_t gen_ = 0;  // 0: no stream
    int64_t streamOnNs_ = 0;
    bool havePrev_ = false;
    int64_t prevCounter_ = 0;
    int64_t prevCaptureNs_ = 0;
};

}  // namespace reversecam
