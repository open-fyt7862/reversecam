// Regression tests for the 2026-12-09 review of the host core (one block per finding, numbered as in the review).
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>

#include "Fakes.h"
#include "TestMain.h"

using namespace reversecam;
using fake::HalRig;
using fake::ViewRig;
using Phase = StateMachine::Phase;
using Mode = view::ConsumerWatchdog::Mode;
using Op = fake::Compositor::Op;
using CT = CaptureCommand::Type;

namespace {

void halLive(HalRig& h) {
    h.boot();
    h.reverse(true);
    h.run(120);
}

void viewLive(ViewRig& v) {
    v.stateTracked(ReverseState::STARTING, StateReason::EDGE);
    v.run(40);
    v.stateTracked(ReverseState::LIVE, StateReason::SIGNAL);
    v.run(100);
}

int camerasAfter(const fake::Compositor& sf, size_t from) {
    int n = 0;
    for (size_t i = from; i < sf.ops.size(); ++i) n += sf.ops[i].kind == Op::FRAME ? 1 : 0;
    return n;
}

bool logHas(const EventLog& log, const std::string& needle) {
    for (const std::string& l : log.lines())
        if (l.find(needle) != std::string::npos) return true;
    return false;
}

std::string lastLineWith(const EventLog& log, const std::string& needle) {
    std::string out;
    for (const std::string& l : log.lines())
        if (l.find(needle) != std::string::npos) out = l;
    return out;
}

// Runs the control thread the way the Android main loop will: sleep until nextDeadlineNs(), then onTimer().
// Asserts the deadline is always in the future after the handler ran, i.e. a timerfd loop never spins.
void driveByDeadlines(HalRig& h, int iterations, int64_t maxStepMs = 20000) {
    for (int i = 0; i < iterations; ++i) {
        h.sm->onTimer();
        h.pump();
        const int64_t now = h.clock.boottimeNs();
        const int64_t d = h.sm->nextDeadlineNs();
        CHECK(d > now);
        const int64_t step = std::min(std::max<int64_t>(d - now, kNsPerMs), ms(maxStepMs));
        h.clock.boot += step;
        h.clock.mono += step;
    }
}

}  // namespace

// ---- 1. hung HAL control thread ----------------------------------------------------------------------------

TEST(review1_silent_hal_frames_are_refused_and_cannot_extend_the_bound) {
    ViewRig v;
    viewLive(v);
    const int64_t silentFrom = v.clock.boottimeNs();
    // The control thread hangs: no onState keepalive for 30 s, but the capture thread keeps sending fresh frames.
    int64_t hiddenAt = -1;
    size_t opsAtSilence = 0;
    bool silenced = false;
    for (int i = 0; i < 30000; ++i) {
        v.run(1, 33, false);
        if (!silenced && v.w.halSilent()) {
            silenced = true;
            opsAtSilence = v.sf.ops.size();
        }
        if (hiddenAt < 0 && v.w.mode() == Mode::HIDDEN) hiddenAt = v.clock.boottimeNs() - silentFrom;
    }
    CHECK(silenced);
    CHECK_EQ(camerasAfter(v.sf, opsAtSilence), 0);  // nothing shown once V4 began
    CHECK(hiddenAt > 0);
    CHECK(hiddenAt <= ms(3000 + 10000 + 2));  // V4 at 3 s, then the 10 s V3 bound; frames never reset it
    CHECK(v.w.unavailable());
    CHECK(!v.pm.held);
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
}

// ---- 2. configuration fault --------------------------------------------------------------------------------

TEST(review2_config_fault_is_hidden_without_display_request) {
    ViewRig v;
    v.stateTracked(ReverseState::INIT);
    v.stateTracked(ReverseState::FAULT, StateReason::CONFIG_FAULT);
    v.run(60000, 0, true);  // with the HAL's 1 s keepalives
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
    CHECK_EQ(v.pm.acquires, 0);
    CHECK(!v.pm.held);
    CHECK_EQ(camerasAfter(v.sf, 0), 0);
    for (const Op& op : v.sf.ops) CHECK(op.kind == Op::HIDE);
}

