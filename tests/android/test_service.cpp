// CallerAuth (RC-H5 caller table) and ServiceCore (IReverseCamera semantics of reverse-service §7).
#include <thread>

#include "CallerAuth.h"
#include "Rig.h"
#include "TestMain.h"

using namespace reversecam;
using namespace rig;

namespace {

// Expected §7 table: [method] -> allowed domains on user / on userdebug.
struct Row {
    Method m;
    bool rv, app, shellUser, shellDebug;
};
const Row kTable[] = {
    {Method::GET_STATE, true, true, false, true},
    {Method::REGISTER_STATE_CALLBACK, true, true, false, true},
    {Method::REGISTER_FRAME_CLIENT, true, false, false, false},
    {Method::DONE_WITH_FRAME, true, false, false, false},
    {Method::REPORT_PRESENTED, true, false, false, false},
    {Method::GET_SETTINGS, false, true, false, false},
    {Method::SET_SETTINGS, false, true, false, false},
    {Method::GET_STATS, false, true, false, true},
};

struct CoreRig {
    fake::Clock clock;
    fake::Copier copier;
    EventLog log;
    TempDir dir;
    Settings defaults{false, 0, "bob", "fit"};
    SettingsService settings{SettingsStore(dir.path, defaults), defaults, &log, &clock};
    struct Fwd : FrameSink {
        FrameSink* t = nullptr;
        void send(const FrameOut& f) override { t->send(f); }
    } fwd;
    FramePath frames{clock, fwd, copier, settings, ms(200)};
    TaskQueue control;
    CallerAuth auth;
    std::vector<std::pair<int32_t, int64_t>> presented;
    std::unique_ptr<svc::ServiceCore> core;

    explicit CoreRig(BuildVariant v = BuildVariant::USER) : auth(v) {
        svc::ServiceCore::Deps d{auth, frames, settings, control, nullptr, &log, &clock};
        d.onPresented = [this](int32_t id, int64_t ns) { presented.emplace_back(id, ns); };
        core = std::make_unique<svc::ServiceCore>(std::move(d));
        fwd.t = core.get();
    }
    // One valid DCAM frame through the real FramePath.
    FramePath::Outcome frame(int64_t ageMs = 5) {
        static int64_t counter = 0;
        DcamFrame f;
        f.captureNs = clock.boottimeNs() - ms(ageMs);
        f.counter = ++counter;
        return frames.onDcamFrame(f);
    }
    void stream(int32_t gen = 1) {
        frames.onStreamOn(gen, clock.boottimeNs(), 720, 576);
        frames.openGate(gen);
        clock.advanceMs(10);
    }
};

}  // namespace

TEST(auth_table_matches_spec) {
    for (BuildVariant v : {BuildVariant::USER, BuildVariant::USERDEBUG, BuildVariant::ENG}) {
        const CallerAuth a(v);
        const bool debug = v != BuildVariant::USER;
        for (const Row& r : kTable) {
            CHECK_EQ(a.allowed(r.m, CallerDomain::REVERSEVIEW), r.rv);
            CHECK_EQ(a.allowed(r.m, CallerDomain::LIBREHU_APP), r.app);
            CHECK_EQ(a.allowed(r.m, CallerDomain::SHELL), debug ? r.shellDebug : r.shellUser);
            CHECK(!a.allowed(r.m, CallerDomain::OTHER));
        }
    }
}

TEST(auth_sid_matching_is_exact) {
    CHECK(classifySid("u:r:reverseview:s0") == CallerDomain::REVERSEVIEW);
    CHECK(classifySid("u:r:librehu_app:s0") == CallerDomain::LIBREHU_APP);
    CHECK(classifySid("u:r:shell:s0") == CallerDomain::SHELL);
    for (const char* s : {"", "u:r:reverseview:s0:c1", "u:r:reverseview:s1", "u:r:reverseview", "u:r:reverseview:s0 ",
                          "u:r:librehu_app:s0:c512,c768", "u:r:untrusted_app:s0", "reverseview",
                          "u:r:hal_reversecam_default:s0", "u:r:system_server:s0"})
        CHECK(classifySid(s) == CallerDomain::OTHER);
    CHECK(classifySid(nullptr) == CallerDomain::OTHER);
    const CallerAuth a(BuildVariant::ENG);
    CHECK(!a.allowed(Method::REGISTER_FRAME_CLIENT, static_cast<const char*>(nullptr)));
}

