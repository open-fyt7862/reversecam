// reverseview's own frame-age watchdog and display state (§5.1 V1-V5, §5.2, K2). It decides on its own
// CLOCK_BOOTTIME what the layer shows, whatever the HAL reports. Single-threaded: the Android client posts every
// binder callback, SurfaceFlinger callback and timer onto its present thread and calls these methods there.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "EventLog.h"
#include "Interfaces.h"
#include "PowerRequest.h"
#include "Types.h"
#include "ViewInterfaces.h"

namespace reversecam {
namespace view {

struct ConsumerTiming {
    int64_t maxFrameAgeNs = ms(200);     // V1
    int64_t noFrameNs = ms(500);         // V2
    int64_t halGoneLimitNs = ms(10000);  // V3
    int64_t keepaliveLossNs = ms(3000);  // V4
    int64_t fenceLateNs = ms(200);       // V5: every fence within 200 ms (logged when late)
    int64_t fenceStallNs = ms(500);      // V5: no fence for 500 ms → DISPLAY_FAULT
};

class ConsumerWatchdog {
  public:
    enum class Mode { HIDDEN, NO_SIGNAL, LIVE };

    ConsumerWatchdog(const Clock& clock, Compositor& compositor, FrameReturner& hal, PowerManagerClient& pm,
                     EventLog* log, ConsumerTiming timing = ConsumerTiming{});

    // Start-up: connect to SurfaceFlinger (waitForService done by the caller).
    void start();

    void onHalConnected();
    void onHalDied();
    void onState(ReverseState state, StateReason reason, int64_t halTimeNs);
    void onFrame(const Frame& f);
    void onTransactionComplete(TxId tx, int64_t presentNs);
    void onSurfaceFlingerDied();
    void onSurfaceFlingerReconnected();
    void onPowerManagerPublished();
    void tick();

    int64_t nextDeadlineNs() const;

    Mode mode() const { return mode_; }
    bool displayFault() const { return displayFault_; }
    bool halGone() const { return dead_ || silent_; }  // V3 (death / INIT after active) or V4 (keepalive lost)
    bool halSilent() const { return silent_; }         // V4 only
    bool unavailable() const { return goneExpired_; }  // the V3 10 s limit passed
    bool displayRequestHeld() const { return power_.held(); }
    std::optional<int32_t> shownFrame() const { return shownFrame_; }
    // Camera buffers kept back from the HAL because a stalled or dead compositor may still scan them out.
    size_t retainedBuffers() const;

  private:
    bool stateActive() const;  // what the last HAL state alone asks for
    bool active() const;
    bool framesAllowed() const;
    void enterGone(int64_t now, bool dead, bool wasActive, const char* why);
    void apply(int64_t now);
    void setMode(Mode m, int64_t now);
    void returnShown(TxId replacingTx = 0);
    void retireUpTo(TxId tx);
    void retainForFault();
    void releaseRetained();
    void track(TxId tx, int64_t now, std::optional<int32_t> frameId);
    void enterDisplayFault(int64_t now);
    void log(EventKind k, const std::string& s);

    const Clock& clock_;
    Compositor& comp_;
    FrameReturner& hal_;
    PowerRequest power_;
    EventLog* log_;
    ConsumerTiming t_;

    bool haveState_ = false;
    ReverseState state_ = ReverseState::OFF;
    StateReason reason_ = StateReason::NONE;
    bool activeSeen_ = false;  // this HAL instance published STARTING / LIVE / NO_SIGNAL
    int64_t lastStateRxNs_ = 0;
    bool halConnected_ = false;

    bool dead_ = false;    // V3
    bool silent_ = false;  // V4
    bool goneWasActive_ = false;
    int64_t goneStartNs_ = 0;
    bool goneExpired_ = false;

    int32_t maxGen_ = 0;
    int64_t lastPresentedCaptureNs_ = 0;
    int64_t lastV1Ns_ = 0;
    std::optional<int32_t> shownFrame_;
    Mode mode_ = Mode::HIDDEN;

    bool sfConnected_ = false;
    struct Pending {
        int64_t submitNs;
        std::optional<int32_t> frameId;
    };
    std::map<TxId, Pending> pending_;
    int64_t lastFenceNs_ = 0;
    bool displayFault_ = false;
    std::set<TxId> recoveryTx_;
    std::map<TxId, std::vector<int32_t>> retire_;
    std::vector<int32_t> faultRetained_;  // returned only on a fence of a later transaction, or never (HAL death)
};

}  // namespace view
}  // namespace reversecam
