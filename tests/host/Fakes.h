// Deterministic fakes for the injected reverse-camera interfaces, plus two harnesses:
//   HalRig   StateMachine + FramePath with a simulated capture thread (FIFO command queue) and camera
//   ViewRig  ConsumerWatchdog with a fake SurfaceFlinger, HAL frame returner and PowerManager
// Nothing here uses a real device node, binder or a hardware value: the geometry is the spec's own example
// (PAL 720x576 in a 1280x720 buffer) and the CSI link values are placeholders the code only passes through.
#pragma once

#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

#include "Config.h"
#include "ConsumerWatchdog.h"
#include "EventLog.h"
#include "FramePath.h"
#include "Interfaces.h"
#include "Settings.h"
#include "StateMachine.h"

namespace reversecam {
inline std::ostream& operator<<(std::ostream& o, ReverseState s) { return o << toString(s); }
inline std::ostream& operator<<(std::ostream& o, StateReason r) { return o << toString(r); }
inline std::ostream& operator<<(std::ostream& o, StateMachine::Phase p) { return o << toString(p); }
namespace view {
inline std::ostream& operator<<(std::ostream& o, ConsumerWatchdog::Mode m) {
    return o << (m == ConsumerWatchdog::Mode::HIDDEN ? "HIDDEN" : m == ConsumerWatchdog::Mode::LIVE ? "LIVE" : "NO_SIGNAL");
}
}  // namespace view
}  // namespace reversecam

namespace fake {

using namespace reversecam;

class Clock : public reversecam::Clock {
  public:
    std::atomic<int64_t> boot{ms(100000)};
    std::atomic<int64_t> mono{ms(100000)};
    int64_t boottimeNs() const override { return boot.load(); }
    int64_t monotonicNs() const override { return mono.load(); }
    void advanceMs(int64_t v) {
        boot += ms(v);
        mono += ms(v);
    }
    void suspendMs(int64_t v) { boot += ms(v); }  // CLOCK_MONOTONIC stops in suspend
};

class Gpio : public GpioLine {
  public:
    bool physicalHigh = true;  // active-low line released
    bool failRequest = false;
    bool failRead = false;
    bool held = false;
    int requests = 0;
    bool request() override {
        ++requests;
        if (failRequest) return false;
        held = true;
        return true;
    }
    std::optional<bool> readPhysicalHigh() override {
        if (failRead) return std::nullopt;
        return physicalHigh;
    }
    void release() override { held = false; }
};

class Tp : public Tp2850Source {
  public:
    std::optional<Tp2850Status> status = Tp2850Status{true, VideoStandard::PAL, 720, 576};
    std::optional<CsiLink> link = CsiLink{1, 1};  // placeholder values: passed through, never interpreted
    std::optional<Tp2850Status> readStatus() override { return status; }
    std::optional<CsiLink> readLink() override { return link; }
};

class Listener : public StateListener {
  public:
    struct E {
        ReverseState s;
        StateReason r;
        int64_t t;
    };
    std::vector<E> events;  // keepalives excluded
    int keepalives = 0;
    void onState(ReverseState s, StateReason r, int64_t t) override {
        if (r == StateReason::KEEPALIVE) {
            ++keepalives;
            return;
        }
        events.push_back({s, r, t});
    }
    bool saw(ReverseState s) const {
        for (const E& e : events)
            if (e.s == s) return true;
        return false;
    }
};

class Wake : public WakeLock {
  public:
    bool held = false;
    bool fail = false;
    int acquires = 0;
    bool acquire() override {
        ++acquires;
        if (fail) return false;
        held = true;
        return true;
    }
    void release() override { held = false; }
};

class Sink : public FrameSink {
  public:
    std::vector<FrameOut> sent;
    bool autoReturn = true;
    FramePath* path = nullptr;
    std::vector<int32_t> toReturn;
    void send(const FrameOut& f) override {
        sent.push_back(f);
        if (autoReturn) toReturn.push_back(f.id);  // returned after the call (no re-entry under FramePath's mutex)
    }
    void flush() {
        for (const int32_t id : toReturn) path->doneWithFrame(id);
        toReturn.clear();
    }
};

class Copier : public FrameCopier {
  public:
    std::atomic<bool> fail{false};
    std::function<void()> during;  // runs inside the copy (models time passing or a concurrent gate close)
    bool copy(int32_t, int32_t, const Settings&) override {
        if (during) during();
        return !fail.load();
    }
};

class Dt : public DtReader {
  public:
    bool exists = true;
    std::map<std::string, std::string> props = {
        {"line-name", std::string("car-reverse") + '\0'},
        {"polarity", std::string("active-low") + '\0'},
        {"source", std::string("gpio") + '\0'},
    };
    bool nodeExists() override { return exists; }
    std::optional<std::string> readProperty(std::string_view name) override {
        const auto it = props.find(std::string(name));
        if (it == props.end()) return std::nullopt;
        return it->second;
    }
};

inline VendorConfig vendorConfig() {
    VendorConfig v;
    v.gpioChipLabel = "test-chip";  // test value; the real label comes from gate SE-3
    return v;
}

// Simulated capture thread: commands queue in FIFO order and run on pump().
class Capture : public CaptureControl {
  public:
    std::deque<CaptureCommand> queue;
    std::vector<CaptureCommand> history;
    bool stuck = false;
    bool failOpen = false;
    int failStreamOn = 0;  // the next N STREAM_ON fail
    void submit(const CaptureCommand& c) override {
        queue.push_back(c);
        history.push_back(c);
    }
    int count(CaptureCommand::Type ty) const {
        int n = 0;
        for (const auto& c : history) n += c.type == ty ? 1 : 0;
        return n;
    }
};

struct HalRig {
    Clock clock;
    Gpio gpio;
    Tp tp;
    Capture capture;
    Listener listener;
    Wake wake;
    Sink sink;
    Copier copier;
    EventLog log;
    SettingsService settings{SettingsStore("/nonexistent", vendorConfig().defaults), vendorConfig().defaults,
                             &log, &clock};
    FramePath frames{clock, sink, copier, settings, ms(200)};
    std::unique_ptr<StateMachine> sm;