TEST(auth_callback_sids_exact) {
    CHECK(isReverseHalSid("u:r:hal_reversecam_default:s0"));
    CHECK(isFytMcuSid("u:r:fyt_mcu:s0"));
    for (const char* s : {"u:r:hal_reversecam_default:s0:c1", "u:r:reverseview:s0", "u:r:shell:s0", "",
                          "u:r:fyt_mcu:s0 ", "u:r:librehu_app:s0"}) {
        CHECK(!isReverseHalSid(s));
        CHECK(!isFytMcuSid(s));
    }
    CHECK(!isReverseHalSid(nullptr));
    CHECK(!isFytMcuSid(nullptr));
    CHECK(!isFytMcuSid("u:r:hal_reversecam_default:s0"));
    CHECK(!isReverseHalSid("u:r:fyt_mcu:s0"));
}

TEST(auth_build_variant_fails_closed) {
    CHECK(parseBuildVariant("userdebug") == BuildVariant::USERDEBUG);
    CHECK(parseBuildVariant("eng") == BuildVariant::ENG);
    for (const char* s : {"user", "", "USERDEBUG", "userdebug ", "debug", "eng\n"})
        CHECK(parseBuildVariant(s) == BuildVariant::USER);
}

TEST(service_refuses_every_wrong_caller_without_side_effects) {
    CoreRig r;
    r.settings.onDataReady();
    ReverseState st;
    Settings s;
    Stats stats;
    svc::ServiceCore::Token tok = 0;
    for (const char* sid : {kOther, kShell, static_cast<const char*>(nullptr)}) {
        CHECK(r.core->getState(sid, &st) == (sid == kShell ? Ex::SECURITY : Ex::SECURITY));
        CHECK(r.core->registerFrameClient(sid, kPid, std::make_shared<FrameCb>(), &tok) == Ex::SECURITY);
        CHECK(r.core->registerStateCallback(sid, std::make_shared<StateCb>(), sid, &tok, &added_) == Ex::SECURITY);
        CHECK(r.core->setSettings(sid, Settings{true, 90, "none", "fill"}) == Ex::SECURITY);
        CHECK(r.core->getSettings(sid, &s) == Ex::SECURITY);
        CHECK(r.core->getStats(sid, &stats) == Ex::SECURITY);
        CHECK(r.core->doneWithFrame(sid, kPid, 1) == Ex::SECURITY);
        CHECK(r.core->reportPresented(sid, kPid, 1, 5) == Ex::SECURITY);
    }
    // LibreHU-service cannot take frames or touch the frame path; reverseview cannot change settings.
    CHECK(r.core->registerFrameClient(kApp, kPid, std::make_shared<FrameCb>(), &tok) == Ex::SECURITY);
    CHECK(r.core->setSettings(kRv, Settings{true, 90, "none", "fill"}) == Ex::SECURITY);
    CHECK(!r.core->hasFrameClient());
    CHECK_EQ(r.core->stateCallbackCount(), size_t{0});
    CHECK(r.settings.current() == r.defaults);
    CHECK_EQ(r.control.pending(), size_t{0});
    CHECK(r.core->securityRefusals() >= 26u);
}

TEST(service_shell_allowed_only_on_debug_builds) {
    CoreRig user(BuildVariant::USER);
    CoreRig dbg(BuildVariant::USERDEBUG);
    ReverseState st;
    Stats s;
    CHECK(user.core->getState(kShell, &st) == Ex::SECURITY);
    CHECK(user.core->getStats(kShell, &s) == Ex::SECURITY);
    CHECK(dbg.core->getState(kShell, &st) == Ex::NONE);
    CHECK(dbg.core->getStats(kShell, &s) == Ex::NONE);
    Settings x;
    CHECK(dbg.core->getSettings(kShell, &x) == Ex::SECURITY);
}

TEST(service_one_frame_client_never_preempted) {
    CoreRig r;
    auto a = std::make_shared<FrameCb>();
    auto b = std::make_shared<FrameCb>();
    svc::ServiceCore::Token ta = 0, tb = 0;
    CHECK(r.core->registerFrameClient(kRv, kPid, a, &ta) == Ex::NONE);
    CHECK(ta != 0);
    CHECK(r.core->registerFrameClient(kRv, kPid, b, &tb) == Ex::ILLEGAL_STATE);
    r.stream();
    CHECK(r.frame() == FramePath::Outcome::SENT);
    CHECK_EQ(a->count(), size_t{1});
    CHECK_EQ(b->count(), size_t{0});
    // Death of the first: its held buffer goes back, then the second may register.
    CHECK_EQ(r.frames.snapshot().held, size_t{1});
    r.core->onFrameClientDied(ta);
    CHECK_EQ(r.frames.snapshot().held, size_t{0});
    CHECK(r.frame() == FramePath::Outcome::VALID_NO_CLIENT);
    CHECK(r.core->registerFrameClient(kRv, kPid, b, &tb) == Ex::NONE);
    // A late death notification for the old token must not drop the new client.
    r.core->onFrameClientDied(ta);
    CHECK(r.core->hasFrameClient());
    CHECK(r.frame() == FramePath::Outcome::SENT);
    CHECK_EQ(b->count(), size_t{1});
}

