// HalMain: start-up order (§3), configuration faults, fail-closed capture, the state property, ACC and the
// interface-to-core wiring (GPIO edge → state machine → capture worker → FramePath → ServiceCore → frame client).
#include "Rig.h"
#include "TestMain.h"

using namespace reversecam;
using namespace rig;

namespace {
std::vector<std::string> expectedSteps() {
    return {"dt", "vendor_config", "core", "capture_thread", "state_machine", "tp_settle", "register"};
}
}  // namespace

TEST(hal_startup_order_and_register_last) {
    HalHarness h;
    h.backend = std::make_unique<ScriptedCapture>(h.clock);
    ReverseState atRegister = ReverseState::FAULT;
    svc::HalPlatform p = h.platform();
    p.registerService = [&](svc::ServiceCore& core) {
        core.getState(kRv, &atRegister);
        ++h.registered;
        return true;
    };
    h.hal = std::make_unique<svc::HalMain>(std::move(p));
    CHECK(h.hal->init());
    CHECK(h.hal->steps() == expectedSteps());
    CHECK_EQ(h.registered, 1);
    CHECK(atRegister != ReverseState::FAULT);
    // The line name came from DT and the chip label from the vendor file; nothing else.
    CHECK_EQ(h.gpioFactoryCalls, 1);
    CHECK_EQ(h.gpioLabel, std::string("test-chip"));
    CHECK_EQ(h.gpioLine, std::string("car-reverse"));
    CHECK_EQ(h.gpioDebounce, 30000u);
    CHECK(h.gpio->requests >= 1);
}

TEST(hal_missing_platform_piece_does_nothing) {
    HalHarness h;
    svc::HalPlatform p = h.platform();
    p.registerService = nullptr;
    svc::HalMain hal(std::move(p));
    CHECK(!hal.init());
    CHECK(hal.steps().empty());
}

TEST(hal_registration_failure_is_reported) {
    HalHarness h;
    h.registerOk = false;
    CHECK(!h.init());
    CHECK_EQ(h.registered, 1);
}

namespace {
struct FlappingTp : fake::Tp {
    int n = 0;
    std::optional<Tp2850Status> readStatus() override {
        ++n;
        return Tp2850Status{(n % 2) == 0, VideoStandard::PAL, 720, 576};
    }
};
}  // namespace

TEST(hal_settle_is_bounded) {
    HalHarness h;
    FlappingTp flap;
    svc::HalPlatform p = h.platform();
    p.tp = &flap;
    svc::HalMain hal(std::move(p));
    CHECK(hal.init());
    CHECK(h.sleeps <= svc::HalMain::kSettleReads - 1);
}

TEST(hal_config_fault_registers_and_publishes_fault) {
    for (int variant = 0; variant < 4; ++variant) {
        HalHarness h;
        if (variant == 0) h.vendor = std::nullopt;                                              // no reversecam.json
        if (variant == 1) h.vendor = R"({"gpio_chip_label": "x", "polarity": "active-high"})";  // trigger key
        if (variant == 2) h.dt.exists = false;                                                  // no /reverse-input
        if (variant == 3) h.dt.props["source"] = std::string("video_signal") + '\0';           // bring-up only
        CHECK(h.init());
        CHECK(h.hal->configFault());
        CHECK(h.hal->steps() == expectedSteps());
        CHECK_EQ(h.registered, 1);
        CHECK_EQ(h.gpioFactoryCalls, 0);  // no line is ever requested on a configuration fault
        CHECK(h.state() == ReverseState::FAULT);
        CHECK(h.hal->machine().publishedReason() == StateReason::CONFIG_FAULT);
    }
}

TEST(hal_polarity_only_from_dt) {
    HalHarness h;
    h.dt.props["polarity"] = std::string("active-high") + '\0';
    h.backend = std::make_unique<ScriptedCapture>(h.clock);
    CHECK(h.init());
    h.gpio->physicalHigh = true;  // active-high: asserted
    h.hal->onLineEdge(true, h.clock.boottimeNs());
    h.pump();
    CHECK(h.state() == ReverseState::STARTING);
    // The vendor file cannot override it: a polarity key makes the whole file a configuration fault.
    HalHarness h2;
    h2.vendor = R"({"gpio_chip_label": "test-chip", "gpio_active_low": true})";
    CHECK(h2.init());
    CHECK(h2.hal->configFault());
}

TEST(hal_fail_closed_capture_never_streams) {
    HalHarness h;  // default backend: FailClosedCapture
    CHECK(h.init());
    CHECK(!h.hal->configFault());
    h.advance(50);
    CHECK(h.state() == ReverseState::OFF);  // RECOVER with reverse released publishes OFF
    h.reverse(true);
    h.advance(3000);
    CHECK(h.state() == ReverseState::FAULT);  // engaged but no camera: reverseview shows no-signal
    CHECK(!h.hal->captureWorker().streaming());
    CHECK_EQ(h.hal->frames().snapshot().validInGate, uint64_t{0});
    h.reverse(false);
    h.advance(500);
    CHECK(h.state() == ReverseState::OFF);
}

TEST(hal_fail_closed_adapters_refuse_everything) {
    svc::FailClosedCapture c;
    int64_t ns = 0;
    DcamFrame f;
    CHECK(!c.open());
    CHECK(!c.streamOn(StreamGeometry{}, 1, &ns));
    CHECK(c.waitFrame(1, &f) == svc::CaptureBackend::Wait::ERROR);
    svc::FailClosedCopier cp;
    CHECK(!cp.copy(0, 0, Settings{false, 0, "bob", "fit"}));
}

