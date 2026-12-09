#include "FramePath.h"

#include "Interfaces.h"

namespace reversecam {

FramePath::FramePath(const Clock& clock, FrameSink& sink, FrameCopier& copier, const SettingsService& settings,
                     int64_t maxFrameAgeNs, size_t poolSize, int32_t firstFrameId)
    : clock_(clock),
      sink_(sink),
      copier_(copier),
      settings_(settings),
      validator_(maxFrameAgeNs),
      pool_(poolSize, firstFrameId) {}

void FramePath::openGate(int32_t gen) {
    std::lock_guard<std::mutex> lock(mu_);
    gateGen_ = gen;
    snap_.validInGate = 0;
    snap_.firstValidNs = 0;
    snap_.lastValidNs = 0;
    snap_.dropRunStartNs = 0;
}

void FramePath::closeGate() {
    std::lock_guard<std::mutex> lock(mu_);
    gateGen_ = 0;
    snap_.dropRunStartNs = 0;
}

FramePath::Snapshot FramePath::snapshot() const {
    std::lock_guard<std::mutex> lock(mu_);
    Snapshot s = snap_;
    s.gateGen = gateGen_;
    s.held = pool_.held();
    return s;
}

void FramePath::onStreamOn(int32_t gen, int64_t streamOnNs, uint32_t width, uint32_t height) {
    std::lock_guard<std::mutex> lock(mu_);
    validator_.onStreamOn(gen, streamOnNs);
    width_ = width;
    height_ = height;
}

void FramePath::onStreamOff() {
    std::lock_guard<std::mutex> lock(mu_);
    validator_.onStreamOff();
}

void FramePath::noteProgress() {
    std::lock_guard<std::mutex> lock(mu_);
    ++snap_.progress;
}

FramePath::Outcome FramePath::onDcamFrame(const DcamFrame& f) {
    const Settings settings = settings_.current();  // before mu_: lock order is never FramePath → Settings
    int32_t slot = 0;
    int32_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (validator_.checkCompletion(f) != FrameValidator::Verdict::VALID) {
            ++snap_.framesStale;
            return Outcome::STALE;
        }
        gen = validator_.gen();
        if (gen != gateGen_) return Outcome::GATED;
        const std::optional<int32_t> s = pool_.reserve();
        if (!s) {
            ++snap_.framesDropped;
            if (snap_.dropRunStartNs == 0) {
                snap_.dropRunStartNs = clock_.boottimeNs();
                if (waker_) waker_();
            }
            return Outcome::DROPPED;  // never blocks capture (§4.4)
        }
        slot = *s;
    }

    const bool copied = copier_.copy(f.dcamSlot, slot, settings);

    std::lock_guard<std::mutex> lock(mu_);
    if (!copied) {
        pool_.cancel(slot);
        return Outcome::COPY_FAILED;
    }
    const int64_t now = clock_.boottimeNs();
    if (gen != gateGen_ || gen != validator_.gen()) {
        pool_.cancel(slot);
        return Outcome::GATED;
    }
    if (!validator_.freshAt(f.captureNs, now)) {
        pool_.cancel(slot);
        ++snap_.framesStale;
        return Outcome::STALE;
    }
    snap_.dropRunStartNs = 0;
    snap_.lastValidNs = now;
    if (snap_.firstValidNs == 0) snap_.firstValidNs = now;
    ++snap_.validInGate;
    if (waker_) waker_();
    if (!client_) {
        pool_.cancel(slot);
        return Outcome::VALID_NO_CLIENT;
    }
    FrameOut out;
    out.id = pool_.commit(slot);
    out.streamGen = gen;
    out.captureNs = f.captureNs;
    out.frameCounter = f.counter;
    out.slot = slot;
    out.width = static_cast<int32_t>(width_);
    out.height = static_cast<int32_t>(height_);
    out.transform = transformFor(settings);
    out.fill = settings.fit == "fill";
    sink_.send(out);
    return Outcome::SENT;
}

void FramePath::setWaker(std::function<void()> waker) {
    std::lock_guard<std::mutex> lock(mu_);
    waker_ = std::move(waker);
}

void FramePath::setClient(bool connected) {
    std::lock_guard<std::mutex> lock(mu_);
    client_ = connected;
    if (!connected) pool_.releaseAll();
}

bool FramePath::doneWithFrame(int32_t frameId) {
    std::lock_guard<std::mutex> lock(mu_);
    return pool_.release(frameId);
}

void FramePath::onClientDied() { setClient(false); }

}  // namespace reversecam
