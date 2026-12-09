// Platform inputs: gpio-cdev line lookup (RC-H5: no numeric line, exact chip label, exact flags, no polarity flag),
// DT/TP2850 sysfs readers, the ioctl allowlist (empty until RV-IOC1), TaskQueue and CaptureWorker.
#include <thread>

#include <condition_variable>
#include <mutex>
#include <set>
#include <sys/stat.h>

#include "FdWatch.h"
#include "IoctlAllowlist.h"
#include "Rig.h"
#include "CallQueue.h"
#include "TaskQueue.h"
#include "TestMain.h"

using namespace reversecam;
using namespace rig;

namespace {
FakeGpioOps twoChips() {
    FakeGpioOps ops;
    ops.chips = {{"other-chip", {"a", "car-reverse", "b"}}, {"test-chip", {"x", "y", "car-reverse", "z"}}};
    return ops;
}
}  // namespace

TEST(gpio_line_by_label_and_name_exact_flags) {
    FakeGpioOps ops = twoChips();
    fake::Clock clock;
    svc::GpioCdevLine line(ops, clock, "test-chip", "car-reverse", 30000);
    CHECK(line.request());
    CHECK_EQ(ops.requests.size(), size_t{1});
    const GpioLineRequest& r = ops.requests[0];
    CHECK_EQ(r.offsets.size(), size_t{1});
    CHECK_EQ(r.offsets[0], 2u);
    CHECK_EQ(r.flags, gpioflag::kReverseLineFlags);
    CHECK((r.flags & gpioflag::ACTIVE_LOW) == 0);  // polarity is never sent to the kernel
    CHECK((r.flags & gpioflag::OUTPUT) == 0);
    CHECK_EQ(r.debounceUs, 30000u);
    CHECK_EQ(line.foundChip(), std::string("/dev/gpiochip1"));
    CHECK(!ops.did("lineinfo other-chip"));  // a chip with another label is never enumerated
    CHECK(!ops.did("getline other-chip"));
    // Every chip fd is closed after the request; only the line fd stays.
    CHECK_EQ(ops.closed.size(), size_t{2});
    CHECK_EQ(line.pollFd(), 7);
}

TEST(gpio_refuses_numeric_missing_and_ambiguous) {
    fake::Clock clock;
    for (const char* bad : {"55", "0", "", "car reverse"}) {
        FakeGpioOps ops = twoChips();
        svc::GpioCdevLine line(ops, clock, "test-chip", bad, 30000);
        CHECK(!line.request());
        CHECK(ops.ops.empty());  // refused before any chip is opened
    }
    {
        FakeGpioOps ops = twoChips();
        svc::GpioCdevLine line(ops, clock, "missing-chip", "car-reverse", 30000);
        CHECK(!line.request());
        CHECK(!ops.did("getline"));
    }
    {
        FakeGpioOps ops;
        ops.chips = {{"test-chip", {"car-reverse"}}, {"test-chip", {"car-reverse"}}};  // two chips, one label
        svc::GpioCdevLine line(ops, clock, "test-chip", "car-reverse", 30000);
        CHECK(!line.request());
        CHECK(!ops.did("getline"));
    }
    {
        FakeGpioOps ops;
        ops.chips = {{"test-chip", {"car-reverse", "car-reverse"}}};  // two lines, one name
        svc::GpioCdevLine line(ops, clock, "test-chip", "car-reverse", 30000);
        CHECK(!line.request());
        CHECK(!ops.did("getline"));
    }
    {
        FakeGpioOps ops = twoChips();  // a debounce of 0 never passes checkLineRequest
        svc::GpioCdevLine line(ops, clock, "test-chip", "car-reverse", 0);
        CHECK(!line.request());
        CHECK(!ops.did("getline"));
    }
}

TEST(gpio_edges_stamped_boottime_and_errors) {
    FakeGpioOps ops = twoChips();
    fake::Clock clock;
    svc::GpioCdevLine line(ops, clock, "test-chip", "car-reverse", 30000);
    CHECK(line.request());
    ops.pending = {{false}, {true}};
    clock.suspendMs(5000);  // BOOTTIME moves, MONOTONIC does not
    std::vector<svc::GpioCdevLine::Edge> e;
    CHECK(line.drainEdges(&e));
    CHECK_EQ(e.size(), size_t{2});
    CHECK_EQ(e[0].boottimeNs, clock.boottimeNs());
    CHECK(!e[0].physicalHigh);
    ops.readFails = true;
    CHECK(!line.drainEdges(&e));
    line.release();
    CHECK(!line.readPhysicalHigh());
}

