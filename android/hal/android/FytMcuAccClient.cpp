// Android build only (libbinder_ndk, vendor.librehu.fytmcu-V1-ndk from the fytmcud package).
#include "FytMcuAccClient.h"

#include <aidl/vendor/librehu/fytmcu/BnFytMcuCallback.h>
#include <aidl/vendor/librehu/fytmcu/IFytMcu.h>
#include <android/binder_ibinder_platform.h>
#include <android/binder_manager.h>
#include <android/binder_status.h>

#include <chrono>
#include <string>

#include "CallerAuth.h"
#include "HalGlue.h"

namespace reversecam {
namespace svc {

namespace fyt = ::aidl::vendor::librehu::fytmcu;

namespace {

class PowerCallback : public fyt::BnFytMcuCallback {
  public:
    explicit PowerCallback(FytMcuAccClient::Post post) : post_(std::move(post)) {}
    ndk::ScopedAStatus onPowerStatus(const fyt::PowerStatus& s) override {
        // Only fytmcud may report ACC: a forged ACC OFF would release the camera (review finding 5).
        if (!isFytMcuSid(AIBinder_getCallingSid())) return ndk::ScopedAStatus::fromExceptionCode(EX_SECURITY);
        post_(accFromFytMcu(static_cast<int32_t>(s.acc)));
        return ndk::ScopedAStatus::ok();
    }
    // Not delivered to power-only clients (librehu-fyt-profile §7.3); ignored if it ever is.
    ndk::ScopedAStatus onEvent(const fyt::McuEvent&) override { return ndk::ScopedAStatus::ok(); }

  private:
    FytMcuAccClient::Post post_;
};

}  // namespace

void fytMcuDied(void* cookie) {
    auto* self = static_cast<FytMcuAccClient*>(cookie);
    {
        std::lock_guard<std::mutex> lock(self->mu_);
        self->died_ = true;
    }
    self->cv_.notify_all();
}

void FytMcuAccClient::start() {
    thread_ = std::thread([this] { run(); });
    thread_.detach();  // lives for the process
}

void FytMcuAccClient::run() {
    const std::string name = std::string(fyt::IFytMcu::descriptor) + "/default";
    ndk::ScopedAIBinder_DeathRecipient death(AIBinder_DeathRecipient_new(fytMcuDied));
    auto cb = ndk::SharedRefBase::make<PowerCallback>(post_);
    // Before the binder leaves the process: the calling SID is attached only once requested.
    AIBinder_setRequestingSid(cb->asBinder().get(), true);
    for (;;) {
        post_(AccInput::UNAVAILABLE);
        ndk::SpAIBinder binder(AServiceManager_waitForService(name.c_str()));
        std::shared_ptr<fyt::IFytMcu> mcu = fyt::IFytMcu::fromBinder(binder);
        if (!mcu) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            died_ = false;
        }
        if (AIBinder_linkToDeath(binder.get(), death.get(), this) != STATUS_OK) continue;
        if (!mcu->registerCallback(cb).isOk()) {
            AIBinder_unlinkToDeath(binder.get(), death.get(), this);
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        fyt::PowerStatus st;
        if (mcu->getPowerStatus(&st).isOk()) post_(accFromFytMcu(static_cast<int32_t>(st.acc)));
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [this] { return died_; });
    }
}

}  // namespace svc
}  // namespace reversecam
