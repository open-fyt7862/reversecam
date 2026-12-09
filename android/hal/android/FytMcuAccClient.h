// ACC from fytmcud (reverse-service K6, §4.3; librehu-fyt-profile §7.3). Android build only.
// A thread waits for vendor.librehu.fytmcu.IFytMcu/default, registers a power-only callback, reads
// getPowerStatus() and links to death. Every status, callback and death becomes an AccInput posted to the control
// thread; absent or dead fytmcud is UNAVAILABLE (ACC treated as on). The control thread never waits for fytmcud.
#pragma once

#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

#include "Interfaces.h"

namespace reversecam {
namespace svc {

class FytMcuAccClient {
  public:
    using Post = std::function<void(AccInput)>;
    explicit FytMcuAccClient(Post post) : post_(std::move(post)) {}
    void start();  // returns at once

  private:
    void run();
    Post post_;
    std::thread thread_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool died_ = false;
    friend void fytMcuDied(void* cookie);
};

}  // namespace svc
}  // namespace reversecam
