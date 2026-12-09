#include "ViewController.h"

#include <algorithm>
#include <string>

namespace reversecam {
namespace view {

ViewController::ViewController(const Clock& clock, Compositor& compositor, PowerManagerClient& pm, EventLog* log,
                               BufferTable& buffers, CallQueue& outbox, TaskQueue& present, ConsumerTiming timing)
    : clock_(clock),
      log_(log),
      buffers_(buffers),
      outbox_(outbox),
      present_(present),
      wd_(clock, compositor, *this, pm, log, timing) {}

void ViewController::logLine(EventKind k, const std::string& s) {
    if (log_) log_->append(clock_.boottimeNs(), k, "view " + s);
}

void ViewController::start() { wd_.start(); }

void ViewController::onHalConnected(uint64_t instance, std::shared_ptr<HalSession> session) {
    if (instance == 0 || !session) return;
    if (instance_ != 0 && instance_ != instance) onHalDied(instance_);  // a missed death: treat it as one
    session_ = std::move(session);
    returns_ = std::make_shared<ReturnBox>();
    instance_ = instance;
    reg_ = Registration::STATE_PENDING;
    inFlight_ = false;
    retryAtNs_ = 0;
    wd_.onHalConnected();
    tryRegister(clock_.boottimeNs());
}

void ViewController::onHalDied(uint64_t instance) {
    if (instance == 0 || instance != instance_) return;  // an older instance
    session_.reset();
    returns_.reset();  // nothing is returned to a dead HAL; its buffers died with it
    instance_ = 0;
    reg_ = Registration::DISCONNECTED;
    inFlight_ = false;
    buffers_.clear();  // a dead HAL's buffers are dropped, never returned
    wd_.onHalDied();
}

void ViewController::onState(uint64_t instance, ReverseState s, StateReason r, int64_t halTimeNs) {
    if (instance == 0 || instance != instance_) {
        ++droppedStale_;
        return;
    }
    wd_.onState(s, r, halTimeNs);
}

void ViewController::onFrame(uint64_t instance, const Frame& f, BufferTable::Buffer buffer) {
    if (instance == 0 || instance != instance_ || !session_) {
        ++droppedStale_;  // late oneway call from a dead instance: drop locally
        return;
    }
    if (!buffer || f.id <= 0 || buffers_.get(f.id)) {
        logLine(EventKind::ERROR, "frame_refused id=" + std::to_string(f.id));
        if (f.id > 0 && !buffers_.get(f.id)) doneWithFrame(f.id);
        return;
    }
    buffers_.put(f.id, std::move(buffer));
    wd_.onFrame(f);  // V1 decides; a refused frame comes straight back through doneWithFrame
}

void ViewController::tryRegister(int64_t now) {
    if (!session_ || inFlight_ || reg_ == Registration::DONE || reg_ == Registration::DISCONNECTED) return;
    std::shared_ptr<HalSession> s = session_;
    const uint64_t inst = instance_;
    const Registration step = reg_;
    TaskQueue& present = present_;
    const bool queued = outbox_.tryPost([this, s, inst, step, &present] {
        const Ex e = step == Registration::STATE_PENDING ? s->registerStateCallback() : s->registerFrameClient();
        present.post([this, inst, step, e] { onRegisterResult(inst, step, e); });
    });
    if (!queued) {
        ++droppedCalls_;
        retryAtNs_ = now + kBusyRetryNs;
        return;
    }
    inFlight_ = true;
    retryAtNs_ = 0;
}

void ViewController::onRegisterResult(uint64_t instance, Registration step, Ex e) {
    if (instance == 0 || instance != instance_ || step != reg_) return;  // a previous instance's answer
    inFlight_ = false;
    const int64_t now = clock_.boottimeNs();
    if (e == Ex::NONE) {
        if (step == Registration::STATE_PENDING) {
            reg_ = Registration::FRAME_PENDING;
            tryRegister(now);
        } else {
            reg_ = Registration::DONE;
            logLine(EventKind::STATE, "frame_client_registered");
        }
        return;
    }
    // Busy frame client: our previous instance's death has not reached the HAL yet (§7: retry every 100 ms).
    const bool busy = step == Registration::FRAME_PENDING && e == Ex::ILLEGAL_STATE;
    retryAtNs_ = now + (busy ? kBusyRetryNs : kErrorRetryNs);
    if (!busy)
        logLine(EventKind::ERROR, std::string(step == Registration::STATE_PENDING ? "register_state_failed ex="
                                                                                   : "register_frame_failed ex=") +
                                      toString(e));
}

void ViewController::tick() {
    const int64_t now = clock_.boottimeNs();
    if (session_ && !inFlight_ && reg_ != Registration::DONE && retryAtNs_ != 0 && now >= retryAtNs_)
        tryRegister(now);
    queueDrain();  // a drain refused by a full outbox is retried here
    wd_.tick();
}

int64_t ViewController::nextDeadlineNs() const {
    int64_t d = wd_.nextDeadlineNs();
    if (session_ && !inFlight_ && reg_ != Registration::DONE && retryAtNs_ != 0) d = std::min(d, retryAtNs_);
    return d;
}

void ViewController::queueDrain() {
    if (!session_ || !returns_) return;
    std::shared_ptr<ReturnBox> box = returns_;
    {
        std::lock_guard<std::mutex> l(box->mu);
        if (box->drainQueued || (box->ids.empty() && !box->havePresent)) return;
        box->drainQueued = true;
    }
    std::shared_ptr<HalSession> s = session_;
    const bool queued = outbox_.tryPost([s, box] {
        std::set<int32_t> ids;
        bool present = false;
        int32_t pid = 0;
        int64_t pns = 0;
        {
            std::lock_guard<std::mutex> l(box->mu);
            ids.swap(box->ids);
            present = box->havePresent;
            pid = box->presentId;
            pns = box->presentNs;
            box->havePresent = false;
            box->drainQueued = false;
        }
        for (const int32_t id : ids) s->doneWithFrame(id);  // returns first: they free the HAL's pool
        if (present) s->reportPresented(pid, pns);
    });
    if (!queued) {
        std::lock_guard<std::mutex> l(box->mu);
        box->drainQueued = false;  // kept pending; tick() tries again
        ++droppedCalls_;
    }
}

void ViewController::doneWithFrame(int32_t id) {
    buffers_.erase(id);
    if (!session_ || !returns_) return;
    {
        std::lock_guard<std::mutex> l(returns_->mu);
        returns_->ids.insert(id);
        if (returns_->ids.size() > kMaxPendingReturns)
            logLine(EventKind::ERROR, "pending_returns_over_cap n=" + std::to_string(returns_->ids.size()));
    }
    queueDrain();
}

void ViewController::reportPresented(int32_t id, int64_t presentNs) {
    if (!session_ || !returns_) return;
    {
        std::lock_guard<std::mutex> l(returns_->mu);
        if (returns_->havePresent) ++returns_->coalesced;  // latency log only: the newest one is enough
        returns_->havePresent = true;
        returns_->presentId = id;
        returns_->presentNs = presentNs;
    }
    queueDrain();
}

size_t ViewController::pendingReturns() const {
    if (!returns_) return 0;
    std::lock_guard<std::mutex> l(returns_->mu);
    return returns_->ids.size();
}

uint64_t ViewController::coalescedPresents() const {
    if (!returns_) return 0;
    std::lock_guard<std::mutex> l(returns_->mu);
    return returns_->coalesced;
}

}  // namespace view
}  // namespace reversecam
