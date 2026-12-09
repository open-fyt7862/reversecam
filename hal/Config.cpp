#include "Config.h"

#include <set>

#include "FlatJson.h"

namespace reversecam {
namespace {

std::string_view chompNewline(std::string_view s) {
    if (!s.empty() && s.back() == '\n') s.remove_suffix(1);
    return s;
}

std::optional<uint32_t> parseDecimal(std::string_view s, uint32_t max) {
    if (s.empty() || s.size() > 10) return std::nullopt;
    if (s.size() > 1 && s[0] == '0') return std::nullopt;
    uint64_t v = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') return std::nullopt;
        v = v * 10 + static_cast<uint64_t>(c - '0');
    }
    if (v > max) return std::nullopt;
    return static_cast<uint32_t>(v);
}

}  // namespace

// ---- DT ----------------------------------------------------------------------------------------------------

std::optional<std::string> dtString(const std::string& raw) {
    if (raw.size() < 2 || raw.back() != '\0') return std::nullopt;
    std::string s = raw.substr(0, raw.size() - 1);
    if (s.find('\0') != std::string::npos) return std::nullopt;  // string lists are not accepted
    return s;
}

bool isValidLineName(std::string_view name) {
    if (name.empty() || name.size() > 31) return false;
    bool allDigits = true;
    for (const char c : name) {
        if (static_cast<unsigned char>(c) <= 0x20 || static_cast<unsigned char>(c) >= 0x7f) return false;
        if (c < '0' || c > '9') allDigits = false;
    }
    return !allDigits;
}

DtResult readDtConfig(DtReader& dt, bool allowVideoSignal) {
    DtResult r;
    if (!dt.nodeExists()) {
        r.error = "missing /reverse-input node";
        return r;
    }
    auto prop = [&](std::string_view name, std::string& out) -> bool {
        const std::optional<std::string> raw = dt.readProperty(name);
        if (!raw) {
            r.error = "missing property " + std::string(name);
            return false;
        }
        const std::optional<std::string> s = dtString(*raw);
        if (!s) {
            r.error = "malformed property " + std::string(name);
            return false;
        }
        out = *s;
        return true;
    };
    std::string line, polarity, source;
    if (!prop("line-name", line) || !prop("polarity", polarity) || !prop("source", source)) return r;

    DtConfig c;
    if (!isValidLineName(line)) {
        r.error = "invalid line-name";
        return r;
    }
    c.lineName = line;
    if (polarity == "active-low") {
        c.polarity = Polarity::ACTIVE_LOW;
    } else if (polarity == "active-high") {
        c.polarity = Polarity::ACTIVE_HIGH;
    } else {
        r.error = "unknown polarity";
        return r;
    }
    if (source == "gpio") {
        c.source = ReverseSource::GPIO;
    } else if (source == "video_signal") {
        if (!allowVideoSignal) {
            r.error = "source video_signal is bring-up only";
            return r;
        }
        c.source = ReverseSource::VIDEO_SIGNAL;
    } else {
        r.error = "unknown source";
        return r;
    }
    r.config = c;
    return r;
}

// ---- vendor config -----------------------------------------------------------------------------------------