TEST(sysfs_dt_reader_fixed_names_only) {
    TempDir d;
    d.write("line-name", std::string("car-reverse") + '\0');
    d.write("polarity", std::string("active-low") + '\0');
    d.write("source", std::string("gpio") + '\0');
    d.write("gpio", "55");
    svc::DtSysfsReader dt(d.path);
    CHECK(dt.nodeExists());
    CHECK(!dt.readProperty("gpio"));  // not one of the three names
    CHECK(!dt.readProperty("../polarity"));
    const DtResult r = readDtConfig(dt, false);
    CHECK(r.config.has_value());
    CHECK_EQ(r.config->lineName, std::string("car-reverse"));
    svc::DtSysfsReader none(d.path + "/absent");
    CHECK(!none.nodeExists());
    CHECK(!readDtConfig(none, false).config);
    d.write("polarity", std::string(200, 'x'));  // oversize property refused
    CHECK(!dt.readProperty("polarity"));
}

TEST(sysfs_tp2850_reader) {
    TempDir d;
    d.write("signal", "1\n");
    d.write("standard", "pal\n");
    d.write("size", "720x576\n");
    d.write("lanes", "2\n");
    d.write("mbps", "216\n");
    svc::SysfsTp2850 tp(d.path);
    const auto st = tp.readStatus();
    CHECK(st && st->signal && st->width == 720 && st->height == 576);
    CHECK(tp.readLink().has_value());
    d.write("standard", "secam\n");
    CHECK(!tp.readStatus());  // breaks the ABI → nullopt, never a guess
    ::unlink((d.path + "/size").c_str());
    CHECK(!tp.readStatus());
}

TEST(ioctl_allowlist_empty_until_rv_ioc1) {
    static_assert(!ioctls::kRvIoc1Recorded, "RV-IOC1 has not run");
    CHECK(ioctls::kSensorAllowed.empty());
    CHECK(ioctls::kImageAllowed.empty());
    // Even candidate commands inside the outer bound are refused until the gate records them.
    for (uint32_t c : {0x5208u, 0x5212u, 0x5a0eu, 0x5a0fu, 0x5a00u, 0x5a36u}) {
        CHECK(ioctls::inOuterBound(static_cast<uint16_t>(c)));
        CHECK(!ioctls::sensorAllowed(c));
        CHECK(!ioctls::imageAllowed(c));
    }
    // Outer bound and never-allowed are disjoint, and every never-allowed example of init-selinux §4.5 is outside.
    for (uint32_t c = 0x5200; c <= 0x5aff; ++c) {
        const auto x = static_cast<uint16_t>(c);
        CHECK(!(ioctls::inOuterBound(x) && ioctls::neverAllowed(x)));
    }
    for (int c : {0x5200, 0x5205, 0x520a, 0x520b, 0x520c, 0x520f, 0x5215, 0x5a06, 0x5a21, 0x5a39, 0x5a42, 0x5a4a})
        CHECK(ioctls::neverAllowed(static_cast<uint16_t>(c)));
}

TEST(task_queue_order_and_reentrancy) {
    TaskQueue q;
    int wakes = 0;
    q.setWaker([&] { ++wakes; });
    std::vector<int> order;
    q.post([&] {
        order.push_back(1);
        q.post([&] { order.push_back(3); });  // runs on the next call
    });
    q.post([&] { order.push_back(2); });
    q.nudge();
    CHECK_EQ(wakes, 3);
    CHECK_EQ(q.runPending(), size_t{2});
    CHECK(order == (std::vector<int>{1, 2}));
    CHECK_EQ(q.runPending(), size_t{1});
    CHECK(order == (std::vector<int>{1, 2, 3}));
}

TEST(thread_task_queue_many_producers) {
    TaskQueue q;
    std::atomic<int> sum{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; ++t)
        ts.emplace_back([&] {
            for (int i = 0; i < 1000; ++i) q.post([&] { ++sum; });
        });
    int ran = 0;
    while (ran < 4000) {
        q.waitFor(1'000'000);
        ran += static_cast<int>(q.runPending());
    }
    for (auto& t : ts) t.join();
    CHECK_EQ(sum.load(), 4000);
}

