// ViewController: reverseview's process glue around the tested ConsumerWatchdog (reverse-service §5). Every binder,
// SurfaceFlinger and PowerManager callback is posted to the present thread and enters here; nothing reaches the
// compositor except through the watchdog, so V1-V5 always decide what is shown.
//
//  * No outgoing HAL call runs on the present thread. Registration, doneWithFrame and reportPresented go through a
//    bounded CallQueue whose worker makes the (non-oneway) binder calls; registration results come back through the
//    present TaskQueue. A stopped HAL therefore blocks only the worker: the watchdog keeps running and shows
//    no-signal / hides on its own timers (K2, V2-V4).
//  * doneWithFrame is never dropped: the HAL frees a client-held buffer only through it (or client death), so one
//    lost return would hold that slot until a process restarts. Frame ids to return wait in a pending set (bounded:
//    one entry per frame the HAL handed over, at most its 4-slot pool, capped at kMaxPendingReturns) and one drain
//    call at a time is queued. The drain returns every pending id first, then the newest reportPresented (older
//    ones are coalesced away). If the outbox is full the drain is re-queued from tick(), never lost.
//  * HAL instances are numbered by the adapter. Callbacks and registration results from an instance that is not
//    the current one (a dead HAL's late oneway calls) are dropped; their buffers are released locally.
//  * After connecting: registerStateCallback, then registerFrameClient, one call in flight at a time. A busy refusal
//    (EX_ILLEGAL_STATE: the old client's death is still being processed) is retried every 100 ms; any other failure
//    every 1 s; a full outbox every 100 ms.
//  * Frame buffers are kept by id until the watchdog returns the frame or the HAL dies. A frame without a buffer is
//    returned at once and never offered to the watchdog.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#include "BinderStatus.h"
#include "CallQueue.h"
#include "ConsumerWatchdog.h"
#include "EventLog.h"
#include "TaskQueue.h"
#include "ViewInterfaces.h"

namespace reversecam {
namespace view {

// One connected IReverseCamera instance (the NDK adapter). Called only on the CallQueue worker; may block.
class HalSession {
  public:
    virtual ~HalSession() = default;
    virtual Ex registerStateCallback() = 0;
    virtual Ex registerFrameClient() = 0;
    virtual void doneWithFrame(int32_t id) = 0;
    virtual void reportPresented(int32_t id, int64_t presentNs) = 0;
};

// Buffers of frames the HAL has handed over, by frame id. The compositor adapter looks the buffer up in showFrame.
class BufferTable {
  public:
    using Buffer = std::shared_ptr<void>;
    void put(int32_t id, Buffer b) { m_[id] = std::move(b); }
    Buffer get(int32_t id) const {
        const auto it = m_.find(id);
        return it == m_.end() ? nullptr : it->second;
    }
    void erase(int32_t id) { m_.erase(id); }
    void clear() { m_.clear(); }
    size_t size() const { return m_.size(); }

  private:
    std::map<int32_t, Buffer> m_;
};

class ViewController : public FrameReturner {
  public:
    static constexpr int64_t kBusyRetryNs = ms(100);
    static constexpr int64_t kErrorRetryNs = ms(1000);
    static constexpr size_t kMaxPendingReturns = 16;  // HAL pool is 4; anything above is a misbehaving HAL

    enum class Registration { DISCONNECTED, STATE_PENDING, FRAME_PENDING, DONE };

    ViewController(const Clock& clock, Compositor& compositor, PowerManagerClient& pm, EventLog* log,
                   BufferTable& buffers, CallQueue& outbox, TaskQueue& present,
                   ConsumerTiming timing = ConsumerTiming{});

    void start();  // SurfaceFlinger is published: connect, layer hidden

    void onHalConnected(uint64_t instance, std::shared_ptr<HalSession> session);
    void onHalDied(uint64_t instance);
    void onState(uint64_t instance, ReverseState s, StateReason r, int64_t halTimeNs);
    void onFrame(uint64_t instance, const Frame& f, BufferTable::Buffer buffer);

    void onTransactionComplete(TxId tx, int64_t presentNs) { wd_.onTransactionComplete(tx, presentNs); }
    void onSurfaceFlingerDied() { wd_.onSurfaceFlingerDied(); }
    void onSurfaceFlingerReconnected() { wd_.onSurfaceFlingerReconnected(); }
    void onPowerManagerPublished() { wd_.onPowerManagerPublished(); }

    void tick();
    int64_t nextDeadlineNs() const;

    // FrameReturner, called by the watchdog: queued to the outbox, never a direct binder call.
    void doneWithFrame(int32_t id) override;
    void reportPresented(int32_t id, int64_t presentNs) override;

    const ConsumerWatchdog& watchdog() const { return wd_; }
    Registration registration() const { return reg_; }
    bool registrationInFlight() const { return inFlight_; }
    uint64_t instance() const { return instance_; }
    uint64_t droppedStale() const { return droppedStale_; }
    uint64_t droppedCalls() const { return droppedCalls_; }
    size_t pendingReturns() const;
    uint64_t coalescedPresents() const;

  private:
    void tryRegister(int64_t now);
    void onRegisterResult(uint64_t instance, Registration step, Ex e);
    // Shared with the drain call on the worker; one per HAL instance (a dead instance's box is abandoned).
    struct ReturnBox {
        mutable std::mutex mu;
        std::set<int32_t> ids;
        bool havePresent = false;
        int32_t presentId = 0;
        int64_t presentNs = 0;
        bool drainQueued = false;
        uint64_t coalesced = 0;
    };
    void queueDrain();
    void logLine(EventKind k, const std::string& s);

    const Clock& clock_;
    EventLog* log_;
    BufferTable& buffers_;
    CallQueue& outbox_;
    TaskQueue& present_;
    ConsumerWatchdog wd_;

    std::shared_ptr<HalSession> session_;
    std::shared_ptr<ReturnBox> returns_;
    uint64_t instance_ = 0;  // 0: none connected
    Registration reg_ = Registration::DISCONNECTED;
    bool inFlight_ = false;
    int64_t retryAtNs_ = 0;
    uint64_t droppedStale_ = 0;
    uint64_t droppedCalls_ = 0;
};

}  // namespace view
}  // namespace reversecam