VendorConfigResult parseVendorConfig(std::string_view text) {
    VendorConfigResult r;
    const std::optional<FlatJson> j = parseFlatJson(text);
    if (!j) {
        r.error = "reversecam.json does not parse";
        return r;
    }
    static const std::set<std::string> kTriggerKeys = {
        "line_name", "line-name", "polarity", "source", "active_low", "gpio_active_low", "invert",
        "inverted", "gpio_line", "line_offset", "standard_override", "reverse_source", "external_reverse"};
    static const std::set<std::string> kKnown = {
        "gpio_chip_label", "debounce_us", "frame_timeout_ms", "max_frame_age_ms", "acc_off_release_ms",
        "kms_deadline_ms", "default_mirror", "default_rotation", "default_deinterlace", "default_fit"};
    for (const auto& kv : *j) {
        if (kTriggerKeys.count(kv.first)) {
            r.error = "trigger key not allowed: " + kv.first;  // K3; RC-V1 also rejects the build
            return r;
        }
        if (!kKnown.count(kv.first)) {
            r.error = "unknown key: " + kv.first;
            return r;
        }
    }

    VendorConfig c;
    auto str = [&](const char* key, std::string& out, bool required) -> bool {
        const auto it = j->find(key);
        if (it == j->end()) {
            if (required) r.error = std::string("missing ") + key;
            return !required;
        }
        if (it->second.kind != JsonValue::Kind::STRING) {
            r.error = std::string("not a string: ") + key;
            return false;
        }
        out = it->second.str;
        return true;
    };
    auto num = [&](const char* key, int64_t& out, int64_t lo, int64_t hi) -> bool {
        const auto it = j->find(key);
        if (it == j->end()) return true;  // spec default
        if (it->second.kind != JsonValue::Kind::INT || it->second.i < lo || it->second.i > hi) {
            r.error = std::string("out of range: ") + key;
            return false;
        }
        out = it->second.i;
        return true;
    };

    if (!str("gpio_chip_label", c.gpioChipLabel, true)) return r;
    if (c.gpioChipLabel.empty() || c.gpioChipLabel.size() > 31) {
        r.error = "invalid gpio_chip_label";
        return r;
    }
    int64_t debounce = c.debounceUs;
    // Upper bounds keep the §2 budgets reachable: edge ≤ 60 ms, no-signal ≤ 500 ms, frame age ≤ 200 ms.
    if (!num("debounce_us", debounce, 1, 50000)) return r;
    c.debounceUs = static_cast<uint32_t>(debounce);
    if (!num("frame_timeout_ms", c.frameTimeoutMs, 1, 500)) return r;
    if (!num("max_frame_age_ms", c.maxFrameAgeMs, 1, 200)) return r;
    if (!num("acc_off_release_ms", c.accOffReleaseMs, 0, 60000)) return r;
    if (!num("kms_deadline_ms", c.kmsDeadlineMs, 0, 30000)) return r;

    if (const auto it = j->find("default_mirror"); it != j->end()) {
        if (it->second.kind != JsonValue::Kind::BOOL) {
            r.error = "not a bool: default_mirror";
            return r;
        }
        c.defaults.mirror = it->second.b;
    }
    int64_t rot = c.defaults.rotation;
    if (!num("default_rotation", rot, 0, 270)) return r;
    c.defaults.rotation = static_cast<int32_t>(rot);
    if (!str("default_deinterlace", c.defaults.deinterlace, false)) return r;
    if (!str("default_fit", c.defaults.fit, false)) return r;
    if (!isValid(c.defaults)) {
        r.error = "invalid default settings";
        return r;
    }
    r.config = c;
    return r;
}

// ---- TP2850 sysfs ------------------------------------------------------------------------------------------

std::optional<Tp2850Status> parseTp2850Status(std::string_view signal, std::string_view standard,
                                              std::string_view size) {
    Tp2850Status s;
    signal = chompNewline(signal);
    if (signal == "1") {
        s.signal = true;
    } else if (signal == "0") {
        s.signal = false;
    } else {
        return std::nullopt;
    }
    standard = chompNewline(standard);
    if (standard == "ntsc") s.standard = VideoStandard::NTSC;
    else if (standard == "pal") s.standard = VideoStandard::PAL;
    else if (standard == "ahd720p25") s.standard = VideoStandard::AHD720P25;
    else if (standard == "ahd720p30") s.standard = VideoStandard::AHD720P30;
    else if (standard == "tvi720p25") s.standard = VideoStandard::TVI720P25;
    else if (standard == "tvi720p30") s.standard = VideoStandard::TVI720P30;
    else if (standard == "unknown") s.standard = VideoStandard::UNKNOWN;
    else return std::nullopt;

    size = chompNewline(size);
    const size_t x = size.find('x');
    if (x == std::string_view::npos) return std::nullopt;
    const std::optional<uint32_t> w = parseDecimal(size.substr(0, x), 4096);
    const std::optional<uint32_t> h = parseDecimal(size.substr(x + 1), 4096);
    if (!w || !h) return std::nullopt;
    s.width = *w;
    s.height = *h;
    return s;
}

std::optional<CsiLink> parseCsiLink(std::string_view lanes, std::string_view mbps) {
    const std::optional<uint32_t> l = parseDecimal(chompNewline(lanes), 8);
    const std::optional<uint32_t> m = parseDecimal(chompNewline(mbps), 10000);
    if (!l || !m || *l == 0 || *m == 0) return std::nullopt;
    return CsiLink{*l, *m};
}

}  // namespace reversecam
