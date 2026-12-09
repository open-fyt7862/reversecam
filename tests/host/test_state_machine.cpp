// RC-H1: every §4.3 transition of the capture HAL state machine on a fake clock.
#include "Fakes.h"
#include "TestMain.h"

using namespace reversecam;
using fake::HalRig;
using Phase = StateMachine::Phase;
using CT = CaptureCommand::Type;

namespace {

void toLive(HalRig& h) {
    h.boot();
    h.reverse(true);
    h.run(120);
}

int64_t sinceLastValidMs(HalRig& h) { return (h.clock.boottimeNs() - h.frames.snapshot().lastValidNs) / kNsPerMs; }

bool logHas(const EventLog& log, const std::string& needle) {
    for (const std::string& l : log.lines())
        if (l.find(needle) != std::string::npos) return true;
    return false;
}

}  // namespace

TEST(sm_boot_reaches_idle_and_publishes_off) {
    HalRig h;
    h.boot();
    CHECK_EQ(h.phase(), Phase::IDLE);
    CHECK_EQ(h.pub(), ReverseState::OFF);
    CHECK(h.listener.events.size() >= 2);
    CHECK_EQ(h.listener.events.front().s, ReverseState::INIT);
    CHECK(h.gpio.held);
    CHECK_EQ(h.capture.count(CT::OPEN), 1);
    CHECK_EQ(h.capture.count(CT::STREAM_ON), 0);
    CHECK(!h.wake.held);
}

TEST(sm_boot_with_reverse_asserted_starts_at_once) {
    HalRig h;
    h.gpio.physicalHigh = false;  // active-low: asserted at boot (CAM-R3)
    h.boot();
    CHECK_EQ(h.phase(), Phase::STARTING);
    h.run(60);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
}

TEST(sm_reverse_on_shows_starting_then_live_within_budget) {
    HalRig h;
    h.boot();
    const int64_t edge = h.clock.boottimeNs();
    h.reverse(true);
    CHECK_EQ(h.pub(), ReverseState::STARTING);  // no-signal screen at once
    CHECK_EQ(h.listener.events.back().r, StateReason::EDGE);
    CHECK(h.wake.held);
    CHECK_EQ(h.capture.count(CT::STREAM_ON), 1);
    h.run(40);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
    const int64_t liveAt = h.listener.events.back().t;
    CHECK((liveAt - edge) <= ms(100));
    CHECK(!h.sink.sent.empty());
    CHECK(h.sm->stats().lastFirstFrameNs > 0);
    CHECK(logHas(h.log, "first_frame"));
}

TEST(sm_line_bounce_inside_debounce_never_reaches_the_machine) {
    // gpiolib applies DEBOUNCE (30 000 µs, checked by RC-H5) before an event exists. Model of that contract: a
    // level is reported only after it has been stable for the debounce time.
    auto debounced = [](const std::vector<std::pair<int64_t, bool>>& raw, int64_t debounceMs, int64_t endMs) {
        std::vector<std::pair<int64_t, bool>> out;
        bool reported = true;
        for (size_t i = 0; i < raw.size(); ++i) {
            const int64_t until = i + 1 < raw.size() ? raw[i + 1].first : endMs;
            if (until - raw[i].first >= debounceMs && raw[i].second != reported) {
                reported = raw[i].second;
                out.push_back({raw[i].first + debounceMs, reported});
            }
        }
        return out;
    };
    // 10 ms low pulse on an active-low line: filtered. 40 ms low: one event.
    CHECK(debounced({{0, false}, {10, true}}, 30, 200).empty());
    const auto held = debounced({{0, false}, {40, true}}, 30, 200);
    CHECK_EQ(held.size(), size_t(2));

    HalRig h;
    h.boot();
    for (const auto& e : debounced({{0, false}, {10, true}, {15, false}, {20, true}}, 30, 200))
        h.sm->onLineEvent(e.second, h.clock.boottimeNs());
    CHECK_EQ(h.phase(), Phase::IDLE);
    CHECK_EQ(h.capture.count(CT::STREAM_ON), 0);
}

