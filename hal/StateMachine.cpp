#include "StateMachine.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>

namespace reversecam {

const char* toString(ReverseState s) {
    switch (s) {
        case ReverseState::INIT: return "INIT";
        case ReverseState::OFF: return "OFF";
        case ReverseState::STARTING: return "STARTING";
        case ReverseState::LIVE: return "LIVE";
        case ReverseState::NO_SIGNAL: return "NO_SIGNAL";
        case ReverseState::FAULT: return "FAULT";
    }
    return "?";
}

const char* toString(StateReason r) {
    switch (r) {
        case StateReason::NONE: return "NONE";
        case StateReason::EDGE: return "EDGE";
        case StateReason::SIGNAL: return "SIGNAL";
        case StateReason::STALE: return "STALE";
        case StateReason::CAPTURE_STUCK: return "CAPTURE_STUCK";
        case StateReason::ACC_OFF: return "ACC_OFF";
        case StateReason::CONFIG_FAULT: return "CONFIG_FAULT";
        case StateReason::RECOVERING: return "RECOVERING";
        case StateReason::KEEPALIVE: return "KEEPALIVE";
    }
    return "?";
}

const char* toString(VideoStandard s) {
    switch (s) {
        case VideoStandard::NTSC: return "ntsc";
        case VideoStandard::PAL: return "pal";
        case VideoStandard::AHD720P25: return "ahd720p25";
        case VideoStandard::AHD720P30: return "ahd720p30";
        case VideoStandard::TVI720P25: return "tvi720p25";
        case VideoStandard::TVI720P30: return "tvi720p30";
        case VideoStandard::UNKNOWN: return "unknown";
    }
    return "?";
}

const char* toString(StateMachine::Phase p) {
    switch (p) {
        case StateMachine::Phase::INIT: return "INIT";
        case StateMachine::Phase::IDLE: return "IDLE";
        case StateMachine::Phase::STARTING: return "STARTING";
        case StateMachine::Phase::STREAMING: return "STREAMING";
        case StateMachine::Phase::NO_SIGNAL: return "NO_SIGNAL";
        case StateMachine::Phase::STOPPING: return "STOPPING";
        case StateMachine::Phase::RECOVER: return "RECOVER";
        case StateMachine::Phase::CONFIG_FAULT: return "CONFIG_FAULT";
    }
    return "?";
}

namespace {
// §4.3 RECOVER backoff: 100, 200, 400, 800, 1000 ms, then every 1 s.
int64_t backoffNs(int idx) {
    static const int64_t kSteps[] = {ms(100), ms(200), ms(400), ms(800), ms(1000)};
    return kSteps[std::min(idx, 4)];
}
}  // namespace

StateMachine::StateMachine(Deps deps, HalConfigInputs config, FixedTiming timing)
    : d_(deps), cfg_(std::move(config)), t_(timing) {
    if (cfg_.vendor) {
        frameTimeoutNs_ = ms(cfg_.vendor->frameTimeoutMs);
        accOffReleaseNs_ = ms(cfg_.vendor->accOffReleaseMs);
    }
}

void StateMachine::start() {
    if (started_) return;
    started_ = true;
    const int64_t now = d_.clock.boottimeNs();
    bootMinusMono_ = now - d_.clock.monotonicNs();
    if (!cfg_.vendor || !cfg_.dt || cfg_.maxWidth == 0 || cfg_.maxHeight == 0) {
        std::string why = !cfg_.vendor ? "vendor: " + cfg_.vendorError
                          : !cfg_.dt   ? "dt: " + cfg_.dtError
                                       : std::string("no maximum frame size");
        d_.log.append(now, EventKind::ERROR, "config_fault " + why);
        enter(Phase::CONFIG_FAULT, StateReason::CONFIG_FAULT);
        return;
    }
    enter(Phase::INIT, StateReason::NONE);
    evaluate();
}

// ---- helpers -----------------------------------------------------------------------------------------------

bool StateMachine::asserted(bool physicalHigh) const {
    return cfg_.dt->polarity == Polarity::ACTIVE_LOW ? !physicalHigh : physicalHigh;
}

bool StateMachine::reverseWanted() const {
    return phase_ != Phase::CONFIG_FAULT && lineAsserted_ && !accReleased_;
}

bool StateMachine::streamPhase() const {
    return phase_ == Phase::STARTING || phase_ == Phase::STREAMING || phase_ == Phase::NO_SIGNAL;
}

ReverseState StateMachine::mapped() const {
    switch (phase_) {
        case Phase::INIT: return ReverseState::INIT;
        case Phase::IDLE: return ReverseState::OFF;
        case Phase::STARTING: return ReverseState::STARTING;
        case Phase::STREAMING: return ReverseState::LIVE;
        case Phase::NO_SIGNAL: return ReverseState::NO_SIGNAL;
        case Phase::STOPPING: return ReverseState::OFF;
        case Phase::RECOVER: return reverseWanted() ? ReverseState::FAULT : ReverseState::OFF;
        case Phase::CONFIG_FAULT: return ReverseState::FAULT;
    }
    return ReverseState::FAULT;
}

void StateMachine::publishCurrent(StateReason reason, bool force) {
    const ReverseState s = mapped();
    if (!force && havePublished_ && s == pubState_) return;
    const int64_t now = d_.clock.boottimeNs();
    havePublished_ = true;
    pubState_ = s;
    pubReason_ = reason;
    lastPublishNs_ = now;
    d_.listener.onState(s, reason, now);
    d_.log.append(now, EventKind::STATE,
                  std::string(toString(s)) + " reason=" + toString(reason) + " phase=" + toString(phase_));
}

int32_t nextStreamGen(int32_t gen) { return gen <= 0 || gen == INT32_MAX ? 1 : gen + 1; }

bool StateMachine::geometryKnown() const {
    return tp_ && tp_->signal && tp_->standard != VideoStandard::UNKNOWN && tp_->width != 0 && tp_->height != 0 &&
           link_ && tp_->width <= cfg_.maxWidth && tp_->height <= cfg_.maxHeight;
}

std::optional<StreamGeometry> StateMachine::geometry() {
    if (!tp_ || !tp_->signal || tp_->standard == VideoStandard::UNKNOWN || tp_->width == 0 || tp_->height == 0 ||
        !link_)
        return std::nullopt;
    if (tp_->width > cfg_.maxWidth || tp_->height > cfg_.maxHeight) {
        if (!geometryOversizeLogged_) {
            geometryOversizeLogged_ = true;
            d_.log.append(d_.clock.boottimeNs(), EventKind::ERROR,
                          "size_exceeds_buffers " + std::to_string(tp_->width) + "x" + std::to_string(tp_->height));
        }
        return std::nullopt;
    }
    geometryOversizeLogged_ = false;
    StreamGeometry g;
    g.standard = tp_->standard;
    g.width = tp_->width;
    g.height = tp_->height;
    g.link = *link_;
    return g;
}

void StateMachine::submit(const CaptureCommand& c) {
    ++outstanding_;
    d_.capture.submit(c);
}

void StateMachine::requestStreamOn() {
    const std::optional<StreamGeometry> g = geometry();
    if (!g) return;
    if (streamCommandedOn_) requestStreamOff();
    gen_ = nextStreamGen(gen_);
    streamGeometry_ = *g;
    d_.frames.openGate(gen_);
    CaptureCommand c;
    c.type = CaptureCommand::Type::STREAM_ON;
    c.streamGen = gen_;
    c.geometry = *g;
    submit(c);
    streamCommandedOn_ = true;
    lastRestartNs_ = d_.clock.boottimeNs();
    // The progress watchdog is not re-armed here: a restart queued behind a stuck ioctl must not hide the stall.
}

void StateMachine::requestStreamOff() {
    d_.frames.closeGate();  // from here on no frame of the old generation is sent
    if (!streamCommandedOn_) return;
    CaptureCommand c;
    c.type = CaptureCommand::Type::STREAM_OFF;
    c.streamGen = gen_;
    submit(c);
    streamCommandedOn_ = false;
}

void StateMachine::streamFailure() {
    ++failures_;
    if (failures_ >= t_.maxStreamFailures) {
        d_.log.append(d_.clock.boottimeNs(), EventKind::ERROR, "stream_failures " + std::to_string(failures_));
        enterRecover(StateReason::RECOVERING, false);
        return;
    }
    if (phase_ == Phase::STREAMING) enter(Phase::NO_SIGNAL, StateReason::STALE);
    if (streamPhase() && outstanding_ == 0) {
        requestStreamOn();
        ++stats_.streamRestarts;
    }
}

// ---- transitions -------------------------------------------------------------------------------------------

void StateMachine::enter(Phase p, StateReason reason) {
    const int64_t now = d_.clock.boottimeNs();
    const Phase from = phase_;
    const int64_t fromEnterNs = phaseEnterNs_;
    phase_ = p;
    phaseEnterNs_ = now;
    switch (p) {
        case Phase::INIT: {
            publishCurrent(reason, false);
            if (gpioHeld_) {  // re-request the line (after resume, §6), so its level is read fresh
                d_.gpio.release();
                gpioHeld_ = false;
            }
            if (!d_.gpio.request()) {
                d_.log.append(now, EventKind::ERROR, "init_failed step=gpio_request");
                enterRecover(StateReason::RECOVERING, false, true);
                return;
            }
            gpioHeld_ = true;
            const std::optional<bool> level = d_.gpio.readPhysicalHigh();
            tp_ = d_.tp.readStatus();
            link_ = d_.tp.readLink();
            if (!level || !tp_ || !link_) {
                d_.log.append(now, EventKind::ERROR,
                              std::string("init_failed step=") + (!level ? "gpio_read" : !tp_ ? "tp_status" : "tp_link"));
                enterRecover(StateReason::RECOVERING, false, !level);
                return;
            }
            lineAsserted_ = cfg_.dt->source == ReverseSource::GPIO ? asserted(*level) : tp_->signal;
            CaptureCommand c;
            c.type = CaptureCommand::Type::OPEN;
            submit(c);
            openCommanded_ = true;
            return;
        }
        case Phase::IDLE:
            d_.frames.closeGate();
            presentLoggedForLive_ = false;
            if (reverseWanted()) {
                enter(Phase::STARTING, StateReason::EDGE);
                return;
            }
            publishCurrent(reason, false);
            return;
        case Phase::STARTING:
            publishCurrent(reason, false);
            failures_ = 0;
            requestStreamOn();  // waits for signal=1 and a known geometry if they are not there yet
            return;
        case Phase::STREAMING: {
            failures_ = 0;
            backoffIdx_ = 0;
            presentLoggedForLive_ = false;
            const FramePath::Snapshot s = d_.frames.snapshot();
            if (from == Phase::STARTING) {
                // First frame after the edge: the CAM-R1 latency.
                stats_.lastFirstFrameNs = s.firstValidNs;
                d_.log.append(now, EventKind::FIRST_FRAME,
                              "gen=" + std::to_string(gen_) + " since=edge latency_ms=" +
                                  std::to_string((s.firstValidNs - stats_.lastEdgeNs) / kNsPerMs));
            } else {
                // Back from NO_SIGNAL: the first valid frame of this LIVE period, measured from the NO_SIGNAL entry.
                const int64_t first = s.firstValidNs > fromEnterNs ? s.firstValidNs : s.lastValidNs;
                d_.log.append(now, EventKind::FIRST_FRAME,
                              "gen=" + std::to_string(gen_) + " since=no_signal latency_ms=" +
                                  std::to_string((first - fromEnterNs) / kNsPerMs));
            }
            publishCurrent(reason, false);
            return;
        }
        case Phase::NO_SIGNAL:
            if (reason == StateReason::SIGNAL) requestStreamOff();  // signal lost or geometry change (§4.2)
            lastRestartNs_ = now;
            publishCurrent(reason, false);
            return;
        case Phase::STOPPING:
            requestStreamOff();
            publishCurrent(reason, reason == StateReason::ACC_OFF);
            if (outstanding_ == 0) enter(Phase::IDLE, reason);
            return;
        case Phase::RECOVER:
            return;  // enterRecover() only
        case Phase::CONFIG_FAULT:
            (void)from;
            d_.frames.closeGate();
            publishCurrent(StateReason::CONFIG_FAULT, false);
            return;
    }
}

void StateMachine::enterRecover(StateReason reason, bool immediate, bool gpioFailed) {
    const int64_t now = d_.clock.boottimeNs();
    phase_ = Phase::RECOVER;
    phaseEnterNs_ = now;
    requestStreamOff();
    if (openCommanded_) {
        CaptureCommand c;
        c.type = CaptureCommand::Type::CLOSE;
        submit(c);
        openCommanded_ = false;
    }
    // The line stays requested unless it is what failed: a capture fault must not hide a reverse release, or the
    // no-signal screen would stay up for as long as a stuck ioctl lasts. INIT re-requests it anyway.
    if (gpioFailed && gpioHeld_) {
        d_.gpio.release();
        gpioHeld_ = false;
    }
    if (immediate) {
        recoverAtNs_ = now;
    } else {
        recoverAtNs_ = now + backoffNs(backoffIdx_);
        if (backoffIdx_ < 5) ++backoffIdx_;
    }
    publishCurrent(reason, true);
}

// ---- inputs ------------------------------------------------------------------------------------------------

bool StateMachine::checkResume() {
    const int64_t now = d_.clock.boottimeNs();
    const int64_t bmm = now - d_.clock.monotonicNs();
    const bool resumed = bmm - bootMinusMono_ > t_.resumeJumpNs;
    bootMinusMono_ = bmm;
    if (!resumed || phase_ == Phase::CONFIG_FAULT) return false;
    d_.log.append(now, EventKind::ERROR, "resume_detected");
    enterRecover(StateReason::RECOVERING, true);
    return true;
}

void StateMachine::onLineEvent(bool physicalHigh, int64_t eventNs) {
    if (!started_ || phase_ == Phase::CONFIG_FAULT || cfg_.dt->source != ReverseSource::GPIO) return;
    checkResume();  // a pre-suspend geometry must never be streamed for an edge that woke us
    const bool a = asserted(physicalHigh);
    stats_.lastEdgeNs = eventNs;
    d_.log.append(eventNs, EventKind::EDGE,
                  std::string("level=") + (physicalHigh ? "1" : "0") + " asserted=" + (a ? "1" : "0") +
                      (accReleased_ ? " ignored=acc_off" : ""));
    if (a != lineAsserted_) {
        lineAsserted_ = a;
        if (!accReleased_) {
            if (phase_ == Phase::IDLE && a) enter(Phase::STARTING, StateReason::EDGE);
            else if (streamPhase() && !a) enter(Phase::STOPPING, StateReason::EDGE);
            else if (phase_ == Phase::RECOVER) publishCurrent(StateReason::EDGE, false);
        }
    }
    evaluate();
}

void StateMachine::onLineError() {
    if (!started_ || phase_ == Phase::CONFIG_FAULT) return;
    checkResume();
    if (phase_ == Phase::RECOVER) {
        evaluate();
        return;
    }
    d_.log.append(d_.clock.boottimeNs(), EventKind::ERROR, "gpio_line_error");
    enterRecover(StateReason::RECOVERING, false, true);
    evaluate();
}

void StateMachine::onTpChanged() {
    if (!started_ || phase_ == Phase::CONFIG_FAULT) return;
    checkResume();
    const int64_t now = d_.clock.boottimeNs();
    std::optional<Tp2850Status> st = d_.tp.readStatus();
    if (!st) {
        d_.log.append(now, EventKind::ERROR, "tp2850_status_unreadable");
        st = Tp2850Status{};  // treated as signal lost
    }
    const bool hadSignal = tp_ && tp_->signal;
    tp_ = st;
    if (hadSignal != st->signal)
        d_.log.append(now, EventKind::STATE, std::string("tp2850 signal=") + (st->signal ? "1" : "0") +
                                                 " standard=" + toString(st->standard));

    if (cfg_.dt->source == ReverseSource::VIDEO_SIGNAL && phase_ != Phase::INIT && phase_ != Phase::RECOVER) {
        const bool a = st->signal;
        if (a != lineAsserted_) {
            lineAsserted_ = a;
            stats_.lastEdgeNs = now;
            if (!accReleased_) {
                if (phase_ == Phase::IDLE && a) enter(Phase::STARTING, StateReason::EDGE);
                else if (streamPhase() && !a) enter(Phase::STOPPING, StateReason::EDGE);
            }
        }
    }

    if (streamPhase()) {
        const std::optional<StreamGeometry> g = geometry();
        // A geometry that becomes unusable (unknown standard, oversize, unreadable link) is a change too: DCAM must
        // never keep streaming into buffers sized for the old one.
        const bool changed = streamCommandedOn_ && (!g || !(*g == streamGeometry_));
        if (phase_ == Phase::STREAMING && (!st->signal || changed)) {
            enter(Phase::NO_SIGNAL, StateReason::SIGNAL);
        } else if (!st->signal || changed) {
            requestStreamOff();
        }
        // STARTING, or NO_SIGNAL with the stream off: start as soon as signal=1 and the geometry is known.
        if ((phase_ == Phase::STARTING || phase_ == Phase::NO_SIGNAL) && !streamCommandedOn_ && g &&
            outstanding_ == 0) {
            requestStreamOn();
            if (phase_ == Phase::NO_SIGNAL) ++stats_.streamRestarts;
        }
    }
    evaluate();
}

void StateMachine::onAcc(AccInput acc) {
    if (!started_) return;
    checkResume();
    const int64_t now = d_.clock.boottimeNs();
    if (acc == AccInput::OFF) {
        if (acc_ != AccInput::OFF) {
            acc_ = AccInput::OFF;
            accOffSinceNs_ = now;
        }
    } else {
        // ON, or fytmcud absent/dead → treated as ON so the camera stays available (§4.3).
        const bool wasReleased = accReleased_;
        acc_ = acc;
        accReleased_ = false;
        if (wasReleased && phase_ == Phase::CONFIG_FAULT) {
            d_.log.append(now, EventKind::ACC_RELEASE, "cleared config_fault");
            publishCurrent(StateReason::CONFIG_FAULT, true);
        } else if (wasReleased) {
            d_.log.append(now, EventKind::ACC_RELEASE, std::string("cleared by ") + (acc == AccInput::ON ? "acc_on" : "fytmcud_unavailable"));
            // A line already asserted is handled like a fresh edge.
            if (phase_ == Phase::IDLE && lineAsserted_) enter(Phase::STARTING, StateReason::EDGE);
            else if (phase_ == Phase::RECOVER) publishCurrent(StateReason::RECOVERING, false);
        }
    }
    evaluate();
}

void StateMachine::onCaptureResult(const CaptureResult& r) {
    if (!started_) return;
    checkResume();
    // Only replies to a submitted command settle it; STREAM_ERROR is an unsolicited event from a running stream.
    if (r.type != CaptureResult::Type::STREAM_ERROR && outstanding_ > 0) --outstanding_;
    const int64_t now = d_.clock.boottimeNs();
    switch (r.type) {
        case CaptureResult::Type::OPENED:
            if (phase_ == Phase::INIT) {
                if (r.ok) {
                    enter(Phase::IDLE, StateReason::NONE);
                } else {
                    d_.log.append(now, EventKind::ERROR, "init_failed step=capture_open");
                    enterRecover(StateReason::RECOVERING, false);
                }
            }
            break;
        case CaptureResult::Type::CLOSED:
            break;
        case CaptureResult::Type::STREAM_ON:
            if (r.streamGen != gen_ || !streamCommandedOn_) break;  // superseded; FIFO turns it off again
            if (r.ok) {
                stats_.lastStreamOnNs = r.timeNs;
                d_.log.append(now, EventKind::STREAM_ON,
                              "gen=" + std::to_string(gen_) + " " + toString(streamGeometry_.standard) + " " +
                                  std::to_string(streamGeometry_.width) + "x" + std::to_string(streamGeometry_.height));
            } else {
                d_.frames.closeGate();
                streamCommandedOn_ = false;
                d_.log.append(now, EventKind::ERROR, "stream_on_failed gen=" + std::to_string(r.streamGen));
                if (streamPhase()) streamFailure();
            }
            break;
        case CaptureResult::Type::STREAM_OFF:
            d_.log.append(now, EventKind::STREAM_OFF, "gen=" + std::to_string(r.streamGen));
            break;
        case CaptureResult::Type::STREAM_ERROR:
            if (r.streamGen != gen_ || !streamCommandedOn_ || !streamPhase()) break;
            d_.log.append(now, EventKind::ERROR, "stream_error gen=" + std::to_string(r.streamGen));
            requestStreamOff();
            streamFailure();
            break;
    }
    evaluate();
}

void StateMachine::onPresented(int32_t frameId, int64_t presentNs) {
    stats_.lastPresentNs = presentNs;
    if (phase_ == Phase::STREAMING && !presentLoggedForLive_) {
        presentLoggedForLive_ = true;  // one PRESENT line per LIVE period; every present would flood the ring
        d_.log.append(presentNs, EventKind::PRESENT,
                      "id=" + std::to_string(frameId) + " edge_to_present_ms=" +
                          std::to_string((presentNs - stats_.lastEdgeNs) / kNsPerMs));
    }
}

void StateMachine::onTimer() { evaluate(); }

// ---- time-based rules --------------------------------------------------------------------------------------

void StateMachine::evaluate() {
    if (!started_) return;
    // §6 resume detection: CLOCK_BOOTTIME − CLOCK_MONOTONIC grew by more than 1 s.
    checkResume();
    const int64_t now = d_.clock.boottimeNs();
    if (phase_ == Phase::CONFIG_FAULT) {
        // The ACC bound holds here too: after acc_off_release_ms the fault is republished with reason ACC_OFF, which
        // makes every client drop its display request (§5.2). FAULT stays the state (the banner keys on it).
        if (acc_ == AccInput::OFF && !accReleased_ && now - accOffSinceNs_ >= accOffReleaseNs_) {
            accReleased_ = true;
            d_.log.append(now, EventKind::ACC_RELEASE, "config_fault after_ms=" +
                                                           std::to_string((now - accOffSinceNs_) / kNsPerMs));
            publishCurrent(StateReason::ACC_OFF, true);
        }
        if (now - lastPublishNs_ >= t_.keepaliveNs) {
            lastPublishNs_ = now;
            d_.listener.onState(pubState_, StateReason::KEEPALIVE, now);
        }
        return;
    }

    // §4.3 ACC rule.
    if (acc_ == AccInput::OFF && !accReleased_ && now - accOffSinceNs_ >= accOffReleaseNs_) {
        accReleased_ = true;
        d_.log.append(now, EventKind::ACC_RELEASE, "after_ms=" + std::to_string((now - accOffSinceNs_) / kNsPerMs));
        if (streamPhase()) {
            enter(Phase::STOPPING, StateReason::ACC_OFF);
        } else if (phase_ != Phase::INIT) {
            publishCurrent(StateReason::ACC_OFF, true);
        }
    }

    const FramePath::Snapshot s = d_.frames.snapshot();

    // §4.4 capture progress watchdog, while a stream should be running with signal present.
    const bool watch = streamPhase() && streamCommandedOn_ && tp_ && tp_->signal;
    if (!watch || !progressWatch_ || s.progress != lastProgress_) lastProgressChangeNs_ = now;
    progressWatch_ = watch;
    lastProgress_ = s.progress;
    const int64_t stall = now - lastProgressChangeNs_;

    switch (phase_) {
        case Phase::INIT:
            if (now - phaseEnterNs_ >= t_.opTimeoutNs) {
                d_.log.append(now, EventKind::ERROR, "capture_stuck step=open");
                enterRecover(StateReason::CAPTURE_STUCK, false);
            }
            break;
        case Phase::IDLE:
            break;
        case Phase::STARTING:
            if (s.gateGen == gen_ && gen_ != 0 && s.lastValidNs > 0 && s.lastValidNs >= phaseEnterNs_) {
                enter(Phase::STREAMING, StateReason::SIGNAL);
            } else if (now - phaseEnterNs_ >= t_.startTimeoutNs) {
                enter(Phase::NO_SIGNAL, tp_ && tp_->signal ? StateReason::STALE : StateReason::SIGNAL);
            } else if (!streamCommandedOn_ && outstanding_ == 0 && geometry()) {
                // A failed or errored stream whose commands have drained: start again now, not at the 1.5 s timeout.
                requestStreamOn();
                ++stats_.streamRestarts;
            }
            break;
        case Phase::STREAMING:
            if (s.gateGen != gen_ || now - s.lastValidNs >= frameTimeoutNs_) {
                enter(Phase::NO_SIGNAL, StateReason::STALE);
            } else if (s.dropRunStartNs != 0 && now - s.dropRunStartNs >= t_.dropFaultNs) {
                d_.log.append(now, EventKind::ERROR, "buffer_starvation");
                enter(Phase::NO_SIGNAL, StateReason::STALE);
            }
            break;
        case Phase::NO_SIGNAL:
            if (tp_ && tp_->signal && s.gateGen == gen_ && gen_ != 0 && s.lastValidNs > phaseEnterNs_) {
                enter(Phase::STREAMING, StateReason::SIGNAL);
            } else if (outstanding_ == 0 && geometry() &&
                       (!streamCommandedOn_ || now - lastRestartNs_ >= t_.restartPeriodNs)) {
                requestStreamOn();
                ++stats_.streamRestarts;
            }
            break;
        case Phase::STOPPING:
            if (outstanding_ == 0) {
                enter(Phase::IDLE, pubReason_);
            } else if (now - phaseEnterNs_ >= t_.opTimeoutNs) {
                d_.log.append(now, EventKind::ERROR, "capture_stuck step=stream_off");
                enterRecover(StateReason::CAPTURE_STUCK, false);
            }
            break;
        case Phase::RECOVER:
            if (now >= recoverAtNs_ && outstanding_ == 0) enter(Phase::INIT, StateReason::RECOVERING);
            break;
        case Phase::CONFIG_FAULT:
            break;
    }

    if (watch && streamPhase() && stall >= t_.progressStallNs) {
        if (stall >= t_.captureStuckNs) {
            d_.log.append(now, EventKind::ERROR, "capture_stuck stall_ms=" + std::to_string(stall / kNsPerMs));
            enterRecover(StateReason::CAPTURE_STUCK, false);
        } else if (phase_ != Phase::NO_SIGNAL) {
            enter(Phase::NO_SIGNAL, StateReason::CAPTURE_STUCK);
        }
    }

    logBursts(now, s);
    syncWakeLock(now);

    if (now - lastPublishNs_ >= t_.keepaliveNs) {
        lastPublishNs_ = now;
        d_.listener.onState(pubState_, StateReason::KEEPALIVE, now);
    }
}

bool StateMachine::wantWakeLock() const {
    return phase_ != Phase::CONFIG_FAULT && !accReleased_ && (reverseWanted() || phase_ == Phase::STOPPING);
}

void StateMachine::syncWakeLock(int64_t now) {
    const bool want = wantWakeLock();
    if (want && !wakeHeld_) {
        if (now - lastWakeTryNs_ >= t_.wakeRetryNs) {
            lastWakeTryNs_ = now;
            wakeHeld_ = d_.wakeLock.acquire();
        }
    } else if (!want && wakeHeld_) {
        d_.wakeLock.release();
        wakeHeld_ = false;
    }
}

void StateMachine::logBursts(int64_t now, const FramePath::Snapshot& s) {
    stats_.framesStale = s.framesStale;
    stats_.framesDropped = s.framesDropped;
    if (now - lastBurstLogNs_ < ms(1000)) return;
    bool logged = false;
    if (s.framesStale != lastStaleLogged_) {
        d_.log.append(now, EventKind::STALE_BURST, "count=" + std::to_string(s.framesStale - lastStaleLogged_));
        lastStaleLogged_ = s.framesStale;
        logged = true;
    }
    if (s.framesDropped != lastDroppedLogged_) {
        d_.log.append(now, EventKind::DROP_BURST, "count=" + std::to_string(s.framesDropped - lastDroppedLogged_));
        lastDroppedLogged_ = s.framesDropped;
        logged = true;
    }
    if (logged) lastBurstLogNs_ = now;
}

int64_t StateMachine::nextDeadlineNs() const {
    const int64_t now = d_.clock.boottimeNs();
    int64_t next = lastPublishNs_ + t_.keepaliveNs;
    auto at = [&](int64_t t) { next = std::min(next, std::max(t, now)); };
    if (acc_ == AccInput::OFF && !accReleased_) at(accOffSinceNs_ + accOffReleaseNs_);
    if (phase_ == Phase::CONFIG_FAULT) return next;
    if (!wakeHeld_ && wantWakeLock()) at(lastWakeTryNs_ + t_.wakeRetryNs);
    const FramePath::Snapshot s = d_.frames.snapshot();
    switch (phase_) {
        case Phase::INIT:
        case Phase::STOPPING: at(phaseEnterNs_ + t_.opTimeoutNs); break;
        case Phase::STARTING: at(phaseEnterNs_ + t_.startTimeoutNs); break;
        case Phase::STREAMING:
            at(s.lastValidNs + frameTimeoutNs_);
            if (s.dropRunStartNs) at(s.dropRunStartNs + t_.dropFaultNs);
            break;
        // Only deadlines evaluate() can act on: a restart needs no command in flight and a usable geometry, and
        // RECOVER waits for the capture thread to answer. Otherwise the timer would fire at `now` forever.
        case Phase::NO_SIGNAL:
            if (outstanding_ == 0 && geometryKnown()) at(lastRestartNs_ + t_.restartPeriodNs);
            break;
        case Phase::RECOVER:
            if (outstanding_ == 0) at(recoverAtNs_);
            break;
        default: break;
    }
    const bool watch = streamPhase() && streamCommandedOn_ && tp_ && tp_->signal;
    if (watch && progressWatch_)
        at(lastProgressChangeNs_ + (phase_ == Phase::NO_SIGNAL ? t_.captureStuckNs : t_.progressStallNs));
    return next;
}

Stats StateMachine::stats() const {
    Stats s = stats_;
    const FramePath::Snapshot f = d_.frames.snapshot();
    s.framesStale = f.framesStale;
    s.framesDropped = f.framesDropped;
    return s;
}

}  // namespace reversecam
