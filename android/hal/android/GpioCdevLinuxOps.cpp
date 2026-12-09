// Linux/Android build only. The three chip ioctls here are the whole policy allowxperm set on
// reverse_gpio_device (init-selinux §4.4); the static_asserts tie the UAPI numbers to it.
#include "GpioCdevLinuxOps.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>

namespace reversecam {
namespace svc {

static_assert((GPIO_GET_CHIPINFO_IOCTL & 0xffff) == 0xb401, "policy allowxperm 0xb401");
static_assert((GPIO_V2_GET_LINEINFO_IOCTL & 0xffff) == 0xb405, "policy allowxperm 0xb405");
static_assert((GPIO_V2_GET_LINE_IOCTL & 0xffff) == 0xb407, "policy allowxperm 0xb407");
static_assert(GPIO_V2_LINE_FLAG_INPUT == gpioflag::INPUT);
static_assert(GPIO_V2_LINE_FLAG_EDGE_RISING == gpioflag::EDGE_RISING);
static_assert(GPIO_V2_LINE_FLAG_EDGE_FALLING == gpioflag::EDGE_FALLING);
static_assert(GPIO_V2_LINE_FLAG_ACTIVE_LOW == gpioflag::ACTIVE_LOW);
static_assert(GPIO_V2_LINE_FLAG_OUTPUT == gpioflag::OUTPUT);
static_assert(GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME == gpioflag::EVENT_CLOCK_REALTIME);

namespace {

bool chipName(const char* n) {
    if (std::strncmp(n, "gpiochip", 8) != 0 || n[8] == '\0') return false;
    for (const char* p = n + 8; *p; ++p)
        if (*p < '0' || *p > '9') return false;
    return true;
}

std::string fixed(const char* s, size_t n) { return std::string(s, ::strnlen(s, n)); }

}  // namespace

std::vector<std::string> GpioCdevLinuxOps::chipPaths() {
    std::vector<std::string> out;
    DIR* d = ::opendir("/dev");
    if (!d) return out;
    while (const dirent* e = ::readdir(d))
        if (chipName(e->d_name)) out.push_back(std::string("/dev/") + e->d_name);
    ::closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

int GpioCdevLinuxOps::openChip(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode)) {
        ::close(fd);
        return -1;
    }
    return fd;
}

std::optional<std::string> GpioCdevLinuxOps::chipLabel(int chipFd, uint32_t* lines) {
    gpiochip_info info{};
    if (::ioctl(chipFd, GPIO_GET_CHIPINFO_IOCTL, &info) != 0) return std::nullopt;
    *lines = info.lines;
    return fixed(info.label, sizeof(info.label));
}

std::optional<std::string> GpioCdevLinuxOps::lineName(int chipFd, uint32_t offset) {
    gpio_v2_line_info li{};
    li.offset = offset;
    if (::ioctl(chipFd, GPIO_V2_GET_LINEINFO_IOCTL, &li) != 0) return std::nullopt;
    return fixed(li.name, sizeof(li.name));
}

int GpioCdevLinuxOps::requestLine(int chipFd, const GpioLineRequest& req) {
    // Defence in depth: GpioCdevLine already ran checkLineRequest; nothing else may ever reach the kernel.
    if (req.offsets.size() != 1 || req.flags != gpioflag::kReverseLineFlags || req.debounceUs == 0) return -1;
    gpio_v2_line_request r{};
    r.offsets[0] = req.offsets[0];
    r.num_lines = 1;
    std::strncpy(r.consumer, req.consumer.c_str(), sizeof(r.consumer) - 1);
    r.config.flags = req.flags;
    r.config.num_attrs = 1;
    r.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_DEBOUNCE;
    r.config.attrs[0].attr.debounce_period_us = req.debounceUs;
    r.config.attrs[0].mask = 1;  // bit 0 = the one requested line
    if (::ioctl(chipFd, GPIO_V2_GET_LINE_IOCTL, &r) != 0 || r.fd < 0) return -1;
    const int fl = ::fcntl(r.fd, F_GETFL);
    if (fl < 0 || ::fcntl(r.fd, F_SETFL, fl | O_NONBLOCK) != 0) {
        ::close(r.fd);
        return -1;
    }
    return r.fd;
}

std::optional<bool> GpioCdevLinuxOps::readValue(int lineFd) {
    gpio_v2_line_values v{};
    v.mask = 1;
    if (::ioctl(lineFd, GPIO_V2_LINE_GET_VALUES_IOCTL, &v) != 0) return std::nullopt;
    return (v.bits & 1) != 0;  // physical level: no ACTIVE_LOW flag was requested
}

int GpioCdevLinuxOps::readEdges(int lineFd, std::vector<RawEdge>* out) {
    int count = 0;
    for (;;) {
        gpio_v2_line_event ev[16];
        const ssize_t n = ::read(lineFd, ev, sizeof(ev));
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return count;
            return -1;
        }
        if (n == 0 || n % static_cast<ssize_t>(sizeof(gpio_v2_line_event)) != 0) return -1;
        const size_t k = static_cast<size_t>(n) / sizeof(gpio_v2_line_event);
        for (size_t i = 0; i < k; ++i) {
            out->push_back({ev[i].id == GPIO_V2_LINE_EVENT_RISING_EDGE});
            ++count;
        }
        if (k < 16) return count;
    }
}

void GpioCdevLinuxOps::closeFd(int fd) {
    if (fd >= 0) ::close(fd);
}

}  // namespace svc
}  // namespace reversecam