TEST(sm_duplicate_level_events_do_not_toggle) {
    HalRig h;
    h.boot();
    h.reverse(true);
    h.reverse(true);  // level-based, never toggle-based
    h.run(60);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
    h.reverse(false);
    h.reverse(false);
    h.run(5);
    CHECK_EQ(h.phase(), Phase::IDLE);
}

TEST(sm_short_pulse_that_passes_debounce_ends_cleanly) {
    HalRig h;
    h.boot();
    h.reverse(true);
    h.run(5);
    h.reverse(false);
    h.run(5);
    CHECK_EQ(h.phase(), Phase::IDLE);
    CHECK_EQ(h.pub(), ReverseState::OFF);
    CHECK(!h.wake.held);
    CHECK_EQ(h.capture.count(CT::STREAM_OFF), 1);
}

TEST(sm_release_during_starting_without_signal) {
    HalRig h;
    h.tp.status = Tp2850Status{false, VideoStandard::UNKNOWN, 0, 0};
    h.boot();
    h.reverse(true);
    CHECK_EQ(h.pub(), ReverseState::STARTING);
    CHECK_EQ(h.capture.count(CT::STREAM_ON), 0);  // no geometry: nothing is streamed
    h.run(300);
    h.reverse(false);
    h.run(2);
    CHECK_EQ(h.phase(), Phase::IDLE);
    CHECK(!h.wake.held);
}

TEST(sm_release_hides_within_200ms) {
    HalRig h;
    toLive(h);
    const int64_t edge = h.clock.boottimeNs();
    h.reverse(false);
    CHECK_EQ(h.pub(), ReverseState::OFF);
    CHECK(h.listener.events.back().t - edge <= ms(200));
    CHECK_EQ(h.frames.snapshot().gateGen, 0);
}

TEST(sm_valid_frame_gap_499_stays_live_501_goes_no_signal) {
    HalRig h;
    toLive(h);
    h.cameraFrozen = true;  // frames stop
    while (sinceLastValidMs(h) < 499) h.run(1);
    CHECK_EQ(sinceLastValidMs(h), int64_t(499));
    CHECK_EQ(h.pub(), ReverseState::LIVE);
    h.run(2);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    CHECK_EQ(h.sm->publishedReason(), StateReason::STALE);
}

TEST(sm_no_signal_returns_to_live_on_a_new_valid_frame) {
    HalRig h;
    toLive(h);
    h.cameraFrozen = true;
    h.run(600);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    const int restartsBefore = h.sm->stats().streamRestarts;
    h.run(1500);
    CHECK(h.sm->stats().streamRestarts > restartsBefore);  // restarted every 1 s while here
    h.cameraFrozen = false;
    h.run(1100);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
}

TEST(sm_starting_without_frame_for_1500ms_goes_no_signal) {
    HalRig h;
    h.boot();
    h.cameraFrozen = true;
    h.reverse(true);
    h.run(1499);
    CHECK_EQ(h.pub(), ReverseState::STARTING);
    h.run(1);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
}

