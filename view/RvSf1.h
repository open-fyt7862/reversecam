// Pass/fail rule of blocking gate RV-SF1 (§5.1 V5, §11), as a pure function over what the 240 fps film and the
// process trace of an RV-SF1 run show. The on-device harness fills the observations; the host tests pin the rule.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Types.h"

namespace reversecam {
namespace view {

struct RvSf1Observation {
    enum class Kind {
        CAMERA_FRAME_VISIBLE,  // a camera image is on the panel; captureNs from the frame-counter overlay
        NO_SIGNAL_VISIBLE,     // a no-signal image drawn after the stall started (a fresh transaction)
        DISPLAY_BLACK,         // panel dark or backlight off
        DIRECT_POWER_CALL,     // reverseview called goToSleep or a SurfaceFlinger power mode (trace)
    };
    Kind kind;
    int64_t timeNs = 0;
    int64_t captureNs = 0;  // CAMERA_FRAME_VISIBLE only
};

struct RvSf1Verdict {
    bool pass = false;
    std::string reason;
    int64_t safeAtNs = -1;  // first black / fresh no-signal observation
};

// Pass iff: no direct display-power call; the panel is black or shows a fresh no-signal image no later than
// stall + hardLimit (2.0 s); and from then on no camera image older than maxFrameAge is visible.
RvSf1Verdict evaluateRvSf1(int64_t stallStartNs, std::vector<RvSf1Observation> observations,
                           int64_t hardLimitNs = ms(2000), int64_t maxFrameAgeNs = ms(200));

}  // namespace view
}  // namespace reversecam
