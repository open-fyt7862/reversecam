// The camera ioctl allowlist of reverse-service §4.1 and init-selinux §4.5 (low 16 bits: magic byte and number).
//
// kSensorAllowed / kImageAllowed are the RV-IOC1 set: the ioctls RC-S1 records under strace, nothing more. RV-IOC1
// has not run, so both are EMPTY and kRvIoc1Recorded is false; any DCAM implementation must refuse every command
// (CaptureBackend.h). Do not fill them from the candidate list or from stock: the gate fills them from the trace,
// and the vendor policy allowxperm must equal them (RC-S1 checks equality).
//
// The outer bound and the never-allowed lists are copied from init-selinux.md §4.5 (headers at df1fc96b4fa7). They
// are what any future allowlist is checked against, not a grant.
#pragma once

#include <array>
#include <cstdint>

namespace reversecam {
namespace ioctls {

constexpr uint8_t kSensorMagic = 0x52;  // 'R', sprd_sensor.h
constexpr uint8_t kImageMagic = 0x5a;   // 'Z', sprd_img.h

constexpr bool kRvIoc1Recorded = false;
constexpr std::array<uint16_t, 0> kSensorAllowed{};
constexpr std::array<uint16_t, 0> kImageAllowed{};

struct Range {
    uint16_t lo;
    uint16_t hi;  // inclusive
};

// init-selinux §4.5 neverallowxperm sprd_camera_device ~{ ... }.
constexpr std::array<Range, 13> kOuterBound{{
    {0x5208, 0x5208}, {0x5212, 0x5212}, {0x521a, 0x521a}, {0x5218, 0x5218}, {0x52ff, 0x52ff},
    {0x5a00, 0x5a05}, {0x5a07, 0x5a07}, {0x5a09, 0x5a0a}, {0x5a0e, 0x5a13}, {0x5a18, 0x5a18},
    {0x5a1f, 0x5a20}, {0x5a2e, 0x5a2f}, {0x5a36, 0x5a36},
}};

// init-selinux §4.5 "never allowed" column: decoder power, reset, I2C, flash, ISP registers, security, IOVA.
constexpr std::array<Range, 14> kNeverAllowed{{
    {0x5200, 0x5207}, {0x5209, 0x5211}, {0x5213, 0x5217}, {0x521b, 0x521b},
    {0x5a06, 0x5a06}, {0x5a16, 0x5a16}, {0x5a21, 0x5a2d}, {0x5a30, 0x5a31}, {0x5a33, 0x5a34},
    {0x5a37, 0x5a37}, {0x5a39, 0x5a3b}, {0x5a3c, 0x5a3e}, {0x5a42, 0x5a42}, {0x5a4a, 0x5a4a},
}};

constexpr bool inRange(uint16_t c, Range r) { return c >= r.lo && c <= r.hi; }

constexpr bool inOuterBound(uint16_t c) {
    for (const Range& r : kOuterBound)
        if (inRange(c, r)) return true;
    return false;
}

constexpr bool neverAllowed(uint16_t c) {
    for (const Range& r : kNeverAllowed)
        if (inRange(c, r)) return true;
    return false;
}

// The check every DCAM ioctl wrapper must make before calling ioctl(2). `cmd` is the full request number.
constexpr bool sensorAllowed(uint32_t cmd) {
    const uint16_t c = static_cast<uint16_t>(cmd & 0xffff);
    if (!kRvIoc1Recorded || (c >> 8) != kSensorMagic || neverAllowed(c) || !inOuterBound(c)) return false;
    for (uint16_t a : kSensorAllowed)
        if (a == c) return true;
    return false;
}

constexpr bool imageAllowed(uint32_t cmd) {
    const uint16_t c = static_cast<uint16_t>(cmd & 0xffff);
    if (!kRvIoc1Recorded || (c >> 8) != kImageMagic || neverAllowed(c) || !inOuterBound(c)) return false;
    for (uint16_t a : kImageAllowed)
        if (a == c) return true;
    return false;
}

// Self-consistency of whatever RV-IOC1 later writes into the two lists.
constexpr bool listsConsistent() {
    for (uint16_t a : kSensorAllowed)
        if ((a >> 8) != kSensorMagic || neverAllowed(a) || !inOuterBound(a)) return false;
    for (uint16_t a : kImageAllowed)
        if ((a >> 8) != kImageMagic || neverAllowed(a) || !inOuterBound(a)) return false;
    return kSensorMagic != kImageMagic;
}
static_assert(listsConsistent(), "RV-IOC1 allowlist outside the init-selinux §4.5 outer bound");
static_assert(kRvIoc1Recorded || (kSensorAllowed.empty() && kImageAllowed.empty()),
              "allowlist entries without a recorded RV-IOC1 trace");

}  // namespace ioctls
}  // namespace reversecam