TEST(sm_three_stream_failures_go_recover_with_backoff) {
    HalRig h;
    h.boot();
    h.capture.failStreamOn = 1000;
    h.reverse(true);
    CHECK_EQ(h.phase(), Phase::RECOVER);
    CHECK_EQ(h.capture.count(CT::STREAM_ON), 3);
    CHECK_EQ(h.pub(), ReverseState::FAULT);  // reverse is on
    CHECK(h.wake.held);
    // INIT re-entries: 100, 200, 400, 800, 1000, 1000 ms after each RECOVER entry.
    std::vector<int64_t> opens;
    int lastOpens = h.capture.count(CT::OPEN);
    for (int i = 0; i < 6000; ++i) {
        h.run(1);
        if (h.capture.count(CT::OPEN) != lastOpens) {
            lastOpens = h.capture.count(CT::OPEN);
            opens.push_back(h.clock.boottimeNs());
        }
    }
    CHECK(opens.size() >= 6);
    if (opens.size() >= 6) {
        // Every cycle fails within the same ms it starts, so the gap between INITs is the backoff (+1 ms step).
        const int64_t gaps[] = {200, 400, 800, 1000, 1000};
        for (int i = 0; i < 5; ++i) {
            const int64_t g = (opens[static_cast<size_t>(i + 1)] - opens[static_cast<size_t>(i)]) / kNsPerMs;
            CHECK(g >= gaps[i] && g <= gaps[i] + 2);
        }
    }
    h.capture.failStreamOn = 0;
    h.run(1200);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
}

TEST(sm_recover_publishes_off_when_reverse_is_off) {
    HalRig h;
    h.boot();
    h.capture.failStreamOn = 1000;
    h.reverse(true);
    CHECK_EQ(h.pub(), ReverseState::FAULT);
    h.reverse(false);  // the line stays requested in RECOVER, so a release is still seen
    CHECK_EQ(h.pub(), ReverseState::OFF);
    h.run(10);
    CHECK(!h.wake.held);
}

TEST(sm_init_open_failure_recovers) {
    HalRig h;
    h.capture.failOpen = true;
    h.boot();
    CHECK_EQ(h.phase(), Phase::RECOVER);
    h.capture.failOpen = false;
    h.run(150);
    CHECK_EQ(h.phase(), Phase::IDLE);
}

TEST(sm_signal_loss_stops_stream_and_gates_frames) {
    HalRig h;
    toLive(h);
    const size_t sent = h.sink.sent.size();
    h.setSignal(false);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    CHECK_EQ(h.sm->publishedReason(), StateReason::SIGNAL);
    CHECK_EQ(h.frames.snapshot().gateGen, 0);
    // A DCAM completion that races the stream-off is never sent.
    h.liveGen = h.sm->streamGen();
    h.emit(5);
    CHECK_EQ(h.sink.sent.size(), sent);
}

TEST(sm_standard_change_restarts_stream_with_new_geometry) {
    HalRig h;
    toLive(h);
    const int32_t genBefore = h.sm->streamGen();
    h.setSignal(false);  // the kernel drops signal on every table switch (§4.2)
    h.run(20);
    h.setSignal(true, VideoStandard::NTSC, 720, 480);
    const CaptureCommand& on = h.capture.history.back();
    CHECK(on.type == CT::STREAM_ON);
    CHECK(on.geometry.standard == VideoStandard::NTSC);
    CHECK_EQ(on.geometry.height, uint32_t(480));
    CHECK(h.sm->streamGen() > genBefore);
    h.run(80);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
    CHECK_EQ(h.sink.sent.back().height, 480);
    CHECK_EQ(h.sink.sent.back().streamGen, h.sm->streamGen());
}

TEST(sm_size_change_without_signal_drop_restarts_stream) {
    HalRig h;
    toLive(h);
    const int offs = h.capture.count(CT::STREAM_OFF);
    h.setSignal(true, VideoStandard::PAL, 720, 288);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    CHECK_EQ(h.capture.count(CT::STREAM_OFF), offs + 1);
    h.run(80);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
    CHECK_EQ(h.sink.sent.back().height, 288);
}

TEST(sm_size_larger_than_buffers_is_never_streamed) {
    HalRig h;
    h.tp.status = Tp2850Status{true, VideoStandard::AHD720P25, 1920, 1080};
    h.boot();
    h.reverse(true);
    CHECK_EQ(h.capture.count(CT::STREAM_ON), 0);
    h.run(1600);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    CHECK_EQ(h.capture.count(CT::STREAM_ON), 0);
    CHECK(logHas(h.log, "size_exceeds_buffers"));
}

