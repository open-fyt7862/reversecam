// RC-H4: reverseview's own watchdog V1-V5, display-power request (§5.2) and the RV-SF1 rule.
#include "Fakes.h"
#include "RvSf1.h"
#include "TestMain.h"

using namespace reversecam;
using fake::ViewRig;
using Mode = view::ConsumerWatchdog::Mode;
using Op = fake::Compositor::Op;

namespace {

void toLive(ViewRig& v) {
    v.stateTracked(ReverseState::STARTING, StateReason::EDGE);
    v.run(40);
    v.stateTracked(ReverseState::LIVE, StateReason::SIGNAL);
    v.run(100);
}

int camerasShownAfter(const fake::Compositor& sf, size_t from) {
    int n = 0;
    for (size_t i = from; i < sf.ops.size(); ++i) n += sf.ops[i].kind == Op::FRAME ? 1 : 0;
    return n;
}

}  // namespace

TEST(view_boot_hidden_init_hidden) {
    ViewRig v;
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
    v.state(ReverseState::INIT);
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);  // INIT at boot: nothing was active before
    v.state(ReverseState::OFF);
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
    CHECK(!v.pm.held);
}

TEST(view_starting_shows_no_signal_at_once_then_live) {
    ViewRig v;
    v.stateTracked(ReverseState::STARTING, StateReason::EDGE);
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    CHECK(v.sf.last()->kind == Op::NO_SIGNAL);
    CHECK(v.pm.held);
    v.frame();
    CHECK_EQ(v.w.mode(), Mode::LIVE);
    CHECK(v.sf.last()->kind == Op::FRAME);
}

TEST(view_replaced_frame_returns_only_after_next_present) {
    ViewRig v;
    v.stateTracked(ReverseState::LIVE);
    const int32_t a = v.frame();
    v.present();
    v.clock.advanceMs(33);
    const int32_t b = v.frame();
    CHECK(!v.hal.returned(a));  // still on screen until b latches
    v.present();
    CHECK(v.hal.returned(a));
    CHECK(!v.hal.returned(b));
    CHECK_EQ(v.hal.presented.size(), size_t(2));
}

TEST(view_v1_rejects_stale_capture_time) {
    ViewRig v;
    v.stateTracked(ReverseState::LIVE);
    v.clock.advanceMs(1000);
    const int32_t old = v.frame(201);
    CHECK(v.hal.returned(old));
    CHECK_EQ(camerasShownAfter(v.sf, 0), 0);
    const int32_t ok = v.frame(200);
    CHECK(!v.hal.returned(ok));
    CHECK_EQ(v.w.mode(), Mode::LIVE);
}

TEST(view_v1_rejects_old_stream_generation) {
    ViewRig v;
    v.stateTracked(ReverseState::LIVE);
    v.gen = 5;
    v.frame();
    v.clock.advanceMs(33);
    const int32_t old = v.frame(1, 4);
    CHECK(v.hal.returned(old));
    v.clock.advanceMs(33);
    CHECK(!v.hal.returned(v.frame(1, 6)));
}

TEST(view_v1_never_presents_an_older_or_same_capture) {
    ViewRig v;
    v.stateTracked(ReverseState::LIVE);
    v.clock.advanceMs(100);
    const int64_t cap = v.clock.boottimeNs() - ms(5);
    v.frame(0, std::nullopt, cap);
    const int32_t same = v.frame(0, std::nullopt, cap);
    const int32_t older = v.frame(0, std::nullopt, cap - ms(1));
    CHECK(v.hal.returned(same));
    CHECK(v.hal.returned(older));
    CHECK_EQ(camerasShownAfter(v.sf, 0), 1);
}

TEST(view_v1_rejects_frames_while_off_init_or_fault) {
    for (const ReverseState s : {ReverseState::OFF, ReverseState::INIT, ReverseState::FAULT}) {
        ViewRig v;
        v.state(s);
        const int32_t id = v.frame();
        CHECK(v.hal.returned(id));
        CHECK_EQ(camerasShownAfter(v.sf, 0), 0);
    }
}

