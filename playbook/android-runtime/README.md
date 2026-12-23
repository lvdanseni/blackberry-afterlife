# Android 4.3 Runtime Port for BlackBerry PlayBook

This directory contains the clean-room QNX shims, hardware video decoder plugin, host app, home launcher, and build scripts that run **BlackBerry 10's Android 4.3 (API 18) runtime** (extracted from BlackBerry 10.3.3.3216) on the **2011 BlackBerry PlayBook** (Tablet OS 2.1.0.1917).

> **Clean-room / copyright note:** This directory contains **only our own original C shims, Java launcher, and Python/shell build scripts**. No BlackBerry firmware, Android runtime binaries, libraries, or APKs are committed here. To deploy, extract the `sys.android` package from your own archived BB10 10.3.3 firmware image (see [../../leap/README.md](../../leap/README.md)).

![PlayBook-styled dynamic Android 4.3 Home Launcher running live at 1024x600 on the 2011 BlackBerry PlayBook](../images/android43-launcher.png)

![Android 4.3 top-bezel swipe Controls menu with Home, Close App, Back, Keyboard, Portrait/Landscape rotation lock, Volume controls, and Stop Android](../images/android43-controls.png)

---

## What works on PlayBook hardware

Everything runs out of `/var/bb10rt/` using `LD_LIBRARY_PATH`, `LD_PRELOAD`, and RAM-only QNX pathspace symlinks. Nothing in `/apps` or `/base` is modified, so a reboot returns the tablet to stock Tablet OS 2.1.

| Feature | Status | Details |
| --- | --- | --- |
| **Display & GPU** | Working | Fullscreen 1024x600 @ 60 Hz on physical LCD via hardware PowerVR SGX 540 (`SurfaceFlinger` + `OpenGLRenderer`), automatic host reattach across card close/reopen |
| **Launcher & Controls** | Working | One-tap launch from the PlayBook Home Screen (`android43-host.bar` + `android43_ctl`), animated Android robot boot splash with live stage progress + `MM:SS` stopwatch, rotatable PlayBook-styled **PBLauncher** (Installed vs. Built-in Apps, live local clock, Downloads viewer, clean-room on-device `InstallActivity` APK installer), top-bezel swipe Controls overlay (`HOME`, `CLOSE APP`, `BACK`, `KEYBOARD`, `PORTRAIT`/`LANDSCAPE`, `VOL -`, `VOL +`, `STOP ANDROID` to shut down Android 4.3 only and reclaim ~376 MB RAM) |
| **Touch & Keyboard** | Working | Live physical multitouch (`screen_notify()` ring-buffer bridge) and PlayBook's native virtual keyboard (full QNX-to-Android keymaps + background `ictrl` worker) |
| **Native ARMv7 NDK Apps** | Working | Standard ARMv7 (`armeabi-v7a`) NDK `.so` libraries execute through BB10's userspace Bionic + `libchost.so` bridge (with `SOCK_CLOEXEC`/`MSG_FASTOPEN` GOT fixes). Verified with **VLC 3.7.1** (45 MB, 44.4 MB of native `.so`s, 373 plugins) and **Chroma Doze 4.4** |
| **Video & Audio OMX Codecs** | Working | Clean-room `libstagefrighthw.so` exposing **5 Ducati IVA-HD hardware codecs** (H.264, MPEG-4 ASP, H.263, MPEG-2, WMV3/VC-1) with both ByteBuffer/I420 and `ANativeWindow` Surface NEON RGBA output, plus **VP9** (NEON `libvpx`) and **Opus** (fixed-point `libopus`) software OMX decoders (details below) |
| **Audio & Sound Recorder** | Working | 48 kHz stereo speaker & headphone audio (`libaudio_manager.so.1` + `libasound`) with automatic 44.1 kHz `snd_pcm_plugin_params()` resampling fallback, hardware volume buttons, and Sound Recorder Record/Playback |
| **Wi-Fi, TLS 1.2, & 2026 CAs** | Working | Connected via PlayBook's `ti0` interface, TLS 1.2 unlocked in Android's OpenSSL 1.0.1e, and 118 clean SHA-1 Mozilla root CA files (`sync_cacerts.py --sha1-only`, replacing the 204 stock 2013 certs) for fast TLS handshakes and zero certificate warnings |
| **Camera (Front + Rear)** | Working | Full-color live viewfinder preview (real-time NV12-to-BGRA8888 hook) and 5 MP JPEG capture via PlayBook's `libcamapi.so.1` + Ducati ISS |
| **GPS / Location** | Working | Clean-room `liblocation_manager.so.1` waking PlayBook's TI WL128x GNSS receiver (needs clear sky view; BlackBerry's old Wi-Fi location servers are offline) |
| **Bluetooth 2.1+EDR** | Working | Clean-room `libbtapi.so.1` supporting radio ON/OFF, discovery (names, CoD, RSSI), and pairing. BLE/GATT is unavailable on PlayBook's BT 2.1 hardware; RFCOMM/SPP and Android-initiated A2DP remain stubbed |
| **RAM & Stability** | Working | Dalvik heaps tuned to `48m`/`96m` for PlayBook's 1 GB non-overcommit QNX RAM, leaving **~410-590 MB free** with Android 4.3 running |
| **NFC** | Not on hardware | 2011 Wi-Fi PlayBook has no NFC chip (`libnfc.so.1` stays a clean `ENOSYS` stub) |

