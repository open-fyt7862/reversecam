// Fakes for the Android-facing wrappers. Reuses the core fakes (../reversecam/Fakes.h) and adds the pieces the
// wrappers inject: a temp directory, a scripted CaptureBackend, fake binder callbacks, a property store, a fake
// HalSession and fake gpio-cdev ops. No binder, device node or hardware value is used.
#pragma once

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "CaptureBackend.h"
#include "Fakes.h"
#include "GpioCdev.h"
#include "HalGlue.h"
#include "HalMain.h"
#include "ServiceCore.h"
#include "SysfsInputs.h"
#include "ViewController.h"

namespace rig {

using namespace reversecam;

constexpr const char* kRv = "u:r:reverseview:s0";
constexpr const char* kApp = "u:r:librehu_app:s0";
constexpr const char* kShell = "u:r:shell:s0";
constexpr const char* kOther = "u:r:untrusted_app:s0:c512,c768";
constexpr int32_t kPid = 4242;       // the registered reverseview process
constexpr int32_t kOtherPid = 4343;  // another process in the reverseview domain
inline bool added_ = false;          // registerStateCallback out-parameter the tests do not inspect

struct TempDir {
    std::string path;
    TempDir() {
        std::string t = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") + "/rcand.XXXXXX";
        std::vector<char> buf(t.begin(), t.end());
        buf.push_back('\0');
        path = ::mkdtemp(buf.data());
    }
    ~TempDir() { std::system(("rm -rf '" + path + "'").c_str()); }
    void write(const std::string& name, const std::string& content) const {
        FILE* f = std::fopen((path + "/" + name).c_str(), "wb");
        std::fwrite(content.data(), 1, content.size(), f);
        std::fclose(f);
    }
};

class Props : public svc::PropertySetter {
  public:
    std::vector<std::pair<std::string, std::string>> writes;
    bool set(const std::string& n, const std::string& v) override {
        writes.emplace_back(n, v);
        return true;
    }
};

class StateCb : public svc::StateCallback {
  public:
    std::mutex mu;
    std::vector<std::pair<ReverseState, StateReason>> got;
    bool onState(ReverseState s, StateReason r, int64_t) override {
        std::lock_guard<std::mutex> l(mu);
        got.emplace_back(s, r);
        return true;
    }
    size_t count() {
        std::lock_guard<std::mutex> l(mu);
        return got.size();
    }
};

class FrameCb : public svc::FrameCallback {
  public:
    std::mutex mu;
    std::vector<FrameOut> frames;
    bool onFrame(const FrameOut& f) override {
        std::lock_guard<std::mutex> l(mu);
        frames.push_back(f);
        return true;
    }
    size_t count() {
        std::lock_guard<std::mutex> l(mu);
        return frames.size();
    }
};

// A camera that works: frames on demand, so the interface-to-core wiring can be shown end to end. Used only by
// tests; the Android build has no such backend (FailClosedCapture).
class ScriptedCapture : public svc::CaptureBackend {
  public:
    const fake::Clock& clock;
    explicit ScriptedCapture(const fake::Clock& c) : clock(c) {}
    bool failOpen = false;
    bool streamingNow = false;
    std::deque<int64_t> frameAgesMs;  // frames ready to be "completed"
    bool errorNext = false;
    int64_t counter = 0;
    std::vector<std::string> calls;
    bool open() override {
        calls.emplace_back("open");
        return !failOpen;
    }
    void close() override { calls.emplace_back("close"); }
    bool streamOn(const StreamGeometry&, int32_t, int64_t* ns) override {
        calls.emplace_back("stream_on");
        streamingNow = true;
        *ns = clock.boottimeNs();
        return true;
    }
    bool streamOff() override {
        calls.emplace_back("stream_off");
        streamingNow = false;
        return true;
    }
    Wait waitFrame(int64_t, DcamFrame* out) override {
        if (errorNext) {
            errorNext = false;
            return Wait::ERROR;
        }
        if (frameAgesMs.empty()) return Wait::TIMEOUT;
        out->captureNs = clock.boottimeNs() - ms(frameAgesMs.front());
        out->counter = ++counter;
        out->dcamSlot = 0;
        frameAgesMs.pop_front();
        return Wait::FRAME;
    }
    void requeue(int32_t) override { calls.emplace_back("requeue"); }
    const char* name() const override { return "scripted"; }
};

inline std::string vendorJson() { return R"({"gpio_chip_label": "test-chip"})"; }

// HalMain over fakes; the capture worker is stepped by hand.
struct HalHarness {
    fake::Clock clock;
    fake::Dt dt;
    fake::Tp tp;
    fake::Wake wake;
    fake::Copier copier;
    Props props;
    TempDir data;
    std::optional<std::string> vendor = vendorJson();
    std::unique_ptr<svc::CaptureBackend> backend = std::make_unique<svc::FailClosedCapture>();
    fake::Gpio* gpio = nullptr;
    int gpioFactoryCalls = 0;
    std::string gpioLabel, gpioLine;
    uint32_t gpioDebounce = 0;
    bool registerOk = true;
    int registered = 0;
    int sleeps = 0;
    std::unique_ptr<svc::HalMain> hal;