    // Simulated camera inside the capture thread.
    int32_t liveGen = 0;     // gen of the stream DCAM is running
    int64_t counter = 0;
    int64_t frameAgeMs = 5;  // DCAM completion → handled by the capture thread
    bool cameraFrozen = false;
    int periodMs = 33;
    int64_t tick = 0;

    explicit HalRig(HalConfigInputs in = defaultInputs()) {
        sink.path = &frames;
        frames.setClient(true);
        sm = std::make_unique<StateMachine>(
            StateMachine::Deps{clock, gpio, tp, capture, frames, listener, wake, log}, std::move(in));
    }

    static HalConfigInputs defaultInputs() {
        HalConfigInputs in;
        in.vendor = vendorConfig();
        in.dt = DtConfig{"car-reverse", Polarity::ACTIVE_LOW, ReverseSource::GPIO};
        in.maxWidth = 1280;
        in.maxHeight = 720;
        return in;
    }

    // Runs every queued capture command (unless stuck) and answers the state machine.
    void pump() {
        while (!capture.stuck && !capture.queue.empty()) {
            const CaptureCommand c = capture.queue.front();
            capture.queue.pop_front();
            CaptureResult r;
            r.streamGen = c.streamGen;
            r.timeNs = clock.boottimeNs();
            switch (c.type) {
                case CaptureCommand::Type::OPEN:
                    r.type = CaptureResult::Type::OPENED;
                    r.ok = !capture.failOpen;
                    break;
                case CaptureCommand::Type::CLOSE:
                    r.type = CaptureResult::Type::CLOSED;
                    liveGen = 0;
                    frames.onStreamOff();
                    break;
                case CaptureCommand::Type::STREAM_ON:
                    r.type = CaptureResult::Type::STREAM_ON;
                    if (capture.failStreamOn > 0) {
                        --capture.failStreamOn;
                        r.ok = false;
                        liveGen = 0;
                    } else {
                        liveGen = c.streamGen;
                        frames.onStreamOn(c.streamGen, r.timeNs, c.geometry.width, c.geometry.height);
                    }
                    break;
                case CaptureCommand::Type::STREAM_OFF:
                    r.type = CaptureResult::Type::STREAM_OFF;
                    liveGen = 0;
                    frames.onStreamOff();
                    break;
            }
            frames.noteProgress();
            sm->onCaptureResult(r);
        }
    }

    // One DCAM completion, as the capture thread would see it.
    FramePath::Outcome emit(int64_t ageMs) {
        frames.noteProgress();
        DcamFrame f;
        f.captureNs = clock.boottimeNs() - ms(ageMs);
        f.counter = ++counter;
        const FramePath::Outcome o = frames.onDcamFrame(f);
        sink.flush();
        return o;
    }

    void boot() {
        sm->start();
        pump();
    }

    // Advances `n` ms in 1 ms steps; the camera produces a frame every periodMs while a stream runs with signal.
    void run(int64_t n) {
        for (int64_t i = 0; i < n; ++i) {
            clock.advanceMs(1);
            ++tick;
            if (!capture.stuck && liveGen != 0 && tp.status && tp.status->signal && tick % periodMs == 0) {
                // A frozen camera still lets the capture thread's bounded frame wait return (progress).
                if (cameraFrozen) frames.noteProgress();
                else emit(frameAgeMs);
            }
            pump();
            sm->onTimer();
            pump();
        }
    }

    void reverse(bool on) {
        gpio.physicalHigh = !on;  // active-low
        sm->onLineEvent(gpio.physicalHigh, clock.boottimeNs());
        pump();
    }