---

## Video and audio OMX benchmarks (VLC & ExoPlayer/Surface)

`src/playbook_omx_dce.c` + `src/playbook_omx_sw.c` (`libstagefrighthw.so`, auto-linked with static ARMv7 NEON `libvpx` and fixed-point `libopus` by `build_sw_codecs.py`) expose seven OpenMAX IL 1.1.2 decoders: five hardware Ducati IVA-HD codecs (`OMX.playbook.video.decoder.{avc,mpeg4,h263,mpeg2,vc1}`) over `/usr/lib/libdce.so.1` + `/usr/lib/libmemmgr.so.1`, plus software `OMX.playbook.video.decoder.vp9` (`video/x-vnd.on2.vp9`) and `OMX.playbook.audio.decoder.opus` (`audio/opus`). All video decoders support both **ByteBuffer/I420** (VLC) and **`ANativeWindow` / `GraphicBuffer` Surface** output (ExoPlayer / YouTube / SkyTube via dual-core ARM NEON `vst4_u8` RGBA8888 and automatic 2x half-scaling `1920x1080 -> 960x540` for `>720p`).

Measured live on PlayBook hardware (`VLC 3.7.1` I420 and `MediaCodec` Surface):

| Clip | CPU Software (`avcodec`) | Ducati IVA-HD + Dual-Core NEON | Notes |
| --- | --- | --- | --- |
| H.264 720p30 High L4.1 (`ref=4`, 300f) | Stalled on frame 1 (`<2 fps`) | **27.8 fps** (`300/300`f, dec `21.6 ms`, NEON `18.3 ms`) | `ivahd_h264dec`, full 1280x720 |
| H.264 1080p30 High L4.1 (`ref=4`, 302f) | Stalled / OOM (`<1 fps`) | **23.9 fps** (`302/302`f, dec `28.7 ms`, NEON `15.2 ms`) | `ivahd_h264dec`, 2x NEON (`960x540`) |
| H.264 1080p60 High L4.2 (`ref=4`, 600f) | 5s+ lag flush | **30.3 fps** (`600/600`f, dec `28.1 ms`, NEON `15.2 ms`) | `ivahd_h264dec`, sustained ceiling |
| H.264 720p30 High L5.0 (`ref=16`) | CPU decode | Clean SW fallback (`0` TILER allocs, `0` crashes) | Exceeds L4.1 DPB max (9 refs @ 720p) |
| MPEG-4 ASP 720p30 (`bf=2`, 150f) | 79 late, max `266 ms` | **26.9 fps** (`150/150`f, dec `16.2 ms`, NEON `15.3 ms`) | `ivahd_mpeg4vdec`, full 1280x720 |
| MPEG-4 ASP 1080p30 (`bf=2`, 150f) | 81 late, max `177 ms` | **28.6 fps** (`150/150`f, dec `20.8 ms`, NEON `15.7 ms`) | `ivahd_mpeg4vdec`, 2x NEON (`960x540`) |
| H.263 4CIF 704x576 30fps (150f) | 80 late, max `56 ms` | **29.6 fps** (`150/150`f, dec `8.5 ms`, NEON `7.5 ms`) | `ivahd_mpeg4vdec`, full 704x576 |
| MPEG-2 720p30 (`bf=2`, 150f) | 81 late, max `57 ms` | **26.8 fps** (`150/150`f, dec `16.7 ms`, NEON `16.8 ms`) | `ivahd_mpeg2vdec` + `ACodec` bridge |
| MPEG-2 1080p30 (`bf=2`, 150f) | 84 late, max `158 ms` | **28.9 fps** (`150/150`f, dec `20.2 ms`, NEON `17.1 ms`) | `ivahd_mpeg2vdec`, 2x NEON (`960x540`) |
| WMV3 / VC-1 720p30 (all-I, 149f) | CPU `avcodec` | **26.6 fps** (`149/149`f, dec `16.7 ms`, NEON `15.9 ms`) | `ivahd_vc1vdec` + `ACodec` bridge |
| WMV3 / VC-1 1080p30 (all-I, 149f) | CPU `avcodec` | **23.6 fps** (`149/149`f, dec `34.7 ms`, NEON `18.7 ms`) | `ivahd_vc1vdec`, 2x NEON (`960x540`) |
| H.264 Surface 360p / 480p / 720p / 1080p | *(crashed without Surface)* | **118.8 / 62.3 / 38.5 / 29.3 fps** | `ANativeWindow` RGBA NEON (1080p -> 540p) |
| VP9 360p / 480p / 720p / 1080p (Surface OMX) | *(not in Android 4.3)* | **94.0 / 51.6 / 25.2 / 15.4 fps** | Static NEON `libvpx` (`OMX.playbook.video.decoder.vp9`) |
| Opus 48 kHz stereo (Audio OMX) | *(not in Android 4.3)* | **5.5x realtime** (`362 ms` for 2 s) | Static fixed-point `libopus` (`OMX.playbook.audio.decoder.opus`) |

