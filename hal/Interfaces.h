// Injected dependencies of the capture HAL core. Host tests provide fakes; the Android service will provide
// clock_gettime/timerfd, gpio-cdev, the TP2850 sysfs reader, the capture thread, libpower and the binder fan-out.
#pragma once

#include <cstdint>
#include <optional>

#include "Types.h"

namespace reversecam {

class Clock {
  public:
    virtual ~Clock() = default;
    virtual int64_t boottimeNs() const = 0;   // CLOCK_BOOTTIME (counts suspend)
    virtual int64_t monotonicNs() const = 0;  // CLOCK_MONOTONIC (stops in suspend)
};

// The reverse line (§4.1). The real implementation finds the chip by label and the line by DT name with
// planGpioRequest() (GpioRequest.h) and requests exactly INPUT | EDGE_RISING | EDGE_FALLING with the configured
// DEBOUNCE. Control thread only. Edge events reach StateMachine::onLineEvent, stamped with CLOCK_BOOTTIME by the
// reader (gpio-cdev stamps CLOCK_MONOTONIC by default, which stops in suspend).
class GpioLine {
  public:
    virtual ~GpioLine() = default;
    virtual bool request() = 0;
    virtual std::optional<bool> readPhysicalHigh() = 0;  // nullopt on read error
    virtual void release() = 0;
};

// Read-only TP2850 sysfs (§4.1, K4). Control thread only.
class Tp2850Source {
  public:
    virtual ~Tp2850Source() = default;
    virtual std::optional<Tp2850Status> readStatus() = 0;  // nullopt if a file is missing or breaks the ABI
    virtual std::optional<CsiLink> readLink() = 0;
};

// Commands to the capture thread. submit() only queues (the control thread never does a DCAM or sprd_sensor
// ioctl, §4.4); the capture thread runs them in FIFO order and answers with StateMachine::onCaptureResult.
struct CaptureCommand {
    enum class Type { OPEN, CLOSE, STREAM_ON, STREAM_OFF };
    Type type = Type::OPEN;
    int32_t streamGen = 0;     // STREAM_ON / STREAM_OFF
    StreamGeometry geometry;   // STREAM_ON
};

struct CaptureResult {
    enum class Type { OPENED, CLOSED, STREAM_ON, STREAM_OFF, STREAM_ERROR };
    Type type = Type::OPENED;
    bool ok = true;
    int32_t streamGen = 0;
    int64_t timeNs = 0;  // STREAM_ON: CLOCK_BOOTTIME of the ioctl return
};

class CaptureControl {
  public:
    virtual ~CaptureControl() = default;
    virtual void submit(const CaptureCommand& cmd) = 0;  // must not block
};

// IReverseStateCallback fan-out. Called on the control thread; must not block (oneway).
class StateListener {
  public:
    virtual ~StateListener() = default;
    virtual void onState(ReverseState state, StateReason reason, int64_t timeNs) = 0;
};

// `reversecam` wake lock through libpower (ISystemSuspend). Control thread only.
class WakeLock {
  public:
    virtual ~WakeLock() = default;
    virtual bool acquire() = 0;
    virtual void release() = 0;
};

// ACC from fytmcud (K6). UNAVAILABLE = fytmcud not registered or dead: treated as ACC on (§4.3).
enum class AccInput { UNAVAILABLE, ON, OFF };

}  // namespace reversecam
