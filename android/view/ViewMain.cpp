#include "ViewMain.h"

namespace reversecam {
namespace view {

bool ViewMain::init() {
    if (!p_.waitForSurfaceFlinger || !p_.watchPowerManager || !p_.startHalWatch) return false;
    steps_.emplace_back("wait_surfaceflinger");
    if (!p_.waitForSurfaceFlinger()) return false;
    steps_.emplace_back("compositor");
    c_.start();
    steps_.emplace_back("power_watch");
    p_.watchPowerManager([this] { c_.onPowerManagerPublished(); });
    steps_.emplace_back("hal_watch");
    p_.startHalWatch();
    return true;
}

}  // namespace view
}  // namespace reversecam
