// reverseview glue: ViewController (instances, registration retries, buffers) over the real ConsumerWatchdog,
// the fail-closed SurfaceFlinger / PowerManager adapters, and the ViewMain start-up order.
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <set>

#include "FailClosed.h"
#include "Rig.h"
#include "TestMain.h"
#include "ViewMain.h"

using namespace reversecam;
using namespace reversecam::view;
using namespace rig;

namespace {
struct VRig {
    fake::Clock clock;
    fake::Compositor sf;
    fake::Pm pm;
    EventLog log;
    BufferTable buffers;
    CallQueue out{8};
    TaskQueue present;
    ViewController c{clock, sf, pm, &log, buffers, out, present};
    std::shared_ptr<FakeSession> s = std::make_shared<FakeSession>();
    int32_t nextId = 1;
    VRig() {
        c.start();
        c.onPowerManagerPublished();
    }
    // The outbox worker and the present thread, run by hand until both are idle.
    void drain() {
        for (;;) {
            bool did = false;
            while (out.runOne()) did = true;
            did = present.runPending() > 0 || did;
            if (!did) return;
        }
    }
    void connect(uint64_t inst, std::shared_ptr<HalSession> session) {
        c.onHalConnected(inst, std::move(session));
        drain();
    }
    int32_t frame(uint64_t inst, int64_t ageMs = 5, int32_t gen = 1) {
        Frame f;
        f.id = nextId++;
        f.streamGen = gen;
        f.captureNs = clock.boottimeNs() - ms(ageMs);
        c.onFrame(inst, f, buf());
        drain();
        return f.id;
    }
    void run(int64_t n) {
        for (int64_t i = 0; i < n; ++i) {
            clock.advanceMs(1);
            for (view::TxId tx : sf.completable) c.onTransactionComplete(tx, clock.boottimeNs());
            sf.completable.clear();
            c.tick();
            drain();
        }
    }
};
}  // namespace

TEST(view_registers_state_then_frame) {
    VRig r;
    r.connect(1, r.s);
    CHECK(r.s->calls == (std::vector<std::string>{"state", "frame"}));
    CHECK(r.c.registration() == ViewController::Registration::DONE);
}

TEST(view_busy_frame_client_retried_every_100ms) {
    VRig r;
    r.s->frameResults = {Ex::ILLEGAL_STATE, Ex::ILLEGAL_STATE, Ex::NONE};
    r.connect(1, r.s);
    CHECK(r.c.registration() == ViewController::Registration::FRAME_PENDING);
    r.run(99);
    CHECK_EQ(r.s->count("frame"), 1);
    r.run(1);
    CHECK_EQ(r.s->count("frame"), 2);
    r.run(100);
    CHECK_EQ(r.s->count("frame"), 3);
    CHECK(r.c.registration() == ViewController::Registration::DONE);
    CHECK_EQ(r.s->count("state"), 1);
}

TEST(view_security_refusal_retried_slowly) {
    VRig r;
    r.s->stateResults = {Ex::SECURITY};
    r.connect(1, r.s);
    r.run(999);
    CHECK_EQ(r.s->count("state"), 1);
    r.run(1);
    CHECK_EQ(r.s->count("state"), 2);
}

TEST(view_live_frame_shown_and_returned) {
    VRig r;
    r.connect(1, r.s);
    r.c.onState(1, ReverseState::LIVE, StateReason::SIGNAL, 0);
    const int32_t a = r.frame(1);
    CHECK(r.c.watchdog().mode() == ConsumerWatchdog::Mode::LIVE);
    CHECK_EQ(r.buffers.size(), size_t{1});
    r.run(1);
    r.frame(1);
    r.run(2);  // replacement latched: the first buffer goes back
    bool back = false;
    for (int32_t d : r.s->done) back = back || d == a;
    CHECK(back);
    CHECK(!r.buffers.get(a));
}

TEST(view_stale_frame_never_shown) {
    VRig r;
    r.connect(1, r.s);
    r.c.onState(1, ReverseState::LIVE, StateReason::SIGNAL, 0);
    const int32_t a = r.frame(1, 250);  // V1: older than 200 ms
    CHECK(r.c.watchdog().mode() != ConsumerWatchdog::Mode::LIVE);
    for (const auto& op : r.sf.ops) CHECK(op.kind != fake::Compositor::Op::FRAME);
    CHECK_EQ(r.s->done.size(), size_t{1});
    CHECK_EQ(r.s->done[0], a);
    CHECK_EQ(r.buffers.size(), size_t{0});
}

