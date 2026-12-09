#include "GpioCdev.h"

#include "Config.h"

namespace reversecam {
namespace svc {

GpioCdevLine::GpioCdevLine(GpioCdevOps& ops, const Clock& clock, std::string chipLabel, std::string lineName,
                           uint32_t debounceUs)
    : ops_(ops),
      clock_(clock),
      chipLabel_(std::move(chipLabel)),
      lineName_(std::move(lineName)),
      debounceUs_(debounceUs) {}

GpioCdevLine::~GpioCdevLine() { release(); }

bool GpioCdevLine::request() {
    release();
    error_.clear();
    // Refused before any chip is opened (planGpioRequest refuses it too).
    if (!isValidLineName(lineName_)) {
        error_ = "line name invalid or numeric";
        return false;
    }

    struct Opened {
        std::string path;
        int fd;
    };
    std::vector<Opened> opened;
    std::vector<GpioChipInfo> chips;
    for (const std::string& path : ops_.chipPaths()) {
        const int fd = ops_.openChip(path);
        if (fd < 0) continue;
        uint32_t lines = 0;
        const std::optional<std::string> label = ops_.chipLabel(fd, &lines);
        GpioChipInfo info;
        info.label = label.value_or("");
        // Line names are read only on chips that carry the configured label; no other chip is touched further.
        if (label && *label == chipLabel_ && lines <= kMaxLinesPerChip) {
            for (uint32_t off = 0; off < lines; ++off) info.lineNames.push_back(ops_.lineName(fd, off).value_or(""));
        }
        chips.push_back(std::move(info));
        opened.push_back({path, fd});
    }

    const GpioPlan plan = planGpioRequest(chips, chipLabel_, lineName_, debounceUs_);
    bool ok = false;
    if (!plan.request) {
        error_ = plan.error;
    } else if (!checkLineRequest(*plan.request, debounceUs_)) {
        error_ = "line request rejected by checkLineRequest";
    } else {
        const Opened& chip = opened[plan.request->chipIndex];
        lineFd_ = ops_.requestLine(chip.fd, *plan.request);
        if (lineFd_ < 0) {
            error_ = "GPIO_V2_GET_LINE_IOCTL failed";
        } else {
            ok = true;
            ++generation_;
            foundChip_ = chip.path;
            foundOffset_ = plan.request->offsets[0];
        }
    }
    for (const Opened& o : opened) ops_.closeFd(o.fd);  // the line fd stays valid without its chip fd
    return ok;
}

std::optional<bool> GpioCdevLine::readPhysicalHigh() {
    if (lineFd_ < 0) return std::nullopt;
    return ops_.readValue(lineFd_);
}

void GpioCdevLine::release() {
    if (lineFd_ >= 0) ops_.closeFd(lineFd_);
    lineFd_ = -1;
}

bool GpioCdevLine::drainEdges(std::vector<Edge>* out) {
    if (lineFd_ < 0) return false;
    std::vector<RawEdge> raw;
    if (ops_.readEdges(lineFd_, &raw) < 0) return false;
    const int64_t now = clock_.boottimeNs();
    for (const RawEdge& e : raw) out->push_back({e.rising, now});
    return true;
}

}  // namespace svc
}  // namespace reversecam
