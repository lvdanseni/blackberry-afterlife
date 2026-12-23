# Shared Across BlackBerry 10 and PlayBook

Tools, source code, and documentation shared by all **BlackBerry 10** devices (Leap, Z30, Z10, Q10, Q5, Classic, Passport) and the **BlackBerry PlayBook**.

| Path | Purpose |
| --- | --- |
| [al-browser/](al-browser/README.md) | **AL Browser** (Afterlife Browser): flagship native QNX browser (WPE WebKit 2.36.8 + OpenSSL 3.5.0 TLS 1.3 + ML-KEM) with Ducati HW / NEON YouTube video, native fullscreen controls + inline `[ Fullscreen ]` pill, BB10 auto-rotation, zero-RAM tabs, bookmarks, ad/font blockers, crash recovery, `build.sh`, `deploy.sh`, and `test-device.sh` |
| [fdroid-catalog/](fdroid-catalog/README.md) | **F-Droid 4.3 Local Catalog**: zero-dependency local web app (`python3 common/fdroid-catalog/serve.py --open`) to search, filter, and download SHA-256 verified Android 4.3 APKs directly into `common/apks/`, `leap/apks/`, or `playbook/apks/` |
| [scripts/fetch-prebuilt.sh](scripts/fetch-prebuilt.sh) | Downloads and SHA-256-verifies pre-built open-source binaries (AL Browser, OpenSSL 1.0.2u, PlayBook Android 4.3 shims/launcher, BB10 `libtls12_unlock.so`) from GitHub Releases so users can skip cross-compiling |
| [scripts/package-release.sh](scripts/package-release.sh) | Maintainer helper that stages versioned open-source release `.tar.xz` archives and `SHA256SUMS` under git-ignored `release-staging/` (never includes proprietary BlackBerry files) |
| [scripts/bb10mt_pw_guard.py](scripts/bb10mt_pw_guard.py) | PTY wrapper for `bb10mt` that answers BootROM password prompts automatically and aborts immediately if the device attempts counter ever drops |
| [scripts/extract_bb10mt_loader.py](scripts/extract_bb10mt_loader.py) | Pure-Python extractor for RAM loaders in `loaders.dat` (works around the Apple Silicon `bb10mt` build's broken LZMA decoder) |
| [scripts/macos/build-bb10mt-macos.sh](scripts/macos/build-bb10mt-macos.sh) | Builds `bb10mt_aarch64_darwin` and `qnx6pull` natively on Apple Silicon macOS from pinned upstream commits |
| [tools/qnx6pull/qnx6pull.lpr](tools/qnx6pull/qnx6pull.lpr) | Read-only QNX6 directory tree extractor used on macOS to pull `sys.android` without Linux `libfuse` |
| [scripts/sync-time.sh](scripts/sync-time.sh) | Syncs clock and timezone from Linux to any rooted BB10 phone (IANA zoneinfo) or PlayBook (POSIX TZ + `/sbin/rtc`) over SSH |
| [scripts/sync_cacerts.py](scripts/sync_cacerts.py) | Converts a Linux PEM CA bundle (`/etc/ssl/certs/ca-certificates.crt`) into Android 4.3 / BB10 hashed `.0` CA files (both SHA-1 `-subject_hash` and MD5 `-subject_hash_old`) |
| [scripts/build_fdroid_static_db.py](scripts/build_fdroid_static_db.py) | Pre-builds a compact ~6.7 MB static Android 4.3-only F-Droid SQLite catalog (`API <= 18` across F-Droid + Archive + Guardian Project, incompatible apps discarded) |
| [scripts/sync-fdroid-db.sh](scripts/sync-fdroid-db.sh) | Refreshes the Android 4.3 F-Droid catalog on Linux from upstream indexes and pushes the updated ~6.7 MB database to a connected BB10 phone or PlayBook over SSH (`common/scripts/sync-fdroid-db.sh bb10` or `playbook`) |
| [scripts/sync-vlc-playlists.sh](scripts/sync-vlc-playlists.sh) | Pushes curated 720p and 1080p VLC `.m3u` live stream playlists (`common/vlc/`) to `/accounts/1000/shared/videos/` (`/sdcard/Movies/`) on a connected BB10 phone or PlayBook over SSH |
| [vlc/](vlc/) | Curated live-verified H.264 25-30 fps HLS playlists for VLC 3.7.1: `streams-720p.m3u` (12 feeds, PlayBook/Leap daily driver) and `streams-1080p.m3u` (14 feeds, Leap 1080p showcase) |
| [scripts/seed_fdroid_defaults.py](scripts/seed_fdroid_defaults.py) | Seeds F-Droid 1.12.1 dark mode, Wi-Fi icons/screenshots, and disabled automatic updates for both BB10 and PlayBook |
| `apks/` *(git-ignored)* | Drop any Android 4.3 `.apk` files you want on both devices here; `setup-bb10.sh` and `setup-playbook.sh` auto-detect them alongside `leap/apks/` and `playbook/apks/` |
| [al_inspect.py](al_inspect.py) | Read-only splitter for BlackBerry autoloader `.exe` files: finds the end of the Windows `cap.exe` stub and writes out each `.signed` payload (`python3 common/al_inspect.py <autoloader.exe> <out-dir>`) |
| [51-blackberry.rules](51-blackberry.rules) | Linux udev rule so a normal user can access BlackBerry USB devices (vendor `0fca`). Copy to `/etc/udev/rules.d/`, then `sudo udevadm control --reload` |
| [root-methods.md](root-methods.md) | Comparison of BB10 persistent root vs. PlayBook tethered root mechanics |

## Catching the bootloader (both device families)

Start the flash script (`leap/scripts/flash-bb10.sh` or `playbook/scripts/flash-playbook.sh`) first:

- If the device is already powered on and connected over USB (not in BB10 mass-storage mode `0fca:8014`), `bb10mt` can reboot it into BootROM automatically without unplugging.
- Otherwise, use the **listener-first** fallback: with `bb10mt` waiting, unplug the device, power it completely off, and plug it back in while it is off. It appears briefly as USB `0fca:0001` and `bb10mt` connects.

Both PlayBook (`06001a06`) and Leap (`06002e0a`, merged in `bb10mt` commit `d45b66b`) are supported in upstream `bb10mt` (which also added OS-to-bootrom reboot in commit `6d130b9`). Older `v3root.zip` binaries only need `06002e0a=LDR_29` added to `bb10mt.ini`.
