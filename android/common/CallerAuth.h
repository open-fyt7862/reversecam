// CallerAuth: the reverse-service §7 caller table, keyed by the calling SELinux context (the service is registered
// with AIBinder_setRequestingSid(true); uids cannot tell reverseview and LibreHU-service apart, both run as
// `system`). Pure and host-testable (RC-H5). Matching is exact: a missing SID, an unknown domain, or a context with
// another level or categories is OTHER and is refused.
#pragma once

#include <string_view>

namespace reversecam {

enum class Method {
    GET_STATE,
    REGISTER_STATE_CALLBACK,
    REGISTER_FRAME_CLIENT,
    DONE_WITH_FRAME,
    REPORT_PRESENTED,
    GET_SETTINGS,
    SET_SETTINGS,
    GET_STATS,
};

enum class CallerDomain { REVERSEVIEW, LIBREHU_APP, SHELL, OTHER };

// ro.build.type. Anything that is not exactly "userdebug" or "eng" is USER (fail closed: shell gets nothing).
enum class BuildVariant { USER, USERDEBUG, ENG };

constexpr std::string_view kSidReverseview = "u:r:reverseview:s0";
constexpr std::string_view kSidLibrehuApp = "u:r:librehu_app:s0";
constexpr std::string_view kSidShell = "u:r:shell:s0";
// Callers of the callback binders the two processes hand out (they are registered with requesting SIDs too).
constexpr std::string_view kSidReverseHal = "u:r:hal_reversecam_default:s0";
constexpr std::string_view kSidFytMcu = "u:r:fyt_mcu:s0";

// IReverseStateCallback / IReverseFrameCallback in reverseview: only the reverse HAL may call them.
bool isReverseHalSid(const char* sid);
// IFytMcuCallback in the HAL: only fytmcud may post ACC (a forged ACC OFF would release the camera).
bool isFytMcuSid(const char* sid);

BuildVariant parseBuildVariant(std::string_view roBuildType);
CallerDomain classifySid(const char* sid);  // nullptr → OTHER

const char* toString(Method m);
const char* toString(CallerDomain d);

class CallerAuth {
  public:
    explicit CallerAuth(BuildVariant variant) : variant_(variant) {}

    bool allowed(Method m, CallerDomain caller) const;
    bool allowed(Method m, const char* sid) const { return allowed(m, classifySid(sid)); }
    BuildVariant variant() const { return variant_; }

  private:
    BuildVariant variant_;
};

}  // namespace reversecam
