#include "ServiceCore.h"

#include <algorithm>
#include <string>

namespace reversecam {
namespace svc {

ServiceCore::ServiceCore(Deps d) : d_(std::move(d)) {}

void ServiceCore::logLine(EventKind k, const std::string& s) const {
    if (d_.log && d_.clock) d_.log->append(d_.clock->boottimeNs(), k, s);
}

bool ServiceCore::check(Method m, const char* sid) const {
    if (d_.auth.allowed(m, sid)) return true;
    ++refusals_;
    // Only the domain class is logged, never the raw SID string.
    logLine(EventKind::ERROR,
            std::string("caller_refused method=") + toString(m) + " caller=" + toString(classifySid(sid)));
    return false;
}

Ex ServiceCore::getState(const char* sid, ReverseState* out) const {
    if (!check(Method::GET_STATE, sid)) return Ex::SECURITY;
    *out = static_cast<ReverseState>(state_.load());
    return Ex::NONE;
}

size_t ServiceCore::stateSlots(CallerDomain d) {
    switch (d) {
        case CallerDomain::REVERSEVIEW: return kStateSlotsReverseview;
        case CallerDomain::LIBREHU_APP: return kStateSlotsLibrehuApp;
        case CallerDomain::SHELL: return kStateSlotsShell;
        case CallerDomain::OTHER: return 0;
    }
    return 0;
}

Ex ServiceCore::registerStateCallback(const char* sid, std::shared_ptr<StateCallback> cb, const void* identity,
                                      Token* token, bool* added) {
    *added = false;
    if (!check(Method::REGISTER_STATE_CALLBACK, sid)) return Ex::SECURITY;
    if (!cb || identity == nullptr) return Ex::ILLEGAL_ARGUMENT;
    const CallerDomain domain = classifySid(sid);
    Token t = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        size_t used = 0;
        for (const StateEntry& e : states_) {
            if (e.identity == identity) {
                *token = e.token;
                return Ex::NONE;
            }
            used += e.domain == domain ? 1 : 0;
        }
        if (used >= stateSlots(domain)) {
            logLine(EventKind::ERROR, std::string("state_callback_refused reason=slots caller=") + toString(domain));
            return Ex::ILLEGAL_STATE;
        }
        t = nextToken_++;
        states_.push_back({t, domain, identity, cb});
    }
    *added = true;
    *token = t;
    // The current state goes out from the control thread, so it can never overtake (and replace) a newer state
    // that the control thread fans out in the meantime.
    d_.control.post([this, t] {
        if (stateTimeNs_ == 0) return;  // nothing published yet; the first publish reaches this callback
        std::shared_ptr<StateCallback> c;
        {
            std::lock_guard<std::mutex> lock(mu_);
            for (const StateEntry& e : states_)
                if (e.token == t) c = e.cb;
        }
        if (c) c->onState(static_cast<ReverseState>(state_.load()), reason_, stateTimeNs_);
    });
    return Ex::NONE;
}

Ex ServiceCore::registerFrameClient(const char* sid, int32_t pid, std::shared_ptr<FrameCallback> cb, Token* token) {
    if (!check(Method::REGISTER_FRAME_CLIENT, sid)) return Ex::SECURITY;
    if (!cb) return Ex::ILLEGAL_ARGUMENT;
    std::lock_guard<std::mutex> op(clientOpMu_);
    Token t = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (frame_) {
            logLine(EventKind::ERROR, "frame_client_refused reason=busy");
            return Ex::ILLEGAL_STATE;  // never preempts the live client
        }
        t = nextToken_++;
        frame_ = std::move(cb);
        frameToken_ = t;
        framePid_ = pid;
    }
    d_.frames.setClient(true);
    *token = t;
    logLine(EventKind::STATE, "frame_client_registered");
    return Ex::NONE;
}

Ex ServiceCore::checkFrameCaller(Method m, const char* sid, int32_t pid) const {
    if (!check(m, sid)) return Ex::SECURITY;
    std::lock_guard<std::mutex> lock(mu_);
    if (!frame_) return Ex::ILLEGAL_STATE;
    if (pid != framePid_) {
        ++refusals_;
        return Ex::SECURITY;  // a reverseview process that is not the registered frame client
    }
    return Ex::NONE;
}

