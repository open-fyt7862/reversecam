#include "RvSf1.h"

#include <algorithm>

namespace reversecam {
namespace view {

RvSf1Verdict evaluateRvSf1(int64_t stallStartNs, std::vector<RvSf1Observation> obs, int64_t hardLimitNs,
                           int64_t maxFrameAgeNs) {
    using K = RvSf1Observation::Kind;
    std::stable_sort(obs.begin(), obs.end(),
                     [](const RvSf1Observation& a, const RvSf1Observation& b) { return a.timeNs < b.timeNs; });
    RvSf1Verdict v;
    for (const RvSf1Observation& o : obs) {
        if (o.kind == K::DIRECT_POWER_CALL) {
            v.reason = "reverseview made a direct display-power call";
            return v;
        }
    }
    for (const RvSf1Observation& o : obs) {
        if (o.timeNs < stallStartNs) continue;
        if (o.kind == K::DISPLAY_BLACK || o.kind == K::NO_SIGNAL_VISIBLE) {
            v.safeAtNs = o.timeNs;
            break;
        }
    }
    if (v.safeAtNs < 0) {
        v.reason = "no black or fresh no-signal display after the stall";
        return v;
    }
    if (v.safeAtNs - stallStartNs > hardLimitNs) {
        v.reason = "safe display too late";
        return v;
    }
    for (const RvSf1Observation& o : obs) {
        if (o.kind != K::CAMERA_FRAME_VISIBLE || o.timeNs < v.safeAtNs) continue;
        if (o.timeNs - o.captureNs > maxFrameAgeNs) {
            v.reason = "stale camera frame visible after the safe display";
            return v;
        }
    }
    v.pass = true;
    return v;
}

}  // namespace view
}  // namespace reversecam
