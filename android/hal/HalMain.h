// HalMain: assembles the capture HAL from the tested core and injected platform adapters, in the reverse-service
// §3 row 2 order, and is the control thread's entry point afterwards.
//
// Start-up order (steps(), checked by the host tests):
//   dt              read /reverse-input once (line name, polarity, source: K3, the only trigger source)
//   vendor_config   parse /vendor/etc/reversecam/reversecam.json (strict; trigger keys rejected)
//   core            event log, settings (vendor defaults until data_ready), frame path, service core, GPIO line
//   capture_thread  start the capture worker
//   state_machine   StateMachine::start(): requests the GPIO line by name, reads TP2850, queues OPEN
//   tp_settle       bounded wait for TP2850 signal/standard/size to read the same twice (≤ kSettleReads reads)
//   register        add IReverseCamera/default (the adapter enables requesting SIDs before adding)
// A configuration fault does not stop start-up: the service is registered and publishes FAULT/CONFIG_FAULT, so
// LibreHU-service can show its banner and reverseview stays hidden. Nothing here reads a property, setting or
// file other than the two configuration inputs above for the trigger.
//
// Threads: init() and every control entry point run on the control thread (the epoll loop on Android).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "CallerAuth.h"
#include "CaptureBackend.h"
#include "CaptureWorker.h"
#include "Config.h"
#include "EventLog.h"
#include "FramePath.h"
#include "HalGlue.h"
#include "Interfaces.h"
#include "ServiceCore.h"
#include "Settings.h"
#include "StateMachine.h"
#include "TaskQueue.h"

namespace reversecam {
namespace svc {

using GpioFactory =
    std::function<std::unique_ptr<GpioLine>(const std::string& chipLabel, const std::string& lineName,
                                            uint32_t debounceUs)>;

struct HalPlatform {
    const Clock* clock = nullptr;
    DtReader* dt = nullptr;
    std::function<std::optional<std::string>()> readVendorConfig;  // nullopt: missing or unreadable
    GpioFactory makeGpio;
    Tp2850Source* tp = nullptr;
    CaptureBackend* capture = nullptr;
    FrameCopier* copier = nullptr;
    WakeLock* wakeLock = nullptr;
    PropertySetter* props = nullptr;
    std::function<bool(ServiceCore&)> registerService;
    std::function<void(int64_t ns)> sleepNs;
    BuildVariant variant = BuildVariant::USER;
    // True only in a module built as an explicitly marked bring-up image (RC-V1); never read at run time.
    bool allowVideoSignal = false;
    std::string dataDir = "/data/vendor/reversecam";
    bool runCaptureThread = true;            // host tests drive CaptureWorker::step() themselves
    std::function<void()> captureThreadInit;  // SCHED_FIFO 2 on Android
};

class HalMain {
  public:
    // DCAM buffers are sized for the largest standard enabled in DT (§4.2: 1280×720).
    static constexpr uint32_t kMaxWidth = 1280;
    static constexpr uint32_t kMaxHeight = 720;
    static constexpr int kSettleReads = 5;
    static constexpr int64_t kSettleGapNs = 20'000'000;  // 20 ms; ≤ 100 ms in total before registration

    explicit HalMain(HalPlatform p);
    ~HalMain();

    // Returns false only if a platform adapter is missing or registration failed (init restarts the service).
    bool init();
    const std::vector<std::string>& steps() const { return steps_; }

    // ---- control thread ----
    // Drain posted work, run the state machine's time step, publish stats. Call after every wake-up.
    void runControl();
    int64_t nextDeadlineNs() const;
    void onLineEdge(bool physicalHigh, int64_t boottimeNs);
    void onLineError();
    void onTpChanged();

    // ---- any thread ----
    void postAcc(AccInput acc);  // fytmcud client: status, callback, death (UNAVAILABLE)
    void onDataReady();          // vendor.reversecam.data_ready=1 (property watcher thread)
    TaskQueue& control() { return control_; }

    ServiceCore& service() { return *service_; }
    StateMachine& machine() { return *sm_; }
    CaptureWorker& captureWorker() { return *capture_; }
    FramePath& frames() { return *frames_; }
    SettingsService& settings() { return *settings_; }
    EventLog& log() { return log_; }
    GpioLine* gpio() { return gpio_.get(); }
    bool configFault() const { return configFault_; }

    void shutdown();

  private:
    void step(const char* name) { steps_.emplace_back(name); }
    void settleTp();

    // FramePath → ServiceCore; `target` is set once in init() before any other thread runs.
    struct SinkForwarder : FrameSink {
        FrameSink* target = nullptr;
        void send(const FrameOut& f) override {
            if (target) target->send(f);
        }
    };

    HalPlatform p_;
    EventLog log_;
    TaskQueue control_;
    CallerAuth auth_;
    bool configFault_ = false;
    SinkForwarder sinkForwarder_;
    std::unique_ptr<SettingsService> settings_;
    std::unique_ptr<FramePath> frames_;
    std::unique_ptr<ServiceCore> service_;
    std::unique_ptr<StatePropertyMirror> mirror_;
    ListenerChain listeners_;
    std::unique_ptr<GpioLine> gpio_;
    std::unique_ptr<CaptureWorker> capture_;
    std::unique_ptr<StateMachine> sm_;
    std::vector<std::string> steps_;
};

// A GPIO line that is never granted: used when the configuration is faulty (the state machine never asks then).
class RefusedGpio : public GpioLine {
  public:
    bool request() override { return false; }
    std::optional<bool> readPhysicalHigh() override { return std::nullopt; }
    void release() override {}
};

}  // namespace svc
}  // namespace reversecam
