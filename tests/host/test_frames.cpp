// RC-H3 producer validator, the gralloc pool and the send gate (§4.4, K2), including a threaded test of the
// gate invariant for TSan.
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#include "Fakes.h"
#include "TestMain.h"

using namespace reversecam;
using Outcome = FramePath::Outcome;

namespace {

struct PathRig {
    fake::Clock clock;
    fake::Sink sink;
    fake::Copier copier;
    EventLog log;
    SettingsService settings{SettingsStore("/nonexistent", fake::vendorConfig().defaults),
                             fake::vendorConfig().defaults, &log, &clock};
    FramePath path{clock, sink, copier, settings, ms(200)};
    int64_t counter = 0;

    PathRig() {
        sink.path = &path;
        path.setClient(true);
    }
    void stream(int32_t gen) {
        path.openGate(gen);
        path.onStreamOn(gen, clock.boottimeNs(), 720, 576);
        clock.advanceMs(1);
    }
    Outcome frame(int64_t ageMs, std::optional<int64_t> ctr = std::nullopt) {
        DcamFrame f;
        f.captureNs = clock.boottimeNs() - ms(ageMs);
        f.counter = ctr ? *ctr : ++counter;
        const Outcome o = path.onDcamFrame(f);
        sink.flush();
        return o;
    }
};

}  // namespace

TEST(frames_completed_before_stream_on_are_discarded_and_counted) {
    PathRig r;
    r.stream(1);
    CHECK(r.frame(2) == Outcome::STALE);  // completed 2 ms ago, STREAM_ON was 1 ms ago
    CHECK_EQ(r.path.snapshot().framesStale, 1);
    CHECK(r.sink.sent.empty());
    CHECK(r.frame(0) == Outcome::SENT);
}

TEST(frames_non_advancing_counter_is_discarded) {
    PathRig r;
    r.stream(1);
    r.clock.advanceMs(10);
    CHECK(r.frame(1, 7) == Outcome::SENT);
    r.clock.advanceMs(33);
    CHECK(r.frame(1, 7) == Outcome::STALE);  // same counter, later time: a repeated buffer
    CHECK(r.frame(1, 6) == Outcome::STALE);
    CHECK(r.frame(1, 8) == Outcome::SENT);
    CHECK_EQ(r.path.snapshot().framesStale, 2);
}

TEST(frames_without_dcam_counter_need_strictly_increasing_time) {
    PathRig r;
    r.stream(1);
    r.clock.advanceMs(10);
    CHECK(r.frame(1, -1) == Outcome::SENT);
    CHECK(r.frame(1, -1) == Outcome::STALE);  // same completion time
    r.clock.advanceMs(1);
    CHECK(r.frame(1, -1) == Outcome::SENT);
}

TEST(frames_age_201ms_discarded_200ms_sent) {
    PathRig r;
    r.stream(1);
    r.clock.advanceMs(300);
    CHECK(r.frame(201) == Outcome::STALE);
    CHECK(r.frame(200) == Outcome::SENT);
    CHECK_EQ(r.path.snapshot().framesStale, 1);
}

TEST(frames_age_is_checked_at_send_time_after_the_copy) {
    PathRig r;
    r.stream(1);
    r.clock.advanceMs(300);
    r.copier.during = [&] { r.clock.advanceMs(10); };  // a slow copy
    CHECK(r.frame(195) == Outcome::STALE);              // 195 ms at completion, 205 ms at send
    CHECK(r.sink.sent.empty());
    CHECK_EQ(r.path.snapshot().held, size_t(0));  // the slot went back to the pool
}

TEST(frames_future_capture_time_is_rejected) {
    PathRig r;
    r.stream(1);
    r.clock.advanceMs(10);
    CHECK(r.frame(-5) == Outcome::STALE);
}

TEST(frames_of_an_old_generation_are_gated) {
    PathRig r;
    r.stream(1);
    r.clock.advanceMs(10);
    CHECK(r.frame(1) == Outcome::SENT);
    r.path.closeGate();
    CHECK(r.frame(0) == Outcome::GATED);
    r.path.openGate(2);  // control opened gen 2, but DCAM still runs gen 1
    r.clock.advanceMs(1);
    CHECK(r.frame(0) == Outcome::GATED);
    r.path.onStreamOn(2, r.clock.boottimeNs(), 720, 576);
    r.clock.advanceMs(1);
    CHECK(r.frame(0) == Outcome::SENT);
    CHECK_EQ(r.sink.sent.back().streamGen, 2);
    CHECK_EQ(r.sink.sent.size(), size_t(2));
}

TEST(frames_gate_closed_during_copy_is_never_sent) {
    PathRig r;
    r.stream(1);
    r.clock.advanceMs(10);
    r.copier.during = [&] { r.path.closeGate(); };
    CHECK(r.frame(1) == Outcome::GATED);
    CHECK(r.sink.sent.empty());
    CHECK_EQ(r.path.snapshot().held, size_t(0));
}

TEST(frames_pool_full_drops_without_blocking_and_frees_on_done) {
    PathRig r;
    r.sink.autoReturn = false;
    r.stream(1);
    for (int i = 0; i < 4; ++i) {
        r.clock.advanceMs(33);
        CHECK(r.frame(1) == Outcome::SENT);
    }
    r.clock.advanceMs(33);
    CHECK(r.frame(1) == Outcome::DROPPED);
    const FramePath::Snapshot s = r.path.snapshot();
    CHECK_EQ(s.framesDropped, 1);
    CHECK(s.dropRunStartNs != 0);
    CHECK(r.path.doneWithFrame(r.sink.sent[0].id));
    CHECK(!r.path.doneWithFrame(r.sink.sent[0].id));  // already returned
    CHECK(!r.path.doneWithFrame(9999));
    r.clock.advanceMs(33);
    CHECK(r.frame(1) == Outcome::SENT);
    CHECK_EQ(r.path.snapshot().dropRunStartNs, int64_t(0));  // the run ended with a sent frame
}

