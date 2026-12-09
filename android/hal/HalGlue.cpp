#include "HalGlue.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstring>

namespace reversecam {
namespace svc {

AccInput accFromFytMcu(int32_t acc) {
    if (acc == 1) return AccInput::ON;
    if (acc == 0) return AccInput::OFF;
    return AccInput::UNAVAILABLE;
}

void StatePropertyMirror::onState(ReverseState state, StateReason, int64_t) {
    if (have_ && state == last_) return;
    if (props_.set(kProperty, toString(state))) {
        have_ = true;
        last_ = state;
    }
}

bool writeEventsLog(const std::string& dir, const std::string& content, std::string* error) {
    const std::string path = dir + "/events.log";
    const std::string tmp = path + ".tmp";
    const auto fail = [&](const char* step) {
        if (error) *error = std::string(step) + ": " + std::strerror(errno);
        return false;
    };
    ::unlink(tmp.c_str());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0640);
    if (fd < 0) return fail("open tmp");
    size_t off = 0;
    while (off < content.size()) {
        const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return fail("write");
        }
        off += static_cast<size_t>(n);
    }
    if (::fsync(fd) != 0) {
        ::close(fd);
        return fail("fsync");
    }
    if (::close(fd) != 0) return fail("close");
    if (::rename(tmp.c_str(), path.c_str()) != 0) return fail("rename");
    return true;
}

}  // namespace svc
}  // namespace reversecam
