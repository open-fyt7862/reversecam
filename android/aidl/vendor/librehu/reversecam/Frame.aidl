// reverse-service.md §7. Frozen as V1 (aidl_api/vendor.librehu.reversecam/1): never edit a frozen type; add a V2.

package vendor.librehu.reversecam;

import android.hardware.graphics.common.HardwareBuffer;

@VintfStability
parcelable Frame {
    int id;
    int streamGen;
    /** CLOCK_BOOTTIME of DCAM completion. */
    long captureNs;
    /** DCAM frame counter (field named by RC-S1), or -1 if DCAM has none. */
    long frameCounter;
    HardwareBuffer buffer;
    int width;
    int height;
    /** NATIVE_WINDOW_TRANSFORM_* from mirror + rotation. */
    int transform;
    /** false = fit. */
    boolean fill;
}
