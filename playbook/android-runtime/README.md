# Android 4.3 Runtime Port for BlackBerry PlayBook

Research, compatibility shims, and bring-up notes for running BlackBerry 10's Android 4.3 (API 18) runtime from the BlackBerry Leap (BB10 10.3.3.3216, `sys.android=10.3.3.213`) on the 2011 BlackBerry PlayBook (Tablet OS 2.1.0.1917, stock Android 2.3.3 / API 10, pure-Java only).

> **Clean-room / copyright note:** This directory contains **only our own original C shims, Python build/patching scripts, and engineering notes**. No BlackBerry firmware, Android runtime binaries, libraries, or APKs are committed to this repository. To reproduce any step, extract the `sys.android` package from your own archived BB10 10.3.3 firmware image (see [../../leap/README.md](../../leap/README.md)).

## Current status

- **Phase 0 (Linking & CLI bring-up): Done and verified on PlayBook hardware.**
- **Phase 1 (Core daemons, headless Android 4.3 framework, ARMv7 NDK `.so` execution): Done and verified on PlayBook hardware.**
- **Phase 2 (Live 1024x600 physical LCD, hardware SGX540 GLES, input, third-party & ARMv7 NDK APK sideloading): Done and verified on PlayBook hardware.**
  - Clean-room PlayBook `.bar` host window (`android43-host.bar`, `com.local.android43`) displays `SurfaceFlinger` (`android.framebuffer`) fullscreen (`WIN_STATUS_FULLSCREEN`, `60 fps`, hardware PowerVR SGX 540) on the physical 1024x600 LCD, verified via `screen_read_display` (`pb_grab`).
  - Physical multitouch verified on the PlayBook glass: implemented QNX 6.6's missing `screen_notify()` + `screen_get_event()` 64-event ring-buffer bridge in `libbb10_compat.so.1` (blocking watcher thread + `MsgSendPulse` wakeup), restoring live finger taps on Calculator directly on the tablet.
  - Third-party APK sideloading verified via `pm install`: **Chroma Doze 4.4** (`net.pmarks.chromadoze_30.apk`, Android 4.0+ AndroidX AppCompat) installed and rendered live on the physical LCD; **VLC 3.7.1** (`org.videolan.vlc_13070105.apk`, 45 MB, 6-file MultiDex, 4 ARMv7 NDK `.so`s totaling 44.4 MB) installed, extracted `libc++_shared.so`, `libvlc.so` (38.4 MB), `libvlcjni.so`, and `libmla.so` (5.3 MB), initialized 373 native VLC plugins + ARM NEON FPU + Lua + SQLite MediaLibrary, and rendered its onboarding screen live on the physical LCD (note: `MainActivity` hit a `SIGSEGV` after tapping `SKIP`).
  - 1 GB RAM tuning verified: lowering `ro.qnx.vm.heapgrowthlimit*` (`128m-384m` -> `48m`) and `ro.qnx.vm.heapsize*` (`128m-384m` -> `64m`) leaves **331-500 MB free RAM** with Android 4.3 + apps running (up from OOM `fork()`/`pthread_create()` `EAGAIN` exhaustion).
- **Phase 3 (Audio HAL, Wi-Fi PPS bridge, standalone launcher UX, physical-touch polish): Not started.**

## Why this is feasible