TEST(view_frame_without_buffer_refused) {
    VRig r;
    r.connect(1, r.s);
    r.c.onState(1, ReverseState::LIVE, StateReason::SIGNAL, 0);
    Frame f;
    f.id = 9;
    f.streamGen = 1;
    f.captureNs = r.clock.boottimeNs();
    r.c.onFrame(1, f, nullptr);
    r.drain();
    CHECK(r.c.watchdog().mode() != ConsumerWatchdog::Mode::LIVE);
    CHECK_EQ(r.s->done.size(), size_t{1});
}

TEST(view_old_instance_events_dropped_death_shows_no_signal) {
    VRig r;
    r.connect(1, r.s);
    r.c.onState(1, ReverseState::LIVE, StateReason::SIGNAL, 0);
    r.frame(1);
    CHECK(r.c.watchdog().mode() == ConsumerWatchdog::Mode::LIVE);
    r.c.onHalDied(1);
    CHECK(r.c.watchdog().mode() == ConsumerWatchdog::Mode::NO_SIGNAL);  // V3: never the last frame
    CHECK_EQ(r.buffers.size(), size_t{0});  // dropped, not returned to a dead HAL
    const size_t doneBefore = r.s->done.size();
    r.frame(1);  // late oneway call from the dead instance
    r.c.onState(1, ReverseState::OFF, StateReason::NONE, 0);
    CHECK_EQ(r.c.droppedStale(), uint64_t{2});
    CHECK(r.c.watchdog().mode() == ConsumerWatchdog::Mode::NO_SIGNAL);
    CHECK_EQ(r.s->done.size(), doneBefore);
    // The replacement instance: registers again; OFF ends V3.
    auto s2 = std::make_shared<FakeSession>();
    r.connect(2, s2);
    CHECK(s2->calls == (std::vector<std::string>{"state", "frame"}));
    r.c.onState(2, ReverseState::OFF, StateReason::NONE, 0);
    CHECK(r.c.watchdog().mode() == ConsumerWatchdog::Mode::HIDDEN);
    CHECK(!r.c.watchdog().displayRequestHeld());
}

TEST(view_death_while_off_stays_hidden) {
    VRig r;
    r.connect(1, r.s);
    r.c.onState(1, ReverseState::OFF, StateReason::NONE, 0);
    r.c.onHalDied(1);
    r.run(11000);
    CHECK(r.c.watchdog().mode() == ConsumerWatchdog::Mode::HIDDEN);
    CHECK_EQ(r.pm.acquires, 0);
}

TEST(view_fail_closed_adapters_keep_layer_hidden) {
    fake::Clock clock;
    FailClosedCompositor sf;
    FailClosedPowerManager pm;
    BufferTable buffers;
    CallQueue out;
    TaskQueue present;
    ViewController c(clock, sf, pm, nullptr, buffers, out, present);
    const auto drain = [&] {
        while (out.runOne() || present.runPending() > 0) {
        }
    };
    c.start();
    c.onPowerManagerPublished();
    auto s = std::make_shared<FakeSession>();
    c.onHalConnected(1, s);
    drain();
    c.onState(1, ReverseState::LIVE, StateReason::SIGNAL, 0);
    Frame f;
    f.id = 1;
    f.streamGen = 1;
    f.captureNs = clock.boottimeNs();
    c.onFrame(1, f, buf());
    drain();
    CHECK(c.watchdog().mode() == ConsumerWatchdog::Mode::HIDDEN);
    CHECK(!c.watchdog().shownFrame().has_value());
    CHECK(!c.watchdog().displayRequestHeld());
    CHECK_EQ(s->done.size(), size_t{1});  // the frame went straight back
    CHECK(!pm.acquireWakeLock());
    CHECK(pm.isInteractive());  // so the wake-up loop never calls wakeUp
}

TEST(view_main_order_never_waits_for_hal_or_power) {
    fake::Clock clock;
    fake::Compositor sf;
    fake::Pm pm;
    BufferTable buffers;
    CallQueue out;
    TaskQueue present;
    ViewController c(clock, sf, pm, nullptr, buffers, out, present);
    std::vector<std::string> seen;
    std::function<void()> published;
    ViewPlatform p;
    p.waitForSurfaceFlinger = [&] {
        seen.emplace_back("sf");
        return true;
    };
    p.watchPowerManager = [&](std::function<void()> cb) {
        seen.emplace_back("power");
        published = std::move(cb);
    };
    p.startHalWatch = [&] { seen.emplace_back("hal"); };
    ViewMain vm(std::move(p), c);
    CHECK(vm.init());
    CHECK(vm.steps() == (std::vector<std::string>{"wait_surfaceflinger", "compositor", "power_watch", "hal_watch"}));
    CHECK(seen == (std::vector<std::string>{"sf", "power", "hal"}));
    CHECK_EQ(sf.connects, 1);
    ViewPlatform bad;
    bad.waitForSurfaceFlinger = [] { return false; };
    bad.watchPowerManager = [](std::function<void()>) {};
    bad.startHalWatch = [] {};
    ViewMain vm2(std::move(bad), c);
    CHECK(!vm2.init());
}

