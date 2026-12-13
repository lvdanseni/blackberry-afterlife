# BlackBerry PlayBook from Linux

**Result:** a 2011 PlayBook (Wi-Fi 32 GB, Tablet OS 2.1.0.1917) flashed and rooted from Linux, with the root image's security holes fixed and 20 dead cloud apps removed. The built-in Browser loads modern HTTPS sites again thanks to a newer TLS library.

**Status (December 2026):** everything below works. The October re-rooting regression is fixed (`scripts/android-perms-fix.sh` now keeps `sys.android.*`, `native/`, `native/scripts/`, and `start-android-core.sh` reachable/writable), verified across a full reboot + re-root in 14 seconds. `RLogging.cgi` now auto-applies the OpenSSL 1.0.2u TLS 1.2 upgrade and starts `/var/bb10rt/android43_ctl` on re-root, 201 combined stock + Mozilla root CAs are persisted directly on `/var/certmgr/web/user_trusted/`, your exact 55-app baseline is saved in `layout/2026-12-11-installed-apps.txt`, and both PB Browser (WPE WebKit 2.36.8) and BB10's Android 4.3 runtime are verified running on real PlayBook hardware.

![Debloated PlayBook Home Screen with PB Browser, upgraded Browser, Chroma Doze, Dev Mode, fast.com, and Android 4.3](images/home-screen.png)

## What we did, in short

