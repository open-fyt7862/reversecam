// ViewMain: reverseview start-up order (reverse-service §3 row 3, §5.2) over injected platform hooks.
//
//   wait_surfaceflinger  block in waitForService("SurfaceFlinger"); reverseview needs nothing else first
//   compositor           ViewController::start(): client, hidden layer, no-signal buffer
//   power_watch          non-blocking: PowerManager is used only once `power` is published (cold boot may be first)
//   hal_watch            non-blocking: waitForDeclaredService for the HAL on its own thread; every (re)connection
//                        and death is posted to the present thread with a new instance number
// It never waits for system_server, the launcher or LibreHU (§3 row 5).
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "ViewController.h"

namespace reversecam {
namespace view {

struct ViewPlatform {
    std::function<bool()> waitForSurfaceFlinger;                          // blocks
    // Must not block. The adapter calls onPublished on the present thread (it posts it there).
    std::function<void(std::function<void()> onPublished)> watchPowerManager;
    std::function<void()> startHalWatch;                                  // must not block
};

class ViewMain {
  public:
    ViewMain(ViewPlatform p, ViewController& controller) : p_(std::move(p)), c_(controller) {}

    bool init();
    const std::vector<std::string>& steps() const { return steps_; }

  private:
    ViewPlatform p_;
    ViewController& c_;
    std::vector<std::string> steps_;
};

}  // namespace view
}  // namespace reversecam
