// Small pieces between the core and Android: the fytmcud ACC mapping (K6), the vendor.reversecam.state mirror
// (§7: for shell tests, not an API), a listener fan-out, and the events.log writer (§8).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Interfaces.h"
#include "Types.h"

namespace reversecam {
namespace svc {

// IFytMcu PowerStatus.acc (librehu-fyt-profile §7.3: UNKNOWN = -1, OFF = 0, ON = 1). Anything but a definite ON or
// OFF is UNAVAILABLE, which the state machine treats as ACC on (§4.3: the camera stays available; the MCU's power
// cut bounds the drain). fytmcud absent or dead is UNAVAILABLE too.
AccInput accFromFytMcu(int32_t acc);

class PropertySetter {
  public:
    virtual ~PropertySetter() = default;
    virtual bool set(const std::string& name, const std::string& value) = 0;
};

// Writes exactly one property, vendor.reversecam.state, and only when the state changes (keepalives do not write).
// Values are the property_contexts enum: INIT OFF STARTING LIVE NO_SIGNAL FAULT.
class StatePropertyMirror : public StateListener {
  public:
    static constexpr const char* kProperty = "vendor.reversecam.state";
    explicit StatePropertyMirror(PropertySetter& props) : props_(props) {}
    void onState(ReverseState state, StateReason reason, int64_t timeNs) override;

  private:
    PropertySetter& props_;
    bool have_ = false;
    ReverseState last_ = ReverseState::INIT;
};

class ListenerChain : public StateListener {
  public:
    void add(StateListener* l) { ls_.push_back(l); }
    void onState(ReverseState state, StateReason reason, int64_t timeNs) override {
        for (StateListener* l : ls_) l->onState(state, reason, timeNs);
    }

  private:
    std::vector<StateListener*> ls_;
};

// /data/vendor/reversecam/events.log: temp file (O_CREAT | O_EXCL | O_NOFOLLOW after removing a stale one), write,
// fsync, rename. Runs on its own thread, never on the control or capture thread.
bool writeEventsLog(const std::string& dir, const std::string& content, std::string* error);

}  // namespace svc
}  // namespace reversecam
