// Android build only.
#include "HalClientAidl.h"

#include <aidl/vendor/librehu/reversecam/BnReverseFrameCallback.h>
#include <aidl/vendor/librehu/reversecam/BnReverseStateCallback.h>
#include <aidl/vendor/librehu/reversecam/IReverseCamera.h>
#include <aidlcommonsupport/NativeHandle.h>
#include <android/binder_ibinder_platform.h>
#include <android/binder_manager.h>
#include <android/binder_status.h>
#include <android/hardware_buffer.h>
#include <cutils/native_handle.h>
#include <vndk/hardware_buffer.h>

#include <chrono>
#include <string>

#include "CallerAuth.h"

namespace reversecam {
namespace view {

namespace rcaidl = ::aidl::vendor::librehu::reversecam;

namespace {

Ex exFrom(const ndk::ScopedAStatus& st) {
    if (st.isOk()) return Ex::NONE;
    switch (st.getExceptionCode()) {
        case EX_SECURITY: return Ex::SECURITY;
        case EX_ILLEGAL_ARGUMENT: return Ex::ILLEGAL_ARGUMENT;
        case EX_ILLEGAL_STATE: return Ex::ILLEGAL_STATE;  // busy: retried every 100 ms
        default: return Ex::UNSUPPORTED_OPERATION;        // transport error: retried every 1 s
    }
}

// HardwareBuffer → AHardwareBuffer (cloned handle). nullptr on any failure: the frame is then refused.
BufferTable::Buffer importBuffer(const ::aidl::android::hardware::graphics::common::HardwareBuffer& hb) {
    native_handle_t* h = ::android::dupFromAidl(hb.handle);
    if (!h) return nullptr;
    AHardwareBuffer_Desc d{};
    d.width = static_cast<uint32_t>(hb.description.width);
    d.height = static_cast<uint32_t>(hb.description.height);
    d.layers = static_cast<uint32_t>(hb.description.layers);
    d.format = static_cast<uint32_t>(hb.description.format);
    d.usage = static_cast<uint64_t>(hb.description.usage);
    d.stride = static_cast<uint32_t>(hb.description.stride);
    AHardwareBuffer* out = nullptr;
    const int rc = AHardwareBuffer_createFromHandle(&d, h, AHARDWAREBUFFER_CREATE_FROM_HANDLE_METHOD_CLONE, &out);
    native_handle_close(h);
    native_handle_delete(h);
    if (rc != 0 || !out) return nullptr;
    return BufferTable::Buffer(out, [](void* b) { AHardwareBuffer_release(static_cast<AHardwareBuffer*>(b)); });
}

class StateCb : public rcaidl::BnReverseStateCallback {
  public:
    StateCb(TaskQueue& q, ViewController& c, uint64_t instance) : q_(q), c_(c), instance_(instance) {}
    ndk::ScopedAStatus onState(rcaidl::ReverseState s, rcaidl::StateReason r, int64_t t) override {
        if (!isReverseHalSid(AIBinder_getCallingSid())) return ndk::ScopedAStatus::fromExceptionCode(EX_SECURITY);
        ViewController& c = c_;
        const uint64_t inst = instance_;
        q_.post([&c, inst, s, r, t] {
            c.onState(inst, static_cast<ReverseState>(s), static_cast<StateReason>(r), t);
        });
        return ndk::ScopedAStatus::ok();
    }

  private:
    TaskQueue& q_;
    ViewController& c_;
    uint64_t instance_;
};

class FrameCb : public rcaidl::BnReverseFrameCallback {
  public:
    FrameCb(TaskQueue& q, ViewController& c, uint64_t instance) : q_(q), c_(c), instance_(instance) {}
    ndk::ScopedAStatus onFrame(const rcaidl::Frame& f) override {
        if (!isReverseHalSid(AIBinder_getCallingSid())) return ndk::ScopedAStatus::fromExceptionCode(EX_SECURITY);
        Frame vf;
        vf.id = f.id;
        vf.streamGen = f.streamGen;
        vf.captureNs = f.captureNs;
        vf.transform = f.transform;
        vf.fill = f.fill;
        BufferTable::Buffer buf = importBuffer(f.buffer);
        ViewController& c = c_;
        const uint64_t inst = instance_;
        q_.post([&c, inst, vf, buf] { c.onFrame(inst, vf, buf); });
        return ndk::ScopedAStatus::ok();
    }

  private:
    TaskQueue& q_;
    ViewController& c_;
    uint64_t instance_;
};

class Session : public HalSession {
  public:
    Session(std::shared_ptr<rcaidl::IReverseCamera> hal, std::shared_ptr<StateCb> s, std::shared_ptr<FrameCb> f)
        : hal_(std::move(hal)), state_(std::move(s)), frame_(std::move(f)) {}
    Ex registerStateCallback() override { return exFrom(hal_->registerStateCallback(state_)); }
    Ex registerFrameClient() override { return exFrom(hal_->registerFrameClient(frame_)); }
    void doneWithFrame(int32_t id) override { (void)hal_->doneWithFrame(id); }
    void reportPresented(int32_t id, int64_t ns) override { (void)hal_->reportPresented(id, ns); }

  private:
    std::shared_ptr<rcaidl::IReverseCamera> hal_;
    std::shared_ptr<StateCb> state_;
    std::shared_ptr<FrameCb> frame_;
};

struct Cookie {
    HalWatcher* w;
    uint64_t instance;
};

void onUnlinked(void* cookie) { delete static_cast<Cookie*>(cookie); }

}  // namespace

void halDied(void* cookie) {
    auto* c = static_cast<Cookie*>(cookie);
    HalWatcher* w = c->w;
    const uint64_t inst = c->instance;
    ViewController& vc = w->c_;
    w->present_.post([&vc, inst] { vc.onHalDied(inst); });
    {
        std::lock_guard<std::mutex> lock(w->mu_);
        w->dead_ = inst;
    }
    w->cv_.notify_all();
}

void HalWatcher::start() { std::thread([this] { run(); }).detach(); }

void HalWatcher::run() {
    const std::string name = std::string(rcaidl::IReverseCamera::descriptor) + "/default";
    ndk::ScopedAIBinder_DeathRecipient death(AIBinder_DeathRecipient_new(halDied));
    AIBinder_DeathRecipient_setOnUnlinked(death.get(), onUnlinked);
    for (;;) {
        ndk::SpAIBinder binder(AServiceManager_waitForService(name.c_str()));
        std::shared_ptr<rcaidl::IReverseCamera> hal = rcaidl::IReverseCamera::fromBinder(binder);
        if (!hal) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        const uint64_t inst = next_++;
        auto* cookie = new Cookie{this, inst};
        if (AIBinder_linkToDeath(binder.get(), death.get(), cookie) != STATUS_OK) {
            delete cookie;
            continue;  // died between lookup and link: look it up again
        }
        auto stateCb = ndk::SharedRefBase::make<StateCb>(present_, c_, inst);
        auto frameCb = ndk::SharedRefBase::make<FrameCb>(present_, c_, inst);
        // Callers are checked by SID (only the reverse HAL); the SID must be requested before the binders leave.
        AIBinder_setRequestingSid(stateCb->asBinder().get(), true);
        AIBinder_setRequestingSid(frameCb->asBinder().get(), true);
        auto session = std::make_shared<Session>(hal, stateCb, frameCb);
        ViewController& vc = c_;
        present_.post([&vc, inst, session] { vc.onHalConnected(inst, session); });
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [this, inst] { return dead_ == inst; });
    }
}

}  // namespace view
}  // namespace reversecam
