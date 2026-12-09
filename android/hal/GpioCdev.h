// The reverse line over gpio-cdev (reverse-service §4.1, K3, RC-H5).
//
// GpioCdevOps is the complete set of kernel operations the HAL may perform on gpio-cdev, one method per allowed
// UAPI call. There is no generic ioctl: on the chip fd only GPIO_GET_CHIPINFO_IOCTL (0xb401),
// GPIO_V2_GET_LINEINFO_IOCTL (0xb405) and GPIO_V2_GET_LINE_IOCTL (0xb407) exist, matching the policy allowxperm;
// value reads and edge reads go to the line fd that GET_LINE returns. The Linux implementation is
// android/GpioCdevLinuxOps.cpp; host tests use a fake.
//
// GpioCdevLine never takes a line number from anywhere. The chip is found by the vendor-config label (exactly one
// chip may carry it), the line by the DT name (exactly one line of that chip may carry it), numeric names are
// refused (planGpioRequest), and the request must pass checkLineRequest (one line, INPUT | EDGE_RISING |
// EDGE_FALLING, the configured debounce) before it reaches the kernel. Polarity is never sent to the kernel
// (no ACTIVE_LOW flag): the line reports the physical level and the state machine applies the DT polarity.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "GpioRequest.h"
#include "Interfaces.h"

namespace reversecam {
namespace svc {

struct RawEdge {
    bool rising = false;
};

class GpioCdevOps {
  public:
    virtual ~GpioCdevOps() = default;
    virtual std::vector<std::string> chipPaths() = 0;          // /dev/gpiochipN, sorted
    virtual int openChip(const std::string& path) = 0;         // O_RDONLY | O_CLOEXEC, -1 on error
    virtual std::optional<std::string> chipLabel(int chipFd, uint32_t* lines) = 0;        // 0xb401
    virtual std::optional<std::string> lineName(int chipFd, uint32_t offset) = 0;         // 0xb405
    virtual int requestLine(int chipFd, const GpioLineRequest& req) = 0;                  // 0xb407 → line fd
    virtual std::optional<bool> readValue(int lineFd) = 0;     // GPIO_V2_LINE_GET_VALUES_IOCTL on the line fd
    // Non-blocking read of pending gpio_v2_line_event records. -1 on error (line lost), else the count appended.
    virtual int readEdges(int lineFd, std::vector<RawEdge>* out) = 0;
    virtual void closeFd(int fd) = 0;
};

class GpioCdevLine : public GpioLine {
  public:
    static constexpr uint32_t kMaxLinesPerChip = 512;

    struct Edge {
        bool physicalHigh;
        int64_t boottimeNs;
    };

    GpioCdevLine(GpioCdevOps& ops, const Clock& clock, std::string chipLabel, std::string lineName,
                 uint32_t debounceUs);
    ~GpioCdevLine() override;

    bool request() override;
    std::optional<bool> readPhysicalHigh() override;
    void release() override;

    int pollFd() const { return lineFd_; }
    // Incremented by every successful request(). The kernel usually hands the new line fd the number the old one
    // had, so watchers must re-register on a generation change, never by comparing fd numbers (FdWatch).
    uint64_t generation() const { return generation_; }
    // Control thread, on EPOLLIN: every pending edge, stamped with CLOCK_BOOTTIME at read (gpio-cdev stamps
    // CLOCK_MONOTONIC, which stops in suspend). false if the line fd failed (→ StateMachine::onLineError).
    bool drainEdges(std::vector<Edge>* out);

    const std::string& lastError() const { return error_; }
    const std::string& foundChip() const { return foundChip_; }  // SE-3 log check: path of the chip used
    uint32_t foundOffset() const { return foundOffset_; }

  private:
    GpioCdevOps& ops_;
    const Clock& clock_;
    std::string chipLabel_;
    std::string lineName_;
    uint32_t debounceUs_;
    int lineFd_ = -1;
    std::string error_;
    std::string foundChip_;
    uint32_t foundOffset_ = 0;
    uint64_t generation_ = 0;
};

}  // namespace svc
}  // namespace reversecam
