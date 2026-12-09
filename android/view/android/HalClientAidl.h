// reverseview's IReverseCamera client. Android build only (libbinder_ndk, vendor.librehu.reversecam-V1-ndk).
// A watcher thread waits for the declared HAL, numbers each connection, links to death and posts connect, state,
// frame and death events to the present thread. ViewController ignores events of any instance but the current.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

#include "TaskQueue.h"
#include "ViewController.h"

namespace reversecam {
namespace view {

class HalWatcher {
  public:
    HalWatcher(TaskQueue& present, ViewController& controller) : present_(present), c_(controller) {}
    void start();  // returns at once

  private:
    void run();
    TaskQueue& present_;
    ViewController& c_;
    std::atomic<uint64_t> next_{1};
    std::mutex mu_;
    std::condition_variable cv_;
    uint64_t dead_ = 0;
    friend void halDied(void* cookie);
};

}  // namespace view
}  // namespace reversecam