TEST(sm_buffer_starvation_drops_never_block_and_clear_on_return) {
    HalRig h;
    toLive(h);
    h.sink.autoReturn = false;  // reverseview keeps all 4 buffers
    h.run(200);
    CHECK_EQ(h.frames.snapshot().held, size_t(4));
    CHECK(h.sm->stats().framesDropped > 0);  // dropped, capture never waited
    h.run(600);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    CHECK(logHas(h.log, "drop_burst"));
    // reverseview returns its buffers (or dies): frames flow again.
    h.frames.onClientDied();
    h.frames.setClient(true);
    h.sink.autoReturn = true;
    h.run(1200);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
}

TEST(sm_buffer_starvation_alone_triggers_no_signal) {
    // Valid frames keep arriving for most of the window but every one is dropped: the starvation rule, not the
    // frame-timeout rule, must fire 500 ms after the first drop.
    fake::HalRig h;
    toLive(h);
    h.sink.autoReturn = false;
    while (h.frames.snapshot().dropRunStartNs == 0) h.run(1);
    const int64_t start = h.frames.snapshot().dropRunStartNs;
    while (h.clock.boottimeNs() - start < ms(500)) {
        h.run(1);
        if (h.pub() == ReverseState::NO_SIGNAL) break;
    }
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    CHECK(h.clock.boottimeNs() - start <= ms(500));
}

TEST(sm_capture_stall_500ms_no_signal_5s_fault_without_abort) {
    HalRig h;
    toLive(h);
    h.capture.stuck = true;  // capture thread in an uninterruptible ioctl: no frames, no progress, no answers
    const int64_t stallStart = h.clock.boottimeNs();
    h.run(501);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    while (h.clock.boottimeNs() - stallStart < ms(4900)) h.run(10);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    h.run(200);
    CHECK_EQ(h.pub(), ReverseState::FAULT);
    CHECK_EQ(h.sm->publishedReason(), StateReason::CAPTURE_STUCK);
    CHECK(logHas(h.log, "capture_stuck"));
    // Stays FAULT (no abort, no busy re-queueing) while stuck.
    const size_t queued = h.capture.queue.size();
    h.run(3000);
    CHECK_EQ(h.pub(), ReverseState::FAULT);
    CHECK_EQ(h.capture.queue.size(), queued);
    // The ioctl returns: queued commands drain, INIT, live again.
    h.capture.stuck = false;
    h.run(1500);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
}

TEST(sm_capture_stuck_in_stream_on_is_caught_by_progress_watchdog) {
    HalRig h;
    h.boot();
    h.capture.stuck = true;
    h.reverse(true);
    h.run(499);
    CHECK_EQ(h.pub(), ReverseState::STARTING);
    h.run(2);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    CHECK_EQ(h.sm->publishedReason(), StateReason::CAPTURE_STUCK);
}

TEST(sm_capture_fault_does_not_hide_reverse_release) {
    HalRig h;
    toLive(h);
    h.capture.stuck = true;
    h.run(5200);
    CHECK_EQ(h.pub(), ReverseState::FAULT);
    h.reverse(false);
    CHECK_EQ(h.pub(), ReverseState::OFF);
    h.run(10);
    CHECK(!h.wake.held);
}

TEST(sm_stopping_with_stuck_capture_times_out_to_recover) {
    HalRig h;
    toLive(h);
    h.capture.stuck = true;
    h.reverse(false);
    CHECK_EQ(h.phase(), Phase::STOPPING);
    CHECK_EQ(h.pub(), ReverseState::OFF);  // hidden at once, even though stream-off has not returned
    h.run(5001);
    CHECK_EQ(h.phase(), Phase::RECOVER);
    CHECK_EQ(h.pub(), ReverseState::OFF);
    CHECK(!h.wake.held);
}