Earlier static ELF analysis ([../analysis/bb10rt/unresolved.txt](../analysis/bb10rt/unresolved.txt)) showed that the Leap's Android 4.3 runtime shares the same QNX microkernel packaging (`sys.android.gYABgKAOw1czN6neiAT72SGO.ns`), ARMv7/NEON ABI, and `init.cfg` / `start-android-core.sh` architecture as the PlayBook's 2.3 runtime, and even still ships `gralloc.SGX.so` (from the OMAP4470 Z10, same PowerVR SGX family as PlayBook's OMAP4430/SGX540).

Live hardware testing revealed a further advantage: PlayBook Tablet OS 2.1.0.1917 already runs a **QNX 6.6.0 kernel** (`2014/03/19`), and BB10's ARMv7 Android NDK `.so` support is implemented in userspace (`libsmartdl.so` -> `linker` -> Bionic `libc.so` -> `libchost.so` -> QNX `libc.so.3`).

## Methodology

Everything is staged in `/var/bb10rt/` on a rooted PlayBook and tested using `LD_LIBRARY_PATH`, `LD_PRELOAD`, and RAM-only QNX process-manager symlinks (`ln -sPf`). Nothing in `/apps` or `/base` is modified, so a reboot returns the tablet to stock 2.1.

Work is gated into four fail-fast phases so the highest-risk unknowns (dynamic linking, QNX kernel syscalls, Dalvik/NDK, then display/EGL) are proven before building peripheral HALs:

1. **Phase 0 (Link & CLI smoke tests):** Satisfy all 17 missing BB10 shared libraries and 353 unresolved symbols with minimal shims/stubs, verify eager `LD_BIND_NOW=1` loading on PlayBook hardware, and run Android 4.3 `dalvikvm` bytecode.
2. **Phase 1 (Core daemons, headless framework, NDK `.so`):** Start all 5 BB10 core daemons (`lowmemorykiller`, `android_resmgr`, `epolld`, `logd`, `binder`), boot `init` -> `servicemanager` -> `zygote` -> `system_server` headlessly, and load + execute code from a real ARMv7 Android NDK `.so`.
3. **Phase 2 (Display, `SurfaceFlinger`, input, APK render):** Bridge `libscreen.so.1` property/session gaps (`SCREEN_PROPERTY_DPI`, session creation), bring up SGX540 or software `libEGL` + `SurfaceFlinger`, fix `installd`/`keystore` `/data` permissions, boot to `sys.boot_completed=1`, and render an APK on screen with touch input.
4. **Phase 3 (Usability & integration):** Audio shim/HAL over PlayBook's `libasound.so.2`, APK launcher UX, and RAM tuning for PlayBook's 1 GB ceiling.

## Completed work and verified hardware findings

### 1. Missing libraries and symbols (353/353 resolved)

`build_shims.py` cross-compiles 18 QNX ARMv7 shared libraries (linked with `-static-libgcc` so they depend only on PlayBook's system libs):

- **`libslog2.so.1`**: Working QNX slog2 implementation logging to `/var/bb10rt/logs/slog2.log` (and optional stderr via `BB10RT_SLOG2_STDERR=1`). Because 235 of the 236 BB10 ELFs link `libslog2.so.1`, it also carries `DT_NEEDED: libbb10_compat.so.1` so every BB10 process pulls in compatibility shims automatically.
- **`libbb10_compat.so.1`**: Provides missing symbols from PlayBook's existing system libraries (`procmgr_timer_tolerance`, `arc4random`, pipe-backed `inotify_*`, `_FSinx`, `pps_decoder_push_array`, `__aeabi_idiv0`, `__aeabi_ldiv0`, `slogf`, `forensics_logworthy_async`, `posix_madvise(5)` emulation, plus logged stubs for newer `libscreen`/`libasound`/`libcamapi`/`msgserver` calls).
- **16 stub `.so` libraries**: Clean `ENOSYS` stubs for hardware/BB10 services not needed for bring-up (`libbtapi`, `libbb_a11y_*`, `liblocation_manager`, `libgeo_search`, `libnfc`, `libaudio_manager`, `libPushService`, `libpng16`, `libresarb`, `libtrackpad_converter`, `libcontext`, `libsensor`, `libVoiceServices`, `libcsm`, `libtracelog`).

### 2. Real PlayBook vs BB10 gaps uncovered and solved on hardware

| Gap | Root cause | Fix / status |
|---|---|---|
| **`R_ARM_REL32` text relocations** | PlayBook's `ldqnx` rejects `R_ARM_REL32` (24 entries across `libdvm.so`, `libcrypto.so`, `libvorbisidec.so`, and 3 Stagefright software codecs). | All 24 entries target symbols inside the same `.so`, so `(S + A - P)` is load-base invariant. `patch_rel32.py` pre-resolves all 24 entries statically, compacts `.rel.dyn`, and strips `DT_TEXTREL`. |
| **QNX non-root abilities + Binder FD passing** | Daemons (`epolld`, `binder`, `init`) drop to non-root Android UIDs before `resmgr_attach()` or Binder cross-process FD passing (`MsgSend to dup_chid`). Missing `PROCMGR_AID_KEYDATA` (30) broke all `BitTube` / `InputChannel` / `GraphicBuffer` FD transfers with `EPERM`. | `src/bb10_exec.c` grants inheritable `PROCMGR_ADN_NONROOT` for all PlayBook kernel abilities (`0..41`, including `KEYDATA=30`) via `procmgr_ability()` before `execvp()`. Confirmed 0 `dup_chid` errors afterward. |
| **`posix_madvise(..., 5)` missing** | Dalvik's `dvmHeapBitmapZero()` and `dvmHeapSource` call BB10's QNX extension `posix_madvise(addr, len, 5)` (`POSIX_MADV_DISCARD`) to discard and zero-fill anonymous pages. PlayBook's kernel returns `EINVAL`, leaving stale GC mark bits that crash `scanObject()` (`libdvm.so+0x412e4`) on heap string data during `ZygoteInit`. | Emulated `advice == 5` in `libbb10_compat.so.1` using `mmap(..., PROT_READ\|PROT_WRITE, MAP_PRIVATE\|MAP_ANON\|MAP_FIXED, -1, 0)` (releases RAM and guarantees demand-zero) loaded via `LD_PRELOAD`. |
| **`SCREEN_PROPERTY_DPI` (`115`) unsupported** | `libframebuffer_screen.so` queries `screen_get_display_property_iv(disp, 115, &dpi)`, which PlayBook's `libscreen.so.1` rejects with `ENOTSUP` (48). | Interposed `screen_get_display_property_iv` in `libbb10_compat.so.1` to return `170` DPI (PlayBook's physical 7" 1024x600 density) when `pname == 115`. |
| **`GRAPHICS_ROOT` & SGX540 EGL** | SSH shells lack PlayBook's boot `GRAPHICS_ROOT`, causing `libEGL.so` to fail with `load_driver: error enumerating displays`. | Exported `GRAPHICS_ROOT=/usr/lib/graphics/omap4430` in `init.cfg`. PlayBook's own `graphics.conf` already defines `gralloc-module = SGX` and `libIMGegl.so` / `libImgGLESv1_CM.so` / `libImgGLESv2.so`, so `SurfaceFlinger` and `OpenGLRenderer` initialized hardware PowerVR SGX 540 cleanly. |
| **`init` property files, `installd` `chown`, & `dalvik-cache` `flock`** | `init` skips `default.cfg` / `build.cfg` if group/world-writable (`0777`), leaving `ro.build.version.sdk=0`. `installd` runs as `android_root` (QNX UID 800, mapped to 0 by `libbionic`), so `chown`/`fchown` to app UIDs fails `EPERM` on QNX6FS, leaving `/data/app-lib` unwriteable (`INSTALL_FAILED_INTERNAL_ERROR`) and `/data/dalvik-cache/*.dex` mode `0644` owned by `800` (causing `Can't lock dex cache` / `ClassNotFoundException` in third-party apps). | Set `0644` `0:0` on `.cfg` files; interposed `chown`/`lchown`/`fchown`/`chmod`/`fchmod` in `libbb10_compat.so.1` to widen `/data/data/*`, `/data/user/*`, `/data/app*` dirs to `0777` and `/data/dalvik-cache/` files to `0666` under UID `0`/`800`. |
| **Hidden `SCREEN_CHILD_WINDOW` behind PlayBook Home Screen** | `libframebuffer_screen.so` creates `android.framebuffer` as a `SCREEN_CHILD_WINDOW` (`type=1`, `parent=(none)`), which PlayBook's `sys.navigator` keeps `WIN_STATUS_INVISIBLE` behind the Home Screen. | Built a minimal PlayBook native `.bar` host app (`src/android43_host.c`, `package_bar.py`) that creates `SCREEN_APPLICATION_WINDOW` group `android43-host-group` and writes `/tmp/android43_group`. Interposed `screen_create_window_type` in `libbb10_compat.so.1` to call `screen_join_window_group` so `android.framebuffer` attaches as a visible fullscreen child (`WIN_STATUS_FULLSCREEN`, `z=5`). |
| **1 GB RAM OOM (`fork()` / `pthread_create()` `EAGAIN`)** | BB10's `init.cfg` sets `ro.qnx.vm.heapgrowthlimit` to `128m-384m` and `ro.qnx.vm.heapsize` to `128m-384m` (for 2 GB BB10 phones). QNX Neutrino does not overcommit anonymous mappings, so 5+ Dalvik VMs booting together exhausted PlayBook's 1024 MB RAM (`fork() failed` in Zygote, `pthread_create failed: Resource temporarily unavailable` in `system_server`). | Lowered `ro.qnx.vm.heapgrowthlimit*` to `48m` and `ro.qnx.vm.heapsize*` to `64m` in `init.cfg` and `default.cfg`. All 8+ Android processes boot cleanly with **331-500 MB free RAM** remaining. |
| **`lowmemorykiller` daemon-mode shutdown** | Without BB10's Android navigator wrapper, `QNXNavigatorClient` enters `daemon` mode when idle or between apps and `lowmemorykiller` runs `oomAdjShutdown()`, killing `init` (`oom_adj -17`) and tearing down the runtime after ~3-5 minutes. | Disabled `lowmemorykiller` in `start.sh` for standalone `android43_host` mode; Android 4.3 boots and runs indefinitely without it. |
| **Missing `screen_notify()` (physical touch unresponsive)** | QNX Screen delivered `SCREEN_EVENT_MTOUCH_TOUCH`/`MOVE`/`RELEASE` into `system_server`'s context, but BB10's `libinput.so` relies on QNX 6.6's `screen_notify(ctx, 3, NULL, &sigev)` to wake its `MsgReceive()` loop before draining `screen_get_event(ctx, ev, 0)`. PlayBook's QNX 6.5 `libscreen.so.1` lacks `screen_notify()`, so a no-op stub left `libinput.so` sleeping forever. | Implemented `screen_notify()` + interposed `screen_get_event()` in `libbb10_compat.so.1`: one detached watcher thread blocks in PlayBook's real `screen_get_event(ctx, tmp, -1ULL)` (0% idle CPU), pushes the flat 96-byte `screen_event` into a 64-entry ring buffer, and fires `MsgSendPulse()` with the caller's `sigevent`. Confirmed live physical finger taps work directly on Calculator. |
| **No `SYSCALL_EMU` kernel flag** | `androidloader` logs `Failed to enable SYSCALL_EMU thread flag: Invalid argument` on PlayBook's kernel. | Normal ARMv7 NDK `.so` libraries calling Bionic `libc.so` work in userspace through `libchost.so` (verified with VLC 3.7.1's `libc++_shared.so`, `libvlc.so`, `libvlcjni.so`, `libmla.so`). NDK code executing raw inline ARM `SVC #0` Linux syscalls directly will fail without kernel support. |

### 3. Hardware verification log (Phases 0, 1, and 2)

- **Eager linking (`LD_BIND_NOW=1`):** Passed on `dalvikvm`, `app_process`, `dexopt`, and `logcat`.
- **Android 4.3 Dalvik VM 1.6.0 (ARMv7-A NEON JIT):** Executed real `am.jar` and `pm.jar` Java bytecode on PlayBook.
- **Core daemons:** All 5 BB10 daemons (`lowmemorykiller`, `android_resmgr`, `epolld`, `logd`, `binder`) ran stably together, serving `/dev/binder`, `/dev/alarm`, `/dev/android/{epoll,eventfd,lowmemorykiller}`, `/dev/log/*`, and `/proc/cpuinfo`, with zero `dup_chid` Binder FD errors.
- **Full Android 4.3 boot (`BOOT_COMPLETED`):** `init` -> `servicemanager` -> `installd` -> `keystore` -> `mediaserver` -> `zygote` (2,878 classes preloaded in 4.0 s) -> `system_server` booted with 60+ live Binder services (`SurfaceFlinger`, `window`, `input`, `input_method`, `activity`, `package`, `display`, `power`, `audio`, `sensorservice`, `wifi`, `connectivity`, etc.), 9 real PlayBook hardware sensors, and `Displayed com.qnx.android.app.launcher/.LaunchActivity`.
- **Hardware PowerVR SGX 540 live physical LCD rendering (pixel-verified):** `android43_host` (`com.local.android43`, installed as `android43-host.bar` and launched via `/pps/system/navigator/control` `msg::launchApp`) became active and fullscreen (`visible:1`). `SurfaceFlinger` joined `android43-host-group` (`screen_join_window_group -> 0`, `android.framebuffer` `status = WIN_STATUS_FULLSCREEN`, `parent = win-2`, `PowerVR SGX 540`, `OpenGL ES-CM 1.1` / `GLES 2.0`, `gralloc_module SGX`, 1024x600 @ 60 Hz, 170 DPI). Direct physical display captures via `pb_grab` (`screen_read_display`) pixel-verified:
  - **Android 4.3 Calculator (`com.android.calculator2/.Calculator`):** Rendered live at 1024x600 and responded to both injected taps (`7 + 8 = 15`, `CLR`) and live physical finger taps on the PlayBook glass through our `screen_notify()` bridge.
  - **Chroma Doze 4.4 (`net.pmarks.chromadoze_30.apk`):** Third-party Android 4.0+ AndroidX AppCompat APK installed via `pm install` (`Success`) and rendered its full-color 30-band equalizer UI live at 1024x600 (`Displayed +1s787ms`, `477 MB` free RAM).
  - **VLC 3.7.1 (`org.videolan.vlc_13070105.apk`, 45 MB, ARMv7 NDK):** Installed via `pm install` (`Success`), extracted all 4 ARMv7 native libraries into `/data/app-lib/org.videolan.vlc-1/` (`libc++_shared.so` 0.55 MB, `libmla.so` 5.32 MB, `libvlc.so` 38.40 MB, `libvlcjni.so` 0.08 MB), completed 6-file MultiDex `dexopt`, loaded all 4 NDK libraries inside Dalvik, initialized `VLC media player 3.0.23 Vetinari` (`373 modules`, `CPU has capabilities ARM_NEON FPU`, Lua scripts, and C++ SQLite MediaLibrary discoverer), and rendered `OnboardingActivity` live on the physical PlayBook LCD (`387 MB` free RAM). Tapping `SKIP` transitioned to `MainActivity`, which then hit a `SIGSEGV` (`signal 11`) right after `W/PathParser` during UI vector drawing.
- **Standalone ARMv7 Android NDK test:** `test_ndk` loaded VLC 3.7.1's `lib/armeabi-v7a/libc++_shared.so` through BB10's `smart_dlopen` + Bionic `libc.so` + `libchost.so` and executed `__cxa_demangle("_ZN7android14SurfaceFlinger4initEv")` -> `"android::SurfaceFlinger::init()"` (`status=0`).

## What is left to do

### Phase 3 (next)
1. **Audio output:** Implement `libaudio_manager.so.1` shim over PlayBook's `libasound.so.2` (or wire Android 4.3's ALSA audio HAL) so apps like Chroma Doze and VLC play sound through PlayBook speakers.
2. **Wi-Fi PPS bridge & standalone launcher UX:** Bridge PlayBook's `/pps/services/networking/interfaces/ti0` to `/pps/services/networking/interfaces/wlan0` (currently `WifiNative` logs missing `wlan0`), and add an in-tablet Android 4.3 start/stop + app launcher flow inside `android43_host` so SSH is not required to switch apps.
3. **Investigate VLC `MainActivity` `SIGSEGV` & test more ARMv7 NDK APKs:** Check whether `MainActivity`'s crash after `W/PathParser` is Skia/OpenGLRenderer or `libmla.so`, and test Firefox 68 (`org.mozilla.fennec_fdroid_689400.apk`) and Open Camera (`net.sourceforge.opencamera_90.apk`).