TEST(review2_fault_after_active_reverse_shows_no_signal) {
    ViewRig v;
    viewLive(v);
    v.stateTracked(ReverseState::FAULT, StateReason::CAPTURE_STUCK);
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    CHECK(v.pm.held);
    // Same instance, a CONFIG_FAULT reason after an active reverse also keeps the no-signal screen.
    ViewRig v2;
    viewLive(v2);
    v2.stateTracked(ReverseState::FAULT, StateReason::CONFIG_FAULT);
    CHECK_EQ(v2.w.mode(), Mode::NO_SIGNAL);
    // A capture fault with reverse on at boot (no STARTING before) is still a reverse: FAULT/RECOVERING shows.
    ViewRig v3;
    v3.stateTracked(ReverseState::INIT);
    v3.stateTracked(ReverseState::FAULT, StateReason::RECOVERING);
    CHECK_EQ(v3.w.mode(), Mode::NO_SIGNAL);
}

TEST(review2_acc_off_reason_releases_any_state) {
    ViewRig v;
    viewLive(v);
    v.stateTracked(ReverseState::FAULT, StateReason::CAPTURE_STUCK);
    CHECK(v.pm.held);
    v.stateTracked(ReverseState::FAULT, StateReason::ACC_OFF);
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
    CHECK(!v.pm.held);
}

TEST(review2_hal_config_fault_honours_acc_off_bound) {
    HalConfigInputs in = HalRig::defaultInputs();
    in.dt.reset();
    in.dtError = "missing /reverse-input node";
    HalRig h(in);
    h.boot();
    CHECK_EQ(h.pub(), ReverseState::FAULT);
    h.sm->onAcc(AccInput::OFF);
    h.run(9999);
    CHECK_EQ(h.listener.events.back().r, StateReason::CONFIG_FAULT);
    h.run(2);
    CHECK_EQ(h.listener.events.back().s, ReverseState::FAULT);
    CHECK_EQ(h.listener.events.back().r, StateReason::ACC_OFF);
    CHECK_EQ(h.wake.acquires, 0);  // never a wake lock in a configuration fault
    h.sm->onAcc(AccInput::ON);
    CHECK_EQ(h.listener.events.back().r, StateReason::CONFIG_FAULT);
    CHECK(h.capture.history.empty());
}

TEST(review2_hal_config_fault_acc_bound_uses_vendor_default_when_vendor_missing) {
    // Without a vendor file accOffReleaseNs_ is 0: ACC off releases at once (the safe direction).
    HalConfigInputs in = HalRig::defaultInputs();
    in.vendor.reset();
    HalRig h(in);
    h.boot();
    h.sm->onAcc(AccInput::OFF);
    h.run(1);
    CHECK_EQ(h.listener.events.back().r, StateReason::ACC_OFF);
}

// ---- 3. unsolicited STREAM_ERROR ---------------------------------------------------------------------------

TEST(review3_stream_error_does_not_settle_a_pending_command) {
    HalRig h;
    halLive(h);
    h.capture.stuck = true;
    h.reverse(false);  // STREAM_OFF queued behind a stuck ioctl
    CHECK_EQ(h.phase(), Phase::STOPPING);
    CHECK(h.wake.held);
    CaptureResult r;
    r.type = CaptureResult::Type::STREAM_ERROR;
    r.streamGen = h.sm->streamGen();
    h.sm->onCaptureResult(r);
    h.run(5);
    CHECK_EQ(h.phase(), Phase::STOPPING);  // the STREAM_OFF is still outstanding
    CHECK(h.wake.held);
    h.run(5000);
    CHECK_EQ(h.phase(), Phase::RECOVER);
    CHECK(logHas(h.log, "capture_stuck step=stream_off"));
}

TEST(review3_stream_error_during_pending_stream_on) {
    HalRig h;
    h.boot();
    h.capture.stuck = true;
    h.reverse(true);  // STREAM_ON queued
    CaptureResult r;
    r.type = CaptureResult::Type::STREAM_ERROR;
    r.streamGen = h.sm->streamGen();
    h.sm->onCaptureResult(r);  // closes the gate and queues STREAM_OFF; counts as one failure
    CHECK_EQ(h.capture.count(CT::STREAM_ON), 1);  // no restart queued while commands are in flight
    h.capture.stuck = false;
    h.pump();
    h.run(200);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
}