TEST(frames_client_death_returns_every_buffer) {
    PathRig r;
    r.sink.autoReturn = false;
    r.stream(1);
    for (int i = 0; i < 4; ++i) {
        r.clock.advanceMs(33);
        r.frame(1);
    }
    CHECK_EQ(r.path.snapshot().held, size_t(4));
    r.path.onClientDied();
    CHECK_EQ(r.path.snapshot().held, size_t(0));
    r.clock.advanceMs(33);
    CHECK(r.frame(1) == Outcome::VALID_NO_CLIENT);  // validated (producer liveness), nothing sent
    r.path.setClient(true);
    r.clock.advanceMs(33);
    CHECK(r.frame(1) == Outcome::SENT);
}

TEST(frames_ids_are_unique_while_held) {
    PathRig r;
    r.sink.autoReturn = false;
    r.stream(1);
    for (int i = 0; i < 4; ++i) {
        r.clock.advanceMs(33);
        r.frame(1);
    }
    for (size_t i = 0; i < 4; ++i)
        for (size_t j = i + 1; j < 4; ++j) CHECK(r.sink.sent[i].id != r.sink.sent[j].id);
}

TEST(frames_copy_failure_frees_the_slot) {
    PathRig r;
    r.stream(1);
    r.clock.advanceMs(10);
    r.copier.fail = true;
    CHECK(r.frame(1) == Outcome::COPY_FAILED);
    CHECK_EQ(r.path.snapshot().held, size_t(0));
    CHECK_EQ(r.path.snapshot().validInGate, uint64_t(0));
}

TEST(frames_carry_settings_from_the_next_frame) {
    fake::Clock clock;
    EventLog log;
    char tmpl[] = "/tmp/reversecam-frames-XXXXXX";
    const std::string dir = mkdtemp(tmpl);
    SettingsService svc(SettingsStore(dir, fake::vendorConfig().defaults), fake::vendorConfig().defaults, &log,
                        &clock);
    svc.onDataReady();
    fake::Sink sink;
    fake::Copier copier;
    FramePath path(clock, sink, copier, svc, ms(200));
    sink.path = &path;
    path.setClient(true);
    path.openGate(1);
    path.onStreamOn(1, clock.boottimeNs(), 720, 576);
    clock.advanceMs(10);
    path.onDcamFrame({clock.boottimeNs() - ms(1), 1, 0});
    CHECK_EQ(sink.sent.back().transform, 0);
    CHECK(!sink.sent.back().fill);
    CHECK(svc.set(Settings{true, 90, "none", "fill"}) == SetResult::OK);
    clock.advanceMs(33);
    path.onDcamFrame({clock.boottimeNs() - ms(1), 2, 0});
    CHECK_EQ(sink.sent.back().transform, transform::ROT_90 | transform::FLIP_H);
    CHECK(sink.sent.back().fill);
    std::remove((dir + "/settings.json").c_str());
    rmdir(dir.c_str());
}

// The gate invariant under real threads: once closeGate() has returned, no frame is sent until openGate().
TEST(thread_gate_invariant_and_pool_under_concurrency) {
    struct CheckingSink : FrameSink {
        std::atomic<bool> gateOpen{false};
        std::atomic<int> violations{0};
        std::atomic<int> sent{0};
        std::mutex mu;
        std::vector<int32_t> pending;
        void send(const FrameOut& f) override {
            if (!gateOpen.load()) ++violations;
            ++sent;
            std::lock_guard<std::mutex> lock(mu);
            pending.push_back(f.id);
        }
        std::vector<int32_t> take() {
            std::lock_guard<std::mutex> lock(mu);
            std::vector<int32_t> out;
            out.swap(pending);
            return out;
        }
    };
    fake::Clock clock;
    EventLog log;
    SettingsService svc(SettingsStore("/nonexistent", fake::vendorConfig().defaults), fake::vendorConfig().defaults,
                        &log, &clock);
    CheckingSink sink;
    fake::Copier copier;
    FramePath path(clock, sink, copier, svc, ms(200));
    path.setClient(true);
    std::atomic<int> wakes{0};
    path.setWaker([&] { ++wakes; });

    std::atomic<bool> stop{false};
    std::atomic<int32_t> streamGen{0};
    std::thread capture([&] {
        int64_t ctr = 0;
        int32_t onGen = 0;
        while (!stop.load()) {
            const int32_t g = streamGen.load();
            if (g != onGen) {
                path.onStreamOn(g, clock.boottimeNs() - 1, 720, 576);
                onGen = g;
            }
            clock.boot += 1000;  // 1 µs per iteration keeps frames fresh and times increasing
            path.noteProgress();
            path.onDcamFrame({clock.boottimeNs(), ++ctr, 0});
        }
    });
    std::thread binder([&] {
        while (!stop.load()) {
            for (const int32_t id : sink.take()) path.doneWithFrame(id);
            std::this_thread::yield();
        }
    });
    for (int32_t g = 1; g <= 300; ++g) {
        sink.gateOpen = true;
        path.openGate(g);
        streamGen = g;
        std::this_thread::yield();
        (void)path.snapshot();
        path.closeGate();
        sink.gateOpen = false;
        std::this_thread::yield();
    }
    stop = true;
    capture.join();
    binder.join();
    CHECK_EQ(sink.violations.load(), 0);
    CHECK(path.snapshot().held <= size_t(4));
}
