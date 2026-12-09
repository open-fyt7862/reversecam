# reversecam

Reverse-camera service for FYT 6315 (UIS7862) head units: watches the reverse-gear line, starts the TP2850 capture and shows the camera full screen, with a view process and an AIDL interface for apps.

Part of [open-fyt7862](https://github.com/open-fyt7862); developed in
[UIS7862_Headunit_Project](https://github.com/open-fyt7862/UIS7862_Headunit_Project), whose `kernel-5.15/specs/`
holds the specs linked below. Community project, not affiliated with FYT. Apache-2.0 (see `LICENSE`). No FYT code,
decompiler output or FYT binaries.

## Supported targets

| Target | Android | Kernel | Status |
|---|---|---|---|
| FYT 6315, LineageOS 22.2 and later | 15+ | Unisoc 5.15 (DCAM capture) | Host-tested; not built in AOSP or run on a unit yet |
| Mainline 6.18 / 7.x | — | — | Not planned yet: no Unisoc camera pipeline on mainline, so it needs a different capture backend |

`tests/android/` (static checks): the spec and fytmcud cross-checks need the parent's specs and the fytmcud repo. Set `REVERSECAM_SPECS_DIR` and `FYTMCUD_DIR`, or use this repo as the parent's `external/reversecam` submodule next to `external/fytmcud`; otherwise they are skipped.

## reversecam: portable core

Host-testable C++17 core of the reverse-camera service in
[`reverse-service.md`](https://github.com/open-fyt7862/UIS7862_Headunit_Project/blob/main/kernel-5.15/specs/reverse-service.md) (rev. 2). Nothing here talks to Android, binder,
SurfaceFlinger, DCAM, gpio-cdev, sysfs or libpower yet. Time, capture, GPIO, TP2850 status, frame delivery, the
compositor and PowerManager are injected, so the rules run under deterministic host tests in
[`tests/host/`](tests/host/).

**Status:** host-tested only. No value here comes from hardware. `gpio_chip_label` has no default (gate SE-3); the
TP2850 geometry and CSI link come from sysfs at run time; the DCAM counter field (RC-S1), the ioctl allowlist
(RV-IOC1), the heap branch (C-2-heap) and the pixel path (C-2) are not touched.

## What is implemented

| File | Spec | Content |
|---|---|---|
| `hal/Types.h` | §7 | `ReverseState`, `StateReason`, `Stats` with the frozen AIDL values; TP2850 status, CSI link, stream geometry |
| `hal/Interfaces.h` | §4 | `Clock` (BOOTTIME + MONOTONIC), `GpioLine`, `Tp2850Source`, `CaptureControl` (queue-only commands to the capture thread, FIFO results), `StateListener`, `WakeLock`, `AccInput` (`UNAVAILABLE` = fytmcud absent) |
| `hal/Config.{h,cpp}` | §4.1, §4.3, §8 | DT `/reverse-input` reader (missing node/property or unknown value → configuration fault; `video_signal` only with the bring-up flag); strict `reversecam.json` (unknown and trigger keys rejected, bounded values); TP2850 sysfs ABI parser |
| `hal/GpioRequest.{h,cpp}` | §4.1, RC-H5 | Chip by unique label, line by unique DT name, numeric names refused; `checkLineRequest` accepts exactly one line, `INPUT \| EDGE_RISING \| EDGE_FALLING` and the configured debounce |
| `hal/FlatJson.{h,cpp}` | §8 | Strict flat-object parser (string/int/bool, no nesting, no duplicates, ≤ 4 KiB) |
| `hal/Settings.{h,cpp}` | §7, §8, RC-H2 | Validation, mirror/rotation → `NATIVE_WINDOW_TRANSFORM_*`, crash-safe `SettingsStore` (stale tmp removed, `O_EXCL \| O_NOFOLLOW`, fsync, rename, dir fsync, symlink refused, corrupt → vendor defaults), `SettingsService` (invalid → `ILLEGAL_ARGUMENT`, nothing changes; never holds the reader mutex across I/O) |
| `hal/EventLog.{h,cpp}` | §8 | In-memory 2 × 64 KiB ring, one sanitised line per event with `CLOCK_BOOTTIME` ns |
| `hal/FrameValidator.{h,cpp}` | §4.4 K2, RC-H3 | Rules (a) after latest `STREAM_ON`, (b) counter advanced or strictly later completion when the counter is -1, (c) age ≤ 200 ms at send |
| `hal/FramePool.{h,cpp}` | §4.4 | 4 gralloc slots FREE → COPYING → HELD; client death frees all |
| `hal/FramePath.{h,cpp}` | §4.4 | Thread-safe path capture → pool → copy → final gate and age check → send. **Invariant:** after `closeGate()` returns no frame is sent until `openGate()`. Drops never block capture |
| `hal/StateMachine.{h,cpp}` | §4.3, §4.4, §6, RC-H1 | `INIT → IDLE → STARTING → STREAMING ⇄ NO_SIGNAL → STOPPING`, `RECOVER` (100/200/400/800/1000 ms, then 1 s), permanent `CONFIG_FAULT`; 1.5 s start timeout, 500 ms frame timeout, 500 ms buffer starvation, signal loss and standard/size change → stream off and restart, 1 s restart in `NO_SIGNAL`, 3 stream failures → `RECOVER`, capture progress 500 ms → `NO_SIGNAL` and 5 s → `FAULT`/`CAPTURE_STUCK` without abort, ACC-off release after `acc_off_release_ms` with the line ignored until ACC on, fytmcud absent = ACC on, resume detection (BOOTTIME − MONOTONIC > 1 s) → `RECOVER` → `INIT`, wake lock with 100 ms retry, 1 s keepalive, event log lines |
| `view/ViewInterfaces.h` | §5 | `Compositor` (connect, fresh client, show frame / no-signal / hide, completion by transaction id), `FrameReturner`, `PowerManagerClient` (wake lock, `isInteractive`, `wakeUp` only: no `goToSleep`, no power mode) |
| `view/ConsumerWatchdog.{h,cpp}` | §5.1 V1-V5, RC-H4 | reverseview's own decisions: V1 per-frame check, V2 500 ms, V3 HAL death / INIT after active (10 s → hidden, request released), V4 3 s keepalive loss, V5 fence stall → `DISPLAY_FAULT` (camera buffers stop, one no-signal on a fresh client, display request released, wake-up loop off, cleared by a completed post-fault transaction); SurfaceFlinger restart re-applies state from no-signal, never the last frame |
| `view/PowerRequest.{h,cpp}` | §5.2 | Bounded request: acquire when active and PowerManager is published, `isInteractive` every 100 ms, `wakeUp` at most every 500 ms, release on `OFF`, `ACC_OFF`, V3 limit, `DISPLAY_FAULT` |
| `view/RvSf1.{h,cpp}` | §5.1 V5, §11 RV-SF1 | The gate's pass rule over film/trace observations: black or fresh no-signal within 2.0 s, no direct display-power call, no camera image older than 200 ms afterwards |

Not implemented on purpose: AIDL and the binder services, `CallerAuth` (SID policy; the RC-H5 `CallerAuth` table
is still open), `DcamCapture` and `IoctlAllowlist.h` (wait for RC-S1 / RV-IOC1), the real `GpioLine`,
`Tp2850Source`, `DtReader`, libpower and fytmcud clients, `timerfd`/`main.cpp`, the `events.log` file writer, the
copy/deinterlace/NV21 path (C-2), the early-KMS fallback (§5.3), `reversecam-cli`, `.rc`, VINTF and sepolicy.

## Threads

| Thread | May call | Shared state |
|---|---|---|
| control | every `StateMachine` method, `FramePath::openGate/closeGate/snapshot` | — |
| capture | `FramePath::onStreamOn/onStreamOff/noteProgress/onDcamFrame`, then posts `CaptureResult` to control | FramePath mutex |
| binder pool | `FramePath::setClient/doneWithFrame/onClientDied`, `SettingsService::get/set`, forwards `reportPresented` to control | FramePath mutex, SettingsService mutexes |
| reverseview present | every `ConsumerWatchdog` method (binder and SurfaceFlinger callbacks are posted to it) | — |

`FrameSink::send` and the FramePath waker run under the FramePath mutex: they must only queue a oneway call or
write an eventfd. Lock order is SettingsService → nothing and FramePath → nothing (the frame path reads settings
before it takes its own mutex).

## Decisions taken where the spec leaves room (review these)

1. **Debounce stays in gpiolib.** The HAL adds no second software debounce (it would double the 30 ms of the §2
   edge budget). The host test models the gpiolib contract; RC-H5 checks the request carries `debounce_us`.
   Edge timestamps must be taken on `CLOCK_BOOTTIME` by the reader, since gpio-cdev stamps `CLOCK_MONOTONIC`.
2. **The capture thread's frame wait must be bounded** (well under 500 ms) and post progress when it times out.
   Otherwise "decoder locked but DCAM delivers nothing" reads as `CAPTURE_STUCK` instead of `STALE`. The progress
   watchdog runs only while a stream is commanded and TP2850 reports `signal=1`.
3. **`RECOVER` keeps the GPIO line** unless the line itself failed, so releasing reverse during a stuck ioctl
   still publishes `OFF` (otherwise the no-signal screen could stay up as long as the ioctl hangs). `INIT` still
   re-requests the line, which covers the §6 resume rule.
4. `INIT` (open) and `STOPPING` (stream off) give up after 5 s and go `RECOVER`/`CAPTURE_STUCK`. The spec gives no
   bound; `STOPPING` already publishes `OFF` on entry.
5. A failed `STREAM_ON` (or a `STREAM_ERROR`) is retried with a new generation as soon as the commands in flight
   have drained, also in `STARTING`; 3 in a row → `RECOVER`. `STREAM_ERROR` is an unsolicited event and never
   settles a pending command. The backoff index resets
   on the first valid frame, not on a successful `INIT`, so an open-then-fail loop keeps backing off.
6. In `NO_SIGNAL`, when the stream is off and `signal=1` with a known geometry returns, the stream starts at once
   rather than at the next 1 s slot. A running stream is restarted every 1 s.
7. A size larger than the DT maximum (§4.2), or `standard=unknown`, is never streamed and is logged once. If it
   appears under a running stream (even with `signal` still 1) the stream is stopped and restarted only once the
   geometry is usable again; host-side this no longer depends on XS-RV-5 alone.
8. A frame that passes every rule while no reverseview is registered counts as valid for the HAL's own state
   (`VALID_NO_CLIENT`); nothing is sent.
9. `present` is logged once per `LIVE` period and stale/drop bursts at most once per second, so the 128 KiB ring
   is not flooded at 30 fps.
10. **A HAL lost while `OFF` (binder death, or keepalive loss) stays hidden and never acquires the display
    request**, so a crash loop while parked cannot wake the screen. V3/V4 show no-signal only if reverse was
    active when the HAL was lost.
11. V3 (binder death, or `INIT` after an active state) ends when the HAL publishes any state other than `INIT`.
    After binder death, a frame from the newly connected instance that passes V1 is shown and restarts the 10 s
    limit. **V4 (keepalive lost, binder alive) refuses every frame and frames never extend its bound**: a hung
    HAL control thread whose capture thread still sends ends hidden, with the request released, 3 s + 10 s after
    its last state. Only a state message ends V4. The newest-`streamGen` memory resets on HAL death.
12. A replaced camera buffer is returned to the HAL only after the replacing transaction completes, so the HAL
    never copies into a buffer that may still be scanned out. On `DISPLAY_FAULT` or SurfaceFlinger death the shown
    buffer and every not-yet-latched predecessor are retained until a transaction submitted afterwards completes,
    or the HAL dies (then they are dropped, never returned). Transaction ids must increase across clients.
13. V5 counts 500 ms from the later of the last completed fence and the oldest waiting submission, so detection is
    ≤ 500 ms plus one frame period after a SurfaceFlinger stop. A fence later than 200 ms is logged.
14. In `DISPLAY_FAULT` hide/no-signal transactions are still submitted (only camera buffers stop), and the fault
    clears on completion of any transaction submitted after it, through the fresh client or after a
    SurfaceFlinger restart.
15. `reversecam.json` key names for the user-setting defaults are `default_mirror`, `default_rotation`,
    `default_deinterlace`, `default_fit`. Bounds: `debounce_us` 1…50 000, `frame_timeout_ms` 1…500,
    `max_frame_age_ms` 1…200, `acc_off_release_ms` 0…60 000, `kms_deadline_ms` 0…30 000. Sanity bounds on sysfs:
    size ≤ 4096×4096, lanes 1…8, mbps 1…10 000. GPIO line names are 1…31 printable bytes without spaces.
16. `setSettings` before `data_ready` and a failed write both return `IO_ERROR` and change nothing.
17. Mirror is applied before rotation: `transform = rotation bits XOR FLIP_H` (`NATIVE_WINDOW_TRANSFORM_*`
    applies flips before the 90° turn). Verify on the panel during G-CAM-2.
18. **Configuration fault** stays `FAULT`/`CONFIG_FAULT` for LibreHU's banner, but reverseview treats it as hidden
    with no display request unless the same HAL instance had already shown an active reverse (STARTING, LIVE or
    NO_SIGNAL). `FAULT` with any other reason is a reverse (the HAL publishes it only while reverse is wanted) and
    shows no-signal. The ACC bound applies in `CONFIG_FAULT` too: after `acc_off_release_ms` the fault is
    republished with reason `ACC_OFF`, and ACC on republishes `CONFIG_FAULT`. reverseview releases on reason
    `ACC_OFF` in every state. With no vendor file the bound is 0 (release at once). §4.3 and §5.2 disagree here;
    this is the reading that cannot cover the UI. Spec decision needed.
19. **The consumer shows frames only while the HAL state is `STARTING` or `LIVE`.** In `NO_SIGNAL` even fresh
    frames are returned unshown, matching the §4.3 display column; the HAL publishes `LIVE` itself on a valid frame.
20. The resume check runs before every input (edge, TP2850 change, ACC, capture result, timer), so an edge that
    arrives after a suspend never streams the pre-suspend geometry.
21. `nextDeadlineNs()` only contains deadlines `onTimer()` can act on (no restart deadline while a command is in
    flight or the geometry is unusable, no `RECOVER` deadline while the capture thread has not answered), so a
    timerfd loop never fires at `now` repeatedly. The wake-lock retry is scheduled whenever the lock is wanted,
    `STOPPING` included.
22. Stream generations run 1…INT32_MAX and wrap to 1; frame ids wrap too and skip ids a client still holds.
    reverseview keeps only the newest generation, so a wrap (2³¹ restarts) would need a new HAL instance.
23. `settings.json` is opened `O_NONBLOCK` and must be a regular file (a FIFO or directory loads the defaults).
24. `FIRST_FRAME` after `NO_SIGNAL` is logged `since=no_signal` with the latency from the `NO_SIGNAL` entry;
    `Stats.lastFirstFrameNs` is the first frame after the edge only.

## Tests

```bash
tests/host/run_tests.sh                  # ASan + UBSan, no CMake needed
SANITIZE=thread tests/host/run_tests.sh  # TSan; the thread_* tests matter here
CXX=g++-16 SANITIZE=none tests/host/run_tests.sh
cmake -S tests/host -B /tmp/reversecam-cmake && cmake --build /tmp/reversecam-cmake \
  && ctest --test-dir /tmp/reversecam-cmake --output-on-failure
```

| File | Gate |
|---|---|
| `test_state_machine.cpp` | RC-H1 (every §4.3 transition, 499/501 ms gap, bounce, release during `STARTING`, 3 failures and backoff, standard/size change, starvation, capture stall 500 ms / 5 s, ACC off 10 s, fytmcud absent, suspend/resume, configuration fault) |
| `test_frames.cpp` | RC-H3, pool, gate invariant under threads |
| `test_settings.cpp` | RC-H2 |
| `test_config.cpp` | RC-H5 (DtConfig, GPIO request), vendor config, TP2850 ABI, JSON, event log |
| `test_view.cpp` | RC-H4 (V1-V5, V3 10 s, power request), RV-SF1 rule |
| `test_integration.cpp` | producer and consumer on one clock: K2 end to end, HAL death, no stale image after detection, hung HAL control thread, configuration fault |
| `test_review.cpp` | one regression per finding of the 2026-12-09 host-core review (each was checked to fail with its fix reverted) |

Device gates the host core cannot close (from the review): RV-SF1 may fail on a unit whose PowerManager
screen-off timeout is "never", since reverseview only releases its request; RC-F1's frozen test pattern with an
advancing DCAM counter is undetectable without a content or overlay check; RV-PM1, RV-IOC1, C-2, C-2-heap, RC-S1,
XS-RV-5, BOOTTIME edge stamps, a bounded DCAM frame wait and the G-MCU-2 power cut are all still open.

Still to do: `CallerAuth` (RC-H5), the "stalled present thread" case of RC-H4 (a stopped present thread runs no
code, so only RC-F1 on the device can check it), and replay of real RC-S1 traces once they exist.