TEST(view_no_hal_call_on_present_thread) {
    VRig r;
    r.c.onHalConnected(1, r.s);  // no drain: everything must still be queued
    CHECK(r.s->calls.empty());
    CHECK(r.c.registrationInFlight());
    CHECK_EQ(r.out.queued(), size_t{1});
    r.drain();
    r.c.onState(1, ReverseState::LIVE, StateReason::SIGNAL, 0);
    Frame f;
    f.id = 50;
    f.streamGen = 1;
    f.captureNs = r.clock.boottimeNs() - ms(250);  // stale → returned
    r.c.onFrame(1, f, buf());
    CHECK(r.s->done.empty());  // queued, not called
    r.drain();
    CHECK(r.s->done == (std::vector<int32_t>{50}));
}

TEST(view_registration_result_from_old_instance_ignored) {
    VRig r;
    auto s1 = std::make_shared<FakeSession>();
    r.c.onHalConnected(1, s1);  // state registration queued for instance 1
    r.c.onHalDied(1);
    auto s2 = std::make_shared<FakeSession>();
    s2->stateResults = {Ex::SECURITY};
    r.c.onHalConnected(2, s2);
    r.drain();
    // Instance 1's successful answer must not advance instance 2, whose own answer was a refusal.
    CHECK(r.c.registration() == ViewController::Registration::STATE_PENDING);
    CHECK_EQ(s2->count("frame"), 0);
}

TEST(view_full_outbox_never_drops_frame_returns) {
    VRig r;
    r.connect(1, r.s);
    r.c.onState(1, ReverseState::LIVE, StateReason::SIGNAL, 0);
    // A stalled HAL: the outbox worker is stuck and the queue is full of other calls.
    for (size_t i = 0; i < r.out.capacity(); ++i) CHECK(r.out.tryPost([] {}));
    std::vector<int32_t> sent;
    for (int i = 0; i < 4; ++i) {  // the HAL's whole 4-slot pool, every frame stale → returned
        Frame f;
        f.id = 100 + i;
        f.streamGen = 1;
        f.captureNs = r.clock.boottimeNs() - ms(300);
        r.c.onFrame(1, f, buf());
        sent.push_back(f.id);
    }
    CHECK_EQ(r.c.pendingReturns(), size_t{4});  // kept, not dropped
    CHECK(r.s->done.empty());
    CHECK_EQ(r.buffers.size(), size_t{0});
    // Still full on every tick: nothing is lost, nothing grows beyond the pending set.
    for (int i = 0; i < 50; ++i) {
        r.clock.advanceMs(10);
        r.c.tick();
    }
    CHECK_EQ(r.out.queued(), r.out.capacity());
    CHECK_EQ(r.c.pendingReturns(), size_t{4});
    // Recovery: the worker drains its backlog, then tick() queues the single drain call.
    while (r.out.runOne()) {
    }
    r.c.tick();
    CHECK_EQ(r.out.queued(), size_t{1});
    r.drain();
    std::vector<int32_t> got = r.s->done;
    std::sort(got.begin(), got.end());
    CHECK(got == sent);
    CHECK_EQ(r.c.pendingReturns(), size_t{0});
}

TEST(view_one_drain_call_returns_first_and_coalesces_presents) {
    VRig r;
    r.connect(1, r.s);
    r.c.onState(1, ReverseState::LIVE, StateReason::SIGNAL, 0);
    struct Rec : FakeSession {
        std::vector<std::string> order;
        void doneWithFrame(int32_t id) override {
            order.push_back("done" + std::to_string(id));
            FakeSession::doneWithFrame(id);
        }
        void reportPresented(int32_t id, int64_t) override { order.push_back("present" + std::to_string(id)); }
    };
    auto rec = std::make_shared<Rec>();
    r.connect(2, rec);
    r.c.onState(2, ReverseState::LIVE, StateReason::SIGNAL, 0);
    r.c.reportPresented(7, 1);
    r.c.reportPresented(8, 2);
    r.c.doneWithFrame(5);
    r.c.reportPresented(9, 3);
    r.c.doneWithFrame(6);
    CHECK_EQ(r.out.queued(), size_t{1});  // one drain call, however many frames
    r.drain();
    CHECK(rec->order == (std::vector<std::string>{"done5", "done6", "present9"}));
    CHECK_EQ(r.c.coalescedPresents(), uint64_t{2});
}

