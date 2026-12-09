// The capture HAL's control-thread state machine (§4.3, §4.4, §6). Everything time-based runs off the injected
// CLOCK_BOOTTIME; the driver calls onTimer() at nextDeadlineNs() (timerfd) and after every input. Single-threaded:
// every method must be called on the control thread. Capture work is only ever queued (CaptureControl).
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "Config.h"
#include "EventLog.h"
#include "FramePath.h"
#include "Interfaces.h"
#include "Types.h"

namespace reversecam {

// Fixed by the spec text (§4.3, §4.4, §6); not vendor-tunable.
struct FixedTiming {
    int64_t startTimeoutNs = ms(1500);      // STARTING → NO_SIGNAL without a valid frame
    int64_t restartPeriodNs = ms(1000);     // stream restart while NO_SIGNAL
    int64_t dropFaultNs = ms(500);          // "no free buffer" drops in a row → NO_SIGNAL
    int64_t progressStallNs = ms(500);      // capture progress stalled → NO_SIGNAL
    int64_t captureStuckNs = ms(5000);      // … → FAULT, capture_stuck
    int64_t keepaliveNs = ms(1000);
    int64_t resumeJumpNs = ms(1000);        // BOOTTIME − MONOTONIC growth that means a suspend happened
    int64_t wakeRetryNs = ms(100);
    int64_t opTimeoutNs = ms(5000);         // INIT open / STOPPING stream-off without an answer
    int maxStreamFailures = 3;
};

struct HalConfigInputs {
    std::optional<VendorConfig> vendor;  // nullopt → configuration fault
    std::string vendorError;
    std::optional<DtConfig> dt;          // nullopt → configuration fault
    std::string dtError;
    // DCAM buffers are sized for the largest standard enabled in DT (§4.2); a larger `size` is never streamed.
    uint32_t maxWidth = 0;
    uint32_t maxHeight = 0;
};

class StateMachine {
  public:
    enum class Phase { INIT, IDLE, STARTING, STREAMING, NO_SIGNAL, STOPPING, RECOVER, CONFIG_FAULT };

    struct Deps {
        const Clock& clock;
        GpioLine& gpio;
        Tp2850Source& tp;
        CaptureControl& capture;
        FramePath& frames;
        StateListener& listener;
        WakeLock& wakeLock;
        EventLog& log;
    };

    StateMachine(Deps deps, HalConfigInputs config, FixedTiming timing = FixedTiming{});

    void start();

    // Inputs (control thread).
    void onLineEvent(bool physicalHigh, int64_t eventNs);
    void onLineError();
    void onTpChanged();  // TP2850 `signal` POLLPRI, or a periodic re-read
    void onAcc(AccInput acc);
    void onCaptureResult(const CaptureResult& r);
    void onPresented(int32_t frameId, int64_t presentNs);  // reportPresented, forwarded by the binder pool
    void onTimer();

    int64_t nextDeadlineNs() const;

    Phase phase() const { return phase_; }
    ReverseState published() const { return pubState_; }
    StateReason publishedReason() const { return pubReason_; }
    bool wakeLockHeld() const { return wakeHeld_; }
    bool accReleased() const { return accReleased_; }
    int32_t streamGen() const { return gen_; }
    Stats stats() const;

  private:
    void evaluate();
    void enter(Phase p, StateReason reason);
    void enterRecover(StateReason reason, bool immediate, bool gpioFailed = false);
    void publishCurrent(StateReason reason, bool force);
    ReverseState mapped() const;
    bool reverseWanted() const;
    bool streamPhase() const;
    std::optional<StreamGeometry> geometry();
    bool geometryKnown() const;
    bool checkResume();
    bool wantWakeLock() const;
    void requestStreamOn();
    void requestStreamOff();
    void submit(const CaptureCommand& c);
    void streamFailure();
    void syncWakeLock(int64_t now);
    void logBursts(int64_t now, const FramePath::Snapshot& s);
    bool asserted(bool physicalHigh) const;

    Deps d_;
    HalConfigInputs cfg_;
    FixedTiming t_;
    int64_t frameTimeoutNs_ = 0;
    int64_t accOffReleaseNs_ = 0;

    Phase phase_ = Phase::INIT;
    int64_t phaseEnterNs_ = 0;
    bool started_ = false;

    ReverseState pubState_ = ReverseState::INIT;
    StateReason pubReason_ = StateReason::NONE;
    bool havePublished_ = false;
    int64_t lastPublishNs_ = 0;

    bool lineAsserted_ = false;
    AccInput acc_ = AccInput::UNAVAILABLE;
    int64_t accOffSinceNs_ = 0;
    bool accReleased_ = false;

    std::optional<Tp2850Status> tp_;
    std::optional<CsiLink> link_;
    bool geometryOversizeLogged_ = false;

    bool gpioHeld_ = false;
    bool openCommanded_ = false;
    bool streamCommandedOn_ = false;
    int outstanding_ = 0;
    int32_t gen_ = 0;
    StreamGeometry streamGeometry_;

    int64_t lastRestartNs_ = 0;
    int failures_ = 0;
    int backoffIdx_ = 0;
    int64_t recoverAtNs_ = 0;

    uint64_t lastProgress_ = 0;
    int64_t lastProgressChangeNs_ = 0;
    bool progressWatch_ = false;

    bool wakeHeld_ = false;
    int64_t lastWakeTryNs_ = INT64_MIN / 2;

    int64_t bootMinusMono_ = 0;

    int32_t lastStaleLogged_ = 0;
    int32_t lastDroppedLogged_ = 0;
    int64_t lastBurstLogNs_ = INT64_MIN / 2;
    bool presentLoggedForLive_ = false;

    Stats stats_;
};

const char* toString(StateMachine::Phase p);

// Stream generations are 1…INT32_MAX and wrap to 1 (no signed overflow). A wrap needs 2^31 restarts.
int32_t nextStreamGen(int32_t gen);

}  // namespace reversecam