TEST(view_v2_live_without_frames_shows_no_signal_at_500ms) {
    ViewRig v;
    toLive(v);
    v.frame();  // the last frame that passes V1
    const size_t opsBefore = v.sf.ops.size();
    v.run(499, 0);  // frames stop; the HAL still says LIVE
    CHECK_EQ(v.w.mode(), Mode::LIVE);
    v.run(1, 0);
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    CHECK(v.sf.last()->kind == Op::NO_SIGNAL);
    CHECK_EQ(camerasShownAfter(v.sf, opsBefore), 0);
}

TEST(view_v2_live_state_that_never_had_a_frame_is_no_signal) {
    ViewRig v;
    v.stateTracked(ReverseState::LIVE);
    v.run(2000, 0);
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    CHECK_EQ(camerasShownAfter(v.sf, 0), 0);
}

TEST(view_no_signal_state_replaces_the_last_frame_at_once) {
    ViewRig v;
    toLive(v);
    const int32_t shown = *v.w.shownFrame();
    v.stateTracked(ReverseState::NO_SIGNAL, StateReason::STALE);
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    CHECK(v.sf.last()->kind == Op::NO_SIGNAL);
    v.present();
    CHECK(v.hal.returned(shown));
    // While the HAL says NO_SIGNAL, even a fresh frame is not shown (§4.3 display column); LIVE brings frames back.
    v.clock.advanceMs(33);
    const int32_t fresh = v.frame();
    CHECK(v.hal.returned(fresh));
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    v.stateTracked(ReverseState::LIVE, StateReason::SIGNAL);
    v.clock.advanceMs(33);
    v.frame();
    CHECK_EQ(v.w.mode(), Mode::LIVE);
}

TEST(view_off_hides_and_releases_request) {
    ViewRig v;
    toLive(v);
    CHECK(v.pm.held);
    v.stateTracked(ReverseState::OFF, StateReason::EDGE);
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
    CHECK(v.sf.last()->kind == Op::HIDE);
    CHECK(!v.pm.held);
}

TEST(view_acc_off_release_drops_display_request) {
    ViewRig v;
    toLive(v);
    v.stateTracked(ReverseState::OFF, StateReason::ACC_OFF);
    CHECK(!v.pm.held);
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
}

TEST(view_v3_hal_death_no_signal_then_10s_limit) {
    ViewRig v;
    toLive(v);
    v.w.onHalDied();
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    CHECK(v.sf.last()->kind == Op::NO_SIGNAL);
    CHECK(v.w.halGone());
    CHECK(v.pm.held);
    v.run(9990, 0, false);
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    v.run(20, 0, false);
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
    CHECK(v.w.unavailable());
    CHECK(!v.pm.held);
    // The HAL returns: INIT keeps the limit's result, OFF ends V3.
    v.state(ReverseState::INIT);
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
    v.state(ReverseState::OFF);
    CHECK(!v.w.unavailable());
    CHECK(!v.w.halGone());
}

TEST(view_v3_new_hal_generations_restart_from_one) {
    ViewRig v;
    v.gen = 40;
    toLive(v);
    v.w.onHalDied();
    v.state(ReverseState::INIT);
    v.state(ReverseState::STARTING, StateReason::EDGE);
    v.gen = 1;  // the new HAL instance
    v.clock.advanceMs(33);
    const int32_t id = v.frame();
    CHECK(!v.hal.returned(id));
    CHECK_EQ(v.w.mode(), Mode::LIVE);
}

TEST(view_v3_frames_of_the_dead_hal_are_not_returned_to_it) {
    ViewRig v;
    toLive(v);
    const size_t doneBefore = v.hal.done.size();
    v.w.onHalDied();
    v.present();
    CHECK_EQ(v.hal.done.size(), doneBefore);
}

TEST(view_v3_init_after_active_state_shows_no_signal) {
    ViewRig v;
    toLive(v);
    v.state(ReverseState::INIT);  // restarted HAL whose death we have not seen yet
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    CHECK(v.w.halGone());
    v.state(ReverseState::OFF);
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
}

TEST(view_v4_no_keepalive_for_3s_is_hal_gone) {
    ViewRig v;
    toLive(v);
    v.run(2800, 33, false);  // frames, but no onState keepalive (the last state arrived 100 ms before)
    CHECK(!v.w.halGone());
    v.run(200, 33, false);
    CHECK(v.w.halGone());
    CHECK(v.w.halSilent());
    // A silent HAL's frames are refused at once (its control thread may be hung while capture still sends).
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    const size_t opsAt = v.sf.ops.size();
    v.run(600, 33, false);
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    CHECK_EQ(camerasShownAfter(v.sf, opsAt), 0);
    v.w.onState(ReverseState::LIVE, StateReason::KEEPALIVE, v.clock.boottimeNs());
    CHECK(!v.w.halGone());
}