TEST(service_frames_only_through_framepath_checks) {
    CoreRig r;
    auto a = std::make_shared<FrameCb>();
    svc::ServiceCore::Token t = 0;
    r.core->registerFrameClient(kRv, kPid, a, &t);
    r.stream();
    CHECK(r.frame(201) == FramePath::Outcome::STALE);  // K2 age bound, producer side
    r.frames.closeGate();
    CHECK(r.frame(5) == FramePath::Outcome::GATED);
    CHECK_EQ(a->count(), size_t{0});
    r.frames.openGate(1);
    CHECK(r.frame(5) == FramePath::Outcome::SENT);
    CHECK_EQ(a->count(), size_t{1});
    const FrameOut f = a->frames[0];
    CHECK(r.core->doneWithFrame(kRv, kPid, f.id) == Ex::NONE);
    CHECK(r.core->doneWithFrame(kRv, kPid, f.id) == Ex::ILLEGAL_ARGUMENT);  // already returned
    CHECK(r.core->doneWithFrame(kRv, kPid, 12345) == Ex::ILLEGAL_ARGUMENT);
}

TEST(service_state_callbacks_initial_state_and_death) {
    CoreRig r;
    r.core->onState(ReverseState::FAULT, StateReason::CONFIG_FAULT, 10);
    r.core->onState(ReverseState::FAULT, StateReason::KEEPALIVE, 20);
    auto cb = std::make_shared<StateCb>();
    svc::ServiceCore::Token t = 0;
    int idA = 0;
    CHECK(r.core->registerStateCallback(kApp, cb, &idA, &t, &added_) == Ex::NONE);
    CHECK_EQ(cb->count(), size_t{0});  // sent from the control thread, not the binder thread
    r.control.runPending();
    CHECK_EQ(cb->count(), size_t{1});
    // The initial send carries the real reason, not KEEPALIVE (reverseview keys CONFIG_FAULT on it).
    CHECK(cb->got[0].second == StateReason::CONFIG_FAULT);
    svc::ServiceCore::Token t2 = 0;
    bool added = true;
    CHECK(r.core->registerStateCallback(kApp, cb, &idA, &t2, &added) == Ex::NONE);  // same binder: no-op
    CHECK_EQ(t2, t);
    CHECK(!added);  // the adapter links no second death recipient
    CHECK_EQ(r.core->stateCallbackCount(), size_t{1});
    r.core->onState(ReverseState::OFF, StateReason::NONE, 30);
    CHECK_EQ(cb->count(), size_t{2});
    r.core->onStateCallbackDied(t);
    r.core->onState(ReverseState::STARTING, StateReason::EDGE, 40);
    CHECK_EQ(cb->count(), size_t{2});
    CHECK_EQ(r.core->stateCallbackCount(), size_t{0});
}

TEST(service_state_callback_slots_per_domain) {
    CoreRig r(BuildVariant::USERDEBUG);
    std::vector<int> ids(32);
    size_t next = 0;
    svc::ServiceCore::Token t = 0;
    bool added = false;
    // LibreHU-service and shell fill their own slots with new callback objects...
    for (size_t i = 0; i < svc::ServiceCore::kStateSlotsLibrehuApp; ++i) {
        CHECK(r.core->registerStateCallback(kApp, std::make_shared<StateCb>(), &ids[next++], &t, &added) == Ex::NONE);
        CHECK(added);
    }
    CHECK(r.core->registerStateCallback(kApp, std::make_shared<StateCb>(), &ids[next++], &t, &added) ==
          Ex::ILLEGAL_STATE);
    CHECK(!added);
    for (size_t i = 0; i < svc::ServiceCore::kStateSlotsShell; ++i)
        CHECK(r.core->registerStateCallback(kShell, std::make_shared<StateCb>(), &ids[next++], &t, &added) == Ex::NONE);
    CHECK(r.core->registerStateCallback(kShell, std::make_shared<StateCb>(), &ids[next++], &t, &added) ==
          Ex::ILLEGAL_STATE);
    // ...and reverseview still registers (review finding 4).
    for (size_t i = 0; i < svc::ServiceCore::kStateSlotsReverseview; ++i)
        CHECK(r.core->registerStateCallback(kRv, std::make_shared<StateCb>(), &ids[next++], &t, &added) == Ex::NONE);
    CHECK(r.core->registerStateCallback(kRv, std::make_shared<StateCb>(), &ids[next++], &t, &added) ==
          Ex::ILLEGAL_STATE);
    // A death frees exactly its own domain's slot.
    r.core->onStateCallbackDied(t);
    CHECK(r.core->registerStateCallback(kRv, std::make_shared<StateCb>(), &ids[next++], &t, &added) == Ex::NONE);
    CHECK(r.core->registerStateCallback(kApp, std::make_shared<StateCb>(), &ids[next++], &t, &added) ==
          Ex::ILLEGAL_STATE);
    CHECK_EQ(svc::ServiceCore::stateSlots(CallerDomain::OTHER), size_t{0});
    CHECK(r.core->registerStateCallback(kRv, std::make_shared<StateCb>(), nullptr, &t, &added) ==
          Ex::ILLEGAL_ARGUMENT);
}

