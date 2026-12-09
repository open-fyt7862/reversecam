// Shared value types of the reverse-camera core (specs/reverse-service.md rev. 2).
// The enums carry the frozen AIDL V1 values of §7 so the future binder adapter is a plain cast.
#pragma once

#include <cstdint>
#include <string>

namespace reversecam {

constexpr int64_t kNsPerMs = 1'000'000;
constexpr int64_t ms(int64_t v) { return v * kNsPerMs; }

// §7 ReverseState.
enum class ReverseState : int32_t { INIT = 0, OFF = 1, STARTING = 2, LIVE = 3, NO_SIGNAL = 4, FAULT = 5 };

// §7 StateReason.
enum class StateReason : int32_t {
    NONE = 0,
    EDGE = 1,
    SIGNAL = 2,
    STALE = 3,
    CAPTURE_STUCK = 4,
    ACC_OFF = 5,
    CONFIG_FAULT = 6,
    RECOVERING = 7,
    KEEPALIVE = 8,
};

const char* toString(ReverseState s);
const char* toString(StateReason r);

// §7 Stats.
struct Stats {
    int64_t lastEdgeNs = 0;
    int64_t lastStreamOnNs = 0;
    int64_t lastFirstFrameNs = 0;
    int64_t lastPresentNs = 0;
    int32_t framesDropped = 0;
    int32_t framesStale = 0;
    int32_t streamRestarts = 0;
};

// TP2850 `standard` values of the required sysfs ABI (§4.1).
enum class VideoStandard { NTSC, PAL, AHD720P25, AHD720P30, TVI720P25, TVI720P30, UNKNOWN };
const char* toString(VideoStandard s);

// One read of /sys/class/video_decoder/tp2850/{signal,standard,size}.
struct Tp2850Status {
    bool signal = false;
    VideoStandard standard = VideoStandard::UNKNOWN;
    uint32_t width = 0;   // 0 when `size` did not parse
    uint32_t height = 0;
    bool operator==(const Tp2850Status& o) const {
        return signal == o.signal && standard == o.standard && width == o.width && height == o.height;
    }
};

// `lanes` and `mbps`, read once per INIT and passed to SET_SENSOR_IF (§4.1).
struct CsiLink {
    uint32_t lanes = 0;
    uint32_t mbps = 0;
};

// Geometry the capture thread starts a stream with.
struct StreamGeometry {
    VideoStandard standard = VideoStandard::UNKNOWN;
    uint32_t width = 0;
    uint32_t height = 0;
    CsiLink link;
    bool operator==(const StreamGeometry& o) const {
        return standard == o.standard && width == o.width && height == o.height && link.lanes == o.link.lanes &&
               link.mbps == o.link.mbps;
    }
};

}  // namespace reversecam