TEST(view_v4_silent_hal_without_frames_goes_hidden_after_10s) {
    ViewRig v;
    toLive(v);
    v.run(3100, 0, false);
    CHECK_EQ(v.w.mode(), Mode::NO_SIGNAL);
    v.run(10000, 0, false);
    CHECK_EQ(v.w.mode(), Mode::HIDDEN);
    CHECK(!v.pm.held);
}

TEST(view_v5_surfaceflinger_stall_enters_display_fault_within_500ms) {
    ViewRig v;
    toLive(v);
    v.sf.stalled = true;  // SIGSTOP SurfaceFlinger with a moving image
    const int64_t stall = v.clock.boottimeNs();
    const int clientBefore = v.sf.client;
    const size_t opsAtStall = v.sf.ops.size();
    while (!v.w.displayFault() && v.clock.boottimeNs() - stall < ms(700)) v.run(1);
    CHECK(v.w.displayFault());
    // 500 ms without a fence while a submission waits: counted from the first submission after the stall
    CHECK(v.sf.ops.size() > opsAtStall);
    CHECK(v.clock.boottimeNs() - stall <= ms(500 + 33));
    // one no-signal transaction on a fresh client
    CHECK_EQ(v.sf.freshConnects, 1);
    CHECK(v.sf.client > clientBefore);
    CHECK(v.sf.last()->kind == Op::NO_SIGNAL);
    CHECK_EQ(v.sf.last()->client, v.sf.client);
    // display wake lock released, wake-up loop off, no camera buffer submitted
    CHECK(!v.pm.held);
    v.pm.interactive = false;
    const size_t opsAtFault = v.sf.ops.size();
    const int wakes = v.pm.wakeUps;
    v.run(3000);
    CHECK_EQ(camerasShownAfter(v.sf, opsAtFault), 0);
    CHECK_EQ(v.pm.wakeUps, wakes);
    CHECK_EQ(v.sf.freshConnects, 1);  // one attempt only
    CHECK(!v.pm.held);
}

TEST(view_v5_recovers_when_a_no_signal_fence_completes) {
    ViewRig v;
    toLive(v);
    v.sf.stalled = true;
    v.run(600);
    CHECK(v.w.displayFault());
    v.sf.stalled = false;  // SIGCONT
    v.present();
    CHECK(!v.w.displayFault());
    CHECK(v.pm.held);
    v.run(100);
    CHECK_EQ(v.w.mode(), Mode::LIVE);
}

TEST(view_v5_late_fence_is_logged_but_not_a_fault) {
    ViewRig v;
    toLive(v);
    v.sf.stalled = true;
    v.run(300);
    v.sf.stalled = false;
    v.present();
    CHECK(!v.w.displayFault());
    bool late = false;
    for (const auto& l : v.log.lines()) late |= l.find("present_late") != std::string::npos;
    CHECK(late);
}

TEST(view_v5_stall_with_fresh_client_failing_waits_for_surfaceflinger) {
    ViewRig v;
    toLive(v);
    v.sf.stalled = true;
    v.sf.failConnect = true;
    v.run(600);
    CHECK(v.w.displayFault());
    CHECK(!v.pm.held);
    // SurfaceFlinger dies and comes back.
    v.w.onSurfaceFlingerDied();
    v.sf.stalled = false;
    v.sf.failConnect = false;
    v.w.onSurfaceFlingerReconnected();
    CHECK(v.sf.last()->kind == Op::NO_SIGNAL);
    v.present();
    CHECK(!v.w.displayFault());
}

TEST(view_surfaceflinger_restart_never_reshows_the_old_frame) {
    ViewRig v;
    toLive(v);
    const int64_t lastCapture = v.sf.ops.back().captureNs;
    v.w.onSurfaceFlingerDied();
    const int32_t during = v.frame();  // arrives while there is no compositor
    CHECK(v.hal.returned(during));
    v.w.onSurfaceFlingerReconnected();
    CHECK(v.sf.last()->kind == Op::NO_SIGNAL);
    // the old frame is never re-delivered as current
    const int32_t replay = v.frame(0, std::nullopt, lastCapture);
    CHECK(v.hal.returned(replay));
    v.clock.advanceMs(33);
    v.frame();
    CHECK_EQ(v.w.mode(), Mode::LIVE);
}

