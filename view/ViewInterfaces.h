// Injected dependencies of the reverseview core (§5). The Android client will implement them over
// SurfaceComposerClient / transaction-completed callbacks, the IReverseCamera binder and libpowermanager.
#pragma once

#include <cstdint>

namespace reversecam {
namespace view {

// The parts of IReverseFrameCallback::onFrame's Frame the consumer decides on (the buffer itself stays in the
// adapter, keyed by id).
struct Frame {
    int32_t id = 0;
    int32_t streamGen = 0;
    int64_t captureNs = 0;  // CLOCK_BOOTTIME of DCAM completion
    int32_t transform = 0;
    bool fill = false;
};

// 0 = the transaction could not be applied. Ids increase strictly over the process lifetime, across fresh
// clients and SurfaceFlinger restarts (buffer retirement relies on the order).
using TxId = uint64_t;

// One SurfaceFlinger layer on the internal display (§5.1). Every apply returns a transaction id whose
// completion (present fence or transaction-completed callback) arrives as ConsumerWatchdog::onTransactionComplete.
class Compositor {
  public:
    virtual ~Compositor() = default;
    // Client, hidden layer and no-signal buffer. Called at start and after SurfaceFlinger restarts.
    virtual bool connect() = 0;
    // A fresh SurfaceComposerClient for the DISPLAY_FAULT attempt (V5); the old client is abandoned.
    virtual bool connectFresh() = 0;
    virtual TxId showFrame(const Frame& f) = 0;
    virtual TxId showNoSignal() = 0;
    virtual TxId hide() = 0;
};

// Calls back to the HAL (IReverseCamera). Oneway-like: must not block.
class FrameReturner {
  public:
    virtual ~FrameReturner() = default;
    virtual void doneWithFrame(int32_t id) = 0;
    virtual void reportPresented(int32_t id, int64_t presentNs) = 0;
};

// The only display-power surface reverseview has (K5, §5.2): a PowerManager wake lock tagged `reverseview` with
// SCREEN_BRIGHT_WAKE_LOCK | ACQUIRE_CAUSES_WAKEUP, isInteractive and wakeUp. There is deliberately no goToSleep
// and no SurfaceFlinger power mode here.
class PowerManagerClient {
  public:
    virtual ~PowerManagerClient() = default;
    virtual bool acquireWakeLock() = 0;
    virtual void releaseWakeLock() = 0;
    virtual bool isInteractive() = 0;
    virtual void wakeUp() = 0;  // WAKE_REASON_APPLICATION, "reverseview"
};

}  // namespace view
}  // namespace reversecam
