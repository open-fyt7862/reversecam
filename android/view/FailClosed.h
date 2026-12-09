// The SurfaceFlinger and PowerManager adapters reverseview ships until their gates pass. Both fail closed:
//
//  * FailClosedCompositor (RV-SF1, plus the RC-F1 input-window verification of §5.1): connect() fails, so the
//    watchdog keeps the layer HIDDEN, never submits a camera buffer and holds no display request. The head unit
//    shows its normal UI; no camera image, stale or fresh, can appear.
//  * FailClosedPowerManager (RV-PM1): the wake lock is never granted, isInteractive() reports true so no wakeUp is
//    ever sent, and there is no goToSleep or power-mode call to make at all (K5).
//
// The real adapters (libgui SurfaceComposerClient layer at z = INT32_MAX - 1 with an input window; libpowermanager
// IPowerManager acquireWakeLock / releaseWakeLock / wakeUp / isInteractive) are written only against the pinned
// Android 15 tree once RV-PM1 has confirmed that surface; android/main.cpp refuses to build with
// REVERSEVIEW_GATE_RV_PM1_PASSED or REVERSEVIEW_GATE_RV_SF1_PASSED until they exist.
#pragma once

#include "ViewInterfaces.h"

namespace reversecam {
namespace view {

class FailClosedCompositor : public Compositor {
  public:
    bool connect() override { return false; }
    bool connectFresh() override { return false; }
    TxId showFrame(const Frame&) override { return 0; }
    TxId showNoSignal() override { return 0; }
    TxId hide() override { return 0; }
};

class FailClosedPowerManager : public PowerManagerClient {
  public:
    bool acquireWakeLock() override { return false; }
    void releaseWakeLock() override {}
    bool isInteractive() override { return true; }
    void wakeUp() override {}
};

}  // namespace view
}  // namespace reversecam
