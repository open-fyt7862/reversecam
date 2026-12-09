// reverse-service.md §7. Frozen as V1 (aidl_api/vendor.librehu.reversecam/1): never edit a frozen type; add a V2.

package vendor.librehu.reversecam;

@VintfStability
@Backing(type="int")
enum StateReason {
    NONE = 0,
    EDGE = 1,
    SIGNAL = 2,
    STALE = 3,
    CAPTURE_STUCK = 4,
    ACC_OFF = 5,
    CONFIG_FAULT = 6,
    RECOVERING = 7,
    KEEPALIVE = 8,
}
