# Android 4.3 Runtime Port for BlackBerry PlayBook

Research, compatibility shims, and bring-up notes for running BlackBerry 10's Android 4.3 (API 18) runtime from the BlackBerry Leap (BB10 10.3.3.3216, `sys.android=10.3.3.213`) on the 2011 BlackBerry PlayBook (Tablet OS 2.1.0.1917, stock Android 2.3.3 / API 10, pure-Java only).

> **Clean-room / copyright note:** This directory contains **only our own original C shims, Python build/patching scripts, and engineering notes**. No BlackBerry firmware, Android runtime binaries, libraries, or APKs are committed to this repository. To reproduce any step, extract the `sys.android` package from your own archived BB10 10.3.3 firmware image (see [../../leap/README.md](../../leap/README.md)).

## Current status

- **Phase 0 (Linking & CLI bring-up): Done and verified on PlayBook hardware.**
- **Phase 1 (Core daemons, headless Android 4.3 framework, ARMv7 NDK `.so` execution): Done and verified on PlayBook hardware.**
- **Phase 2 (Display, `SurfaceFlinger`, SGX540 hardware GLES, full boot, APK rendering): Core milestone verified on hardware** (full Android 4.3 boot with 60+ Binder services, `BOOT_COMPLETED`, hardware PowerVR SGX 540 `SurfaceFlinger` + `OpenGLRenderer`, and pixel-verified 1024x600 Android 4.3 Calculator render). Remaining in Phase 2: host QNX `screen` parent window (so `android.framebuffer` `SCREEN_CHILD_WINDOW` appears on the physical LCD with live touch input) and verifying third-party APK install/launch (`pm install` + `/data/app-lib` perms).
- **Phase 3 (Audio HAL, launcher/APK UX, 1 GB RAM tuning): Not started.**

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
| **`init` property files & `installd` `chown`** | `init` skips `default.cfg` / `build.cfg` if group/world-writable (`0777`), leaving `ro.build.version.sdk=0` (causing `PackageManager` to reject system APKs). `installd` runs as `android_root` (QNX UID 800, mapped to 0 by `libbionic`), so `chown` to app UIDs fails `EPERM` on QNX6FS. | Set `0644` `0:0` on `.cfg` files; interposed `chown`/`lchown`/`fchown`/`chmod` in `libbb10_compat.so.1` to relax `/data/data/*` dir permissions (`0777`) when `chown` hits `EPERM` under UID `0`/`800`. |
| **No `SYSCALL_EMU` kernel flag** | `androidloader` logs `Failed to enable SYSCALL_EMU thread flag: Invalid argument` on PlayBook's kernel. | Normal ARMv7 NDK `.so` libraries that call Bionic `libc.so` work in userspace through `libchost.so` (verified below). NDK code that executes raw inline ARM `SVC #0` Linux syscalls directly will fail without kernel support. |

### 3. Hardware verification log (Phases 0, 1, and 2)

- **Eager linking (`LD_BIND_NOW=1`):** Passed on `dalvikvm`, `app_process`, `dexopt`, and `logcat`.
- **Android 4.3 Dalvik VM 1.6.0 (ARMv7-A NEON JIT):** Executed real `am.jar` and `pm.jar` Java bytecode on PlayBook.
- **Core daemons:** All 5 BB10 daemons (`lowmemorykiller`, `android_resmgr`, `epolld`, `logd`, `binder`) ran stably together, serving `/dev/binder`, `/dev/alarm`, `/dev/android/{epoll,eventfd,lowmemorykiller}`, `/dev/log/*`, and `/proc/cpuinfo`, with zero `dup_chid` Binder FD errors.
- **Full Android 4.3 boot (`BOOT_COMPLETED`):** `init` -> `servicemanager` -> `installd` -> `keystore` -> `mediaserver` -> `zygote` (2,878 classes preloaded in 4.0 s) -> `system_server` booted with 60+ live Binder services (`SurfaceFlinger`, `window`, `input`, `input_method`, `activity`, `package`, `display`, `power`, `audio`, `sensorservice`, `wifi`, `connectivity`, etc.), 9 real PlayBook hardware sensors, and `Displayed com.qnx.android.app.launcher/.LaunchActivity`.
- **Hardware PowerVR SGX 540 rendering (pixel-verified):** `SurfaceFlinger` acquired PlayBook's 1024x600 60 Hz display (`PowerVR SGX 540`, `OpenGL ES-CM 1.1` / `GLES 2.0`, `gralloc_module SGX`, 170 DPI) and posted 417 frames (256 Mpixels). Launched Android 4.3 Calculator (`com.android.calculator2/.Calculator`) via `am start` as `800:10044`, initialized hardware `OpenGLRenderer`, and visually verified crisp 1024x600 Calculator frames (including blinking cursor and BB10 back-bar) directly from `/dev/screen/<pid>/win-12/win-12-{1,2}.bmp`. Memory during Calculator run: `zygote` 36 MB, `system_server` 39 MB, `com.android.calculator2` 38 MB, ~96 MB free RAM remaining out of 1024 MB.
- **ARMv7 Android NDK execution:** `test_ndk` loaded VLC 3.7.1's `lib/armeabi-v7a/libc++_shared.so` through BB10's `smart_dlopen` + Bionic `libc.so` + `libchost.so` and executed `__cxa_demangle("_ZN7android14SurfaceFlinger4initEv")` -> `"android::SurfaceFlinger::init()"` (`status=0`).