TEST(view_pending_returns_dropped_on_hal_death) {
    VRig r;
    r.connect(1, r.s);
    for (size_t i = 0; i < r.out.capacity(); ++i) CHECK(r.out.tryPost([] {}));
    r.c.doneWithFrame(3);
    CHECK_EQ(r.c.pendingReturns(), size_t{1});
    r.c.onHalDied(1);
    CHECK_EQ(r.c.pendingReturns(), size_t{0});  // never returned to a dead instance
    while (r.out.runOne()) {
    }
    r.c.tick();
    CHECK(r.s->done.empty());
}

namespace {
// A HAL whose binder calls hang (SIGSTOPped HAL or capture thread holding FramePath's mutex): RC-F1.
class BlockingSession : public HalSession {
  public:
    std::mutex mu;
    std::condition_variable cv;
    bool released = false;
    std::atomic<int> blockedCalls{0};
    std::mutex idsMu;
    std::set<int32_t> returned;
    Ex registerStateCallback() override { return Ex::NONE; }
    Ex registerFrameClient() override { return Ex::NONE; }
    void doneWithFrame(int32_t id) override {
        block();
        std::lock_guard<std::mutex> l(idsMu);
        returned.insert(id);
    }
    size_t returnedCount() {
        std::lock_guard<std::mutex> l(idsMu);
        return returned.size();
    }
    void reportPresented(int32_t, int64_t) override { block(); }
    void release() {
        {
            std::lock_guard<std::mutex> l(mu);
            released = true;
        }
        cv.notify_all();
    }

  private:
    void block() {
        ++blockedCalls;
        std::unique_lock<std::mutex> l(mu);
        cv.wait(l, [this] { return released; });
    }
};
}  // namespace

TEST(thread_view_blocked_hal_does_not_stop_watchdog) {
    fake::Clock clock;
    fake::Compositor sf;
    fake::Pm pm;
    BufferTable buffers;
    CallQueue out(8);
    TaskQueue present;
    ViewController c(clock, sf, pm, nullptr, buffers, out, present);
    c.start();
    c.onPowerManagerPublished();
    auto hal = std::make_shared<BlockingSession>();
    out.start();
    c.onHalConnected(1, hal);
    for (int i = 0; i < 1000 && c.registration() != ViewController::Registration::DONE; ++i) {
        present.waitFor(1'000'000);
        present.runPending();
    }
    CHECK(c.registration() == ViewController::Registration::DONE);

    c.onState(1, ReverseState::LIVE, StateReason::SIGNAL, clock.boottimeNs());
    int32_t id = 1;
    const auto step = [&](int64_t msTotal, bool frames) {
        for (int64_t i = 0; i < msTotal; ++i) {
            clock.advanceMs(1);
            if (frames && i % 33 == 0) {
                Frame f;
                f.id = id++;
                f.streamGen = 1;
                f.captureNs = clock.boottimeNs() - ms(5);
                c.onFrame(1, f, buf());
            }
            for (view::TxId tx : sf.completable) c.onTransactionComplete(tx, clock.boottimeNs());
            sf.completable.clear();
            present.runPending();
            c.tick();
        }
    };
    step(400, true);  // live; the first returned buffer hangs the outbox worker
    CHECK(c.watchdog().mode() == ConsumerWatchdog::Mode::LIVE);
    for (int i = 0; i < 1000 && hal->blockedCalls.load() == 0; ++i) present.waitFor(1'000'000);
    CHECK(hal->blockedCalls.load() >= 1);

    // The HAL's capture stops too. The present thread keeps running: V2 shows no-signal within 500 ms.
    step(501, false);
    CHECK(c.watchdog().mode() == ConsumerWatchdog::Mode::NO_SIGNAL);
    // No keepalive (hung control thread): V4 at 3 s, hidden and request released at 3 s + 10 s.
    step(13000, false);
    CHECK(c.watchdog().mode() == ConsumerWatchdog::Mode::HIDDEN);
    CHECK(!c.watchdog().displayRequestHeld());
    CHECK(out.queued() <= out.capacity());
    CHECK(c.droppedCalls() == 0 || c.pendingReturns() > 0);
    // Recovery: the HAL resumes. Every buffer it handed over comes back (none was dropped while it was stalled).
    hal->release();
    const size_t sent = static_cast<size_t>(id - 1);
    for (int i = 0; i < 2000 && hal->returnedCount() < sent; ++i) {
        clock.advanceMs(1);
        for (view::TxId tx : sf.completable) c.onTransactionComplete(tx, clock.boottimeNs());
        sf.completable.clear();
        present.waitFor(1'000'000);
        present.runPending();
        c.tick();
    }
    CHECK_EQ(hal->returnedCount(), sent);
    CHECK_EQ(c.pendingReturns(), size_t{0});
    out.stop();
}
