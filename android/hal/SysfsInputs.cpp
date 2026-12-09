#include "SysfsInputs.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace reversecam {
namespace svc {

std::optional<std::string> readSmallFile(const std::string& path, size_t max) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return std::nullopt;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return std::nullopt;
    }
    std::string out;
    char buf[128];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return std::nullopt;
        }
        if (n == 0) break;
        out.append(buf, static_cast<size_t>(n));
        if (out.size() > max) {
            ::close(fd);
            return std::nullopt;
        }
    }
    ::close(fd);
    return out;
}

bool DtSysfsReader::nodeExists() {
    struct stat st {};
    return ::stat(dir_.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::optional<std::string> DtSysfsReader::readProperty(std::string_view name) {
    if (name != "line-name" && name != "polarity" && name != "source") return std::nullopt;
    return readSmallFile(dir_ + "/" + std::string(name), kMaxPropertyBytes);
}

std::optional<std::string> SysfsTp2850::attr(const char* name) const {
    return readSmallFile(dir_ + "/" + name, kMaxValueBytes);
}

std::optional<Tp2850Status> SysfsTp2850::readStatus() {
    const auto signal = attr("signal");
    const auto standard = attr("standard");
    const auto size = attr("size");
    if (!signal || !standard || !size) return std::nullopt;
    return parseTp2850Status(*signal, *standard, *size);
}

std::optional<CsiLink> SysfsTp2850::readLink() {
    const auto lanes = attr("lanes");
    const auto mbps = attr("mbps");
    if (!lanes || !mbps) return std::nullopt;
    return parseCsiLink(*lanes, *mbps);
}

int SysfsTp2850::openSignalWatch() const {
    const int fd = ::open((dir_ + "/signal").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd >= 0) rearmSignalWatch(fd);
    return fd;
}

bool SysfsTp2850::rearmSignalWatch(int fd) {
    char buf[kMaxValueBytes];
    if (::lseek(fd, 0, SEEK_SET) < 0) return false;
    return ::read(fd, buf, sizeof(buf)) >= 0;
}

bool Tp2850SignalWatch::ensureOpen() {
    if (fd_ >= 0) return false;
    fd_ = tp_.openSignalWatch();
    if (fd_ < 0) return false;
    ++gen_;
    return true;
}

bool Tp2850SignalWatch::rearm() { return fd_ >= 0 && SysfsTp2850::rearmSignalWatch(fd_); }

bool Tp2850SignalWatch::onEvent(bool errorBit) {
    if (fd_ < 0) return true;
    if (!rearm() && errorBit) {
        ++closedOnError_;
        close();
    }
    return true;
}

void Tp2850SignalWatch::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

}  // namespace svc
}  // namespace reversecam
