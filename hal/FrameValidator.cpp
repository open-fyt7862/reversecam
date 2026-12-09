#include "FrameValidator.h"

namespace reversecam {

void FrameValidator::onStreamOn(int32_t gen, int64_t streamOnNs) {
    gen_ = gen;
    streamOnNs_ = streamOnNs;
    havePrev_ = false;
}

void FrameValidator::onStreamOff() {
    gen_ = 0;
    havePrev_ = false;
}

FrameValidator::Verdict FrameValidator::checkCompletion(const DcamFrame& f) {
    if (gen_ == 0) return Verdict::NO_STREAM;
    if (f.captureNs <= streamOnNs_) return Verdict::BEFORE_STREAM_ON;
    if (havePrev_) {
        if (f.counter >= 0 && prevCounter_ >= 0) {
            if (f.counter <= prevCounter_) return Verdict::NOT_ADVANCED;
        } else if (f.captureNs <= prevCaptureNs_) {
            return Verdict::NOT_ADVANCED;
        }  // a counter that is -1 on either frame falls back to strictly increasing completion time
    }
    havePrev_ = true;
    prevCounter_ = f.counter;
    prevCaptureNs_ = f.captureNs;
    return Verdict::VALID;
}

bool FrameValidator::freshAt(int64_t captureNs, int64_t nowNs) const {
    return captureNs <= nowNs && nowNs - captureNs <= maxAgeNs_;
}

}  // namespace reversecam