    svc::HalPlatform platform(BuildVariant v = BuildVariant::USER) {
        svc::HalPlatform p;
        p.clock = &clock;
        p.dt = &dt;
        p.readVendorConfig = [this] { return vendor; };
        p.makeGpio = [this](const std::string& label, const std::string& line, uint32_t deb) {
            ++gpioFactoryCalls;
            gpioLabel = label;
            gpioLine = line;
            gpioDebounce = deb;
            auto g = std::make_unique<fake::Gpio>();
            gpio = g.get();
            return std::unique_ptr<GpioLine>(std::move(g));
        };
        p.tp = &tp;
        p.capture = backend.get();
        p.copier = &copier;
        p.wakeLock = &wake;
        p.props = &props;
        p.registerService = [this](svc::ServiceCore&) {
            ++registered;
            return registerOk;
        };
        p.sleepNs = [this](int64_t ns) {
            ++sleeps;
            clock.boot += ns;
            clock.mono += ns;
        };
        p.variant = v;
        p.dataDir = data.path;
        p.runCaptureThread = false;
        return p;
    }

    bool init(BuildVariant v = BuildVariant::USER) {
        hal = std::make_unique<svc::HalMain>(platform(v));
        const bool ok = hal->init();
        pump();
        return ok;
    }

    // Capture thread and control thread until both are idle.
    void pump() {
        for (int i = 0; i < 64; ++i) {
            bool did = false;
            while (hal->captureWorker().step(0)) did = true;
            did = hal->control().runPending() > 0 || did;
            hal->runControl();
            if (!did) break;
        }
    }

    void advance(int64_t msTotal) {
        for (int64_t i = 0; i < msTotal; ++i) {
            clock.advanceMs(1);
            pump();
        }
    }

    void reverse(bool on) {
        gpio->physicalHigh = !on;  // DT polarity active-low
        hal->onLineEdge(gpio->physicalHigh, clock.boottimeNs());
        pump();
    }

    ReverseState state() {
        ReverseState s = ReverseState::INIT;
        hal->service().getState(kRv, &s);
        return s;
    }
};

// gpio-cdev with scripted chips. Records every operation so tests can prove what was never done.
class FakeGpioOps : public svc::GpioCdevOps {
  public:
    struct Chip {
        std::string label;
        std::vector<std::string> lines;
    };
    std::vector<Chip> chips;
    std::vector<std::string> ops;
    std::vector<GpioLineRequest> requests;
    int nextFd = 100;
    std::map<int, size_t> chipFds;
    bool value = true;
    std::vector<svc::RawEdge> pending;
    bool readFails = false;
    std::vector<int> closed;

    std::vector<std::string> chipPaths() override {
        std::vector<std::string> p;
        for (size_t i = 0; i < chips.size(); ++i) p.push_back("/dev/gpiochip" + std::to_string(i));
        return p;
    }
    int openChip(const std::string& path) override {
        ops.push_back("open " + path);
        const size_t idx = std::stoul(path.substr(13));
        const int fd = nextFd++;
        chipFds[fd] = idx;
        return fd;
    }
    std::optional<std::string> chipLabel(int fd, uint32_t* lines) override {
        const Chip& c = chips[chipFds.at(fd)];
        ops.push_back("chipinfo " + c.label);
        *lines = static_cast<uint32_t>(c.lines.size());
        return c.label;
    }
    std::optional<std::string> lineName(int fd, uint32_t off) override {
        const Chip& c = chips[chipFds.at(fd)];
        ops.push_back("lineinfo " + c.label);
        return c.lines.at(off);
    }
    int requestLine(int fd, const GpioLineRequest& r) override {
        ops.push_back("getline " + chips[chipFds.at(fd)].label);
        requests.push_back(r);
        return 7;
    }
    std::optional<bool> readValue(int) override { return value; }
    int readEdges(int, std::vector<svc::RawEdge>* out) override {
        if (readFails) return -1;
        const int n = static_cast<int>(pending.size());
        out->insert(out->end(), pending.begin(), pending.end());
        pending.clear();
        return n;
    }
    void closeFd(int fd) override { closed.push_back(fd); }
    bool did(const std::string& prefix) const {
        for (const auto& o : ops)
            if (o.rfind(prefix, 0) == 0) return true;
        return false;
    }
};

class FakeSession : public view::HalSession {
  public:
    std::vector<std::string> calls;
    std::deque<Ex> stateResults;
    std::deque<Ex> frameResults;
    std::vector<int32_t> done;
    Ex registerStateCallback() override {
        calls.emplace_back("state");
        if (stateResults.empty()) return Ex::NONE;
        const Ex e = stateResults.front();
        stateResults.pop_front();
        return e;
    }
    Ex registerFrameClient() override {
        calls.emplace_back("frame");
        if (frameResults.empty()) return Ex::NONE;
        const Ex e = frameResults.front();
        frameResults.pop_front();
        return e;
    }
    void doneWithFrame(int32_t id) override { done.push_back(id); }
    void reportPresented(int32_t, int64_t) override {}
    int count(const std::string& c) const {
        int n = 0;
        for (const auto& x : calls) n += x == c ? 1 : 0;
        return n;
    }
};

inline view::BufferTable::Buffer buf() { return std::make_shared<int>(1); }

}  // namespace rig
