// NDK binder adapter for vendor.librehu.reversecam.IReverseCamera/default. Android build only.
// Every method reads AIBinder_getCallingSid() and hands the decision to ServiceCore (CallerAuth, one frame
// client, death handling). No logic lives here beyond type conversion.
#pragma once

#include <aidl/android/hardware/graphics/common/HardwareBuffer.h>
#include <aidl/vendor/librehu/reversecam/BnReverseCamera.h>
#include <android/binder_auto_utils.h>

#include <memory>
#include <optional>

#include "ServiceCore.h"

namespace reversecam {
namespace svc {

namespace rcaidl = ::aidl::vendor::librehu::reversecam;
using ::aidl::android::hardware::graphics::common::HardwareBuffer;

// The 4 gralloc buffers of §4.4, by FramePath slot. dup() returns a parcel-ready copy of the slot's handle, or
// nullopt (the frame is then not sent).
class BufferSource {
  public:
    virtual ~BufferSource() = default;
    virtual std::optional<HardwareBuffer> dup(int32_t slot) = 0;
};

class ReverseCameraAidl : public rcaidl::BnReverseCamera {
  public:
    ReverseCameraAidl(ServiceCore& core, BufferSource& buffers);

    ndk::ScopedAStatus getState(rcaidl::ReverseState* out) override;
    ndk::ScopedAStatus registerStateCallback(const std::shared_ptr<rcaidl::IReverseStateCallback>& cb) override;
    ndk::ScopedAStatus registerFrameClient(const std::shared_ptr<rcaidl::IReverseFrameCallback>& cb) override;
    ndk::ScopedAStatus doneWithFrame(int32_t id) override;
    ndk::ScopedAStatus reportPresented(int32_t id, int64_t presentNs) override;
    ndk::ScopedAStatus getSettings(rcaidl::Settings* out) override;
    ndk::ScopedAStatus setSettings(const rcaidl::Settings& s) override;
    ndk::ScopedAStatus getStats(rcaidl::Stats* out) override;

  private:
    // Links `binder` to death; on failure (already dead) runs the death path at once. Returns false then.
    bool link(AIBinder* binder, ServiceCore::Token token, bool frameClient);

    ServiceCore& core_;
    BufferSource& buffers_;
    ndk::ScopedAIBinder_DeathRecipient death_;
};

// Creates the service, enables requesting SIDs (before the binder leaves the process), and adds it as
// IReverseCamera/default. `keep` holds the reference for the process lifetime.
bool registerReverseCamera(ServiceCore& core, BufferSource& buffers, std::shared_ptr<ReverseCameraAidl>* keep);

}  // namespace svc
}  // namespace reversecam