TEST(capture_worker_fifo_and_progress) {
    fake::Clock clock;
    ScriptedCapture cam(clock);
    fake::Copier copier;
    EventLog log;
    Settings def{false, 0, "bob", "fit"};
    SettingsService settings(SettingsStore("/nonexistent", def), def, &log, &clock);
    fake::Sink sink;
    FramePath frames(clock, sink, copier, settings, ms(200));
    sink.path = &frames;
    std::vector<CaptureResult> results;
    svc::CaptureWorker w(clock, cam, frames, [&](const CaptureResult& r) { results.push_back(r); });
    CaptureCommand open;
    open.type = CaptureCommand::Type::OPEN;
    CaptureCommand on;
    on.type = CaptureCommand::Type::STREAM_ON;
    on.streamGen = 4;
    on.geometry = StreamGeometry{VideoStandard::PAL, 720, 576, CsiLink{1, 1}};
    w.submit(open);
    w.submit(on);
    CHECK(results.empty());  // submit only queues
    CHECK(w.step(0));
    CHECK(w.step(0));
    CHECK_EQ(results.size(), size_t{2});
    CHECK(results[0].type == CaptureResult::Type::OPENED);
    CHECK(results[1].type == CaptureResult::Type::STREAM_ON && results[1].streamGen == 4);
    CHECK(w.streaming());
    const uint64_t p0 = frames.snapshot().progress;
    CHECK(!w.step(0));  // no frame ready: a bounded wait that still counts as progress
    CHECK(frames.snapshot().progress > p0);
    frames.openGate(4);
    frames.setClient(true);
    clock.advanceMs(5);
    cam.frameAgesMs = {2};
    CHECK(w.step(0));
    CHECK_EQ(sink.sent.size(), size_t{1});
    cam.errorNext = true;
    CHECK(w.step(0));
    CHECK(results.back().type == CaptureResult::Type::STREAM_ERROR);
    CHECK(!w.streaming());
}

TEST(thread_capture_worker_real_thread) {
    fake::Clock clock;
    ScriptedCapture cam(clock);
    fake::Copier copier;
    EventLog log;
    Settings def{false, 0, "bob", "fit"};
    SettingsService settings(SettingsStore("/nonexistent", def), def, &log, &clock);
    fake::Sink sink;
    sink.autoReturn = false;
    FramePath frames(clock, sink, copier, settings, ms(200));
    TaskQueue control;
    svc::CaptureWorker w(clock, cam, frames, [&](const CaptureResult& r) { control.post([r] { (void)r; }); });
    w.start();
    CaptureCommand open;
    open.type = CaptureCommand::Type::OPEN;
    for (int i = 0; i < 50; ++i) w.submit(open);
    while (w.queued() > 0) control.waitFor(1'000'000);
    w.stop();
    control.runPending();
    CHECK_EQ(w.queued(), size_t{0});
}

namespace {
// An epoll set as the kernel keeps it: closing an fd drops it from the set.
struct FakeEpoll {
    std::set<int> registered;
    int adds = 0;
    bool add(int fd) {
        ++adds;
        return registered.insert(fd).second;
    }
    void remove(int fd) { registered.erase(fd); }
    void kernelClose(int fd) { registered.erase(fd); }
};
}  // namespace

TEST(gpio_watch_follows_request_generation_not_fd_number) {
    FakeEpoll ep;
    FakeGpioOps ops = twoChips();  // requestLine always returns fd 7, as the kernel reuses the lowest free number
    fake::Clock clock;
    svc::GpioCdevLine line(ops, clock, "test-chip", "car-reverse", 30000);
    FdWatch w([&](int fd) { return ep.add(fd); }, [&](int fd) { ep.remove(fd); });
    CHECK(line.request());
    w.sync(line.pollFd(), line.generation());
    CHECK(ep.registered.count(7) == 1);
    w.sync(line.pollFd(), line.generation());  // no change: no re-registration
    CHECK_EQ(ep.adds, 1);
    // INIT after RECOVER or resume: the old fd is closed (the kernel drops it from epoll) and the new one reuses 7.
    ep.kernelClose(line.pollFd());
    CHECK(line.request());
    CHECK_EQ(line.pollFd(), 7);
    CHECK_EQ(line.generation(), uint64_t{2});
    w.sync(line.pollFd(), line.generation());
    CHECK(ep.registered.count(7) == 1);  // an fd-number comparison would have left it unregistered
    CHECK_EQ(w.registrations(), uint64_t{2});
    // A failed re-request: unregistered, and the generation does not move.
    ops.chips.clear();
    CHECK(!line.request());
    CHECK_EQ(line.generation(), uint64_t{2});
    w.sync(line.pollFd(), line.generation());
    CHECK(ep.registered.empty());
    CHECK_EQ(w.watchedFd(), -1);
}

