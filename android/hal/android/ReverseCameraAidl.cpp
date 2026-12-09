// Android build only (libbinder_ndk, vendor.librehu.reversecam-V1-ndk).
#include "ReverseCameraAidl.h"

#include <android/binder_ibinder_platform.h>
#include <android/binder_manager.h>
#include <android/binder_status.h>

#include <string>

namespace reversecam {
namespace svc {

// The portable layer uses the binder EX_* values directly.
static_assert(static_cast<int32_t>(Ex::SECURITY) == EX_SECURITY);
static_assert(static_cast<int32_t>(Ex::ILLEGAL_ARGUMENT) == EX_ILLEGAL_ARGUMENT);
static_assert(static_cast<int32_t>(Ex::ILLEGAL_STATE) == EX_ILLEGAL_STATE);
static_assert(static_cast<int32_t>(Ex::UNSUPPORTED_OPERATION) == EX_UNSUPPORTED_OPERATION);

// The core enums carry the frozen V1 values (core Types.h); the conversion is a cast.
#define RC_SAME(E, V) \
    static_assert(static_cast<int32_t>(rcaidl::E::V) == static_cast<int32_t>(::reversecam::E::V), #E "::" #V)
RC_SAME(ReverseState, INIT);
RC_SAME(ReverseState, OFF);
RC_SAME(ReverseState, STARTING);
RC_SAME(ReverseState, LIVE);
RC_SAME(ReverseState, NO_SIGNAL);
RC_SAME(ReverseState, FAULT);
RC_SAME(StateReason, NONE);
RC_SAME(StateReason, EDGE);
RC_SAME(StateReason, SIGNAL);
RC_SAME(StateReason, STALE);
RC_SAME(StateReason, CAPTURE_STUCK);
RC_SAME(StateReason, ACC_OFF);
RC_SAME(StateReason, CONFIG_FAULT);
RC_SAME(StateReason, RECOVERING);
RC_SAME(StateReason, KEEPALIVE);
#undef RC_SAME

namespace {

ndk::ScopedAStatus toStatus(Ex e) {
    if (e == Ex::NONE) return ndk::ScopedAStatus::ok();
    return ndk::ScopedAStatus::fromExceptionCode(static_cast<binder_exception_t>(e));
}

struct DeathCookie {
    ServiceCore* core;
    ServiceCore::Token token;
    bool frameClient;
};

void onBinderDied(void* cookie) {
    auto* c = static_cast<DeathCookie*>(cookie);
    if (c->frameClient) c->core->onFrameClientDied(c->token);
    else c->core->onStateCallbackDied(c->token);
}

void onUnlinked(void* cookie) { delete static_cast<DeathCookie*>(cookie); }

class StateCallbackAidl : public StateCallback {
  public:
    explicit StateCallbackAidl(std::shared_ptr<rcaidl::IReverseStateCallback> cb) : cb_(std::move(cb)) {}
    bool onState(ReverseState s, StateReason r, int64_t t) override {
        return cb_->onState(static_cast<rcaidl::ReverseState>(s), static_cast<rcaidl::StateReason>(r), t).isOk();
    }

  private:
    std::shared_ptr<rcaidl::IReverseStateCallback> cb_;
};

class FrameCallbackAidl : public FrameCallback {
  public:
    FrameCallbackAidl(std::shared_ptr<rcaidl::IReverseFrameCallback> cb, BufferSource& buffers)
        : cb_(std::move(cb)), buffers_(buffers) {}
    // Under FramePath's mutex: only a handle dup and a oneway transaction.
    bool onFrame(const FrameOut& f) override {
        std::optional<HardwareBuffer> hb = buffers_.dup(f.slot);
        if (!hb) return false;
        rcaidl::Frame out;
        out.id = f.id;
        out.streamGen = f.streamGen;
        out.captureNs = f.captureNs;
        out.frameCounter = f.frameCounter;
        out.buffer = std::move(*hb);
        out.width = f.width;
        out.height = f.height;
        out.transform = f.transform;
        out.fill = f.fill;
        return cb_->onFrame(out).isOk();
    }

  private:
    std::shared_ptr<rcaidl::IReverseFrameCallback> cb_;
    BufferSource& buffers_;
};

Settings fromAidl(const rcaidl::Settings& s) {
    Settings o;
    o.mirror = s.mirror;
    o.rotation = s.rotation;
    o.deinterlace = s.deinterlace;
    o.fit = s.fit;
    return o;
}

}  // namespace

ReverseCameraAidl::ReverseCameraAidl(ServiceCore& core, BufferSource& buffers)
    : core_(core), buffers_(buffers), death_(AIBinder_DeathRecipient_new(onBinderDied)) {
    AIBinder_DeathRecipient_setOnUnlinked(death_.get(), onUnlinked);
}

bool ReverseCameraAidl::link(AIBinder* binder, ServiceCore::Token token, bool frameClient) {
    auto* cookie = new DeathCookie{&core_, token, frameClient};
    if (AIBinder_linkToDeath(binder, death_.get(), cookie) == STATUS_OK) return true;
    onBinderDied(cookie);  // already dead: drop it now
    delete cookie;
    return false;
}

ndk::ScopedAStatus ReverseCameraAidl::getState(rcaidl::ReverseState* out) {
    ReverseState s = ReverseState::INIT;
    const Ex e = core_.getState(AIBinder_getCallingSid(), &s);
    *out = static_cast<rcaidl::ReverseState>(s);
    return toStatus(e);
}

ndk::ScopedAStatus ReverseCameraAidl::registerStateCallback(
    const std::shared_ptr<rcaidl::IReverseStateCallback>& cb) {
    if (!cb) return toStatus(Ex::ILLEGAL_ARGUMENT);
    ndk::SpAIBinder b = cb->asBinder();
    ServiceCore::Token token = 0;
    bool added = false;
    const Ex e = core_.registerStateCallback(AIBinder_getCallingSid(), std::make_shared<StateCallbackAidl>(cb),
                                             b.get(), &token, &added);
    if (e == Ex::NONE && added) link(b.get(), token, false);  // a re-registration keeps its one death link
    return toStatus(e);
}

ndk::ScopedAStatus ReverseCameraAidl::registerFrameClient(const std::shared_ptr<rcaidl::IReverseFrameCallback>& cb) {
    if (!cb) return toStatus(Ex::ILLEGAL_ARGUMENT);
    ServiceCore::Token token = 0;
    const Ex e = core_.registerFrameClient(AIBinder_getCallingSid(), AIBinder_getCallingPid(),
                                           std::make_shared<FrameCallbackAidl>(cb, buffers_), &token);
    if (e == Ex::NONE) link(cb->asBinder().get(), token, true);
    return toStatus(e);
}

ndk::ScopedAStatus ReverseCameraAidl::doneWithFrame(int32_t id) {
    return toStatus(core_.doneWithFrame(AIBinder_getCallingSid(), AIBinder_getCallingPid(), id));
}

ndk::ScopedAStatus ReverseCameraAidl::reportPresented(int32_t id, int64_t presentNs) {
    return toStatus(core_.reportPresented(AIBinder_getCallingSid(), AIBinder_getCallingPid(), id, presentNs));
}

ndk::ScopedAStatus ReverseCameraAidl::getSettings(rcaidl::Settings* out) {
    Settings s;
    const Ex e = core_.getSettings(AIBinder_getCallingSid(), &s);
    if (e == Ex::NONE) {
        out->mirror = s.mirror;
        out->rotation = s.rotation;
        out->deinterlace = s.deinterlace;
        out->fit = s.fit;
    }
    return toStatus(e);
}

ndk::ScopedAStatus ReverseCameraAidl::setSettings(const rcaidl::Settings& s) {
    return toStatus(core_.setSettings(AIBinder_getCallingSid(), fromAidl(s)));
}

ndk::ScopedAStatus ReverseCameraAidl::getStats(rcaidl::Stats* out) {
    Stats s;
    const Ex e = core_.getStats(AIBinder_getCallingSid(), &s);
    if (e == Ex::NONE) {
        out->lastEdgeNs = s.lastEdgeNs;
        out->lastStreamOnNs = s.lastStreamOnNs;
        out->lastFirstFrameNs = s.lastFirstFrameNs;
        out->lastPresentNs = s.lastPresentNs;
        out->framesDropped = s.framesDropped;
        out->framesStale = s.framesStale;
        out->streamRestarts = s.streamRestarts;
    }
    return toStatus(e);
}

bool registerReverseCamera(ServiceCore& core, BufferSource& buffers, std::shared_ptr<ReverseCameraAidl>* keep) {
    auto service = ndk::SharedRefBase::make<ReverseCameraAidl>(core, buffers);
    ndk::SpAIBinder binder = service->asBinder();
    // Must precede addService: the SID is only attached to transactions once requested (§7, CallerAuth).
    AIBinder_setRequestingSid(binder.get(), true);
    const std::string name = std::string(ReverseCameraAidl::descriptor) + "/default";
    if (AServiceManager_addService(binder.get(), name.c_str()) != EX_NONE) return false;
    *keep = std::move(service);
    return true;
}

}  // namespace svc
}  // namespace reversecam