| Area | What and how | Details |
| --- | --- | --- |
| **Flash** | Official 2.1.0.1917, then Psyden's ROOT V1.4 image, both with `bb10mt` on Linux. The 2011 bootrom doesn't enforce image signatures, so bb10mt's "Signature send error" is harmless here. | [notes/rooting-playbook-from-linux.md](notes/rooting-playbook-from-linux.md) |
| **Root** | Psyden's `PlayBook-root-setup-V3.py`. It is **tethered**: after every reboot, turn Development Mode back on (it switches itself off) and run the script again. | same |
| **Security fixes** | The root image opens an unauthenticated root shell (qconn on port 9090), allows empty-password SSH, and ships a stranger's SSH key. Our fixes: [root-kit-hardening.diff](root-kit-hardening.diff), plus replacing the key with your own. | same |
| **Debloat** | 20 apps removed with `scripts/pb_cgi.py Uninstall <id>`: App World, Music Store, PressReader, Weather, Print To Go, Accessories Store, Help, and all 14 BlackBerry Bridge apps. Keep `sys.bbbridge`, a hidden service the Browser uses. | [notes/session-notes-2026-10-02.md](notes/session-notes-2026-10-02.md) |
| **Browser TLS** | The system TLS library is OpenSSL 1.0.0e (TLS 1.0), so most HTTPS sites fail. We rebuilt **OpenSSL 1.0.2u** as a drop-in `libssl.so.2`/`libcrypto.so.2` (verified TLS 1.2 on `howsmyssl.com`, Wikipedia, GitHub, Google) and merged 201 stock + Mozilla root CAs directly into persistent `/var/certmgr/web/user_trusted/`. `scripts/tls-switch.sh` layers OpenSSL 1.0.2u in RAM and restarts the AIR process; `RLogging.cgi` and `root.sh` re-apply it automatically on every re-root. OpenSSL 1.0.2u is the ABI ceiling for the stock Browser (`libwebkitplatform.so.0.1` and `libcurl.so.2` directly import OpenSSL 1.0.x symbols); TLS 1.3 and post-quantum (ML-KEM) require either the WPE WebKit port or a TLS proxy. | same, section "TLS upgrade" |
| **Android apps** | The runtime is **Android 2.3.3 (API 10)** and runs **pure-Java apps only**: any APK that bundles native `.so` libraries fails, which rules out Firefox and VLC. **Chroma Doze 3.7.1** (white noise) works. APKs are converted to `.bar` with BlackBerry's `apk2bar` and installed with `scripts/pb_install.py`. | [notes/rooting-playbook-from-linux.md](notes/rooting-playbook-from-linux.md#android-apps) |
| **PB Browser (modern browser)** | Standalone WPE WebKit 2.36.8 browser with ARMv7 JIT, OpenSSL 3.5.0 (TLS 1.3 + ML-KEM), HTTP/2, PowerVR SGX540 GLES 2.0 compositing, 60 fps smooth touch scrolling, and virtual keyboard support. Installed as a native Home Screen app (`PB Browser`). | [PB-BROWSER-BUILD-GUIDE.md](PB-BROWSER-BUILD-GUIDE.md), [notes/playbook-webkit-port-handoff.md](notes/playbook-webkit-port-handoff.md) |
| **BB10's Android 4.3 on the PlayBook** | **Phases 0, 1, 2, and 3 done and verified on hardware:** clean-room QNX shims (`screen_notify()` touch bridge, `ictrl` background-thread PlayBook virtual keyboard bridge, `libaudio_manager.so.1` wired to PlayBook `audioman` PPS + `libasound` speaker audio, `libstagefrighthw.so` OMAP4430 IVA-HD Ducati hardware video decoders for H.264/MPEG-4/H.263/MPEG-2/VC-1/WMV3 over `libdce.so.1` + 2D TILER + dual-core NEON + `ACodec` `video/mpeg2`/`video/wvc1`/`video/x-ms-wmv` bridge, Camera HAL over `libcamapi.so.1` + NV12-to-BGRA8888 `copy_frame()` hook, `liblocation_manager.so.1` GPS/Location HAL over `/pps/services/geolocation/control`, `libbtapi.so.1` Bluetooth 2.1+EDR HAL over `/pps/services/bluetooth/` + `bt_remotedevices` GID 301, `eglClientWaitSyncKHR` WebView fence fix, `glDiscardFramebufferEXT` SGX540 crash fix, `pps_decoder_get_string(md_title_seekable)` `QNXMediaPlayer` fix, `libchost.so` GOT `SOCK_CLOEXEC`/`MSG_FASTOPEN` socket fix, `SSL_ctrl` TLS 1.2 unlock, `fb_group_watcher` host auto-reattach), 24 `R_ARM_REL32` patches, `posix_madvise(5)` emulation, `PROCMGR_AID_KEYDATA` Binder FD passing, 48m/64m Dalvik heap tuning (331-500 MB free RAM), Wi-Fi PPS bridge (`ti0`), 236 Mozilla root CAs (`cacerts-added`), PlayBook timezone sync, one-tap auto-start from the PlayBook **Android 4.3** icon (`android43_ctl`, auto-started by `RLogging.cgi`/`root.sh`), `android43-host.bar` v1.0.0.9 (86x86 Android robot icon, animated boot progress bar, top-bezel Quick Controls bar), and PlayBook-styled dynamic Home Launcher **PBLauncher v1.3** (Installed vs Built-in Apps, live local clock, and clean-room `DownloadsActivity` viewer over PlayBook shared downloads). Verified live on the 1024x600 physical LCD with SGX 540 OpenGL, multitouch, PlayBook virtual keyboard, 48 kHz audio + Sound Recorder, Wi-Fi + TLS 1.2 HTTPS, front+rear Camera preview + 5 MP JPEG capture, TI WL128x GNSS location wakeups, Bluetooth 2.1+EDR radio ON/OFF + discovery, and third-party/NDK APKs (Chroma Doze 4.4 and VLC 3.7.1 streaming with Ducati hardware decode across H.264 720p/1080p up to 30.3 fps, MPEG-4 720p/1080p up to 28.6 fps, H.263 4CIF 29.6 fps, MPEG-2 720p/1080p up to 28.9 fps, and WMV3/VC-1 720p/1080p up to 26.6 fps, plus SW VP8/VP9/HEVC/AV1 360p). | [android-runtime/README.md](android-runtime/README.md) |

## Lessons that cost us the most time

- **Development Mode turns off on every reboot.** The root script then fails with a misleading "Path traversal failed".
- **Uninstall IDs need `-` instead of `.`.** Dotted IDs return `success` and do nothing.
- **Never kill system processes by name** (`slay`). Doing so took down the app launcher once. Kill one exact PID, then check `launcher-secure` is still running.
- **The root script orphans the Android runtime**, causing a crash loop every 5 seconds. Fix: installer `Terminate`, kill the orphaned zygote and system_server by PID, and *don't* press `Launch`. Opening an Android app starts the runtime cleanly.
- **Before restarting a system service, note its device node's owner and mode.** The relaunched AIR server came up root-only (`/dev/airfork` 600) and the Browser failed with "error 13" until we fixed it with `chown 89:0`.
- **`restart-launcher.sh` needs `umask 002`, and must run after `tls-switch.sh`.** Boot `/scripts/env.sh` uses `umask 002`; without it, `launcher-secure` creates first-run app `data/`/`logs/`/`tmp/` folders as `2750`/`750` (breaking AIR apps like Clock on first launch). Running `tls-switch.sh` in parallel with `restart-launcher.sh` also kills `adl -airfork` mid-spawn and leaves the screen blank. Both are fixed in `root-kit-hardening.diff`.
- **One change at a time, with a Browser test after each.** That is how we found what broke things. The step plan is in [notes/step-by-step-plan-2026-10-02.md](notes/step-by-step-plan-2026-10-02.md).

