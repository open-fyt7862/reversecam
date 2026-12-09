// ServiceCore: the IReverseCamera semantics of reverse-service §7, without binder. The NDK adapter
// (android/ReverseCameraAidl.cpp) passes AIBinder_getCallingSid() and wraps callbacks; everything it decides is here
// so the host tests cover it.
//
//  * Every call is checked against CallerAuth first (EX_SECURITY otherwise).
//  * One frame client. A second registration while the first is alive is refused (EX_ILLEGAL_STATE) and never
//    preempts; reverseview retries every 100 ms until the old client's death has been processed.
//  * Clients are dropped only by death (no unregister in V1). A dead frame client's buffers return to the pool.
//  * Frames reach the client only through FramePath (FrameSink::send under its mutex, after the producer-side K2
//    checks). There is no other send path.
//  * doneWithFrame / reportPresented are bound to the registered frame client: no client → EX_ILLEGAL_STATE, a
//    reverseview process other than the one that registered (calling pid) → EX_SECURITY.
//  * State callbacks have per-domain slots (kStateSlots), so LibreHU-service or shell re-registering new callback
//    objects can never use up reverseview's slots. Re-registering the same binder returns its token, `added` false,
//    and the adapter does not link a second death recipient.
//  * reportPresented is forwarded to the control thread; state fan-out runs on the control thread.
//
// Threads: binder pool for the Ex-returning calls and the death notifications; control thread for onState and
// publishStats; the capture thread (inside FramePath's mutex) for send.
// Lock order: clientOpMu_ → FramePath → mu_. send() takes only mu_ (FramePath's mutex is already held).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "BinderStatus.h"
#include "CallerAuth.h"
#include "EventLog.h"
#include "FramePath.h"
#include "Interfaces.h"
#include "Settings.h"
#include "TaskQueue.h"
#include "Types.h"

namespace reversecam {
namespace svc {

// IReverseStateCallback (oneway). Return false if the transport reported the binder dead; the death
// notification still does the cleanup.
class StateCallback {
  public:
    virtual ~StateCallback() = default;
    virtual bool onState(ReverseState state, StateReason reason, int64_t timeNs) = 0;
};

// IReverseFrameCallback (oneway). Called with FramePath's mutex held: it must only queue the oneway transaction
// and must not call back into the service.
class FrameCallback {
  public:
    virtual ~FrameCallback() = default;
    virtual bool onFrame(const FrameOut& frame) = 0;
};

class ServiceCore : public StateListener, public FrameSink {
  public:
    using Token = uint64_t;  // never 0
    // Per caller domain (§7 allows only these three to register state callbacks).
    static constexpr size_t kStateSlotsReverseview = 2;
    static constexpr size_t kStateSlotsLibrehuApp = 4;
    static constexpr size_t kStateSlotsShell = 2;
    static size_t stateSlots(CallerDomain d);

    struct Deps {
        const CallerAuth& auth;
        FramePath& frames;
        SettingsService& settings;
        TaskQueue& control;
        // Runs on the control thread (StateMachine::onPresented).
        std::function<void(int32_t frameId, int64_t presentNs)> onPresented;
        EventLog* log = nullptr;
        const Clock* clock = nullptr;
    };

    explicit ServiceCore(Deps d);

    // ---- IReverseCamera (binder pool) ----
    Ex getState(const char* sid, ReverseState* out) const;
    // `identity` is the callback's binder (AIBinder*); a second registration of the same binder is a no-op.
    // `added` is false when `identity` was already registered (same token returned; link no new death recipient).
    Ex registerStateCallback(const char* sid, std::shared_ptr<StateCallback> cb, const void* identity, Token* token,
                             bool* added);
    // `pid` is AIBinder_getCallingPid(); the frame path calls below must come from the same process.
    Ex registerFrameClient(const char* sid, int32_t pid, std::shared_ptr<FrameCallback> cb, Token* token);
    Ex doneWithFrame(const char* sid, int32_t pid, int32_t frameId);
    Ex reportPresented(const char* sid, int32_t pid, int32_t frameId, int64_t presentNs);
    Ex getSettings(const char* sid, Settings* out) const;
    Ex setSettings(const char* sid, const Settings& s);
    Ex getStats(const char* sid, Stats* out) const;

    // ---- linkToDeath (binder pool), or a failed link at registration ----
    void onStateCallbackDied(Token token);
    void onFrameClientDied(Token token);

    // ---- control thread ----
    void onState(ReverseState state, StateReason reason, int64_t timeNs) override;
    void publishStats(const Stats& s);

    // ---- capture thread, inside FramePath's mutex ----
    void send(const FrameOut& frame) override;

    bool hasFrameClient() const;
    size_t stateCallbackCount() const;
    uint64_t securityRefusals() const { return refusals_.load(); }

  private:
    struct StateEntry {
        Token token;
        CallerDomain domain;
        const void* identity;
        std::shared_ptr<StateCallback> cb;
    };

    bool check(Method m, const char* sid) const;
    Ex checkFrameCaller(Method m, const char* sid, int32_t pid) const;
    void logLine(EventKind k, const std::string& s) const;

    Deps d_;
    mutable std::atomic<uint64_t> refusals_{0};

    std::mutex clientOpMu_;  // serialises frame-client registration and death with FramePath::setClient
    mutable std::mutex mu_;
    std::shared_ptr<FrameCallback> frame_;
    Token frameToken_ = 0;
    int32_t framePid_ = 0;
    std::vector<StateEntry> states_;
    Token nextToken_ = 1;

    std::atomic<int32_t> state_{static_cast<int32_t>(ReverseState::INIT)};
    StateReason reason_ = StateReason::NONE;  // control thread only
    int64_t stateTimeNs_ = 0;                 // control thread only
    Stats stats_;                             // under mu_
};

}  // namespace svc
}  // namespace reversecam