TEST(view_power_request_wakes_at_most_every_500ms) {
    ViewRig v;
    toLive(v);
    const int before = v.pm.wakeUps;
    for (int i = 0; i < 20; ++i) {
        v.pm.interactive = false;  // a power key or goToSleep during reverse
        v.run(50);
    }
    const int wakes = v.pm.wakeUps - before;
    CHECK(wakes >= 2 && wakes <= 3);  // 1000 ms window
}

TEST(view_power_request_waits_for_power_manager) {
    fake::Clock clock;
    fake::Compositor sf;
    fake::Returner hal;
    fake::Pm pm;
    view::ConsumerWatchdog w(clock, sf, hal, pm, nullptr);
    w.start();
    w.onHalConnected();
    w.onState(ReverseState::STARTING, StateReason::EDGE, 0);
    CHECK_EQ(w.mode(), Mode::NO_SIGNAL);  // SurfaceFlinger has the display on for the boot animation
    CHECK_EQ(pm.acquires, 0);
    w.onPowerManagerPublished();
    CHECK(pm.held);
}

// ---- RV-SF1 rule -------------------------------------------------------------------------------------------

TEST(rvsf1_rule) {
    using K = view::RvSf1Observation::Kind;
    const int64_t s = ms(1000);
    // frozen image for 600 ms, then a fresh no-signal: pass
    CHECK(view::evaluateRvSf1(s, {{K::CAMERA_FRAME_VISIBLE, s + ms(300), s - ms(10)},
                                  {K::NO_SIGNAL_VISIBLE, s + ms(600), 0}})
              .pass);
    // panel black at 1.9 s: pass
    CHECK(view::evaluateRvSf1(s, {{K::DISPLAY_BLACK, s + ms(1900), 0}}).pass);
    // nothing safe within 2.0 s: fail
    CHECK(!view::evaluateRvSf1(s, {{K::DISPLAY_BLACK, s + ms(2001), 0}}).pass);
    CHECK(!view::evaluateRvSf1(s, {{K::CAMERA_FRAME_VISIBLE, s + ms(1500), s - ms(5)}}).pass);
    // a direct power call fails regardless
    CHECK(!view::evaluateRvSf1(s, {{K::DISPLAY_BLACK, s + ms(100), 0}, {K::DIRECT_POWER_CALL, s + ms(50), 0}}).pass);
    // stale frame shown again after the safe display: fail; fresh one: pass
    CHECK(!view::evaluateRvSf1(s, {{K::NO_SIGNAL_VISIBLE, s + ms(400), 0},
                                   {K::CAMERA_FRAME_VISIBLE, s + ms(900), s - ms(10)}})
               .pass);
    CHECK(view::evaluateRvSf1(s, {{K::NO_SIGNAL_VISIBLE, s + ms(400), 0},
                                  {K::CAMERA_FRAME_VISIBLE, s + ms(3000), s + ms(2950)}})
              .pass);
}

TEST(rvsf1_consumer_side_of_the_gate) {
    // The host-checkable part of RV-SF1: while SurfaceFlinger is stopped, reverseview stops camera buffers, makes
    // its one fresh no-signal attempt and drops its display request well inside 2.0 s, and never has a way to
    // set display power itself (PowerManagerClient has no goToSleep/setPowerMode).
    ViewRig v;
    toLive(v);
    v.sf.stalled = true;
    const int64_t stall = v.clock.boottimeNs();
    v.run(2000);
    using K = view::RvSf1Observation::Kind;
    std::vector<view::RvSf1Observation> obs;
    for (const Op& op : v.sf.ops) {
        if (op.client != v.sf.client) continue;  // only the fresh client can reach the panel while SF is stopped
        if (op.kind == Op::NO_SIGNAL) obs.push_back({K::NO_SIGNAL_VISIBLE, stall + ms(500), 0});
    }
    const view::RvSf1Verdict verdict = view::evaluateRvSf1(stall, obs);
    CHECK(verdict.pass);
    CHECK(!v.pm.held);
}