Ex ServiceCore::doneWithFrame(const char* sid, int32_t pid, int32_t frameId) {
    const Ex e = checkFrameCaller(Method::DONE_WITH_FRAME, sid, pid);
    if (e != Ex::NONE) return e;
    return d_.frames.doneWithFrame(frameId) ? Ex::NONE : Ex::ILLEGAL_ARGUMENT;
}

Ex ServiceCore::reportPresented(const char* sid, int32_t pid, int32_t frameId, int64_t presentNs) {
    const Ex e = checkFrameCaller(Method::REPORT_PRESENTED, sid, pid);
    if (e != Ex::NONE) return e;
    if (frameId <= 0 || presentNs <= 0) return Ex::ILLEGAL_ARGUMENT;
    if (d_.onPresented) {
        auto fn = d_.onPresented;
        d_.control.post([fn, frameId, presentNs] { fn(frameId, presentNs); });
    }
    return Ex::NONE;
}

Ex ServiceCore::getSettings(const char* sid, Settings* out) const {
    if (!check(Method::GET_SETTINGS, sid)) return Ex::SECURITY;
    *out = d_.settings.current();
    return Ex::NONE;
}

Ex ServiceCore::setSettings(const char* sid, const Settings& s) {
    if (!check(Method::SET_SETTINGS, sid)) return Ex::SECURITY;
    switch (d_.settings.set(s)) {
        case SetResult::OK: return Ex::NONE;
        case SetResult::ILLEGAL_ARGUMENT: return Ex::ILLEGAL_ARGUMENT;
        case SetResult::IO_ERROR: return Ex::ILLEGAL_STATE;  // before data_ready, or the atomic write failed
    }
    return Ex::ILLEGAL_STATE;
}

Ex ServiceCore::getStats(const char* sid, Stats* out) const {
    if (!check(Method::GET_STATS, sid)) return Ex::SECURITY;
    std::lock_guard<std::mutex> lock(mu_);
    *out = stats_;
    return Ex::NONE;
}

void ServiceCore::onStateCallbackDied(Token token) {
    std::lock_guard<std::mutex> lock(mu_);
    states_.erase(std::remove_if(states_.begin(), states_.end(), [&](const StateEntry& e) { return e.token == token; }),
                  states_.end());
}

void ServiceCore::onFrameClientDied(Token token) {
    std::lock_guard<std::mutex> op(clientOpMu_);
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!frame_ || frameToken_ != token) return;  // an older client, already replaced
        frame_.reset();
        frameToken_ = 0;
        framePid_ = 0;
    }
    d_.frames.onClientDied();  // its held buffers return to the pool
    logLine(EventKind::STATE, "frame_client_died");
}

void ServiceCore::onState(ReverseState state, StateReason reason, int64_t timeNs) {
    state_.store(static_cast<int32_t>(state));
    // A keepalive repeats the state; the initial send to a new callback must carry the real reason (CONFIG_FAULT
    // and ACC_OFF change what reverseview does), so keepalives do not overwrite it.
    if (reason != StateReason::KEEPALIVE || stateTimeNs_ == 0) reason_ = reason;
    stateTimeNs_ = timeNs != 0 ? timeNs : 1;
    std::vector<std::shared_ptr<StateCallback>> targets;
    {
        std::lock_guard<std::mutex> lock(mu_);
        targets.reserve(states_.size());
        for (const StateEntry& e : states_) targets.push_back(e.cb);
    }
    for (const auto& c : targets) c->onState(state, reason, timeNs);
}

void ServiceCore::publishStats(const Stats& s) {
    std::lock_guard<std::mutex> lock(mu_);
    stats_ = s;
}

void ServiceCore::send(const FrameOut& frame) {
    std::shared_ptr<FrameCallback> c;
    {
        std::lock_guard<std::mutex> lock(mu_);
        c = frame_;
    }
    // No client here while FramePath still believes it has one: the death is being processed and will release the
    // buffer with the others.
    if (c) c->onFrame(frame);
}

bool ServiceCore::hasFrameClient() const {
    std::lock_guard<std::mutex> lock(mu_);
    return frame_ != nullptr;
}

size_t ServiceCore::stateCallbackCount() const {
    std::lock_guard<std::mutex> lock(mu_);
    return states_.size();
}

}  // namespace svc
}  // namespace reversecam