## What is left to do

### Phase 2 (remaining)
1. **Visible host window + live touch input:** `libframebuffer_screen.so` creates `android.framebuffer` as a `SCREEN_CHILD_WINDOW` (`parent = (none)`, `status = WIN_STATUS_INVISIBLE`), so PlayBook's Home Screen covers it until attached to a visible parent window group (`pb-android-player-application-window`, using the same `screen_join_window_group` host-shell pattern proven in `PB Browser`).
2. **Third-party APK sideloading & NDK APK render:** Ensure `/data/app-lib` is writable (`chmod 777 /var/bb10rt/data/app-lib`) before boot, verify `pm install` + launch of third-party Android 4.3 APKs (including an ARMv7 NDK APK such as VLC), and fix any `libinput.so` touch-event bridging inside the host shell.

### Phase 3 (after Phase 2 passes)
- Audio output (`libaudio_manager.so.1` shim over PlayBook's `libasound.so.2` or ALSA Android 4.3 audio HAL).
- Standalone APK launcher / installer UI (or `/pps/services/android/*` bridge to PlayBook's navigator) + Wi-Fi PPS bridge (`/pps/services/networking/interfaces/wlan0`).
- RAM tuning for 1 GB PlayBook (disable unused telephony/NFC/BT/PIM boot receivers and tune Dalvik heap limits so `BOOT_COMPLETED` does not spike memory).

## Files in this directory

| File | Purpose |
|---|---|
| `build_shims.py` | Cross-compiles all 18 shims/stubs + `bb10_exec` + `test_ndk` into `out/` (git-ignored) |
| `patch_rel32.py` | Pre-resolves the 24 intra-DSO `R_ARM_REL32` relocations in 6 BB10 `.so` files into `out/patched_syslib/` |
| `src/bb10_exec.c` | Grants inheritable QNX `PROCMGR_ADN_NONROOT` abilities before exec |
| `src/test_ndk.c` | Loads and invokes a symbol in an ARMv7 Android NDK `.so` via `libsmartdl.so` |

## Reproduce Phases 0 and 1

Prerequisites: PlayBook rooted over USB (`ssh playbook`), Psyden GCC 9.3 toolchain in `../sdk/psyden-gcc9/playbook-gcc9/`, and the Leap BB10 10.3.3 `sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native` tree extracted locally (default path expected by `patch_rel32.py`: `../analysis/bb10rt/bb10-apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/lib`).

```sh
# 1. Build shims, stubs, and helper binaries
python3 playbook/android-runtime/build_shims.py

# 2. Patch the 6 BB10 libraries with R_ARM_REL32 text relocations
python3 playbook/android-runtime/patch_rel32.py
```

Stage `native/`, `out/shims/`, `out/patched_syslib/`, and `out/bin/*` into `/var/bb10rt/` on the PlayBook, put `/var/bb10rt/shims` before `/var/bb10rt/native/system/lib` on `LD_LIBRARY_PATH`, and set `LD_PRELOAD=/var/bb10rt/shims/libbb10_compat.so.1`.
