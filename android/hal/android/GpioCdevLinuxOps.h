// gpio-cdev UAPI v2 implementation of GpioCdevOps. Linux/Android build only (linux/gpio.h).
#pragma once

#include "GpioCdev.h"

namespace reversecam {
namespace svc {

class GpioCdevLinuxOps : public GpioCdevOps {
  public:
    std::vector<std::string> chipPaths() override;
    int openChip(const std::string& path) override;
    std::optional<std::string> chipLabel(int chipFd, uint32_t* lines) override;
    std::optional<std::string> lineName(int chipFd, uint32_t offset) override;
    int requestLine(int chipFd, const GpioLineRequest& req) override;
    std::optional<bool> readValue(int lineFd) override;
    int readEdges(int lineFd, std::vector<RawEdge>* out) override;
    void closeFd(int fd) override;
};

}  // namespace svc
}  // namespace reversecam
