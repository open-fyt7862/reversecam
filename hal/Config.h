// Configuration inputs of the HAL: the DT /reverse-input node (§4.3, K3), the read-only vendor file
// reversecam.json (§8) and the TP2850 sysfs ABI (§4.1). Every parser is strict; a problem is a configuration
// fault, never a guess.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "Settings.h"
#include "Types.h"

namespace reversecam {

// ---- DT /reverse-input -------------------------------------------------------------------------------------

enum class Polarity { ACTIVE_LOW, ACTIVE_HIGH };
enum class ReverseSource { GPIO, VIDEO_SIGNAL };

struct DtConfig {
    std::string lineName;
    Polarity polarity = Polarity::ACTIVE_LOW;
    ReverseSource source = ReverseSource::GPIO;
};

// Reads raw property bytes of /proc/device-tree/reverse-input/<name> (DT strings end in one NUL).
class DtReader {
  public:
    virtual ~DtReader() = default;
    virtual bool nodeExists() = 0;
    virtual std::optional<std::string> readProperty(std::string_view name) = 0;
};

struct DtResult {
    std::optional<DtConfig> config;
    std::string error;  // set when config is nullopt
};

// `allowVideoSignal` is true only in explicitly marked bring-up images (§4.3, RC-V1); otherwise
// source = "video_signal" is a configuration fault.
DtResult readDtConfig(DtReader& dt, bool allowVideoSignal);

// Validates a DT string property value: exactly one trailing NUL, no embedded NUL, non-empty.
std::optional<std::string> dtString(const std::string& raw);

// GPIO line names: 1..31 bytes (GPIO_MAX_NAME_SIZE 32 with the NUL), printable, and not all digits (a numeric
// line is never accepted, §4.1).
bool isValidLineName(std::string_view name);

// ---- /vendor/etc/reversecam/reversecam.json ----------------------------------------------------------------

struct VendorConfig {
    std::string gpioChipLabel;          // required, no default (gate SE-3)
    uint32_t debounceUs = 30000;
    int64_t frameTimeoutMs = 500;
    int64_t maxFrameAgeMs = 200;
    int64_t accOffReleaseMs = 10000;
    int64_t kmsDeadlineMs = 4000;
    Settings defaults{false, 0, "bob", "fit"};
};

struct VendorConfigResult {
    std::optional<VendorConfig> config;
    std::string error;
};

// Keys: gpio_chip_label (required), debounce_us, frame_timeout_ms, max_frame_age_ms, acc_off_release_ms,
// kms_deadline_ms, default_mirror, default_rotation, default_deinterlace, default_fit. Any other key makes the
// file invalid; trigger keys (line, polarity, source, inversion, standard override) get a specific error.
VendorConfigResult parseVendorConfig(std::string_view text);

// ---- TP2850 sysfs ------------------------------------------------------------------------------------------

// Each argument is the raw file content (a trailing newline is accepted). nullopt if any breaks the ABI.
std::optional<Tp2850Status> parseTp2850Status(std::string_view signal, std::string_view standard,
                                              std::string_view size);
std::optional<CsiLink> parseCsiLink(std::string_view lanes, std::string_view mbps);

}  // namespace reversecam
