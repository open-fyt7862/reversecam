// /vendor/bin/hw/vendor.librehu.reversecam-service (domain hal_reversecam_default). Android build only.
//
// Wires HalMain to the real platform: CLOCK_BOOTTIME, the DT and TP2850 sysfs readers, gpio-cdev, libpower, the
// state property, the binder service and the fytmcud client. DCAM capture, the DCAM → gralloc copy and the gralloc
// buffers are the fail-closed implementations until RV-IOC1, C-2-heap and C-2 pass (CaptureBackend.h).
#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android/binder_process.h>
#include <sched.h>
#include <sys/epoll.h>
#include <time.h>
#include <wakelock/wakelock.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <memory>
#include <optional>
#include <thread>

#include "EpollLoop.h"
#include "FdWatch.h"
#include "FytMcuAccClient.h"
#include "GpioCdev.h"
#include "GpioCdevLinuxOps.h"
#include "HalGlue.h"
#include "HalMain.h"
#include "ReverseCameraAidl.h"
#include "SysfsInputs.h"

#if defined(REVERSECAM_BRINGUP_ALLOW_VIDEO_SIGNAL)
#error "source = video_signal is bring-up only (RC-V1); no product may build this service with it"
#endif

using namespace reversecam;
using namespace reversecam::svc;

namespace {

constexpr const char* kVendorConfig = "/vendor/etc/reversecam/reversecam.json";
constexpr size_t kVendorConfigMax = 4096;  // FlatJson limit
constexpr int64_t kTpPollNs = 1'000'000'000;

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

class LibpowerWakeLock : public WakeLock {
  public:
    bool acquire() override {
        if (!wl_) wl_ = android::wakelock::WakeLock::tryGet("reversecam");
        return wl_.has_value();
    }
    void release() override { wl_.reset(); }

  private:
    std::optional<android::wakelock::WakeLock> wl_;
};

class SystemProperties : public PropertySetter {
  public:
    bool set(const std::string& name, const std::string& value) override {
        return android::base::SetProperty(name, value);
    }
};

// C-2 decides the gralloc format and usage; until then no buffer exists and no frame is sent.
class GatedGrallocBuffers : public BufferSource {
  public:
    std::optional<HardwareBuffer> dup(int32_t) override { return std::nullopt; }
};

void setFifo2() {
    sched_param p{};
    p.sched_priority = 2;
    if (sched_setscheduler(0, SCHED_FIFO, &p) != 0) PLOG(WARNING) << "SCHED_FIFO 2";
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

    BootClock clock;
    DtSysfsReader dt;
    SysfsTp2850 tp;
    GpioCdevLinuxOps gpioOps;
    FailClosedCapture capture;
    FailClosedCopier copier;
    LibpowerWakeLock wakeLock;
    SystemProperties props;
    GatedGrallocBuffers buffers;
    std::shared_ptr<ReverseCameraAidl> service;
    GpioCdevLine* gpioLine = nullptr;

    HalPlatform p;
    p.clock = &clock;
    p.dt = &dt;
    p.readVendorConfig = [] { return readSmallFile(kVendorConfig, kVendorConfigMax); };
    p.makeGpio = [&](const std::string& label, const std::string& line, uint32_t debounceUs) {
        auto g = std::make_unique<GpioCdevLine>(gpioOps, clock, label, line, debounceUs);
        gpioLine = g.get();
        return std::unique_ptr<GpioLine>(std::move(g));
    };
    p.tp = &tp;
    p.capture = &capture;
    p.copier = &copier;
    p.wakeLock = &wakeLock;
    p.props = &props;
    p.registerService = [&](ServiceCore& core) { return registerReverseCamera(core, buffers, &service); };
    p.sleepNs = [](int64_t ns) { std::this_thread::sleep_for(std::chrono::nanoseconds(ns)); };
    p.variant = parseBuildVariant(android::base::GetProperty("ro.build.type", "user"));
    p.allowVideoSignal = false;
    p.captureThreadInit = setFifo2;

    HalMain hal(std::move(p));
    hal.control().setWaker([&loop] { loop.wake(); });
    LOG(INFO) << "capture backend: " << capture.name() << " (" << FailClosedCapture::kReason << ")";
    if (!hal.init()) {
        LOG(ERROR) << "start-up failed (registration)";
        return 1;
    }

    FytMcuAccClient acc([&hal](AccInput a) { hal.postAcc(a); });
    acc.start();

    std::thread([&hal] {
        android::base::WaitForProperty("vendor.reversecam.data_ready", "1");
        hal.onDataReady();
    }).detach();

    std::thread([&hal] {
        android::base::WaitForProperty("vendor.reversecam.data_ready", "1");
        std::string last;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            std::string snap = hal.log().snapshot();
            if (snap == last) continue;
            std::string err;
            if (writeEventsLog("/data/vendor/reversecam", snap, &err)) last = std::move(snap);
            else LOG(WARNING) << "events.log: " << err;
        }
    }).detach();

    // TP2850 `signal` POLLPRI, reopened on every 1 s re-read while it is missing; the re-read itself also covers a
    // missed notification.
    Tp2850SignalWatch tpWatch(tp);
    FdWatch tpReg(
        [&](int fd) {
            return loop.addFd(fd, EPOLLPRI | EPOLLERR, [&](uint32_t events) {
                // A failed re-arm with EPOLLERR closes the watch; the sync below unregisters it and the 1 s poll
                // reopens it (no busy loop on a removed node).
                if (tpWatch.onEvent((events & (EPOLLERR | EPOLLHUP)) != 0)) hal.onTpChanged();
                tpReg.sync(tpWatch.fd(), tpWatch.generation());
            });
        },
        [&](int fd) { loop.removeFd(fd); });
    int64_t nextTpPoll = clock.boottimeNs() + kTpPollNs;

    // The GPIO line is re-requested by every INIT (RECOVER, resume). The new line fd usually reuses the old number,
    // and closing the old one already removed it from epoll, so registration follows the request generation.
    FdWatch gpioReg(
        [&](int fd) {
            return loop.addFd(fd, EPOLLIN | EPOLLERR | EPOLLHUP, [&](uint32_t) {
                std::vector<GpioCdevLine::Edge> edges;
                if (!gpioLine->drainEdges(&edges)) {
                    hal.onLineError();
                    return;
                }
                for (const auto& e : edges) hal.onLineEdge(e.physicalHigh, e.boottimeNs);
            });
        },
        [&](int fd) { loop.removeFd(fd); });

    tpWatch.ensureOpen();
    loop.run([&] {
        if (clock.boottimeNs() >= nextTpPoll) {
            hal.onTpChanged();
            tpWatch.ensureOpen();  // reopen a missing `signal` watch at most once per second
            nextTpPoll = clock.boottimeNs() + kTpPollNs;
        }
        hal.runControl();
        if (gpioLine) gpioReg.sync(gpioLine->pollFd(), gpioLine->generation());
        tpReg.sync(tpWatch.fd(), tpWatch.generation());
        loop.armDeadline(std::min(hal.nextDeadlineNs(), nextTpPoll));
    });
    return 0;
}
