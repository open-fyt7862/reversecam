#include "Settings.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "EventLog.h"
#include "FlatJson.h"
#include "Interfaces.h"

namespace reversecam {

bool isValid(const Settings& s) {
    const bool rot = s.rotation == 0 || s.rotation == 90 || s.rotation == 180 || s.rotation == 270;
    const bool di = s.deinterlace == "none" || s.deinterlace == "bob" || s.deinterlace == "weave";
    const bool fit = s.fit == "fit" || s.fit == "fill";
    return rot && di && fit;
}

int32_t transformFor(const Settings& s) {
    int32_t t = 0;
    switch (s.rotation) {
        case 90: t = transform::ROT_90; break;
        case 180: t = transform::ROT_180; break;
        case 270: t = transform::ROT_270; break;
        default: t = 0; break;
    }
    return s.mirror ? (t ^ transform::FLIP_H) : t;
}

std::optional<Settings> parseSettingsJson(const std::string& text) {
    const std::optional<FlatJson> j = parseFlatJson(text);
    if (!j || j->size() != 4) return std::nullopt;
    const auto m = j->find("mirror");
    const auto r = j->find("rotation");
    const auto d = j->find("deinterlace");
    const auto f = j->find("fit");
    if (m == j->end() || r == j->end() || d == j->end() || f == j->end()) return std::nullopt;
    if (m->second.kind != JsonValue::Kind::BOOL || r->second.kind != JsonValue::Kind::INT ||
        d->second.kind != JsonValue::Kind::STRING || f->second.kind != JsonValue::Kind::STRING)
        return std::nullopt;
    if (r->second.i < 0 || r->second.i > 270) return std::nullopt;
    Settings s;
    s.mirror = m->second.b;
    s.rotation = static_cast<int32_t>(r->second.i);
    s.deinterlace = d->second.str;
    s.fit = f->second.str;
    if (!isValid(s)) return std::nullopt;
    return s;
}

std::string toJson(const Settings& s) {
    return std::string("{\"mirror\": ") + (s.mirror ? "true" : "false") +
           ", \"rotation\": " + std::to_string(s.rotation) + ", \"deinterlace\": " + jsonQuote(s.deinterlace) +
           ", \"fit\": " + jsonQuote(s.fit) + "}\n";
}

SettingsStore::SettingsStore(std::string dir, Settings vendorDefaults)
    : dir_(std::move(dir)), defaults_(std::move(vendorDefaults)) {}

std::string SettingsStore::path() const { return dir_ + "/settings.json"; }
std::string SettingsStore::tmpPath() const { return dir_ + "/settings.json.tmp"; }

LoadResult SettingsStore::load() const {
    LoadResult r;
    r.settings = defaults_;
    // O_NONBLOCK: a FIFO or device at this path must not block start-up in open() or read().
    const int fd = ::open(path().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        if (errno != ENOENT) r.problem = std::string("open: ") + std::strerror(errno);
        return r;
    }
    struct stat st;
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        r.problem = "settings.json is not a regular file";
        ::close(fd);
        return r;
    }
    std::string text;
    char buf[1024];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            r.problem = std::string("read: ") + std::strerror(errno);
            ::close(fd);
            return r;
        }
        if (n == 0) break;
        text.append(buf, static_cast<size_t>(n));
        if (text.size() > kMaxJsonBytes) break;
    }
    ::close(fd);
    const std::optional<Settings> s = parseSettingsJson(text);
    if (!s) {
        r.problem = "invalid settings.json";
        return r;
    }
    r.settings = *s;
    r.fromFile = true;
    return r;
}

SaveResult SettingsStore::save(const Settings& s, const StepHook& hook) const {
    auto fail = [](const char* step) {
        SaveResult r;
        r.step = step;
        r.err = errno;
        return r;
    };
    auto stopped = [](const char* step) {
        SaveResult r;
        r.step = step;
        r.err = EINTR;
        return r;
    };
    if (!isValid(s)) {
        SaveResult r;
        r.step = "validate";
        r.err = EINVAL;
        return r;
    }
    const std::string tmp = tmpPath();
    if (::unlink(tmp.c_str()) != 0 && errno != ENOENT) return fail("unlink stale tmp");
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0660);
    if (fd < 0) return fail("open tmp");
    const std::string data = toJson(s);
    size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            SaveResult r = fail("write tmp");
            ::close(fd);
            return r;
        }
        off += static_cast<size_t>(n);
    }
    if (hook && !hook(SaveStep::TMP_WRITTEN)) {
        ::close(fd);
        return stopped("killed after write");
    }
    if (::fsync(fd) != 0) {
        SaveResult r = fail("fsync tmp");
        ::close(fd);
        return r;
    }
    if (::close(fd) != 0) return fail("close tmp");
    if (hook && !hook(SaveStep::TMP_SYNCED)) return stopped("killed before rename");
    if (::rename(tmp.c_str(), path().c_str()) != 0) return fail("rename");
    if (hook && !hook(SaveStep::RENAMED)) return stopped("killed before dir fsync");
    const int dfd = ::open(dir_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) return fail("open dir");
    if (::fsync(dfd) != 0) {
        SaveResult r = fail("fsync dir");
        ::close(dfd);
        return r;
    }
    ::close(dfd);
    SaveResult ok;
    ok.ok = true;
    return ok;
}

SettingsService::SettingsService(SettingsStore store, Settings vendorDefaults, EventLog* log, const Clock* clock)
    : store_(std::move(store)), log_(log), clock_(clock), current_(std::move(vendorDefaults)) {}

void SettingsService::onDataReady() {
    std::lock_guard<std::mutex> writeLock(writeMu_);
    const LoadResult r = store_.load();
    {
        std::lock_guard<std::mutex> lock(mu_);
        dataReady_ = true;
        current_ = r.settings;
    }
    if (!r.problem.empty() && log_ && clock_)
        log_->append(clock_->boottimeNs(), EventKind::ERROR, "settings_defaults reason=" + r.problem);
}

Settings SettingsService::current() const {
    std::lock_guard<std::mutex> lock(mu_);
    return current_;
}

SetResult SettingsService::set(const Settings& s) {
    if (!isValid(s)) return SetResult::ILLEGAL_ARGUMENT;
    // writeMu_ serialises concurrent setSettings calls with their writes. mu_ is never held across storage I/O,
    // so the capture thread's current() never waits for an fsync.
    std::lock_guard<std::mutex> writeLock(writeMu_);
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!dataReady_) return SetResult::IO_ERROR;
    }
    const SaveResult r = store_.save(s);
    if (!r.ok) {
        if (log_ && clock_)
            log_->append(clock_->boottimeNs(), EventKind::ERROR,
                         std::string("settings_save step=") + r.step + " errno=" + std::to_string(r.err));
        return SetResult::IO_ERROR;
    }
    std::lock_guard<std::mutex> lock(mu_);
    current_ = s;
    return SetResult::OK;
}

}  // namespace reversecam