TEST(fd_watch_retries_failed_add) {
    int fails = 1;
    std::set<int> reg;
    FdWatch w(
        [&](int fd) {
            if (fails-- > 0) return false;
            reg.insert(fd);
            return true;
        },
        [&](int fd) { reg.erase(fd); });
    w.sync(5, 1);
    CHECK(reg.empty());
    w.sync(5, 1);  // same fd and generation, but not registered yet: retried
    CHECK(reg.count(5) == 1);
}

TEST(tp_signal_watch_reopens_when_missing) {
    TempDir d;
    svc::SysfsTp2850 tp(d.path);
    svc::Tp2850SignalWatch watch(tp);
    CHECK(!watch.ensureOpen());  // no `signal` yet (driver not bound)
    CHECK_EQ(watch.fd(), -1);
    d.write("signal", "0\n");
    CHECK(watch.ensureOpen());  // the next periodic re-read opens it
    CHECK(watch.fd() >= 0);
    CHECK_EQ(watch.generation(), uint64_t{1});
    CHECK(!watch.ensureOpen());  // already open
    watch.rearm();
    watch.close();
    CHECK(watch.ensureOpen());
    CHECK_EQ(watch.generation(), uint64_t{2});
}

TEST(thread_call_queue_never_blocks_poster) {
    CallQueue q(4);
    std::mutex mu;
    std::condition_variable cv;
    bool go = false;
    std::atomic<int> ran{0};
    q.start();
    CHECK(q.tryPost([&] {
        std::unique_lock<std::mutex> l(mu);
        cv.wait(l, [&] { return go; });
        ++ran;
    }));
    while (q.queued() != 0) std::this_thread::yield();  // the worker is now blocked inside the call
    int accepted = 0;
    for (int i = 0; i < 10; ++i) accepted += q.tryPost([&] { ++ran; }) ? 1 : 0;
    CHECK_EQ(accepted, 4);
    CHECK_EQ(q.dropped(), uint64_t{6});
    {
        std::lock_guard<std::mutex> l(mu);
        go = true;
    }
    cv.notify_all();
    while (ran.load() < 5) std::this_thread::yield();
    q.stop();
    CHECK(!q.tryPost([] {}));
}

TEST(tp_signal_watch_error_closes_and_reopens) {
    TempDir d;
    svc::SysfsTp2850 tp(d.path);
    svc::Tp2850SignalWatch watch(tp);
    std::set<int> reg;
    int adds = 0;
    FdWatch w(
        [&](int fd) {
            ++adds;
            return reg.insert(fd).second;
        },
        [&](int fd) { reg.erase(fd); });
    // A node whose re-arm read fails (a directory stands in for a removed kernfs node: read() → EISDIR).
    ::mkdir((d.path + "/signal").c_str(), 0700);
    CHECK(watch.ensureOpen());
    w.sync(watch.fd(), watch.generation());
    CHECK_EQ(reg.size(), size_t{1});
    // sysfs_notify sets POLLERR|POLLPRI on every change: an error bit with a good read is not a failure...
    // ...but an error bit with a failed read closes the watch, and the sync unregisters it (no busy loop).
    CHECK(watch.onEvent(true));
    CHECK_EQ(watch.fd(), -1);
    CHECK_EQ(watch.closedOnError(), uint64_t{1});
    w.sync(watch.fd(), watch.generation());
    CHECK(reg.empty());
    // Further events cannot arrive; the 1 s ensureOpen() reopens once the node is back, and the FdWatch
    // re-registers on the new generation even if the kernel reuses the fd number.
    ::rmdir((d.path + "/signal").c_str());
    CHECK(!watch.ensureOpen());  // node still missing: nothing to watch, nothing registered
    w.sync(watch.fd(), watch.generation());
    CHECK(reg.empty());
    d.write("signal", "1\n");
    CHECK(watch.ensureOpen());
    CHECK_EQ(watch.generation(), uint64_t{2});
    w.sync(watch.fd(), watch.generation());
    CHECK_EQ(reg.size(), size_t{1});
    CHECK(watch.onEvent(true));  // a real notification on a healthy node keeps the watch
    CHECK(watch.fd() >= 0);
    CHECK_EQ(watch.closedOnError(), uint64_t{1});
    CHECK(watch.onEvent(false));
    CHECK(watch.fd() >= 0);
}
