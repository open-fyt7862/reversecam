#include "GpioRequest.h"

#include "Config.h"

namespace reversecam {

GpioPlan planGpioRequest(const std::vector<GpioChipInfo>& chips, const std::string& chipLabel,
                         const std::string& lineName, uint32_t debounceUs) {
    GpioPlan p;
    if (!isValidLineName(lineName)) {
        p.error = "line name refused (numeric or malformed)";
        return p;
    }
    std::optional<size_t> chip;
    for (size_t i = 0; i < chips.size(); ++i) {
        if (chips[i].label != chipLabel) continue;
        if (chip) {
            p.error = "gpio chip label is not unique";
            return p;
        }
        chip = i;
    }
    if (!chip) {
        p.error = "no gpio chip with the configured label";
        return p;
    }
    std::optional<uint32_t> offset;
    const std::vector<std::string>& names = chips[*chip].lineNames;
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i] != lineName) continue;
        if (offset) {
            p.error = "line name is not unique on the chip";
            return p;
        }
        offset = static_cast<uint32_t>(i);
    }
    if (!offset) {
        p.error = "line name not found on the chip";
        return p;
    }
    GpioLineRequest req;
    req.chipIndex = *chip;
    req.offsets = {*offset};
    req.flags = gpioflag::kReverseLineFlags;
    req.debounceUs = debounceUs;
    p.request = req;
    return p;
}

bool checkLineRequest(const GpioLineRequest& req, uint32_t configuredDebounceUs) {
    return req.offsets.size() == 1 && req.flags == gpioflag::kReverseLineFlags &&
           req.debounceUs == configuredDebounceUs && req.debounceUs > 0;
}

}  // namespace reversecam
