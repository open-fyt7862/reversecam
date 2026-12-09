#include "EventLog.h"

#include <cinttypes>
#include <cstdio>

namespace reversecam {

const char* toString(EventKind k) {
    switch (k) {
        case EventKind::EDGE: return "edge";
        case EventKind::STATE: return "state";
        case EventKind::STREAM_ON: return "stream_on";
        case EventKind::STREAM_OFF: return "stream_off";
        case EventKind::FIRST_FRAME: return "first_frame";
        case EventKind::STALE_BURST: return "stale_burst";
        case EventKind::DROP_BURST: return "drop_burst";
        case EventKind::PRESENT: return "present";
        case EventKind::ACC_RELEASE: return "acc_release";
        case EventKind::ERROR: return "error";
    }
    return "?";
}

EventLog::EventLog(size_t halfBytes) : half_(halfBytes < kMaxLineBytes ? kMaxLineBytes : halfBytes) {}

void EventLog::append(int64_t boottimeNs, EventKind kind, std::string_view detail) {
    char head[48];
    std::snprintf(head, sizeof head, "%" PRId64 " %s", boottimeNs, toString(kind));
    std::string line = head;
    if (!detail.empty()) {
        line += ' ';
        for (const char c : detail) line.push_back(static_cast<unsigned char>(c) < 0x20 || c == 0x7f ? '?' : c);
    }
    if (line.size() > kMaxLineBytes - 1) line.resize(kMaxLineBytes - 1);
    line += '\n';

    std::lock_guard<std::mutex> lock(mu_);
    if (active_.size() + line.size() > half_) {
        old_ = std::move(active_);
        active_.clear();
    }
    active_ += line;
}

std::vector<std::string> EventLog::lines() const {
    const std::string all = snapshot();
    std::vector<std::string> out;
    size_t start = 0;
    while (start < all.size()) {
        const size_t nl = all.find('\n', start);
        out.push_back(all.substr(start, nl - start));
        start = nl + 1;
    }
    return out;
}

std::string EventLog::snapshot() const {
    std::lock_guard<std::mutex> lock(mu_);
    return old_ + active_;
}

size_t EventLog::bytes() const {
    std::lock_guard<std::mutex> lock(mu_);
    return old_.size() + active_.size();
}

}  // namespace reversecam
