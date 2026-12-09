#include "ConsumerWatchdog.h"

#include <algorithm>
#include <string>

namespace reversecam {
namespace view {

ConsumerWatchdog::ConsumerWatchdog(const Clock& clock, Compositor& compositor, FrameReturner& hal,
                                   PowerManagerClient& pm, EventLog* log, ConsumerTiming timing)
    : clock_(clock), comp_(compositor), hal_(hal), power_(pm), log_(log), t_(timing) {}

void ConsumerWatchdog::log(EventKind k, const std::string& s) {
    if (log_) log_->append(clock_.boottimeNs(), k, "view " + s);
}

void ConsumerWatchdog::start() {
    sfConnected_ = comp_.connect();  // layer exists hidden from start-up, so showing it needs no allocation
    mode_ = Mode::HIDDEN;
    if (!sfConnected_) log(EventKind::ERROR, "surfaceflinger_connect_failed");
}

// ---- rules -------------------------------------------------------------------------------------------------

// The last HAL state on its own. FAULT with CONFIG_FAULT is a banner case for LibreHU, not a reverse: it is hidden
// with no display request unless this HAL instance had already shown an active reverse. Reason ACC_OFF always
// releases (§5.2).
bool ConsumerWatchdog::stateActive() const {
    if (!haveState_ || reason_ == StateReason::ACC_OFF) return false;
    switch (state_) {
        case ReverseState::STARTING:
        case ReverseState::LIVE:
        case ReverseState::NO_SIGNAL: return true;
        case ReverseState::FAULT: return reason_ != StateReason::CONFIG_FAULT || activeSeen_;
        default: return false;
    }
}

bool ConsumerWatchdog::active() const {
    if (dead_ || silent_) return goneWasActive_ && !goneExpired_;
    return stateActive();
}

// V1's state part. Frames are shown only while the HAL says STARTING or LIVE (NO_SIGNAL means the no-signal
// screen, §4.3), never while it is silent (V4: its control thread may be hung while the capture thread still
// sends), and after a binder death only from a newly connected instance.
bool ConsumerWatchdog::framesAllowed() const {
    if (displayFault_ || !sfConnected_ || silent_) return false;
    if (dead_) return halConnected_ && goneWasActive_ && !goneExpired_;
    return haveState_ && reason_ != StateReason::ACC_OFF &&
           (state_ == ReverseState::STARTING || state_ == ReverseState::LIVE);
}

// A replaced camera buffer goes back to the HAL only when the replacing transaction has completed (its buffer was
// latched, so the old one is no longer scanned out); without a replacing transaction it goes back at once.
void ConsumerWatchdog::returnShown(TxId replacingTx) {
    if (shownFrame_ && halConnected_) {
        if (replacingTx != 0) retire_[replacingTx].push_back(*shownFrame_);
        else hal_.doneWithFrame(*shownFrame_);
    }
    shownFrame_.reset();
}

void ConsumerWatchdog::retireUpTo(TxId tx) {
    while (!retire_.empty() && retire_.begin()->first <= tx) {
        if (halConnected_)
            for (const int32_t id : retire_.begin()->second) hal_.doneWithFrame(id);
        retire_.erase(retire_.begin());
    }
}

// A stalled or dead compositor may still scan out the shown buffer and any buffer whose replacement never
// latched. They stay with reverseview until a transaction submitted after this point completes, or the HAL dies.
void ConsumerWatchdog::retainForFault() {
    if (shownFrame_) faultRetained_.push_back(*shownFrame_);
    shownFrame_.reset();
    for (const auto& r : retire_) faultRetained_.insert(faultRetained_.end(), r.second.begin(), r.second.end());
    retire_.clear();
}

void ConsumerWatchdog::releaseRetained() {
    if (halConnected_)
        for (const int32_t id : faultRetained_) hal_.doneWithFrame(id);
    faultRetained_.clear();
}

size_t ConsumerWatchdog::retainedBuffers() const { return faultRetained_.size(); }

void ConsumerWatchdog::track(TxId tx, int64_t now, std::optional<int32_t> frameId) {
    if (tx != 0) pending_[tx] = Pending{now, frameId};
}

void ConsumerWatchdog::setMode(Mode m, int64_t now) {
    if (!sfConnected_) {
        mode_ = Mode::HIDDEN;
        return;  // nothing can be shown; buffers were retained when the compositor went away
    }
    const TxId tx = m == Mode::HIDDEN ? comp_.hide() : comp_.showNoSignal();
    returnShown(tx);  // the camera buffer is never shown again once replaced
    mode_ = m;
    if (tx == 0) {
        log(EventKind::ERROR, "transaction_failed");
        if (!displayFault_) enterDisplayFault(now);
        return;
    }
    track(tx, now, std::nullopt);
    if (displayFault_) recoveryTx_.insert(tx);
}

void ConsumerWatchdog::apply(int64_t now) {
    Mode desired = Mode::NO_SIGNAL;
    if (!active()) {
        desired = Mode::HIDDEN;
    } else if (mode_ == Mode::LIVE && framesAllowed() && now - lastV1Ns_ < t_.noFrameNs) {
        desired = Mode::LIVE;
    }
    if (desired != mode_) setMode(desired, now);
    power_.update(active(), now);
}

void ConsumerWatchdog::enterGone(int64_t now, bool dead, bool wasActive, const char* why) {
    const bool was = dead_ || silent_;
    if (dead) dead_ = true;
    else silent_ = true;
    if (!was) {
        goneStartNs_ = now;
        goneExpired_ = false;
        goneWasActive_ = wasActive;  // a HAL lost while OFF stays hidden and never wakes the screen
    }
    log(EventKind::STATE, std::string("hal_gone why=") + why + (goneWasActive_ ? "" : " hidden=1"));
    if (mode_ == Mode::LIVE) setMode(active() ? Mode::NO_SIGNAL : Mode::HIDDEN, now);  // never the last frame
    apply(now);
}

void ConsumerWatchdog::enterDisplayFault(int64_t now) {
    displayFault_ = true;
    log(EventKind::ERROR, "display_fault");
    pending_.clear();  // fences of the stalled client no longer count
    retainForFault();
    // Release the display wake lock and stop the wake-up loop. reverseview never calls goToSleep or a power mode;
    // what the panel does next is PowerManager's and the composer's decision (K5, RV-SF1).
    power_.setDisabled(true);
    power_.update(false, now);
    mode_ = active() ? Mode::NO_SIGNAL : Mode::HIDDEN;
    if (!comp_.connectFresh()) {
        log(EventKind::ERROR, "display_fault fresh_client_failed");
        return;
    }
    const TxId tx = active() ? comp_.showNoSignal() : comp_.hide();  // the one attempt on a fresh client
    if (tx != 0) {
        recoveryTx_.insert(tx);
        track(tx, now, std::nullopt);
    }
}

// ---- inputs ------------------------------------------------------------------------------------------------

void ConsumerWatchdog::onHalConnected() {
    halConnected_ = true;
    lastStateRxNs_ = clock_.boottimeNs();
}

void ConsumerWatchdog::onHalDied() {
    const int64_t now = clock_.boottimeNs();
    const bool wasActive = active();
    halConnected_ = false;  // its buffers are gone with it; nothing is returned to a dead HAL
    retire_.clear();
    faultRetained_.clear();
    shownFrame_.reset();
    maxGen_ = 0;  // a new HAL instance counts generations from the start again
    activeSeen_ = false;
    log(EventKind::STATE, "hal_died");
    enterGone(now, true, wasActive, "binder_death");
    silent_ = false;  // V4 is about a live binder; the death supersedes it (the 10 s window keeps running)
    apply(now);
}

void ConsumerWatchdog::onState(ReverseState s, StateReason r, int64_t /*halTimeNs*/) {
    const int64_t now = clock_.boottimeNs();
    const bool wasActive = active();
    lastStateRxNs_ = now;
    halConnected_ = true;
    silent_ = false;  // any state message ends V4
    const bool keepalive = r == StateReason::KEEPALIVE && haveState_ && s == state_;
    if (!keepalive) {
        state_ = s;
        reason_ = r == StateReason::KEEPALIVE ? StateReason::NONE : r;
        haveState_ = true;
        if (s == ReverseState::INIT) {
            activeSeen_ = false;
            if (wasActive && !dead_) enterGone(now, true, true, "init_after_active");  // V3
        } else if (s == ReverseState::STARTING || s == ReverseState::LIVE || s == ReverseState::NO_SIGNAL) {
            activeSeen_ = true;
        }
    }
    if (state_ != ReverseState::INIT) dead_ = false;  // V3 ends when the HAL publishes a real state
    if (!dead_ && !silent_) goneExpired_ = false;
    apply(now);
}

void ConsumerWatchdog::onFrame(const Frame& f) {
    const int64_t now = clock_.boottimeNs();
    if (f.streamGen > maxGen_) maxGen_ = f.streamGen;
    const bool ok = framesAllowed() && f.streamGen == maxGen_ && f.captureNs > lastPresentedCaptureNs_ &&
                    f.captureNs <= now && now - f.captureNs <= t_.maxFrameAgeNs;  // V1
    if (!ok) {
        hal_.doneWithFrame(f.id);  // returned unshown
        return;
    }
    const TxId tx = comp_.showFrame(f);
    if (tx == 0) {
        hal_.doneWithFrame(f.id);
        log(EventKind::ERROR, "transaction_failed");
        enterDisplayFault(now);
        return;
    }
    returnShown(tx);
    track(tx, now, f.id);
    shownFrame_ = f.id;
    lastPresentedCaptureNs_ = f.captureNs;
    lastV1Ns_ = now;
    mode_ = Mode::LIVE;
    // V3 after binder death: a frame of the new instance that passes V1 shows the HAL is back. (Never reached in V4:
    // framesAllowed() refuses frames from a silent HAL, so they cannot extend its bound.)
    if (dead_) goneStartNs_ = now;
    power_.update(active(), now);
}

void ConsumerWatchdog::onTransactionComplete(TxId tx, int64_t presentNs) {
    const int64_t now = clock_.boottimeNs();
    const auto it = pending_.find(tx);
    if (it == pending_.end()) return;  // an abandoned client, or already handled
    const int64_t latency = now - it->second.submitNs;
    if (latency > t_.fenceLateNs) log(EventKind::ERROR, "present_late ms=" + std::to_string(latency / kNsPerMs));
    lastFenceNs_ = now;
    if (it->second.frameId && halConnected_) hal_.reportPresented(*it->second.frameId, presentNs);
    pending_.erase(it);
    retireUpTo(tx);
    releaseRetained();  // every tracked transaction was submitted after the last fault or SurfaceFlinger death
    if (displayFault_ && recoveryTx_.count(tx)) {
        displayFault_ = false;
        recoveryTx_.clear();
        power_.setDisabled(false);
        log(EventKind::STATE, "display_fault_cleared");
        apply(now);
    }
}

void ConsumerWatchdog::onSurfaceFlingerDied() {
    const int64_t now = clock_.boottimeNs();
    log(EventKind::ERROR, "surfaceflinger_died");
    sfConnected_ = false;
    pending_.clear();
    lastFenceNs_ = now;
    retainForFault();  // the composer may still show the last buffer until the new SurfaceFlinger composes
    mode_ = Mode::HIDDEN;
}

void ConsumerWatchdog::onSurfaceFlingerReconnected() {
    const int64_t now = clock_.boottimeNs();
    if (!comp_.connect()) {
        log(EventKind::ERROR, "surfaceflinger_connect_failed");
        return;
    }
    sfConnected_ = true;
    lastFenceNs_ = now;
    mode_ = Mode::HIDDEN;  // the new layer starts hidden
    // Re-apply the current state, but never the last camera frame: an active state starts from no-signal.
    if (active()) {
        setMode(Mode::NO_SIGNAL, now);
    } else if (displayFault_) {
        setMode(Mode::HIDDEN, now);  // a completed transaction is still needed to clear the fault
        mode_ = Mode::HIDDEN;
    }
    apply(now);
}

void ConsumerWatchdog::onPowerManagerPublished() {
    power_.onPowerManagerPublished();
    apply(clock_.boottimeNs());
}

void ConsumerWatchdog::tick() {
    const int64_t now = clock_.boottimeNs();
    // V4
    if (halConnected_ && haveState_ && !silent_ && now - lastStateRxNs_ >= t_.keepaliveLossNs)
        enterGone(now, false, active(), "keepalive_lost");
    // V3 limit (also bounds V4)
    if ((dead_ || silent_) && !goneExpired_ && now - goneStartNs_ >= t_.halGoneLimitNs) {
        goneExpired_ = true;
        log(EventKind::ERROR, "hal_unavailable");
    }
    // V2
    if (mode_ == Mode::LIVE && now - lastV1Ns_ >= t_.noFrameNs) setMode(Mode::NO_SIGNAL, now);
    // V5
    if (!displayFault_ && !pending_.empty()) {
        int64_t oldest = INT64_MAX;
        for (const auto& p : pending_) oldest = std::min(oldest, p.second.submitNs);
        if (now - std::max(oldest, lastFenceNs_) >= t_.fenceStallNs) enterDisplayFault(now);
    }
    apply(now);
}

int64_t ConsumerWatchdog::nextDeadlineNs() const {
    const int64_t now = clock_.boottimeNs();
    int64_t next = power_.nextDeadlineNs(now);
    auto at = [&](int64_t t) { next = std::min(next, std::max(now, t)); };
    if (mode_ == Mode::LIVE) at(lastV1Ns_ + t_.noFrameNs);
    if ((dead_ || silent_) && !goneExpired_) at(goneStartNs_ + t_.halGoneLimitNs);
    if (halConnected_ && haveState_ && !silent_) at(lastStateRxNs_ + t_.keepaliveLossNs);
    if (!displayFault_ && !pending_.empty()) {
        int64_t oldest = INT64_MAX;
        for (const auto& p : pending_) oldest = std::min(oldest, p.second.submitNs);
        at(std::max(oldest, lastFenceNs_) + t_.fenceStallNs);
    }
    return next;
}

}  // namespace view
}  // namespace reversecam