## Files in this directory

| File | Purpose |
|---|---|
| `build_shims.py` | Cross-compiles all 18 shims/stubs + `bb10_exec`, `test_ndk`, `android43_host`, and `pb_grab` into `out/` (git-ignored) |
| `patch_rel32.py` | Pre-resolves the 24 intra-DSO `R_ARM_REL32` relocations in 6 BB10 `.so` files into `out/patched_syslib/` |
| `package_bar.py` | Packages `out/bin/android43_host` and a generated 86x86 icon into `out/android43-host.bar` (`com.local.android43`) |
| `src/bb10_exec.c` | Grants inheritable QNX `PROCMGR_ADN_NONROOT` abilities (`0..41`, including `KEYDATA=30`) before exec |
| `src/android43_host.c` | Minimal PlayBook BPS + QNX Screen parent window (`android43-host-group`) that hosts `SurfaceFlinger`'s child window fullscreen on the physical LCD |
| `src/pb_grab.c` | Captures PlayBook's physical 1024x600 display to a raw P6 PPM file via `screen_read_display()` |
| `src/test_ndk.c` | Loads and invokes a symbol in an ARMv7 Android NDK `.so` via `libsmartdl.so` |

## Reproduce Phases 0, 1, and 2

Prerequisites: PlayBook rooted over USB (`ssh playbook`), Psyden GCC 9.3 toolchain in `../sdk/psyden-gcc9/playbook-gcc9/`, and the Leap BB10 10.3.3 `sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native` tree extracted locally (default path expected by `patch_rel32.py`: `../analysis/bb10rt/bb10-apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/lib`).

```sh
# 1. Build shims, stubs, and helper binaries
python3 playbook/android-runtime/build_shims.py

# 2. Patch the 6 BB10 libraries with R_ARM_REL32 text relocations
python3 playbook/android-runtime/patch_rel32.py

# 3. Package the PlayBook host window BAR (out/android43-host.bar)
python3 playbook/android-runtime/package_bar.py
```

Stage `native/`, `out/shims/`, `out/patched_syslib/`, and `out/bin/*` into `/var/bb10rt/` on the PlayBook (with `ro.qnx.vm.heapgrowthlimit*` = `48m` and `ro.qnx.vm.heapsize*` = `64m` in `init.cfg`, and `lowmemorykiller` disabled). Install `out/android43-host.bar` via PlayBook's `sud` PPS installer, `chmod 750 /apps/com.local.android43.testEAndroid43HostArmV7a001/native/android43_host`, launch it via `/pps/system/navigator/control` (`msg::launchApp`), point `/system` and `/data` to `/var/bb10rt/` via `ln -sPf`, and boot Android 4.3 with `/var/bb10rt/shims` first on `LD_LIBRARY_PATH` and `LD_PRELOAD=/var/bb10rt/shims/libbb10_compat.so.1`.