TEST(sm_acc_off_10s_with_line_asserted_releases) {
    HalRig h;
    toLive(h);
    h.sm->onAcc(AccInput::OFF);
    h.run(9998);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
    CHECK(h.wake.held);
    h.run(3);
    CHECK_EQ(h.pub(), ReverseState::OFF);
    CHECK_EQ(h.sm->publishedReason(), StateReason::ACC_OFF);
    CHECK(!h.wake.held);
    CHECK(h.sm->accReleased());
    CHECK(logHas(h.log, "acc_release"));
    // The line is ignored until the next ACC on.
    h.reverse(false);
    h.reverse(true);
    h.run(100);
    CHECK_EQ(h.pub(), ReverseState::OFF);
    CHECK(!h.wake.held);
    // ACC on with the line asserted: like a fresh edge.
    h.sm->onAcc(AccInput::ON);
    h.pump();
    CHECK_EQ(h.pub(), ReverseState::STARTING);
    h.run(80);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
}

TEST(sm_acc_off_shorter_than_bound_changes_nothing) {
    HalRig h;
    toLive(h);
    h.sm->onAcc(AccInput::OFF);
    h.run(5000);
    h.sm->onAcc(AccInput::ON);
    h.run(6000);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
    CHECK(!h.sm->accReleased());
}

TEST(sm_acc_off_in_idle_publishes_off_acc_off) {
    HalRig h;
    h.boot();
    h.sm->onAcc(AccInput::OFF);
    h.run(10001);
    CHECK_EQ(h.listener.events.back().s, ReverseState::OFF);
    CHECK_EQ(h.listener.events.back().r, StateReason::ACC_OFF);
}

TEST(sm_fytmcud_absent_is_treated_as_acc_on) {
    HalRig h;
    toLive(h);
    h.sm->onAcc(AccInput::OFF);
    h.run(3000);
    h.sm->onAcc(AccInput::UNAVAILABLE);  // fytmcud died
    h.run(12000);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
    // After a release, fytmcud disappearing makes the camera available again.
    h.sm->onAcc(AccInput::OFF);
    h.run(10001);
    CHECK_EQ(h.pub(), ReverseState::OFF);
    h.sm->onAcc(AccInput::UNAVAILABLE);
    h.pump();
    h.run(80);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
}

TEST(sm_suspend_resume_reinits_and_never_sends_pre_suspend_frames) {
    HalRig h;
    toLive(h);
    const int32_t genBefore = h.sm->streamGen();
    const int requestsBefore = h.gpio.requests;
    const size_t sentBefore = h.sink.sent.size();
    h.clock.suspendMs(30000);
    // A DCAM buffer completed just before the suspend surfaces after resume: too old, and of the old stream.
    h.emit(30000 + 10);
    h.run(1);
    CHECK(h.gpio.requests > requestsBefore);  // line re-requested, level re-read (§6)
    h.run(200);
    CHECK_EQ(h.pub(), ReverseState::LIVE);  // asserted at resume = fresh edge
    CHECK(h.sm->streamGen() > genBefore);
    for (size_t i = sentBefore; i < h.sink.sent.size(); ++i) {
        CHECK(h.sink.sent[i].streamGen > genBefore);
        CHECK(h.sink.sent[i].captureNs > h.clock.boottimeNs() - ms(30000));
    }
    CHECK(logHas(h.log, "resume_detected"));
}

TEST(sm_suspend_with_release_during_sleep_resumes_off) {
    HalRig h;
    toLive(h);
    h.gpio.physicalHigh = true;  // released while asleep; no edge was delivered
    h.clock.suspendMs(5000);
    h.run(300);
    CHECK_EQ(h.pub(), ReverseState::OFF);
    CHECK(!h.wake.held);
}

TEST(sm_keepalive_every_second) {
    HalRig h;
    h.boot();
    const int before = h.listener.keepalives;
    h.run(5000);
    CHECK(h.listener.keepalives - before >= 4 && h.listener.keepalives - before <= 6);
}