    void setSignal(bool on, VideoStandard std = VideoStandard::PAL, uint32_t w = 720, uint32_t h = 576) {
        tp.status = Tp2850Status{on, std, w, h};
        sm->onTpChanged();
        pump();
    }

    StateMachine::Phase phase() const { return sm->phase(); }
    ReverseState pub() const { return sm->published(); }
};

// ---- reverseview fakes ---------------------------------------------------------------------------------------

class Compositor : public view::Compositor {
  public:
    struct Op {
        enum Kind { FRAME, NO_SIGNAL, HIDE } kind;
        int32_t frameId;
        int64_t captureNs;
        view::TxId tx;
        int client;
    };
    std::vector<Op> ops;
    view::TxId nextTx = 1;
    int client = 0;
    int connects = 0;
    int freshConnects = 0;
    bool failConnect = false;
    bool stalled = false;  // SIGSTOPped SurfaceFlinger: transactions are accepted, nothing completes
    std::vector<view::TxId> completable;

    bool connect() override {
        ++connects;
        if (failConnect) return false;
        ++client;
        return true;
    }
    bool connectFresh() override {
        ++freshConnects;
        if (failConnect) return false;
        ++client;
        return true;
    }
    view::TxId add(Op::Kind k, int32_t id, int64_t cap) {
        const view::TxId tx = nextTx++;
        ops.push_back({k, id, cap, tx, client});
        completable.push_back(tx);
        return tx;
    }
    view::TxId showFrame(const view::Frame& f) override { return add(Op::FRAME, f.id, f.captureNs); }
    view::TxId showNoSignal() override { return add(Op::NO_SIGNAL, 0, 0); }
    view::TxId hide() override { return add(Op::HIDE, 0, 0); }
    const Op* last() const { return ops.empty() ? nullptr : &ops.back(); }
};

class Returner : public view::FrameReturner {
  public:
    std::vector<int32_t> done;
    std::vector<int32_t> presented;
    void doneWithFrame(int32_t id) override { done.push_back(id); }
    void reportPresented(int32_t id, int64_t) override { presented.push_back(id); }
    bool returned(int32_t id) const {
        for (const int32_t d : done)
            if (d == id) return true;
        return false;
    }
};

class Pm : public view::PowerManagerClient {
  public:
    bool held = false;
    bool interactive = true;
    int acquires = 0;
    int wakeUps = 0;
    bool acquireWakeLock() override {
        ++acquires;
        held = true;
        interactive = true;  // ACQUIRE_CAUSES_WAKEUP
        return true;
    }
    void releaseWakeLock() override { held = false; }
    bool isInteractive() override { return interactive; }
    void wakeUp() override {
        ++wakeUps;
        interactive = true;
    }
};

struct ViewRig {
    Clock clock;
    Compositor sf;
    Returner hal;
    Pm pm;
    EventLog log;
    view::ConsumerWatchdog w{clock, sf, hal, pm, &log};
    int32_t nextId = 1;
    int32_t gen = 1;

    ViewRig() {
        w.start();
        w.onHalConnected();
        w.onPowerManagerPublished();
    }

    void state(ReverseState s, StateReason r = StateReason::NONE) { w.onState(s, r, clock.boottimeNs()); }

    // Completes every transaction SurfaceFlinger has accepted (unless stalled).
    void present() {
        if (sf.stalled) return;
        std::vector<view::TxId> c;
        c.swap(sf.completable);
        for (const view::TxId tx : c) w.onTransactionComplete(tx, clock.boottimeNs());
    }

    int32_t frame(int64_t ageMs = 5, std::optional<int32_t> genOverride = std::nullopt,
                  std::optional<int64_t> captureNs = std::nullopt) {
        view::Frame f;
        f.id = nextId++;
        f.streamGen = genOverride ? *genOverride : gen;
        f.captureNs = captureNs ? *captureNs : clock.boottimeNs() - ms(ageMs);
        w.onFrame(f);
        return f.id;
    }

    // `n` ms in 1 ms steps with a frame every `period` ms (0 = none), presenting as SurfaceFlinger would.
    // `keepalive`: the HAL's 1 s onState keepalive.
    void run(int64_t n, int period = 33, bool keepalive = true) {
        for (int64_t i = 0; i < n; ++i) {
            clock.advanceMs(1);
            ++t;
            if (period > 0 && t % period == 0) frame();
            if (keepalive && t % 1000 == 0) w.onState(lastState, StateReason::KEEPALIVE, clock.boottimeNs());
            present();
            w.tick();
        }
    }
    void stateTracked(ReverseState s, StateReason r = StateReason::NONE) {
        lastState = s;
        state(s, r);
    }

    int64_t t = 0;
    ReverseState lastState = ReverseState::OFF;
};

}  // namespace fake
