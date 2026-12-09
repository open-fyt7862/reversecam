// In-memory model of /data/vendor/reversecam/events.log (§8): a ring of two 64 KiB halves, one line per event,
// each line starting with the CLOCK_BOOTTIME timestamp in ns. When the active half would overflow it becomes the
// old half and the previous old half is dropped. Thread-safe; append never blocks on storage (the Android service
// writes snapshot() from its own thread).
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace reversecam {

enum class EventKind {
    EDGE,
    STATE,
    STREAM_ON,
    STREAM_OFF,
    FIRST_FRAME,
    STALE_BURST,
    DROP_BURST,
    PRESENT,
    ACC_RELEASE,
    ERROR,
};

const char* toString(EventKind k);

class EventLog {
  public:
    static constexpr size_t kHalfBytes = 64 * 1024;
    static constexpr size_t kMaxLineBytes = 256;

    explicit EventLog(size_t halfBytes = kHalfBytes);

    // Control characters in `detail` become '?'; the line is cut to kMaxLineBytes (newline included).
    void append(int64_t boottimeNs, EventKind kind, std::string_view detail);

    // Old half then active half, oldest line first.
    std::vector<std::string> lines() const;
    std::string snapshot() const;
    size_t bytes() const;

  private:
    const size_t half_;
    mutable std::mutex mu_;
    std::string old_;
    std::string active_;
};

}  // namespace reversecam
