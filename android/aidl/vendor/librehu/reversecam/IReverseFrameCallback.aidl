// reverse-service.md §7. Frozen as V1 (aidl_api/vendor.librehu.reversecam/1): never edit a frozen type; add a V2.

package vendor.librehu.reversecam;

import vendor.librehu.reversecam.Frame;

@VintfStability
interface IReverseFrameCallback {
    oneway void onFrame(in Frame frame);
}