// ---- 4. timer deadline never spins -------------------------------------------------------------------------

TEST(review4_deadline_no_signal_with_camera_unplugged) {
    HalRig h;
    halLive(h);
    h.setSignal(false, VideoStandard::UNKNOWN, 0, 0);
    CHECK_EQ(h.phase(), Phase::NO_SIGNAL);
    driveByDeadlines(h, 50);
    CHECK_EQ(h.phase(), Phase::NO_SIGNAL);
}

TEST(review4_deadline_recover_with_stuck_close) {
    HalRig h;
    halLive(h);
    h.capture.stuck = true;
    h.sm->onLineError();  // RECOVER queues STREAM_OFF and CLOSE; neither returns
    CHECK_EQ(h.phase(), Phase::RECOVER);
    driveByDeadlines(h, 50);
    CHECK_EQ(h.phase(), Phase::RECOVER);
    h.capture.stuck = false;
    h.pump();
    h.run(300);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
}

TEST(review4_deadline_capture_stuck_fault_and_config_fault) {
    HalRig h;
    halLive(h);
    h.capture.stuck = true;
    driveByDeadlines(h, 300, 50);
    CHECK_EQ(h.pub(), ReverseState::FAULT);
    driveByDeadlines(h, 30);

    HalConfigInputs in = HalRig::defaultInputs();
    in.dt.reset();
    HalRig c(in);
    c.boot();
    c.sm->onAcc(AccInput::OFF);
    driveByDeadlines(c, 30);
    CHECK_EQ(c.listener.events.back().r, StateReason::ACC_OFF);
}

TEST(review4_and_12_wake_lock_retry_is_scheduled_in_stopping) {
    HalRig h;
    h.boot();
    h.wake.fail = true;
    h.capture.stuck = true;
    h.reverse(true);
    h.reverse(false);  // STOPPING with STREAM_OFF stuck, wake lock still wanted and failing
    CHECK_EQ(h.phase(), Phase::STOPPING);
    const int64_t d = h.sm->nextDeadlineNs();
    CHECK(d - h.clock.boottimeNs() <= ms(100));
    const int before = h.wake.acquires;
    driveByDeadlines(h, 10, 1000);
    CHECK(h.wake.acquires - before >= 5);  // retried every 100 ms, only through the deadline
}

// ---- 5. geometry becomes unusable while streaming ----------------------------------------------------------

TEST(review5_oversize_or_unknown_geometry_stops_and_restarts) {
    for (int c = 0; c < 2; ++c) {
        HalRig h;
        halLive(h);
        const int offs = h.capture.count(CT::STREAM_OFF);
        const int ons = h.capture.count(CT::STREAM_ON);
        if (c == 0) h.setSignal(true, VideoStandard::AHD720P25, 1920, 1080);
        else h.setSignal(true, VideoStandard::UNKNOWN, 720, 576);
        CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
        CHECK_EQ(h.capture.count(CT::STREAM_OFF), offs + 1);
        h.run(3000);
        CHECK_EQ(h.capture.count(CT::STREAM_ON), ons);  // never streamed while unusable
        CHECK_EQ(h.frames.snapshot().gateGen, 0);
        h.setSignal(true, VideoStandard::PAL, 720, 576);
        h.run(100);
        CHECK_EQ(h.pub(), ReverseState::LIVE);
    }
}

// ---- 6. buffers a stalled or dead compositor may scan out --------------------------------------------------

