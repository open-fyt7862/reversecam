// The 4 gralloc buffers of §4.4 as slots: FREE → COPYING (capture thread filling it) → HELD (sent to reverseview
// until doneWithFrame). Not thread-safe; FramePath owns one under its mutex.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace reversecam {

class FramePool {
  public:
    // `firstId` only exists so the host tests can reach the wrap at INT32_MAX.
    explicit FramePool(size_t slots = 4, int32_t firstId = 1);

    std::optional<int32_t> reserve();     // a FREE slot → COPYING, or nullopt if none is free
    void cancel(int32_t slot);            // COPYING → FREE
    int32_t commit(int32_t slot);         // COPYING → HELD; returns the frame id (> 0, never one that is held)
    bool release(int32_t frameId);        // HELD → FREE; false for an unknown id
    void releaseAll();                    // client death: every HELD slot → FREE
    size_t held() const;
    size_t size() const { return slots_.size(); }
    void setNextIdForTest(int32_t id) { nextId_ = id > 0 ? id : 1; }  // host tests only: reach the wrap

  private:
    enum class S { FREE, COPYING, HELD };
    struct Slot {
        S state = S::FREE;
        int32_t id = 0;
    };
    bool isHeldId(int32_t id) const;
    std::vector<Slot> slots_;
    int32_t nextId_ = 1;
};

}  // namespace reversecam
