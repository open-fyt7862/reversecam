#include "FdWatch.h"

namespace reversecam {

void FdWatch::sync(int fd, uint64_t generation) {
    if (fd >= 0 && fd == fd_ && generation == gen_) return;
    if (fd_ >= 0) remove_(fd_);
    fd_ = -1;
    gen_ = 0;
    if (fd < 0) return;
    if (add_(fd)) {
        fd_ = fd;
        gen_ = generation;
        ++registrations_;
    }
}

}  // namespace reversecam