TEST(review6_display_fault_retains_scanned_out_buffers_until_post_fault_fence) {
    ViewRig v;
    viewLive(v);
    const int32_t onScreen = *v.w.shownFrame();
    v.sf.stalled = true;
    const size_t opsAtStall = v.sf.ops.size();
    v.run(700);
    CHECK(v.w.displayFault());
    std::vector<int32_t> submitted{onScreen};
    for (size_t i = opsAtStall; i < v.sf.ops.size(); ++i)
        if (v.sf.ops[i].kind == Op::FRAME) submitted.push_back(v.sf.ops[i].frameId);
    for (const int32_t id : submitted) CHECK(!v.hal.returned(id));
    CHECK(v.w.retainedBuffers() >= 1);
    v.run(3000);
    for (const int32_t id : submitted) CHECK(!v.hal.returned(id));
    v.sf.stalled = false;  // SIGCONT: the fresh no-signal fence completes
    v.present();
    for (const int32_t id : submitted) CHECK(v.hal.returned(id));
    CHECK_EQ(v.w.retainedBuffers(), size_t(0));
}

TEST(review6_hal_death_drops_retained_buffers_without_returning) {
    ViewRig v;
    viewLive(v);
    const int32_t onScreen = *v.w.shownFrame();
    v.sf.stalled = true;
    v.run(700);
    CHECK(v.w.displayFault());
    v.w.onHalDied();
    CHECK_EQ(v.w.retainedBuffers(), size_t(0));
    v.sf.stalled = false;
    v.present();
    CHECK(!v.hal.returned(onScreen));  // never to a dead HAL
}

TEST(review6_surfaceflinger_death_retains_until_new_compositor_fence) {
    ViewRig v;
    viewLive(v);
    const int32_t onScreen = *v.w.shownFrame();
    v.w.onSurfaceFlingerDied();
    CHECK(!v.hal.returned(onScreen));
    CHECK_EQ(v.w.retainedBuffers(), size_t(1));
    v.w.onSurfaceFlingerReconnected();
    CHECK(!v.hal.returned(onScreen));
    v.present();
    CHECK(v.hal.returned(onScreen));
}

// ---- 7. HAL death while OFF --------------------------------------------------------------------------------

TEST(review7_hal_death_while_off_stays_hidden_without_wakeup) {
    ViewRig v;
    v.stateTracked(ReverseState::OFF);
    for (int crash = 0; crash < 5; ++crash) {  // a crash loop
        v.w.onHalDied();
        CHECK_EQ(v.w.mode(), Mode::HIDDEN);
        v.run(2000, 0, false);
        v.w.onHalConnected();
        v.state(ReverseState::INIT);
        CHECK_EQ(v.w.mode(), Mode::HIDDEN);
    }
    v.run(12000, 0, false);
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
    CHECK_EQ(v.pm.acquires, 0);
    for (const Op& op : v.sf.ops) CHECK(op.kind == Op::HIDE);
    v.state(ReverseState::OFF);
    CHECK(!v.w.halGone());
}

// ---- 8. resume is detected before the waking input ---------------------------------------------------------

TEST(review8_edge_after_suspend_never_streams_pre_suspend_geometry) {
    HalRig h;
    h.boot();
    const size_t hist = h.capture.history.size();
    h.clock.suspendMs(30000);
    // The kernel re-initialised the decoder for a different standard while we slept.
    h.tp.status = Tp2850Status{true, VideoStandard::NTSC, 720, 480};
    h.reverse(true);
    for (size_t i = hist; i < h.capture.history.size(); ++i)
        if (h.capture.history[i].type == CT::STREAM_ON) CHECK_EQ(h.capture.history[i].geometry.height, uint32_t(480));
    CHECK(logHas(h.log, "resume_detected"));
    h.run(300);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
    CHECK_EQ(h.sink.sent.back().height, 480);
}

TEST(review8_resume_checked_in_every_input) {
    for (int input = 0; input < 4; ++input) {
        HalRig h;
        h.boot();
        h.clock.suspendMs(5000);
        if (input == 0) h.sm->onTpChanged();
        if (input == 1) h.sm->onAcc(AccInput::ON);
        if (input == 2) h.sm->onLineError();
        if (input == 3) {
            CaptureResult r;
            r.type = CaptureResult::Type::CLOSED;
            h.sm->onCaptureResult(r);
        }
        CHECK(logHas(h.log, "resume_detected"));
    }
}

// ---- 9. NO_SIGNAL never becomes LIVE on the consumer by frames alone ---------------------------------------

