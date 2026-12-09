// reverse-service.md §7. Frozen as V1 (aidl_api/vendor.librehu.reversecam/1): never edit a frozen type; add a V2.

package vendor.librehu.reversecam;

@VintfStability
@Backing(type="int")
enum ReverseState {
    INIT = 0,
    OFF = 1,
    STARTING = 2,
    LIVE = 3,
    NO_SIGNAL = 4,
    FAULT = 5,
}