TEST(hal_state_property_mirror_only_on_change) {
    HalHarness h;
    h.backend = std::make_unique<ScriptedCapture>(h.clock);
    CHECK(h.init());
    h.advance(3500);  // several keepalives
    for (const auto& w : h.props.writes) CHECK_EQ(w.first, std::string("vendor.reversecam.state"));
    CHECK(!h.props.writes.empty());
    CHECK_EQ(h.props.writes.back().second, std::string("OFF"));
    const size_t n = h.props.writes.size();
    h.advance(2000);
    CHECK_EQ(h.props.writes.size(), n);
    h.reverse(true);
    CHECK_EQ(h.props.writes.back().second, std::string("STARTING"));
}

TEST(hal_wiring_edge_to_frame_client_live) {
    HalHarness h;
    auto* cam = new ScriptedCapture(h.clock);
    h.backend.reset(cam);
    CHECK(h.init());
    auto client = std::make_shared<FrameCb>();
    svc::ServiceCore::Token t = 0;
    CHECK(h.hal->service().registerFrameClient(kRv, kPid, client, &t) == Ex::NONE);
    auto states = std::make_shared<StateCb>();
    int id = 0;
    CHECK(h.hal->service().registerStateCallback(kApp, states, &id, &t, &added_) == Ex::NONE);
    h.pump();
    CHECK(h.state() == ReverseState::OFF);

    h.reverse(true);
    CHECK(h.state() == ReverseState::STARTING);
    CHECK(cam->streamingNow);
    h.clock.advanceMs(5);
    cam->frameAgesMs = {3};
    h.pump();
    CHECK_EQ(client->count(), size_t{1});
    CHECK(h.state() == ReverseState::LIVE);
    // Too old at send time: never reaches the client (K2 producer check in the same path).
    cam->frameAgesMs = {250};
    h.pump();
    CHECK_EQ(client->count(), size_t{1});
    CHECK(h.hal->service().reportPresented(kRv, kPid, client->frames[0].id, h.clock.boottimeNs()) == Ex::NONE);
    h.pump();
    Stats s;
    CHECK(h.hal->service().getStats(kApp, &s) == Ex::NONE);
    CHECK(s.lastPresentNs != 0);
    CHECK(s.framesStale >= 1);

    h.reverse(false);
    h.advance(50);
    CHECK(h.state() == ReverseState::OFF);
    CHECK(!cam->streamingNow);
    bool sawLive = false;
    for (const auto& e : states->got) sawLive = sawLive || e.first == ReverseState::LIVE;
    CHECK(sawLive);
}

TEST(hal_frame_client_death_returns_buffers) {
    HalHarness h;
    auto* cam = new ScriptedCapture(h.clock);
    h.backend.reset(cam);
    CHECK(h.init());
    auto client = std::make_shared<FrameCb>();
    svc::ServiceCore::Token t = 0;
    h.hal->service().registerFrameClient(kRv, kPid, client, &t);
    h.reverse(true);
    for (int i = 0; i < 4; ++i) {
        h.clock.advanceMs(10);
        cam->frameAgesMs.push_back(2);
        h.pump();
    }
    CHECK_EQ(h.hal->frames().snapshot().held, size_t{4});
    h.hal->service().onFrameClientDied(t);
    CHECK_EQ(h.hal->frames().snapshot().held, size_t{0});
}

TEST(hal_capture_error_restarts_stream) {
    HalHarness h;
    auto* cam = new ScriptedCapture(h.clock);
    h.backend.reset(cam);
    CHECK(h.init());
    h.reverse(true);
    const int32_t gen = h.hal->machine().streamGen();
    cam->errorNext = true;
    h.pump();
    h.advance(20);
    CHECK(h.hal->machine().streamGen() != gen);  // a new generation after STREAM_ERROR
}

TEST(hal_acc_off_release_and_fytmcud_absent) {
    HalHarness h;
    auto* cam = new ScriptedCapture(h.clock);
    h.backend.reset(cam);
    CHECK(h.init());
    h.reverse(true);
    h.hal->postAcc(AccInput::OFF);
    h.pump();
    h.advance(10100);
    CHECK(h.state() == ReverseState::OFF);
    CHECK(h.hal->machine().publishedReason() == StateReason::ACC_OFF);
    h.hal->postAcc(AccInput::UNAVAILABLE);  // fytmcud died: ACC treated as on
    h.pump();
    CHECK(!h.hal->machine().accReleased());
    CHECK(svc::accFromFytMcu(1) == AccInput::ON);
    CHECK(svc::accFromFytMcu(0) == AccInput::OFF);
    for (int v : {-1, 2, 99, -100}) CHECK(svc::accFromFytMcu(v) == AccInput::UNAVAILABLE);
}

TEST(hal_data_ready_enables_settings) {
    HalHarness h;
    CHECK(h.init());
    CHECK(h.hal->service().setSettings(kApp, Settings{true, 180, "weave", "fill"}) == Ex::ILLEGAL_STATE);
    h.hal->onDataReady();
    CHECK(h.hal->service().setSettings(kApp, Settings{true, 180, "weave", "fill"}) == Ex::NONE);
    CHECK(h.hal->settings().current() == (Settings{true, 180, "weave", "fill"}));
}

TEST(hal_events_log_writer) {
    TempDir d;
    std::string err;
    CHECK(svc::writeEventsLog(d.path, "1 EDGE x\n", &err));
    CHECK(svc::writeEventsLog(d.path, "2 STATE y\n", &err));
    const auto got = svc::readSmallFile(d.path + "/events.log", 1024);
    CHECK(got && *got == "2 STATE y\n");
    CHECK(!svc::readSmallFile(d.path + "/events.log.tmp", 1024));
    CHECK(!svc::writeEventsLog(d.path + "/missing", "x", &err));
}
