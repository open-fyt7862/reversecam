// Binder exception codes the wrappers return. The values are the EX_* constants of android/binder_status.h; the
// NDK adapters static_assert them and pass them to ndk::ScopedAStatus::fromExceptionCode, so the portable layer
// stays host-testable without libbinder_ndk.
#pragma once

#include <cstdint>

namespace reversecam {

enum class Ex : int32_t {
    NONE = 0,
    SECURITY = -1,          // caller SID not in the reverse-service §7 table
    ILLEGAL_ARGUMENT = -3,  // invalid settings, unknown frame id, bad timestamp
    ILLEGAL_STATE = -5,     // second frame client while the first is alive; settings before data_ready / write failed
    UNSUPPORTED_OPERATION = -7,
};

inline const char* toString(Ex e) {
    switch (e) {
        case Ex::NONE: return "NONE";
        case Ex::SECURITY: return "SECURITY";
        case Ex::ILLEGAL_ARGUMENT: return "ILLEGAL_ARGUMENT";
        case Ex::ILLEGAL_STATE: return "ILLEGAL_STATE";
        case Ex::UNSUPPORTED_OPERATION: return "UNSUPPORTED_OPERATION";
    }
    return "?";
}

}  // namespace reversecam
