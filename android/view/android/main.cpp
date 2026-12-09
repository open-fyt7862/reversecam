// /system_ext/bin/reverseview (domain reverseview, uid system). Android build only.
//
// Present thread = main thread (SCHED_FIFO 2), running an epoll loop over the TaskQueue eventfd and a
// CLOCK_BOOTTIME timerfd at the ConsumerWatchdog's next deadline. SurfaceFlinger and PowerManager are reached only
// through the fail-closed adapters in FailClosed.h until RV-SF1 and RV-PM1 pass.
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <sched.h>
#include <time.h>

#include <thread>

#include "CallQueue.h"
#include "EpollLoop.h"
#include "EventLog.h"
#include "FailClosed.h"
#include "HalClientAidl.h"
#include "TaskQueue.h"
#include "ViewController.h"
#include "ViewMain.h"

#if defined(REVERSEVIEW_GATE_RV_PM1_PASSED) || defined(REVERSEVIEW_GATE_RV_SF1_PASSED)
#error "the libpowermanager / libgui adapters are not written yet: write them against the pinned tree first"
#endif

using namespace reversecam;
using namespace reversecam::view;

namespace {

int64_t nowNs(clockid_t id) {
    timespec ts{};
    clock_gettime(id, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

class BootClock : public Clock {
  public:
    int64_t boottimeNs() const override { return nowNs(CLOCK_BOOTTIME); }
    int64_t monotonicNs() const override { return nowNs(CLOCK_MONOTONIC); }
};

// waitForService returns a strong reference; only the fact that it exists matters here.
bool waitFor(const char* name) {
    AIBinder* b = AServiceManager_waitForService(name);
    if (!b) return false;
    AIBinder_decStrong(b);
    return true;
}

}  // namespace

int main(int /*argc*/, char** argv) {
    android::base::InitLogging(argv, android::base::LogdLogger(android::base::SYSTEM));
    ABinderProcess_setThreadPoolMaxThreadCount(2);
    ABinderProcess_startThreadPool();

    EpollLoop loop;
    if (!loop.init()) {
        PLOG(ERROR) << "epoll";
        return 1;
    }
    TaskQueue present;
    present.setWaker([&loop] { loop.wake(); });

    BootClock clock;
    EventLog log;
    BufferTable buffers;
    FailClosedCompositor compositor;
    FailClosedPowerManager pm;
    // Every outgoing IReverseCamera call runs on this worker, never on the present thread (a stopped HAL must not
    // stop the V1-V5 watchdog).
    CallQueue outbox;
    outbox.start();
    ViewController controller(clock, compositor, pm, &log, buffers, outbox, present);
    HalWatcher hal(present, controller);

    ViewPlatform vp;
    vp.waitForSurfaceFlinger = [] { return waitFor("SurfaceFlinger"); };
    vp.watchPowerManager = [&present](std::function<void()> onPublished) {
        std::thread([&present, onPublished] {
            if (waitFor("power")) present.post(onPublished);
        }).detach();
    };
    vp.startHalWatch = [&hal] { hal.start(); };

    ViewMain vm(std::move(vp), controller);
    if (!vm.init()) {
        LOG(ERROR) << "SurfaceFlinger wait failed";
        return 1;
    }

    sched_param sp{};
    sp.sched_priority = 2;
    if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0) PLOG(WARNING) << "SCHED_FIFO 2";

    loop.run([&] {
        present.runPending();
        controller.tick();
        loop.armDeadline(controller.nextDeadlineNs());
    });
    return 0;
}
