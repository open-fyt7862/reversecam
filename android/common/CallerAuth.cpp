#include "CallerAuth.h"

#include <cstring>

namespace reversecam {

BuildVariant parseBuildVariant(std::string_view t) {
    if (t == "userdebug") return BuildVariant::USERDEBUG;
    if (t == "eng") return BuildVariant::ENG;
    return BuildVariant::USER;
}

CallerDomain classifySid(const char* sid) {
    if (sid == nullptr) return CallerDomain::OTHER;
    // Bounded: a context longer than any of ours can never match.
    const size_t n = ::strnlen(sid, 64);
    const std::string_view s(sid, n);
    if (s == kSidReverseview) return CallerDomain::REVERSEVIEW;
    if (s == kSidLibrehuApp) return CallerDomain::LIBREHU_APP;
    if (s == kSidShell) return CallerDomain::SHELL;
    return CallerDomain::OTHER;
}

namespace {
bool exactSid(const char* sid, std::string_view want) {
    if (sid == nullptr) return false;
    return std::string_view(sid, ::strnlen(sid, 64)) == want;
}
}  // namespace

bool isReverseHalSid(const char* sid) { return exactSid(sid, kSidReverseHal); }
bool isFytMcuSid(const char* sid) { return exactSid(sid, kSidFytMcu); }

const char* toString(Method m) {
    switch (m) {
        case Method::GET_STATE: return "getState";
        case Method::REGISTER_STATE_CALLBACK: return "registerStateCallback";
        case Method::REGISTER_FRAME_CLIENT: return "registerFrameClient";
        case Method::DONE_WITH_FRAME: return "doneWithFrame";
        case Method::REPORT_PRESENTED: return "reportPresented";
        case Method::GET_SETTINGS: return "getSettings";
        case Method::SET_SETTINGS: return "setSettings";
        case Method::GET_STATS: return "getStats";
    }
    return "?";
}

const char* toString(CallerDomain d) {
    switch (d) {
        case CallerDomain::REVERSEVIEW: return "reverseview";
        case CallerDomain::LIBREHU_APP: return "librehu_app";
        case CallerDomain::SHELL: return "shell";
        case CallerDomain::OTHER: return "other";
    }
    return "?";
}

// reverse-service §7 table. Every row not listed is EX_SECURITY.
bool CallerAuth::allowed(Method m, CallerDomain c) const {
    const bool debug = variant_ == BuildVariant::USERDEBUG || variant_ == BuildVariant::ENG;
    switch (m) {
        case Method::REGISTER_FRAME_CLIENT:
        case Method::DONE_WITH_FRAME:
        case Method::REPORT_PRESENTED: return c == CallerDomain::REVERSEVIEW;
        case Method::GET_STATE:
        case Method::REGISTER_STATE_CALLBACK:
            return c == CallerDomain::REVERSEVIEW || c == CallerDomain::LIBREHU_APP ||
                   (debug && c == CallerDomain::SHELL);
        case Method::GET_SETTINGS:
        case Method::SET_SETTINGS: return c == CallerDomain::LIBREHU_APP;
        case Method::GET_STATS: return c == CallerDomain::LIBREHU_APP || (debug && c == CallerDomain::SHELL);
    }
    return false;
}

}  // namespace reversecam
