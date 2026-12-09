// Producer and consumer together on one fake clock, with the binder hops modelled as queues (oneway calls never
// re-enter the caller). Checks K2 end to end: what is on the panel is never a frame older than 200 ms once a
// fault has been detected, and both sides reach no-signal on their own.
#include <deque>

#include "Fakes.h"
#include "TestMain.h"

using namespace reversecam;
using Mode = view::ConsumerWatchdog::Mode;
using Op = fake::Compositor::Op;

namespace {

struct Wire : StateListener, FrameSink, view::FrameReturner {
    std::deque<FrameOut> frames;
    std::deque<std::pair<ReverseState, StateReason>> states;
    std::deque<int32_t> done;
    bool halAlive = true;
    void onState(ReverseState s, StateReason r, int64_t) override {
        if (halAlive) states.push_back({s, r});
    }
    void send(const FrameOut& f) override {
        if (halAlive) frames.push_back(f);
    }
    void doneWithFrame(int32_t id) override { done.push_back(id); }
    void reportPresented(int32_t, int64_t) override {}
};

struct System {
    fake::Clock clock;
    fake::Gpio gpio;
    fake::Tp tp;
    fake::Capture capture;
    fake::Wake wake;
    fake::Copier copier;
    Wire wire;
    EventLog log;
    SettingsService settings{SettingsStore("/nonexistent", fake::vendorConfig().defaults),
                             fake::vendorConfig().defaults, &log, &clock};
    FramePath frames{clock, wire, copier, settings, ms(200)};
    StateMachine sm;
    fake::Compositor sf;
    fake::Pm pm;
    view::ConsumerWatchdog view{clock, sf, wire, pm, &log};

    int32_t liveGen = 0;
    int64_t counter = 0;
    bool frozenCounter = false;  // DCAM re-delivers the same buffer
    bool cameraOff = false;
    bool controlHung = false;  // the HAL control thread is stuck: no timers, no state, no command handling
    int64_t tick = 0;
    int64_t worstVisibleAgeAfterNs = 0;  // set by run(): age of the camera image on the panel

    explicit System(HalConfigInputs in = fake::HalRig::defaultInputs())
        : sm{StateMachine::Deps{clock, gpio, tp, capture, frames, wire, wake, log}, std::move(in)} {
        frames.setClient(true);
        view.start();
        view.onHalConnected();
        view.onPowerManagerPublished();
        sm.start();
        pump();
    }

    void pump() {
        while (!capture.stuck && !capture.queue.empty()) {
            const CaptureCommand c = capture.queue.front();
            capture.queue.pop_front();
            CaptureResult r;
            r.streamGen = c.streamGen;
            r.timeNs = clock.boottimeNs();
            if (c.type == CaptureCommand::Type::OPEN) r.type = CaptureResult::Type::OPENED;
            if (c.type == CaptureCommand::Type::CLOSE) r.type = CaptureResult::Type::CLOSED;
            if (c.type == CaptureCommand::Type::STREAM_ON) {
                r.type = CaptureResult::Type::STREAM_ON;
                liveGen = c.streamGen;
                frames.onStreamOn(c.streamGen, r.timeNs, c.geometry.width, c.geometry.height);
            }
            if (c.type == CaptureCommand::Type::STREAM_OFF || c.type == CaptureCommand::Type::CLOSE) {
                if (c.type == CaptureCommand::Type::STREAM_OFF) r.type = CaptureResult::Type::STREAM_OFF;
                liveGen = 0;
                frames.onStreamOff();
            }
            frames.noteProgress();
            sm.onCaptureResult(r);
        }
    }

    void deliver() {
        while (!wire.states.empty()) {
            view.onState(wire.states.front().first, wire.states.front().second, clock.boottimeNs());
            wire.states.pop_front();
        }
        while (!wire.frames.empty()) {
            const FrameOut f = wire.frames.front();
            wire.frames.pop_front();
            view.onFrame(view::Frame{f.id, f.streamGen, f.captureNs, f.transform, f.fill});
        }
        while (!wire.done.empty()) {
            if (wire.halAlive) frames.doneWithFrame(wire.done.front());
            wire.done.pop_front();
        }
        if (!sf.stalled) {
            std::vector<view::TxId> c;
            c.swap(sf.completable);
            for (const view::TxId tx : c) view.onTransactionComplete(tx, clock.boottimeNs());
        }
    }

    // Age of what the panel shows now (0 if not a camera frame). The panel shows the newest completed transaction
    // of the current client; with SurfaceFlinger stalled it keeps the last one completed before the stall.
    int64_t visibleCameraAgeNs() const {
        if (sf.ops.empty() || sf.ops.back().kind != Op::FRAME) return 0;
        return clock.boottimeNs() - sf.ops.back().captureNs;
    }

    void run(int64_t n) {
        for (int64_t i = 0; i < n; ++i) {
            clock.advanceMs(1);
            ++tick;
            if (wire.halAlive && !capture.stuck && liveGen != 0 && !cameraOff && tick % 33 == 0) {
                frames.noteProgress();
                DcamFrame f;
                f.captureNs = clock.boottimeNs() - ms(5);
                f.counter = frozenCounter ? counter : ++counter;
                frames.onDcamFrame(f);
            }
            if (wire.halAlive && !controlHung) {
                pump();
                sm.onTimer();
                pump();
            }
            deliver();
            view.tick();
            deliver();
        }
    }