## Open problems

1. **Root and OpenSSL 1.0.2u overlay are still tethered across reboots.** Re-rooting after reboot is now fixed and re-applies TLS 1.2 automatically via `RLogging.cgi` in ~14 seconds (and the 201 root CAs persist on disk). Offline inspection of `/base` and `/scripts/startup.sh` confirmed PlayBook 2.1 has no BB10-style `autostart.conf` or RCFS/package-mount bypass, and hooking `start-android-core.sh` did not fire from unsigned Chroma Doze after reboot because stock `launcher-secure` blocks unsigned apps first. Zero-laptop persistence would need a BlackBerry-signed Android `.bar` trigger or a modified `/base` QNX6FS image (see [../common/root-methods.md](../common/root-methods.md)).
2. **PB Browser runtime lives in `/var/pb-browser/` and requires root.** Everything works cleanly across reopens, but like the TLS 1.2 overlay it depends on the tethered root setup after a reboot. See [PB-BROWSER-BUILD-GUIDE.md](PB-BROWSER-BUILD-GUIDE.md).

## Files

| Path | What |
| --- | --- |
| `scripts/pb_cgi.py` | Sends commands to the tablet's Development Mode installer (`List`, `Uninstall`, …) |
| `scripts/pb_install.py`, `pb_install_batch.py` | Install `.bar` packages |
| `scripts/pb_door.py` | Keeps the developer-mode connection (port 4455) open and uploads your key |
| `scripts/pb_flash_pw.py` | Runs `bb10mt`, answers the device-password prompt, and stops if a password attempt is used up |
| `scripts/tls-switch.sh` | Applies the OpenSSL 1.0.2u and CA overlay on the device and restarts the AIR server |
| `scripts/android-perms-fix.sh` | Restores official modes on the Android runtime while keeping `sys.android.*`, `native/`, `native/scripts/`, and `start-android-core.sh` reachable/writable for re-rooting |
| `scripts/restore-layout.sh` | Restores the saved 5-dock + 11-app single-page home-screen layout (`layout/2026-10-03/`), writes persistent `/var/etc/default_dock` and `/var/etc/default_order`, installs the **Dev Mode** and **fast.com** home-screen shortcuts, updates Browser bookmarks, and syncs time/timezone from the laptop |
| `scripts/sync-time.sh` | Syncs the PlayBook's UTC clock, RTC, POSIX `_CS_TIMEZONE`, and PPS `tzDatabaseId` to the connected laptop's current time and timezone |
| `scripts/on-boot-root.sh` | Experimental once-per-boot root/TLS hook tested via `start-android-core.sh` (requires a signed Android app trigger; blocked by stock `launcher-secure` for unsigned apps) |
| `root-kit-hardening.diff` | Our security and stability fixes to Psyden's root kit (`/accounts/devuser`): closes port 9090, key-only SSH, `umask 002` in `restart-launcher.sh`, runs `tls-switch.sh` before `restart-launcher.sh`, and auto-starts `/var/bb10rt/android43_ctl` |
| `openssl/build.sh`, `shim/`, `test/tlstest.c` | Reproducible OpenSSL 1.0.2u build, a missing-header shim, and an HTTPS test through the system libcurl |
| `PB-BROWSER-BUILD-GUIDE.md` | Full capabilities, architecture, step-by-step build/deploy instructions, and QNX 6.5 pitfall reference for PB Browser |
| `webkit/patches/`, `webkit/pb-browser/`, `webkit/qnx-compat/`, `webkit/playbook-toolchain.cmake`, `webkit/playbook-meson.cross.in` | WPE WebKit 2.36.8 / GLib / libsoup QNX 6.5 patches and PB Browser C sources |
| `layout/2026-10-03/`, `layout/2026-12-11-installed-apps.txt`, `layout/devmode-icon-86.png`, `layout/fast-icon-86.png` | Home-screen layout files from the navigator, saved 55-app baseline list, and 86x86 shortcut icons |
| `analysis/` | Diff of Psyden's image against official, permission snapshots, BB10 runtime analysis scripts |
| `notes/` | Full write-ups and dated session notes |