TEST(sm_config_fault_is_permanent) {
    HalConfigInputs in = HalRig::defaultInputs();
    in.dt.reset();
    in.dtError = "missing /reverse-input node";
    HalRig h(in);
    h.boot();
    CHECK_EQ(h.phase(), Phase::CONFIG_FAULT);
    CHECK_EQ(h.pub(), ReverseState::FAULT);
    CHECK_EQ(h.sm->publishedReason(), StateReason::CONFIG_FAULT);
    h.sm->onLineEvent(false, h.clock.boottimeNs());
    h.sm->onAcc(AccInput::ON);
    h.run(3000);
    CHECK_EQ(h.pub(), ReverseState::FAULT);
    CHECK(h.capture.history.empty());  // never opens anything, never guesses a polarity
    CHECK(!h.gpio.held);
    CHECK(!h.wake.held);
    CHECK(h.listener.keepalives >= 2);
    CHECK(logHas(h.log, "config_fault"));
}

TEST(sm_vendor_config_fault_is_permanent) {
    HalConfigInputs in = HalRig::defaultInputs();
    in.vendor.reset();
    in.vendorError = "missing gpio_chip_label";
    HalRig h(in);
    h.boot();
    CHECK_EQ(h.pub(), ReverseState::FAULT);
    CHECK_EQ(h.sm->publishedReason(), StateReason::CONFIG_FAULT);
}

TEST(sm_wake_lock_retries_every_100ms) {
    HalRig h;
    h.boot();
    h.wake.fail = true;
    h.reverse(true);
    h.run(350);
    CHECK(h.wake.acquires >= 3 && h.wake.acquires <= 5);
    h.wake.fail = false;
    h.run(101);
    CHECK(h.wake.held);
}

TEST(sm_gpio_error_recovers_and_rerequests_line) {
    HalRig h;
    toLive(h);
    const int req = h.gpio.requests;
    h.sm->onLineError();
    CHECK_EQ(h.phase(), Phase::RECOVER);
    CHECK(!h.gpio.held);
    h.run(150);
    CHECK(h.gpio.requests > req);
    h.run(100);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
}

TEST(sm_runtime_stream_error_counts_as_failure) {
    HalRig h;
    toLive(h);
    CaptureResult r;
    r.type = CaptureResult::Type::STREAM_ERROR;
    r.streamGen = h.sm->streamGen();
    h.sm->onCaptureResult(r);
    CHECK_EQ(h.pub(), ReverseState::NO_SIGNAL);
    h.pump();
    h.run(100);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
}

TEST(sm_video_signal_source_bring_up_only) {
    HalConfigInputs in = HalRig::defaultInputs();
    in.dt->source = ReverseSource::VIDEO_SIGNAL;
    HalRig h(in);
    h.tp.status = Tp2850Status{false, VideoStandard::PAL, 720, 576};
    h.boot();
    CHECK_EQ(h.phase(), Phase::IDLE);
    h.sm->onLineEvent(false, h.clock.boottimeNs());  // the GPIO is not the trigger in this mode
    CHECK_EQ(h.phase(), Phase::IDLE);
    h.setSignal(true);
    CHECK_EQ(h.pub(), ReverseState::STARTING);
    h.run(80);
    CHECK_EQ(h.pub(), ReverseState::LIVE);
    h.setSignal(false);
    h.run(5);
    CHECK_EQ(h.pub(), ReverseState::OFF);
}

TEST(sm_next_deadline_is_never_in_the_past_or_beyond_keepalive) {
    HalRig h;
    toLive(h);
    for (int i = 0; i < 50; ++i) {
        const int64_t now = h.clock.boottimeNs();
        const int64_t d = h.sm->nextDeadlineNs();
        CHECK(d >= now);
        CHECK(d <= now + ms(1000));
        h.run(37);
    }
}
