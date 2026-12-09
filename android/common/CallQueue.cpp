#include "CallQueue.h"

namespace reversecam {

CallQueue::~CallQueue() { stop(); }

bool CallQueue::tryPost(Call c) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (stop_ || q_.size() >= capacity_) {
            ++dropped_;
            return false;
        }
        q_.push_back(std::move(c));
    }
    cv_.notify_one();
    return true;
}

void CallQueue::start() {
    thread_ = std::thread([this] {
        for (;;) {
            Call c;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this] { return stop_ || !q_.empty(); });
                if (stop_) return;
                c = std::move(q_.front());
                q_.pop_front();
            }
            c();
        }
    });
}

void CallQueue::stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
        q_.clear();
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool CallQueue::runOne() {
    Call c;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (q_.empty()) return false;
        c = std::move(q_.front());
        q_.pop_front();
    }
    c();
    return true;
}

size_t CallQueue::queued() const {
    std::lock_guard<std::mutex> lock(mu_);
    return q_.size();
}

uint64_t CallQueue::dropped() const {
    std::lock_guard<std::mutex> lock(mu_);
    return dropped_;
}

}  // namespace reversecam
