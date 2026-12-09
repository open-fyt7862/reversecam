#include "HalMain.h"

namespace reversecam {
namespace svc {

HalMain::HalMain(HalPlatform p) : p_(std::move(p)), auth_(p_.variant) {}

HalMain::~HalMain() { shutdown(); }

void HalMain::shutdown() {
    if (capture_) capture_->stop();
}

bool HalMain::init() {
    if (!p_.clock || !p_.dt || !p_.readVendorConfig || !p_.makeGpio || !p_.tp || !p_.capture || !p_.copier ||
        !p_.wakeLock || !p_.props || !p_.registerService || !p_.sleepNs)
        return false;
    const Clock& clock = *p_.clock;

    // 1. DT: the only source of line name, polarity and source (K3).
    step("dt");
    HalConfigInputs in;
    const DtResult dt = readDtConfig(*p_.dt, p_.allowVideoSignal);
    in.dt = dt.config;
    in.dtError = dt.error;

    // 2. The read-only vendor file.
    step("vendor_config");
    const std::optional<std::string> text = p_.readVendorConfig();
    if (text) {
        const VendorConfigResult vr = parseVendorConfig(*text);
        in.vendor = vr.config;
        in.vendorError = vr.error;
    } else {
        in.vendorError = "reversecam.json missing or unreadable";
    }
    in.maxWidth = kMaxWidth;
    in.maxHeight = kMaxHeight;
    configFault_ = !in.vendor || !in.dt;

    // 3. Core objects. FramePath needs the frame sink and ServiceCore needs FramePath, so the sink is a forwarder
    // pointed at the service core before any other thread exists.
    step("core");
    const VendorConfig vendor = in.vendor.value_or(VendorConfig{});
    settings_ = std::make_unique<SettingsService>(SettingsStore(p_.dataDir, vendor.defaults), vendor.defaults, &log_,
                                                  &clock);
    frames_ = std::make_unique<FramePath>(clock, sinkForwarder_, *p_.copier, *settings_, ms(vendor.maxFrameAgeMs));
    frames_->setWaker([this] { control_.nudge(); });

    ServiceCore::Deps sd{auth_, *frames_, *settings_, control_, nullptr, &log_, &clock};
    sd.onPresented = [this](int32_t id, int64_t ns) {
        if (sm_) sm_->onPresented(id, ns);
    };
    service_ = std::make_unique<ServiceCore>(std::move(sd));
    sinkForwarder_.target = service_.get();

    mirror_ = std::make_unique<StatePropertyMirror>(*p_.props);
    listeners_.add(service_.get());
    listeners_.add(mirror_.get());

    if (!configFault_) gpio_ = p_.makeGpio(vendor.gpioChipLabel, in.dt->lineName, vendor.debounceUs);
    if (!gpio_) gpio_ = std::make_unique<RefusedGpio>();

    capture_ = std::make_unique<CaptureWorker>(clock, *p_.capture, *frames_, [this](const CaptureResult& r) {
        control_.post([this, r] { sm_->onCaptureResult(r); });
    });
    sm_ = std::make_unique<StateMachine>(
        StateMachine::Deps{clock, *gpio_, *p_.tp, *capture_, *frames_, listeners_, *p_.wakeLock, log_}, std::move(in));

    // 4. Capture thread.
    step("capture_thread");
    if (p_.runCaptureThread) capture_->start(p_.captureThreadInit);

    // 5. State machine: GPIO line by name, TP2850 status, OPEN queued.
    step("state_machine");
    sm_->start();
    runControl();

    // 6. Let TP2850 settle (bounded) so the first published state uses a stable geometry.
    step("tp_settle");
    if (!configFault_) settleTp();

    // 7. Only now become reachable.
    step("register");
    return p_.registerService(*service_);
}

void HalMain::settleTp() {
    std::optional<Tp2850Status> prev = p_.tp->readStatus();
    for (int i = 1; i < kSettleReads; ++i) {
        p_.sleepNs(kSettleGapNs);
        const std::optional<Tp2850Status> cur = p_.tp->readStatus();
        const bool stable = prev && cur && *prev == *cur;
        prev = cur;
        if (stable) break;
    }
    sm_->onTpChanged();
    runControl();
}

void HalMain::runControl() {
    control_.runPending();
    sm_->onTimer();
    service_->publishStats(sm_->stats());
}

int64_t HalMain::nextDeadlineNs() const { return sm_->nextDeadlineNs(); }

void HalMain::onLineEdge(bool physicalHigh, int64_t boottimeNs) { sm_->onLineEvent(physicalHigh, boottimeNs); }

void HalMain::onLineError() { sm_->onLineError(); }

void HalMain::onTpChanged() { sm_->onTpChanged(); }

void HalMain::postAcc(AccInput acc) {
    control_.post([this, acc] { sm_->onAcc(acc); });
}

void HalMain::onDataReady() {
    if (settings_) settings_->onDataReady();
}

}  // namespace svc
}  // namespace reversecam
