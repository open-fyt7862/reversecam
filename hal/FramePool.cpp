#include "FramePool.h"

#include <limits>

namespace reversecam {

FramePool::FramePool(size_t slots, int32_t firstId) : slots_(slots == 0 ? 1 : slots), nextId_(firstId > 0 ? firstId : 1) {}

bool FramePool::isHeldId(int32_t id) const {
    for (const Slot& s : slots_)
        if (s.state == S::HELD && s.id == id) return true;
    return false;
}

std::optional<int32_t> FramePool::reserve() {
    for (size_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i].state == S::FREE) {
            slots_[i].state = S::COPYING;
            return static_cast<int32_t>(i);
        }
    }
    return std::nullopt;
}

void FramePool::cancel(int32_t slot) {
    if (slot < 0 || static_cast<size_t>(slot) >= slots_.size()) return;
    if (slots_[static_cast<size_t>(slot)].state == S::COPYING) slots_[static_cast<size_t>(slot)].state = S::FREE;
}

int32_t FramePool::commit(int32_t slot) {
    Slot& s = slots_.at(static_cast<size_t>(slot));
    auto advance = [](int32_t id) { return id == std::numeric_limits<int32_t>::max() ? 1 : id + 1; };
    // After a wrap, skip an id a client still holds (at most slots_.size() - 1 of them).
    while (isHeldId(nextId_)) nextId_ = advance(nextId_);
    s.state = S::HELD;
    s.id = nextId_;
    nextId_ = advance(nextId_);
    return s.id;
}

bool FramePool::release(int32_t frameId) {
    for (Slot& s : slots_) {
        if (s.state == S::HELD && s.id == frameId) {
            s.state = S::FREE;
            s.id = 0;
            return true;
        }
    }
    return false;
}

void FramePool::releaseAll() {
    for (Slot& s : slots_) {
        if (s.state == S::HELD) {
            s.state = S::FREE;
            s.id = 0;
        }
    }
}

size_t FramePool::held() const {
    size_t n = 0;
    for (const Slot& s : slots_) n += s.state == S::HELD ? 1 : 0;
    return n;
}

}  // namespace reversecam
