// Pure planning and checking of the one gpio-cdev line request the HAL may make (§4.1, RC-H5). The Android
// GpioLine implementation gathers GPIO_GET_CHIPINFO_IOCTL / GPIO_V2_GET_LINEINFO_IOCTL results into GpioChipInfo,
// calls planGpioRequest(), and passes the plan to GPIO_V2_GET_LINE_IOCTL only if checkLineRequest() accepts it.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace reversecam {

// Values of the GPIO_V2_LINE_FLAG_* bits in linux/gpio.h (UAPI). The Android build static_asserts them against
// the kernel header.
namespace gpioflag {
constexpr uint64_t USED = 1u << 0;
constexpr uint64_t ACTIVE_LOW = 1u << 1;
constexpr uint64_t INPUT = 1u << 2;
constexpr uint64_t OUTPUT = 1u << 3;
constexpr uint64_t EDGE_RISING = 1u << 4;
constexpr uint64_t EDGE_FALLING = 1u << 5;
constexpr uint64_t OPEN_DRAIN = 1u << 6;
constexpr uint64_t OPEN_SOURCE = 1u << 7;
constexpr uint64_t BIAS_PULL_UP = 1u << 8;
constexpr uint64_t BIAS_PULL_DOWN = 1u << 9;
constexpr uint64_t BIAS_DISABLED = 1u << 10;
constexpr uint64_t EVENT_CLOCK_REALTIME = 1u << 11;
// The only flag set the HAL may request.
constexpr uint64_t kReverseLineFlags = INPUT | EDGE_RISING | EDGE_FALLING;
}  // namespace gpioflag

struct GpioChipInfo {
    std::string label;                   // GPIO_GET_CHIPINFO_IOCTL label
    std::vector<std::string> lineNames;  // GPIO_V2_GET_LINEINFO_IOCTL name per offset
};

struct GpioLineRequest {
    size_t chipIndex = 0;
    std::vector<uint32_t> offsets;  // exactly one
    uint64_t flags = 0;
    uint32_t debounceUs = 0;        // GPIO_V2_LINE_ATTR_ID_DEBOUNCE
    std::string consumer = "reversecam";
};

struct GpioPlan {
    std::optional<GpioLineRequest> request;
    std::string error;
};

// Exactly one chip must carry `chipLabel` and exactly one of its lines must carry `lineName`; a numeric line name
// is refused before any lookup.
GpioPlan planGpioRequest(const std::vector<GpioChipInfo>& chips, const std::string& chipLabel,
                         const std::string& lineName, uint32_t debounceUs);

// One line, flags exactly kReverseLineFlags, the configured debounce.
bool checkLineRequest(const GpioLineRequest& req, uint32_t configuredDebounceUs);

}  // namespace reversecam
