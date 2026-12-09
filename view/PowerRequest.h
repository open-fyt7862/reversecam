// §5.2 bounded display-on request through PowerManager. Present thread only.
#pragma once

#include <cstdint>

#include "ViewInterfaces.h"

namespace reversecam {
namespace view {

class PowerRequest {
  public:
    static constexpr int64_t kCheckPeriodNs = 100'000'000;  // isInteractive() every 100 ms
    static constexpr int64_t kWakeMinGapNs = 500'000'000;   // wakeUp at most once per 500 ms

    explicit PowerRequest(PowerManagerClient& pm) : pm_(pm) {}

    void onPowerManagerPublished() { published_ = true; }
    // DISPLAY_FAULT (V5): release the lock and stop the wake-up loop until cleared.
    void setDisabled(bool disabled) { disabled_ = disabled; }
    // `wanted`: the reverse state is active (or V3 shows no-signal). Applies the request at once.
    void update(bool wanted, int64_t nowNs);
    int64_t nextDeadlineNs(int64_t nowNs) const;

    bool held() const { return held_; }
    bool published() const { return published_; }

  private:
    PowerManagerClient& pm_;
    bool published_ = false;
    bool disabled_ = false;
    bool held_ = false;
    int64_t lastCheckNs_ = 0;
    int64_t lastWakeNs_ = 0;
    bool wokeOnce_ = false;
};

}  // namespace view
}  // namespace reversecam
