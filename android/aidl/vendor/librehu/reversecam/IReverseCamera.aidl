// reverse-service.md §7. Frozen as V1 (aidl_api/vendor.librehu.reversecam/1): never edit a frozen type; add a V2.

package vendor.librehu.reversecam;

import vendor.librehu.reversecam.IReverseFrameCallback;
import vendor.librehu.reversecam.IReverseStateCallback;
import vendor.librehu.reversecam.ReverseState;
import vendor.librehu.reversecam.Settings;
import vendor.librehu.reversecam.Stats;

/**
 * Service vendor.librehu.reversecam.IReverseCamera/default. Callers are authorised by SELinux context (§7):
 * registerFrameClient, doneWithFrame, reportPresented: reverseview only (one frame client, never preempted);
 * getState, registerStateCallback: reverseview, librehu_app, shell on userdebug/eng;
 * getSettings, setSettings: librehu_app; getStats: librehu_app, shell on userdebug/eng. Others: EX_SECURITY.
 * There is no unregister: clients are dropped when their binder dies.
 */
@VintfStability
interface IReverseCamera {
    ReverseState getState();
    void registerStateCallback(IReverseStateCallback cb);
    void registerFrameClient(IReverseFrameCallback cb);
    void doneWithFrame(int id);
    void reportPresented(int id, long presentNs);
    Settings getSettings();
    /** Validated (EX_ILLEGAL_ARGUMENT, nothing changes), persisted atomically, applied from the next frame. */
    void setSettings(in Settings s);
    Stats getStats();
}
