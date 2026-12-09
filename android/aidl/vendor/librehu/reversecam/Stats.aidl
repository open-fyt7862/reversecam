// reverse-service.md §7. Frozen as V1 (aidl_api/vendor.librehu.reversecam/1): never edit a frozen type; add a V2.

package vendor.librehu.reversecam;

@VintfStability
parcelable Stats {
    long lastEdgeNs;
    long lastStreamOnNs;
    long lastFirstFrameNs;
    long lastPresentNs;
    int framesDropped;
    int framesStale;
    int streamRestarts;
}
