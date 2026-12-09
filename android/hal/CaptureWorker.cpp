#include "CaptureWorker.h"

#include <chrono>
#include <optional>

#include "IoctlAllowlist.h"

#if defined(REVERSECAM_GATES_RV_IOC1_C2_PASSED)
// The gates passing is not enough: the DCAM backend must be written from the RC-S1 trace, the allowlist filled
// in IoctlAllowlist.h, and the policy allowxperm made equal to it. Until that code exists this flag must not be set.
#error "REVERSECAM_GATES_RV_IOC1_C2_PASSED set, but no DcamCapture exists: write it from the RC-S1 trace first"
#endif

namespace reversecam {
namespace svc {

CaptureWorker::CaptureWorker(const Clock& clock, CaptureBackend& backend, FramePath& frames, ResultSink results)
    : clock_(clock), backend_(backend), frames_(frames), results_(std::move(results)) {}

CaptureWorker::~CaptureWorker() { stop(); }

void CaptureWorker::submit(const CaptureCommand& cmd) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        q_.push_back(cmd);
    }
    cv_.notify_one();
}

void CaptureWorker::start(std::function<void()> onThreadStart) {
    thread_ = std::thread([this, onThreadStart] {
        if (onThreadStart) onThreadStart();
        for (;;) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (stop_) return;
            }
            step();
        }
    });
}

void CaptureWorker::stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool CaptureWorker::streaming() const { return streamingPub_.load(); }

size_t CaptureWorker::queued() const {
    std::lock_guard<std::mutex> lock(mu_);
    return q_.size();
}

void CaptureWorker::run(const CaptureCommand& c) {
    CaptureResult r;
    r.streamGen = c.streamGen;
    switch (c.type) {
        case CaptureCommand::Type::OPEN:
            r.type = CaptureResult::Type::OPENED;
            r.ok = backend_.open();
            break;
        case CaptureCommand::Type::CLOSE:
            r.type = CaptureResult::Type::CLOSED;
            if (streaming_) backend_.streamOff();
            streaming_ = false;
            frames_.onStreamOff();
            backend_.close();
            break;
        case CaptureCommand::Type::STREAM_ON: {
            r.type = CaptureResult::Type::STREAM_ON;
            int64_t onNs = 0;
            r.ok = backend_.streamOn(c.geometry, c.streamGen, &onNs);
            if (r.ok) {
                frames_.onStreamOn(c.streamGen, onNs, c.geometry.width, c.geometry.height);
                streaming_ = true;
                gen_ = c.streamGen;
                r.timeNs = onNs;
            } else {
                streaming_ = false;
                frames_.onStreamOff();
            }
            break;
        }
        case CaptureCommand::Type::STREAM_OFF:
            r.type = CaptureResult::Type::STREAM_OFF;
            r.ok = backend_.streamOff();
            streaming_ = false;
            frames_.onStreamOff();
            break;
    }
    if (r.timeNs == 0) r.timeNs = clock_.boottimeNs();
    streamingPub_.store(streaming_);
    frames_.noteProgress();  // after every ioctl return (§4.4)
    results_(r);
}

bool CaptureWorker::step(int64_t idleWaitNs) {
    std::optional<CaptureCommand> cmd;
    {
        std::unique_lock<std::mutex> lock(mu_);
        if (q_.empty() && !streaming_ && !stop_ && idleWaitNs > 0)
            cv_.wait_for(lock, std::chrono::nanoseconds(idleWaitNs), [this] { return !q_.empty() || stop_; });
        if (!q_.empty()) {
            cmd = q_.front();
            q_.pop_front();
        }
    }
    if (cmd) {
        run(*cmd);
        return true;
    }
    if (!streaming_) return false;

    DcamFrame f;
    const CaptureBackend::Wait w = backend_.waitFrame(kFrameWaitNs, &f);
    frames_.noteProgress();
    switch (w) {
        case CaptureBackend::Wait::FRAME:
            frames_.onDcamFrame(f);  // validation, pool, copy, final gate and age check, send
            backend_.requeue(f.dcamSlot);
            return true;
        case CaptureBackend::Wait::TIMEOUT: return false;
        case CaptureBackend::Wait::ERROR: {
            // Unsolicited: the state machine decides (stream off and restart, or RECOVER after 3).
            streaming_ = false;
            streamingPub_.store(false);
            frames_.onStreamOff();
            CaptureResult r;
            r.type = CaptureResult::Type::STREAM_ERROR;
            r.ok = false;
            r.streamGen = gen_;
            r.timeNs = clock_.boottimeNs();
            results_(r);
            return true;
        }
    }
    return false;
}

}  // namespace svc
}  // namespace reversecam