    void reverse(bool on) {
        gpio.physicalHigh = !on;
        sm.onLineEvent(gpio.physicalHigh, clock.boottimeNs());
        pump();
        deliver();
    }
};

}  // namespace

TEST(e2e_reverse_on_live_off) {
    System s;
    s.reverse(true);
    s.run(150);
    CHECK_EQ(s.sm.published(), ReverseState::LIVE);
    CHECK_EQ(s.view.mode(), Mode::LIVE);
    CHECK(s.pm.held);
    s.reverse(false);
    s.run(5);
    CHECK_EQ(s.view.mode(), Mode::HIDDEN);
    CHECK(!s.pm.held);
    CHECK(!s.wake.held);
    CHECK_EQ(s.frames.snapshot().held, size_t(0));  // every buffer came back
}

TEST(e2e_repeated_dcam_buffer_goes_no_signal_on_both_sides) {
    System s;
    s.reverse(true);
    s.run(200);
    s.frozenCounter = true;  // DCAM keeps completing the same buffer
    const int64_t t0 = s.clock.boottimeNs();
    bool viewNoSignal = false;
    bool halNoSignal = false;
    int64_t viewAt = 0;
    int64_t halAt = 0;
    while (s.clock.boottimeNs() - t0 < ms(1000)) {
        s.run(1);
        if (!viewNoSignal && s.view.mode() == Mode::NO_SIGNAL) {
            viewNoSignal = true;
            viewAt = s.clock.boottimeNs() - t0;
        }
        if (!halNoSignal && s.sm.published() == ReverseState::NO_SIGNAL) {
            halNoSignal = true;
            halAt = s.clock.boottimeNs() - t0;
        }
    }
    CHECK(viewNoSignal);
    CHECK(halNoSignal);
    CHECK(viewAt <= ms(500));
    CHECK(halAt <= ms(500));
    CHECK(s.sm.stats().framesStale > 0);
}

TEST(e2e_hal_death_never_leaves_the_last_frame_up) {
    System s;
    s.reverse(true);
    s.run(200);
    CHECK_EQ(s.view.mode(), Mode::LIVE);
    s.wire.halAlive = false;  // kill -9 the HAL
    s.view.onHalDied();
    CHECK_EQ(s.view.mode(), Mode::NO_SIGNAL);
    s.run(10050);
    CHECK_EQ(s.view.mode(), Mode::HIDDEN);
    CHECK(!s.pm.held);
}

TEST(e2e_stale_image_is_never_visible_after_detection) {
    // Whatever stops (camera, HAL capture thread, SurfaceFlinger), from 700 ms after the stop the panel never
    // shows a camera image older than 200 ms through a working compositor.
    for (int scenario = 0; scenario < 3; ++scenario) {
        System s;
        s.reverse(true);
        s.run(300);
        if (scenario == 0) s.cameraOff = true;
        if (scenario == 1) s.capture.stuck = true;
        if (scenario == 2) s.sf.stalled = true;
        const int64_t t0 = s.clock.boottimeNs();
        while (s.clock.boottimeNs() - t0 < ms(3000)) {
            s.run(1);
            if (scenario == 2) continue;  // a stopped compositor shows what it shows; RV-SF1 covers it
            const int64_t age = s.visibleCameraAgeNs();
            if (s.clock.boottimeNs() - t0 >= ms(700)) CHECK(age == 0 || age <= ms(200));
        }
        if (scenario == 2) {
            CHECK(s.view.displayFault());
            CHECK(!s.pm.held);
        }
    }
}

TEST(e2e_review1_hung_control_thread_releases_the_display) {
    System s;
    s.reverse(true);
    s.run(300);
    CHECK_EQ(s.view.mode(), Mode::LIVE);
    s.controlHung = true;  // capture thread keeps sending fresh frames; no state, no keepalive, no gate close
    const size_t opsAtHang = s.sf.ops.size();
    s.run(3100);
    CHECK_EQ(s.view.mode(), Mode::NO_SIGNAL);  // V4 refuses the silent HAL's frames
    const size_t opsAtSilence = s.sf.ops.size();
    s.run(10100);
    CHECK_EQ(s.view.mode(), Mode::HIDDEN);
    CHECK(!s.pm.held);
    int framesAfterSilence = 0;
    for (size_t i = opsAtSilence; i < s.sf.ops.size(); ++i) framesAfterSilence += s.sf.ops[i].kind == Op::FRAME;
    CHECK_EQ(framesAfterSilence, 0);
    CHECK(s.sf.ops.size() > opsAtHang);
}

TEST(e2e_review2_config_fault_never_covers_the_ui) {
    HalConfigInputs in = fake::HalRig::defaultInputs();
    in.vendor.reset();
    in.vendorError = "unknown key";
    System s(in);
    s.reverse(true);
    s.run(15000);
    CHECK_EQ(s.sm.published(), ReverseState::FAULT);
    CHECK_EQ(s.view.mode(), Mode::HIDDEN);
    CHECK_EQ(s.pm.acquires, 0);
    CHECK(!s.wake.held);
}
