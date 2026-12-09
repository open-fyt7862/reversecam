#include "PowerRequest.h"

#include <algorithm>

namespace reversecam {
namespace view {

void PowerRequest::update(bool wanted, int64_t nowNs) {
    const bool want = wanted && published_ && !disabled_;
    if (!want) {
        if (held_) {
            pm_.releaseWakeLock();
            held_ = false;
        }
        return;
    }
    if (!held_) {
        held_ = pm_.acquireWakeLock();  // ACQUIRE_CAUSES_WAKEUP turns the screen on
        lastCheckNs_ = nowNs;
        return;
    }
    if (nowNs - lastCheckNs_ < kCheckPeriodNs) return;
    lastCheckNs_ = nowNs;
    if (pm_.isInteractive()) return;
    if (wokeOnce_ && nowNs - lastWakeNs_ < kWakeMinGapNs) return;
    pm_.wakeUp();  // a power key or another goToSleep during reverse is undone
    wokeOnce_ = true;
    lastWakeNs_ = nowNs;
}

int64_t PowerRequest::nextDeadlineNs(int64_t nowNs) const {
    if (!held_) return INT64_MAX;
    return std::max(nowNs, lastCheckNs_ + kCheckPeriodNs);
}

}  // namespace view
}  // namespace reversecam
