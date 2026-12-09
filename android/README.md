# reversecam: Android-facing wrappers

Android processes around the tested core in [`../hal`](../hal) and [`../view`](../view), per
[`reverse-service.md`](https://github.com/open-fyt7862/UIS7862_Headunit_Project/blob/main/kernel-5.15/specs/reverse-service.md) §1, §3, §5, §7-§10,
[`init-selinux.md`](https://github.com/open-fyt7862/UIS7862_Headunit_Project/blob/main/kernel-5.15/specs/init-selinux.md) §3-§5 and [`android-vendor.md`](https://github.com/open-fyt7862/UIS7862_Headunit_Project/blob/main/kernel-5.15/specs/android-vendor.md).

**Status:** host-tested and statically checked only. Not built in an AOSP tree; no device run. Every adapter that
would touch DCAM, gralloc, SurfaceFlinger or PowerManager is fail-closed until its gate passes (table below).

## Layout

| Path | Built on host | Content |
|---|---|---|
| `aidl/` | static check | `vendor.librehu.reversecam` V1 (`@VintfStability`), `aidl_interface` with `frozen: true`, frozen dump `aidl_api/vendor.librehu.reversecam/1/` and its `.hash` (computed as AOSP `aidlVerifyHashRule` does for version 1), and the ToT dump `aidl_api/vendor.librehu.reversecam/current/`, byte for byte the V1 dump without a `.hash` (the generated `-V1-ndk` / `-V1-java` modules are API-checked against it; `frozen: true` requires it to equal V1) |
| `common/CallerAuth.*` | yes | The §7 caller table by exact SID (`u:r:reverseview:s0`, `u:r:librehu_app:s0`, `u:r:shell:s0` on userdebug/eng only). Unknown or missing SID, other levels or categories, and an unknown `ro.build.type` all refuse |
| `common/CallerAuth.*` (callbacks) | yes | `isReverseHalSid` / `isFytMcuSid`: reverseview's state/frame callbacks accept only `u:r:hal_reversecam_default:s0`, the HAL's fytmcud power callback only `u:r:fyt_mcu:s0`; both callback binders request SIDs before they leave the process |
| `common/TaskQueue.*` | yes | Posts binder / capture / SurfaceFlinger callbacks to the single owner thread of each core |
| `common/CallQueue.*` | yes | Bounded (32) non-blocking outbox with its own worker: every outgoing reverseview → HAL call (none is oneway) runs there, so a stopped HAL never stops the present thread's watchdog |
| `common/FdWatch.*` | yes | Re-registers an fd with epoll on a new generation, not on a new fd number (a re-requested GPIO line reuses the closed fd's number, and closing dropped it from epoll) |
| `common/EpollLoop.*` | Linux only | eventfd + `CLOCK_BOOTTIME` timerfd + fd handlers (GPIO line, TP2850 `signal` POLLPRI) |
| `hal/ServiceCore.*` | yes | `IReverseCamera` semantics without binder: CallerAuth first, one frame client (second → `EX_ILLEGAL_STATE`, never preempts), `doneWithFrame`/`reportPresented` bound to the registered client's calling pid (none → `EX_ILLEGAL_STATE`, other process → `EX_SECURITY`), state-callback slots per domain (reverseview 2, librehu_app 4, shell 2; re-registering the same binder returns its token and links no second death recipient), death-only removal (stale death tokens ignored), held buffers released on death, frames only via `FramePath` (K2 producer checks), state fan-out from the control thread, initial state with its real reason |
| `hal/CaptureWorker.*` | yes | Capture thread: FIFO commands, progress after every return, bounded 100 ms frame wait, `STREAM_ERROR` posted unsolicited |
| `hal/CaptureBackend.h` | yes | `CaptureBackend` interface; `FailClosedCapture` and `FailClosedCopier`, the only implementations |
| `hal/IoctlAllowlist.h` | yes | `kRvIoc1Recorded = false`, both allowlists empty, outer bound and never-allowed sets of init-selinux §4.5 with `static_assert`s |
| `hal/GpioCdev.*` | yes | Line by unique chip label (vendor file) and unique DT line name; numeric names refused before any open; request must pass `checkLineRequest`; no `ACTIVE_LOW` flag (polarity applied by the state machine from DT); edges stamped `CLOCK_BOOTTIME`; `generation()` counts successful requests for `FdWatch` |
| `hal/SysfsInputs.*` | yes | DT `/reverse-input` (only `line-name`, `polarity`, `source`) and TP2850 sysfs readers, `O_NOFOLLOW`, regular files, size-bounded; `Tp2850SignalWatch` reopens a missing `signal` POLLPRI fd on every 1 s re-read |
| `hal/HalGlue.*` | yes | fytmcud ACC mapping (`UNKNOWN`/absent → treated as on), `vendor.reversecam.state` mirror (on change only), `events.log` writer |
| `hal/HalMain.*` | yes | Start-up order dt → vendor_config → core → capture_thread → state_machine → tp_settle (≤ 5 reads) → register; a configuration fault still registers and publishes `FAULT/CONFIG_FAULT`, and never requests a GPIO line |
| `hal/android/*` | static check | NDK binder service (`AIBinder_setRequestingSid` before `addService`, death links), gpio-cdev UAPI ops (the three chip ioctls + line `GET_VALUES`, `static_assert`ed to `0xb401/0xb405/0xb407`), fytmcud client, `main.cpp` |
| `view/ViewController.*`, `view/ViewMain.*` | yes | reverseview glue over `ConsumerWatchdog`: all HAL calls through the `CallQueue` (a full queue drops and counts; a dropped `doneWithFrame` only starves the HAL pool), registration results back through the present `TaskQueue`, HAL instance numbers (late calls and registration answers from a dead instance dropped), registration state → frame, one call in flight, 100 ms busy retry and 1 s error retry, buffer table, start-up order (SurfaceFlinger wait, compositor, PowerManager watch, HAL watch; never blocks on the HAL or system_server) |
| `view/FailClosed.h` | yes | `FailClosedCompositor` (connect fails → layer stays hidden, no camera buffer ever submitted) and `FailClosedPowerManager` (no wake lock, no `wakeUp`; no `goToSleep` or power-mode surface exists) |
| `view/android/*` | static check | HAL watcher (`waitForService`, linkToDeath, HardwareBuffer import), `main.cpp` |
| `hal/*.rc`, `view/*.rc` | static check | `vendor.reversecam` (cameraserver, `camera graphics system wakelock`) and `reverseview` (system, `graphics system`): `class core`, `restart_period 1`, `SYS_NICE`, task profiles, `ioprio rt 4`, not `critical`, no `writepid`; `on post-fs` start; HAL `on post-fs-data` mkdir + `data_ready` |
| `hal/vendor.librehu.reversecam.xml`, `hal/vendor.librehu.reversecam.fcm.xml`, `hal/vendor.librehu.reversecam.fcm.a16.xml` | static check | Device manifest fragment (installed by `vintf_fragments`); FCM entry `optional="true"` for the Android 15 tree; the same entry without `optional` for Android 16 and later, where AOSP's VINTF match rules no longer support the attribute (gate **FCM-A16**: switching tree switches file, and `checkvintf` must pass) |
| `sepolicy/vendor`, `sepolicy/system_ext/{public,private}` | static check | Component fragments with the canonical names of init-selinux §4. The `reverseview` type is declared in system_ext public (`type reverseview, domain;`) because the vendor neverallow names it and vendor policy only sees public types; `typeattribute reverseview coredomain` and every reverseview/librehu_app rule stay in system_ext private. The reverse-camera neverallows are copied from §4.5 |

## Gates and device adapters not implemented

| Missing | Fail-closed behaviour now | Unblocked by |
|---|---|---|
| `DcamCapture` (`sprd_sensor`/`sprd_image` ioctls) and the filled `IoctlAllowlist.h` | `FailClosedCapture`: OPEN and STREAM_ON fail → `RECOVER`; `OFF` while released, `FAULT` while engaged; no frames. Policy grants no access to `sprd_camera_device`. Defining `REVERSECAM_GATES_RV_IOC1_C2_PASSED` is an `#error` | RV-IOC1 (RC-S1 strace), then RC-S1 equality check |
| Capture heap | no heap access in policy | C-2-heap (branch a or b) |
| DCAM → gralloc copy, NV21/YUV422 conversion, deinterlace, gralloc allocation (`BufferSource`) | `FailClosedCopier` refuses every copy; `GatedGrallocBuffers::dup` returns nothing | C-2 (and MS-3 for the field layout) |
| SurfaceFlinger layer (libgui, z = `INT32_MAX - 1`, input window) | `FailClosedCompositor`: hidden, no camera image | RV-SF1, RC-F1 (input window API on Android 15) |
| PowerManager request (libpowermanager `IPowerManager`) | `FailClosedPowerManager`: no wake lock, no wake-up | RV-PM1 |
| TP2850 `genfscon` on its `/sys/devices` path | not labelled → reads fail → INIT fails → `RECOVER` | path recorded on the unit (init-selinux §4.3, CC-M5) |
| `gpio_chip_label` value | config fault until the vendor file has it | SE-3 |
| `reversecam-cli`, early-KMS fallback (§5.3) | not built | G-CAM-2 S3 / RV-KMS1 for the fallback |

## Device adapter variants (fixed names, none defined)

A real adapter ships only as a fixed variant module that `overrides` its fail-closed default and installs in its
place (the `fytmcud_fmwl1` pattern). [`reversecam-adapters.mk`](reversecam-adapters.mk) holds the names and the
product-side check; products set the gate switches and add `REVERSECAM_ADAPTER_PACKAGES`, never module names of
their own.

| Gate switch | Fixed variant module | Overrides | Needs | Defined |
|---|---|---|---|---|
| `REVERSECAM_GATE_CAPTURE` | `vendor.librehu.reversecam-service_dcam` | `vendor.librehu.reversecam-service` | RV-IOC1, C-2-heap, C-2: `DcamCapture`, filled `IoctlAllowlist.h`, heap, DCAM → gralloc copier, `BufferSource` | no |
| `REVERSECAM_GATE_DISPLAY` | `reverseview_sf` | `reverseview` | RV-SF1, RV-PM1: libgui compositor with input window, libpowermanager client | no |
| `REVERSECAM_GATE_EARLY_KMS` | none (no module contract) | — | G-CAM-2 S3, RV-KMS1, and a §5.3 module split | — |

Fail-closed checks: a gate switch other than `true`/`false`/empty is a build error; a gate set to `true` is a build
error until its variant is listed in `REVERSECAM_ADAPTER_MODULES_DEFINED`; the early-KMS gate is always an error.
`test_static.py` keeps that list equal to the variant modules `Android.bp` defines (each must `override` its
default), and both gate macros still end in `#error` until the code exists. A variant is added in one change
together with its implementation, its gate macro, the removal of that `#error`, the policy it needs and the list
entry.

## Integration steps outside this directory (not done here)

1. `libreversecam_core` is defined in [`../Android.bp`](../Android.bp) (Soong forbids `../` sources): vendor-available,
   host-supported, `hal/*.cpp` and `view/*.cpp`, the same warning flags as `reversecam_android_defaults`.
2. Device tree: add the FCM fragment to `DEVICE_FRAMEWORK_COMPATIBILITY_MATRIX_FILE`, the `sepolicy/*` directories to
   `BOARD_VENDOR_SEPOLICY_DIRS` / `SYSTEM_EXT_{PUBLIC,PRIVATE}_SEPOLICY_DIRS`, the packages to `PRODUCT_PACKAGES`, and
   the `/reverse-input` DT node and ueventd DAC lines. The product sets the three `REVERSECAM_GATE_*` switches,
   includes `android/reversecam-adapters.mk` and adds `$(REVERSECAM_ADAPTER_PACKAGES)` to `PRODUCT_PACKAGES`.
3. `[verify]` in the pinned tree: `android.hardware.graphics.common-V5` as the HardwareBuffer version,
   `vendor.librehu.fytmcu-V1-ndk` module name, `libpower` `WakeLock::tryGet`, `libaidlcommonsupport` `dupFromAidl`,
   `hal_graphics_allocator:fd use` for reverseview, the FCM `optional` attribute at the device FCM level.
4. Spec follow-ups (not owned here): init-selinux §4.1/§4.4 still place the `reverseview` type in system_ext private;
   it must move to public as done here. `librehu_app` and `fyt_deadline` are named by the policy but declared
   nowhere in the tree yet (LibreHU-service and the deadline oneshot own them); AV-5 cannot compile until they
   exist. On the device, confirm under enforcing whether the HAL needs `device:dir` read for `/dev/gpiochip*`
   enumeration, `/sys/class/video_decoder` traversal, and the line-fd anonymous-inode `ioctl`/`read`.

## Tests

```bash
tests/android/run_tests.sh                  # ASan + UBSan, then static checks
SANITIZE=thread tests/android/run_tests.sh _  # TSan (thread_* tests)
PYTHONDONTWRITEBYTECODE=1 python3 tests/android/test_static.py
```

| File | Covers |
|---|---|
| `test_service.cpp` | RC-H5 CallerAuth table per SID and build variant, callback SIDs; ServiceCore refusals without side effects, one frame client, frame calls bound to the client's pid, per-domain callback slots and no duplicate link, death (incl. stale tokens), frames only through FramePath, state callbacks, settings, stats, `reportPresented` routing; register/death vs send under threads |
| `test_hal_main.cpp` | start-up order, registration last, configuration faults, polarity only from DT, fail-closed capture, state property, edge → LIVE → frame client wiring, death returns buffers, `STREAM_ERROR` restart, ACC release and fytmcud absent, `data_ready`, `events.log` |
| `test_inputs.cpp` | gpio-cdev lookup refusals and exact request, BOOTTIME edges, GPIO re-request with a reused fd number stays registered (FdWatch), TP signal watch reopen, DT/TP2850 readers, empty ioctl allowlist, TaskQueue, CallQueue never blocks the poster, CaptureWorker |
| `test_view.cpp` | no HAL call on the present thread, full outbox drops, a blocked HAL (SIGSTOP model) leaves the watchdog running: no-signal at 500 ms and hidden with the request released at 13 s; old-instance registration answers ignored; registration retries, V1 stale refusal, buffer return, dead-instance events, death while OFF, fail-closed view adapters, ViewMain order |
| `test_static.py` | exact snapshot of every policy statement and context line, every policy name declared (ours, AOSP, fytmcud, or the two listed pending owners), no private type named by vendor policy; exact AIDL fields, methods, imports and oneway callbacks; FCM A15/A16 variants; outbox, callback SID, pid binding, single death link and FdWatch wiring in the Android-only sources; AIDL dump = sources, `.hash`, `current` = V1 byte for byte without `.hash` and the generated NDK/Java module names it covers, frozen enum values = core, surface without trigger/unregister methods; Android.bp partitions, paths and process boundary; `.rc`; VINTF/FCM; sepolicy names, placement, gpio ioctls, no camera grants, neverallows = spec, header bound = policy; Android-only sources: no guessed ioctls/GPIOs, no display-power calls, fail-closed wiring, SID before `addService`; adapter contract: fixed variant names, defined list = `Android.bp`, every gate on fails the product build until its variant exists, bad gate values rejected (runs GNU make; skipped without it) |