TEST(review9_frames_during_no_signal_state_are_returned_unshown) {
    ViewRig v;
    viewLive(v);
    v.stateTracked(ReverseState::NO_SIGNAL, StateReason::STALE);
    const size_t ops = v.sf.ops.size();
    v.run(2000);  // fresh frames keep arriving
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    CHECK_EQ(camerasAfter(v.sf, ops), 0);
}

// ---- 10. wrap-around ---------------------------------------------------------------------------------------

TEST(review10_stream_generation_wraps_without_overflow) {
    CHECK_EQ(nextStreamGen(0), 1);
    CHECK_EQ(nextStreamGen(1), 2);
    CHECK_EQ(nextStreamGen(INT32_MAX - 1), INT32_MAX);
    CHECK_EQ(nextStreamGen(INT32_MAX), 1);
    CHECK_EQ(nextStreamGen(-7), 1);
}

TEST(review10_frame_ids_wrap_and_skip_held_ids) {
    FramePool pool(4, INT32_MAX - 1);
    const int32_t a = pool.commit(*pool.reserve());
    const int32_t b = pool.commit(*pool.reserve());
    const int32_t c = pool.commit(*pool.reserve());
    CHECK_EQ(a, INT32_MAX - 1);
    CHECK_EQ(b, INT32_MAX);
    CHECK_EQ(c, 1);  // wrapped, never 0 or negative
    // Hold id 2 and id 1 across a whole cycle: the next ids must skip them.
    const int32_t d = pool.commit(*pool.reserve());
    CHECK_EQ(d, 2);
    CHECK(pool.release(a));
    CHECK(pool.release(b));
    pool.setNextIdForTest(1);  // the counter came round again while 1 and 2 are still held
    const int32_t e = pool.commit(*pool.reserve());
    const int32_t f = pool.commit(*pool.reserve());
    CHECK(e != c && e != d && e > 0);
    CHECK(f != c && f != d && f != e && f > 0);
    CHECK_EQ(e, 3);
}

// ---- 11. settings.json must be a regular file --------------------------------------------------------------

TEST(review11_settings_load_refuses_fifo_and_directory_without_blocking) {
    char tmpl[] = "/tmp/reversecam-review-XXXXXX";
    const std::string dir = mkdtemp(tmpl);
    const std::string path = dir + "/settings.json";
    const Settings defaults{false, 0, "bob", "fit"};
    SettingsStore store(dir, defaults);
    CHECK_EQ(::mkfifo(path.c_str(), 0600), 0);
    const auto t0 = std::chrono::steady_clock::now();
    LoadResult r = store.load();  // would block forever without O_NONBLOCK
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    CHECK(!r.fromFile);
    CHECK(r.settings == defaults);
    CHECK(r.problem.find("regular") != std::string::npos);
    ::unlink(path.c_str());
    CHECK_EQ(::mkdir(path.c_str(), 0700), 0);
    r = store.load();
    CHECK(!r.fromFile);
    CHECK(!r.problem.empty());
    ::rmdir(path.c_str());
    ::rmdir(dir.c_str());
}

// ---- 12. event-log timing ----------------------------------------------------------------------------------

TEST(review12_first_frame_after_no_signal_is_measured_from_no_signal) {
    HalRig h;
    halLive(h);
    const int64_t firstAfterEdge = h.sm->stats().lastFirstFrameNs;
    CHECK(lastLineWith(h.log, "first_frame").find("since=edge") != std::string::npos);
    h.cameraFrozen = true;
    h.run(600);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    h.run(400);
    h.cameraFrozen = false;
    h.run(1200);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
    const std::string line = lastLineWith(h.log, "first_frame");
    CHECK(line.find("since=no_signal") != std::string::npos);
    // latency is bounded by the time spent in NO_SIGNAL, not the time since the original edge
    const size_t at = line.find("latency_ms=");
    CHECK(at != std::string::npos);
    if (at != std::string::npos) CHECK(std::stoll(line.substr(at + 11)) <= 2200);
    CHECK_EQ(h.sm->stats().lastFirstFrameNs, firstAfterEdge);  // CAM-R1 stat is per edge
}