TEST(service_frame_calls_bound_to_registered_client) {
    CoreRig r;
    // No frame client: nothing to return or report.
    CHECK(r.core->doneWithFrame(kRv, kPid, 1) == Ex::ILLEGAL_STATE);
    CHECK(r.core->reportPresented(kRv, kPid, 1, 5) == Ex::ILLEGAL_STATE);
    auto a = std::make_shared<FrameCb>();
    svc::ServiceCore::Token t = 0;
    CHECK(r.core->registerFrameClient(kRv, kPid, a, &t) == Ex::NONE);
    r.stream();
    CHECK(r.frame() == FramePath::Outcome::SENT);
    const int32_t id = a->frames[0].id;
    // Another process in the reverseview domain cannot release or report the client's frames.
    CHECK(r.core->doneWithFrame(kRv, kOtherPid, id) == Ex::SECURITY);
    CHECK(r.core->reportPresented(kRv, kOtherPid, id, 5) == Ex::SECURITY);
    CHECK_EQ(r.frames.snapshot().held, size_t{1});
    CHECK(r.core->doneWithFrame(kRv, kPid, id) == Ex::NONE);
    // After the client's death its pid no longer owns anything; a new client's pid does.
    r.core->onFrameClientDied(t);
    CHECK(r.core->doneWithFrame(kRv, kPid, id) == Ex::ILLEGAL_STATE);
    CHECK(r.core->registerFrameClient(kRv, kOtherPid, a, &t) == Ex::NONE);
    CHECK(r.core->doneWithFrame(kRv, kPid, id) == Ex::SECURITY);
}

TEST(service_settings_and_stats) {
    CoreRig r;
    CHECK(r.core->setSettings(kApp, Settings{true, 90, "none", "fill"}) == Ex::ILLEGAL_STATE);  // before data_ready
    r.settings.onDataReady();
    CHECK(r.core->setSettings(kApp, Settings{true, 45, "none", "fill"}) == Ex::ILLEGAL_ARGUMENT);
    CHECK(r.core->setSettings(kApp, Settings{true, 90, "sharpen", "fill"}) == Ex::ILLEGAL_ARGUMENT);
    Settings got;
    CHECK(r.core->getSettings(kApp, &got) == Ex::NONE);
    CHECK(got == r.defaults);
    CHECK(r.core->setSettings(kApp, Settings{true, 90, "none", "fill"}) == Ex::NONE);
    CHECK(r.core->getSettings(kApp, &got) == Ex::NONE);
    CHECK(got == (Settings{true, 90, "none", "fill"}));
    Stats s;
    s.framesStale = 7;
    r.core->publishStats(s);
    Stats out;
    CHECK(r.core->getStats(kApp, &out) == Ex::NONE);
    CHECK_EQ(out.framesStale, 7);
}

TEST(service_report_presented_goes_to_control_thread) {
    CoreRig r;
    svc::ServiceCore::Token tok = 0;
    CHECK(r.core->registerFrameClient(kRv, kPid, std::make_shared<FrameCb>(), &tok) == Ex::NONE);
    CHECK(r.core->reportPresented(kRv, kPid, 0, 5) == Ex::ILLEGAL_ARGUMENT);
    CHECK(r.core->reportPresented(kRv, kPid, 3, 0) == Ex::ILLEGAL_ARGUMENT);
    CHECK(r.core->reportPresented(kRv, kPid, 3, 99) == Ex::NONE);
    CHECK(r.presented.empty());
    r.control.runPending();
    CHECK_EQ(r.presented.size(), size_t{1});
    CHECK_EQ(r.presented[0].first, 3);
}

// Registration and death racing the capture thread's send (run under TSan too).
TEST(thread_service_register_death_vs_send) {
    CoreRig r;
    r.stream();
    std::atomic<bool> stop{false};
    std::thread capture([&] {
        while (!stop) {
            r.frame(1);
            r.clock.advanceMs(1);
        }
    });
    std::thread done([&] {
        while (!stop) r.core->doneWithFrame(kRv, kPid, 1);
    });
    for (int i = 0; i < 300; ++i) {
        svc::ServiceCore::Token t = 0;
        if (r.core->registerFrameClient(kRv, kPid, std::make_shared<FrameCb>(), &t) == Ex::NONE) r.core->onFrameClientDied(t);
    }
    stop = true;
    capture.join();
    done.join();
    CHECK(!r.core->hasFrameClient());
    CHECK_EQ(r.frames.snapshot().held, size_t{0});
}
