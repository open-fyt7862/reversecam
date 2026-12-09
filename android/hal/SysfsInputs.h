// Read-only file inputs of the HAL: the DT /reverse-input node (§4.3, K3) and the TP2850 sysfs status (§4.1, K4).
// Plain POSIX, so the host tests run them against temporary directories. Both only ever open fixed names under a
// fixed directory: no caller-supplied path component reaches open(2).
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "Config.h"
#include "Interfaces.h"

namespace reversecam {
namespace svc {

// Reads at most `max` bytes (binary-safe, NULs kept). O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK; refuses
// anything that is not a regular file, and a file longer than `max` (a DT property or sysfs value never is).
std::optional<std::string> readSmallFile(const std::string& path, size_t max);

// DT node. The kernel exposes it at /proc/device-tree/reverse-input, a symlink to this path; the HAL reads the
// target directly because that is what `sysfs_reverse_dt` labels (init-selinux §4.3).
class DtSysfsReader : public DtReader {
  public:
    static constexpr const char* kDefaultDir = "/sys/firmware/devicetree/base/reverse-input";
    static constexpr size_t kMaxPropertyBytes = 64;

    explicit DtSysfsReader(std::string dir = kDefaultDir) : dir_(std::move(dir)) {}
    bool nodeExists() override;
    // Only "line-name", "polarity" and "source"; any other name is refused without touching the filesystem.
    std::optional<std::string> readProperty(std::string_view name) override;

  private:
    std::string dir_;
};

// /sys/class/video_decoder/tp2850/{signal,standard,size,lanes,mbps}.
class SysfsTp2850 : public Tp2850Source {
  public:
    static constexpr const char* kDefaultDir = "/sys/class/video_decoder/tp2850";
    static constexpr size_t kMaxValueBytes = 32;

    explicit SysfsTp2850(std::string dir = kDefaultDir) : dir_(std::move(dir)) {}
    std::optional<Tp2850Status> readStatus() override;
    std::optional<CsiLink> readLink() override;

    // `signal` supports poll(POLLPRI). Returns an fd (read once so the next change wakes it) or -1.
    int openSignalWatch() const;
    // After POLLPRI: rewind and read again to re-arm. false if the read failed (node gone).
    static bool rearmSignalWatch(int fd);

  private:
    std::optional<std::string> attr(const char* name) const;
    std::string dir_;
};

// The TP2850 `signal` POLLPRI fd, reopened when it is missing (review finding: a watch that failed at start was
// never retried). The control loop calls ensureOpen() at start and on every periodic re-read, and registers the
// fd with an FdWatch keyed on generation(). close() drops it after an error so the next ensureOpen() reopens it.
class Tp2850SignalWatch {
  public:
    explicit Tp2850SignalWatch(const SysfsTp2850& tp) : tp_(tp) {}
    ~Tp2850SignalWatch() { close(); }
    Tp2850SignalWatch(const Tp2850SignalWatch&) = delete;
    Tp2850SignalWatch& operator=(const Tp2850SignalWatch&) = delete;

    bool ensureOpen();  // true if a new fd was opened now
    // One epoll event on fd(). sysfs_notify reports POLLERR|POLLPRI on every change, so an error bit alone is not a
    // failure; the re-arm read decides. If it fails (node removed, driver unbound) the fd is closed: the caller's
    // FdWatch then unregisters it and the 1 s ensureOpen() reopens it, so a dead node cannot busy-loop the
    // level-triggered loop. Returns true if the status should be re-read (always, so a lost node is noticed).
    bool onEvent(bool errorBit);
    bool rearm();  // after POLLPRI; false if the read failed
    void close();
    uint64_t closedOnError() const { return closedOnError_; }
    int fd() const { return fd_; }
    uint64_t generation() const { return gen_; }

  private:
    const SysfsTp2850& tp_;
    int fd_ = -1;
    uint64_t gen_ = 0;
    uint64_t closedOnError_ = 0;
};

}  // namespace svc
}  // namespace reversecam
