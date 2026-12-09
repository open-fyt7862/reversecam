// reverse-service.md §7. Frozen as V1 (aidl_api/vendor.librehu.reversecam/1): never edit a frozen type; add a V2.

package vendor.librehu.reversecam;

import vendor.librehu.reversecam.ReverseState;
import vendor.librehu.reversecam.StateReason;

@VintfStability
interface IReverseStateCallback {
    /** Also every 1 s with reason KEEPALIVE. */
    oneway void onState(ReverseState state, StateReason reason, long timeNs);
}