## Reproduce it

Everything here is built from public downloads. Put them where the table says (those paths are git-ignored).

| What | Put it in | From | Check |
| --- | --- | --- | --- |
| Official image `PlayBook_2.1.0.1917_R1315.signed` | `firmware/official/` | [playbook-root-downgrade-1.0](https://archive.org/details/playbook-root-downgrade-1.0), folder `2.1.0.1917/Official` | MD5 `794ec09697a45379711cd82e01682a0c` |
| Root image `PlayBook_2.1.0.1917_ROOT_V1.4.EXE` | `firmware/` | [PlayBook-ROOT-patch](https://archive.org/details/PlayBook-ROOT-patch) | MD5 `1897c3fa211bcef627c5afe65b72303a` |
| `PlayBook-root-setup-V3.py`, `BerryShell-V2.py`, `QCL.py` | `third-party/psyden/` | same item | the helper scripts load them from here |
| `bb10mt` + `loaders.dat` | `../leap/v3root/` (shared with the Leap) | `v3root.zip` from [bb10.root.sx](https://bb10.root.sx/blog/pre-rooted-autoloaders-v3) | the PlayBook's ID is already mapped |
| BlackBerry Native SDK 2.1.0 for Linux | `sdk/bbndk-2.1.0/` | [native-sdk-for-blackberry-tablet](https://archive.org/details/native-sdk-for-blackberry-tablet) | installer MD5 `933c13c934c6312a6ff45b09b790b870` |
| Psyden GCC 9.3 toolchain | `sdk/psyden-gcc9/playbook-gcc9/` | [Psyden57/BB-PlayBook-gcc-9.3.0](https://github.com/Psyden57/BB-PlayBook-gcc-9.3.0) | toolchain tarball SHA-256 `fe7c6fc8…dfabf`, target libs `8e6f5c9d…ecf0` |
| BlackBerry Command Line Tools 1.6.1 (`apk2bar`) | `third-party/blackberry.tools.SDK/` | [android-apps-for-blackberry-tablet](https://archive.org/details/android-apps-for-blackberry-tablet) | needs Java 8 |
| Chroma Doze 3.7.1 | `apks/` | [F-Droid archive](https://f-droid.org/archive/net.pmarks.chromadoze_25.apk) | |

**Flash and root:** follow [notes/rooting-playbook-from-linux.md](notes/rooting-playbook-from-linux.md), "Procedure". Then apply `root-kit-hardening.diff` to `/accounts/devuser` on the tablet and replace `.ssh/authorized_keys2` with your own key. The scripts need Python 3 with `cryptography` (`python3 -m venv .venv && .venv/bin/pip install cryptography`).

**OpenSSL 1.0.2u:** `playbook/openssl/build.sh`. It downloads and checks the source, then builds it into `playbook/openssl/out/`. Verified on 2026-10-20: it reproduces the libraries that worked on the tablet (same exports; `libssl` byte-identical). To install, stage `out/*.so.2` and a CA folder in `/var/tls102/` on the tablet and run `scripts/tls-switch.sh` with the Browser closed. Full steps are in the session notes, section "TLS upgrade".

**Android apps:** `ANDROID_HOME=<sdk-with-build-tools-23.0.3> apk2bar app.apk -t bars -os 2.1`, then `scripts/pb_install.py`. The `-os 2.1` matters. Details: [notes/rooting-playbook-from-linux.md](notes/rooting-playbook-from-linux.md#android-apps).

**PB Browser (WPE WebKit 2.36.8):** follow [PB-BROWSER-BUILD-GUIDE.md](PB-BROWSER-BUILD-GUIDE.md). Apply `webkit/patches/0001-*.patch` through `0004-*.patch` to upstream tarballs and build with `webkit/playbook-toolchain.cmake` and `webkit/playbook-meson.cross.in`. About 15-20 minutes on a multi-core Linux host.

**Known gap:** we unpacked the 2012 Native SDK installer by hand and didn't record the exact steps. Its 32-bit host tools then needed 32-bit glibc, zlib and gcc-libs (Arch: `lib32-glibc lib32-zlib lib32-gcc-libs`) and `patchelf --no-sort`.