- **Software-decoded codecs (360p-480p in VLC 3.7.1):** H.264 360p/480p, VP8 360p30, VP9 360p30 (`0` dropped), HEVC/H.265 360p30 (`0-1` dropped), and AV1 360p30 via `dav1d 1.5.3` all play smoothly on CPU. HEVC, VP9, and AV1 cannot be hardware-accelerated on 2011 OMAP4430 IVA-HD silicon.

---

## Installing Android apps (APKs)

Once Android 4.3 is running on the PlayBook (tap the **Android 4.3** icon on the PlayBook Home Screen and wait for **PBLauncher** to load):

### 1. APK compatibility checklist
- **Android API level:** `minSdkVersion <= 18` (Android 4.3 Jelly Bean or older). F-Droid Archive and APKMirror (filtered by Android 4.0-4.3) are reliable sources.
- **CPU architecture:** Pure-Java (`universal`/`noarch`) or **ARMv7 (`armeabi-v7a`)** native NDK APKs. `arm64-v8a`-only and `x86`-only APKs will not run.
- **APK signature:** Standard JAR v1 (`META-INF/*.RSA`). Android 4.3 does not verify v2/v3-only signatures.
- **No Google Play Services:** Standalone and F-Droid apps work best.

### 2. Install over SSH
```sh
scp -O myapp.apk playbook:/tmp/
ssh playbook '/var/bb10rt/a43 pm install -r /tmp/myapp.apk && rm -f /tmp/myapp.apk'
```

The new app shows up immediately under **Installed Apps** in PBLauncher.

### 3. Manage or uninstall apps
- **On the tablet:** Long-press any icon in **PBLauncher** to open **App Info** (Force Stop / Clear Data / Uninstall), or swipe down from the top bezel to toggle Quick Controls.
- **Over SSH:**
  ```sh
  ssh playbook '/var/bb10rt/a43 pm list packages -3'
  ssh playbook '/var/bb10rt/a43 pm uninstall <package.name>'
  ```

---

## Building from source

