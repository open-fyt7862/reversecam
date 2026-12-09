// The DCAM side of the capture thread (reverse-service §4.1, §4.4), and the fail-closed implementations that are
// the only ones in this tree.
//
// A real DcamCapture needs three blocking gates first: RV-IOC1 (the exact sprd_sensor / sprd_image ioctl set,
// recorded under strace by RC-S1 and copied into IoctlAllowlist.h), C-2-heap (which capture heap exists) and C-2
// (pixel format, field layout, frame counter field). Until then:
//   * FailClosedCapture answers every OPEN and STREAM_ON with failure. The state machine stays in RECOVER, publishes
//     OFF while reverse is released and FAULT while it is engaged, and reverseview shows the no-signal screen for
//     an engaged reverse. No frame ever exists, so none can be stale.
//   * FailClosedCopier refuses every DCAM → gralloc copy (C-2 decides NV21 vs YUV422 conversion and deinterlace).
// Defining REVERSECAM_GATES_RV_IOC1_C2_PASSED without writing DcamCapture is a build error (see the .cpp).
#pragma once

#include <cstdint>

#include "FramePath.h"
#include "FrameValidator.h"
#include "Types.h"

namespace reversecam {
namespace svc {

class CaptureBackend {
  public:
    enum class Wait { FRAME, TIMEOUT, ERROR };

    virtual ~CaptureBackend() = default;
    virtual bool open() = 0;
    virtual void close() = 0;
    // On success `streamOnNs` is the CLOCK_BOOTTIME of the STREAM_ON ioctl return.
    virtual bool streamOn(const StreamGeometry& g, int32_t streamGen, int64_t* streamOnNs) = 0;
    virtual bool streamOff() = 0;
    // Bounded wait for one completed DCAM buffer (README decision 2 of the core: well under 500 ms).
    virtual Wait waitFrame(int64_t timeoutNs, DcamFrame* out) = 0;
    // Give a DCAM buffer back to the driver after FramePath has copied (or refused) it.
    virtual void requeue(int32_t dcamSlot) = 0;
    virtual const char* name() const = 0;
};

class FailClosedCapture : public CaptureBackend {
  public:
    static constexpr const char* kReason = "dcam_gated rv_ioc1=open c2=open c2_heap=open";
    bool open() override { return false; }
    void close() override {}
    bool streamOn(const StreamGeometry&, int32_t, int64_t*) override { return false; }
    bool streamOff() override { return true; }
    Wait waitFrame(int64_t, DcamFrame*) override { return Wait::ERROR; }
    void requeue(int32_t) override {}
    const char* name() const override { return "fail-closed"; }
};

class FailClosedCopier : public FrameCopier {
  public:
    bool copy(int32_t, int32_t, const Settings&) override { return false; }
};

}  // namespace svc
}  // namespace reversecam