Prerequisites: rooted PlayBook over USB (`ssh playbook`), [Psyden57's GCC 9.3 toolchain](https://github.com/Psyden57/BB-PlayBook-gcc-9.3.0) in `../sdk/psyden-gcc9/playbook-gcc9/`, and the BB10 10.3.3 `sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native` tree extracted locally (default path expected by `patch_rel32.py`: `../analysis/bb10rt/bb10-apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/lib`).

```sh
# 1. Build all 19 QNX shims/stubs and helper binaries into out/
python3 playbook/android-runtime/build_shims.py

# 2. Pre-resolve the 24 intra-DSO R_ARM_REL32 text relocations in 6 BB10 libs
python3 playbook/android-runtime/patch_rel32.py

# 3. Package the PlayBook host window BAR (out/android43-host.bar)
python3 playbook/android-runtime/package_bar.py

# 4. Build the PlayBook-styled Android 4.3 Home Launcher (out/PBLauncher.apk)
python3 playbook/android-runtime/build_launcher.py

# 5. Generate PlayBook keymaps (out/keymaps/) and 2026 Mozilla CA bundle (out/cacerts/)
python3 playbook/android-runtime/gen_keymaps.py
python3 playbook/android-runtime/sync_cacerts.py
# 6. Deploy everything to a rooted PlayBook in one command (stages /var/bb10rt with
#    48m/64m heaps, phase2/images, 0644 .cfg perms, android43-host.bar, PBLauncher,
#    qnx_settings.db, screen_off_timeout, VLC prefs, and any extra APKs you pass)
PB_PASSWORD=<device-password> playbook/android-runtime/deploy.sh playbook [extra.apk ...]
```

Running `playbook/android-runtime/deploy.sh` also runs steps 1-5 automatically if any output in `out/` is missing. Afterward, verify with `playbook/scripts/check-health.sh playbook`.

---

## Files in this directory

| File | Purpose |
| --- | --- |
| `deploy.sh` | One-command deployer: builds missing outputs, tunes `48m`/`64m` heaps, stages `/var/bb10rt/` + `phase2/images` + `0644` `.cfg` perms, installs `android43-host.bar` + `PBLauncher.apk` + extra APKs, and configures `qnx_settings.db`, `screen_off_timeout`, and VLC prefs |
| `build_shims.py` | Cross-compiles all 19 shims/stubs (`libbb10_compat`, `libslog2`, `libaudio_manager`, `libstagefrighthw`, `liblocation_manager`, `libbtapi`, 13 stubs) + `bb10_exec`, `test_ndk`, `android43_ctl`, `android43_host`, and `pb_grab` into `out/` (git-ignored) |
| `build_sw_codecs.py` | Auto-fetches and cross-compiles static ARMv7 NEON `libvpx.a` (`v1.13.1`, VP9 decoder only) and fixed-point `libopus.a` (`v1.5.2`) into `out/sw-codecs/` (git-ignored) |
| `src/playbook_omx_dce.c` | Clean-room Android 4.3 `libstagefrighthw.so` Ducati IVA-HD plugin (`avc`, `mpeg4`, `h263`, `mpeg2`, `vc1`) with dual-core NEON I420 and `ANativeWindow` Surface RGBA output |
| `src/playbook_omx_sw.c` | Clean-room Android 4.3 software OMX decoders (`OMX.playbook.video.decoder.vp9` via NEON `libvpx`, `OMX.playbook.audio.decoder.opus` via fixed-point `libopus`) |
| `src/playbook_location.c` | Clean-room 29-symbol `liblocation_manager.so.1` GPS/Location shim over `/pps/services/geolocation/control` |
| `src/playbook_bt.c` | Clean-room 99-symbol `libbtapi.so.1` Bluetooth 2.1+EDR shim over `/pps/services/bluetooth/` |
| `patch_rel32.py` | Pre-resolves the 24 intra-DSO `R_ARM_REL32` text relocations in 6 BB10 `.so` files |
| `package_bar.py` | Packages `out/bin/android43_host` and an 86x86 Android robot icon into `out/android43-host.bar` |
| `build_launcher.py`, `launcher/` | Clean-room PlayBook-styled Android 4.3 Home Launcher, Downloads viewer, and on-device `InstallActivity` APK installer (`PBLauncher.apk`) |
| `gen_keymaps.py` | Generates PlayBook QNX-to-Android `BlackBerry.kl` and `BlackBerry.kcm` keymaps |
| `sync_cacerts.py` | Converts a system PEM CA bundle into 118 unique SHA-1 `.0` files for Android's `TrustedCertificateStore` and OpenSSL/GnuTLS |
| `src/bb10_exec.c` | Grants inheritable QNX `PROCMGR_ADN_NONROOT` abilities (`0..41`, including `KEYDATA=30`) before exec |
| `src/android43_host.c` | PlayBook BPS + QNX Screen parent window hosting `SurfaceFlinger` with animated boot bar and top-bezel Quick Controls |
| `src/android43_ctl.c` | Lightweight 100 ms watcher that auto-starts `start-android43.sh` on icon tap and executes sanitized launcher/key requests |
| `src/pb_grab.c` | Captures PlayBook's physical 1024x600 display to a 24-bit BMP via `screen_read_display()` |
| `src/test_ndk.c` | Standalone ARMv7 Android NDK `.so` smoke test via `libsmartdl.so` |
| `scripts/start-android43.sh` | Launches `android43_host`, wires audio/Wi-Fi/camera/GPS/BT PPS paths, strips dead `qcom`/`TI.DUCATI1` entries and registers all 7 `OMX.playbook.*` decoders in `media_codecs.xml`, boots Android 4.3, syncs timezone, and opens PBLauncher |
| `scripts/stop-android43.sh` | Cleanly stops Android 4.3 and restores stock Tablet OS 2.1 `/system` and `/data` RAM symlinks |
| `scripts/a43` | Wrapper to run Android 4.3 CLI tools (`am`, `pm`, `input`, `dumpsys`) as `800:10044` |

---

## Deep engineering notes and pitfalls

For the full technical breakdown of every PlayBook-vs-BB10 ABI/QNX/EGL/OMX/Camera/NDK bug we hit and fixed (so future contributors or AI agents do not repeat the same investigations), see [../notes/engineering-notes.md](../notes/engineering-notes.md).
