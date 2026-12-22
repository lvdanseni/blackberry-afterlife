# BlackBerry 10 Revival Guide (Linux, 2026)

If you have an old **BlackBerry 10 phone** sitting in a drawer, this guide turns it from abandoned hardware into a clean, fast, useful everyday tool again, straight from Linux (no Windows autoloader required, unlike older guides).

![Debloated BlackBerry Leap Home Screen with AL Browser, F-Droid, Fennec F-Droid, VLC, ChromaDoze, Open Camera, KOReader, and term51](images/home-screen.png)

Everything here was built and cold-boot verified on a **BlackBerry Leap (STR100-2)** running BB10 `10.3.3.3216`, and the browser, scripts, and tooling are written to work across the **BlackBerry 10 family** (Leap, Z30, Z10, Q10, Q5, Classic, and Passport).

---

## Why these phones still matter

BlackBerry 10 phones were built with solid hardware, crisp displays, physical keyboards (on Q10/Q5/Classic/Passport), headphone jacks, microSD slots, and a genuine QNX POSIX OS with a built-in **Android 4.3** compatibility layer. On **January 4, 2022**, BlackBerry shut down its cloud servers, leaving stock BB10 phones stuck on a broken setup wizard, cluttered with dead apps (BBM, Blend, Amazon Appstore, BlackBerry World), and running an Android 4.3 layer locked to TLS 1.0 with expired 2018 certificates.

**Afterlife** cleans up the dead cloud clutter, fixes and hardens persistent root, upgrades Android 4.3 to modern TLS 1.2 + 2026 root certificates, adds our flagship native **AL Browser** (WPE WebKit 2.36.8, TLS 1.3 + ML-KEM, 30 fps NEON YouTube, portrait/landscape auto-rotation, native fullscreen controls, zero-RAM tabs, bookmarks, and ad/font blockers), and lets you install modern open-source Android apps headlessly from Linux.

> **Using another BlackBerry 10 model?** The Leap shares its `Z30` autoloader (`STA100`) with the **Z30** and **Classic**. **Z10**, **Q10/Q5**, and **Passport** use their own model-specific autoloaders and AutoRoot images, but once rooted on BB10 10.3.3, our hardening, CA sync, TLS 1.2 unlock, debloat, headless APK installer, clock sync, and **AL Browser** (which auto-detects screen resolution, GPU driver, and RAM) apply across BB10 10.3.3 devices.

---

## Stock BB10 vs. Revived BB10

| Capability | Stock BB10 10.3.3 (in 2026) | Revived BB10 (Afterlife) |
| --- | --- | --- |
| **Setup & dead bloat** | Broken BBID setup, 16 dead cloud apps, Amazon Appstore auto-reinstalls on boot | Setup skipped, 16 dead apps uninstalled, Amazon reinstall permanently blocked, **0 dead cloud daemons** |
| **Web browsing & YouTube** | 2012 stock WebKit1 (breaks on modern JS/CSS/video) | Flagship native **AL Browser** (WPE WebKit 2.36.8, OpenSSL 3.5.0 TLS 1.3 + ML-KEM, **30 fps 480p/720p NEON YouTube**, portrait/landscape auto-rotation, native fullscreen controls + inline `[ Fullscreen ]` pill, zero-RAM tabs, bookmarks, ad/font blockers, Reader Mode, camera/mic/GPS, crash recovery) + **Fennec 68.12** |
| **Android 4.3 HTTPS** | Locked to TLS 1.0 with 204 expired 2018 CAs | **TLS 1.2 + ECDHE-AES-GCM** shim in `zygote` + **118 clean SHA-1 2026 Mozilla CAs** (replacing the 204 stock CAs), RAM-overlaid so signed `/apps` stays stock |
| **Video playback** | Native Videos app only | **VLC 3.7.1** (2026 build) using Qualcomm MSM8960 hardware decode (**44.7 fps** 720p / **34.5 fps** 1080p H.264, **56.4 fps** MPEG-4) |
| **E-books & PDFs** | Legacy Adobe Reader only | **KOReader v2026.07.1** (2026 build, EPUB/PDF/DJVU/MOBI/CBZ with built-in modern OpenSSL) |
| **Root stability & security** | Stock AutoRoot ships public SSH keys and leaves Wi-Fi SSH open | **Persistent hardened root (AutoRoot v4.5 mount-based):** unique SSH host/user keys, **USB-only key-only SSH** (`169.254.0.1`), modular `/var/addons/afterlife` boot init, zero dead cloud daemons |
| **App installation** | Tap APKs manually on phone | One-command headless SSH installer ([scripts/install-apk.sh](scripts/install-apk.sh)) |

---

## Recommended open-source apps

The two core additions are **AL Browser** (our flagship native TLS 1.3 web and YouTube browser) and **F-Droid** (the on-device store that opens the door to installing thousands of compatible Android 4.3 open-source apps). Everything else below is optional: those are simply example apps tested for my own personal use cases, not requirements.

We do not host or link directly to third-party APK files. Obtain open-source releases from their official project release pages or F-Droid and check the SHA-256 hash:

| App | Project / License | Version & Build Date | Role | Verified APK SHA-256 |
| --- | --- | --- | --- | --- |
| **AL Browser** *(core)* | Afterlife (MIT / LGPL-2.1) | Build-date releases (`vYYYY.MM.DD`, [common/al-browser/](../common/al-browser/)) | Flagship native QNX browser (WPE WebKit 2.36.8 + OpenSSL 3.5.0, TLS 1.3 + ML-KEM) with 30 fps 480p/720p NEON YouTube, portrait/landscape auto-rotation, native fullscreen controls, zero-RAM tabs, bookmarks, ad/font blockers, Reader Mode, camera/mic/GPS, and crash recovery | *(pre-built via `fetch-prebuilt.sh` or built from source)* |
| **F-Droid** *(core)* | F-Droid (GPL-3.0) | `1.12.1` / `1012051` (`2021-04-28`) | Last F-Droid client supporting Android 4.0-5.0 (API 14-21); on-device open-source app store with our static Android 4.3 catalog | `49128b38ccf5cb2676435dba1c6143f78a4e33dcd8bbca91a529881c94528ab5` |
| **KOReader** *(optional example)* | KOReader (AGPL-3.0) | `v2026.07.1` (`2026-08-01`, ARMv7 `minSdk=18`) | Actively maintained 2026 e-book & PDF reader (EPUB, PDF, DJVU, MOBI, CBZ) with bundled modern OpenSSL; turns a 5" 720p BB10 screen into a crisp pocket reader | `37c5b72202241ee8e85d186b9147534ffde28d39a98981e3e8f794274ee7df93` |
| **VLC for Android** *(optional example)* | VideoLAN (GPL-3.0) | `3.7.1` / `13070105` (`2026-07-14`) | Actively maintained 2026 media player; leverages hardware H.264/MPEG-4/VC-1 decode up to 1080p30 | `0c316a06fdb44efbdaa9ba7f39c7fd7d5b4efc0e61b2b7a94a008e7625f699cd` |
| **Open Camera** *(optional example)* | Open Camera (GPL-3.0) | `1.53.1` / `90` (`2024-06-04`) | Last Open Camera version supporting Android 4.3; adds manual ISO/exposure/focus, grid overlays, and HDR | `3b58721af4a79f42f5e6f6832a998493719b519f0d65d942d15a9593845049e4` |
| **Chroma Doze** *(optional example)* | ChromaDoze (GPL-3.0) | `4.4` / `30` (`2025-07-27`) | Clean open-source bedside white-noise generator with live frequency shaping and low CPU use | `79823921cfeb823a750af156d902a067fa013eb404dde7ba44058ac76e8f0e1f` |
| **Fennec F-Droid** *(optional example)* | Mozilla / F-Droid (MPL-2.0) | `68.12.0` / `689400` (`2020-08-28`) | Last Firefox-based browser compiled for Android 4.3; bundles its own NSS TLS 1.3 stack as a backup browser | `22ae009aedbe64c528ceb16021a9c23c4f7c68269849cd5a8c7a2f20136217e4` |
| **term51** *(optional example)* | [bb10root/term51](https://github.com/bb10root/term51) (MIT) | `v0.0.2` (native `.bar`, replaces Term49) | Updated native BB10 terminal emulator with bundled `busybox` and `dropbear` SSH client; auto-installed when placed in `leap/apks/` | `63a8fa5e0633c4955b55287980ce1204e2bf3cf8532919fe9f53b67a881fb92d` |

*(Native BlackBerry apps that still work well offline/standard: **BlackBerry Hub** for IMAP/POP/SMTP/Exchange/SMS, **Docs To Go**, **Remember**, **Password Keeper**, **Calculator**, **Clock**, **Calendar**, **Contacts**, **File Manager**, **Pictures/Videos/Music**, and **Assistant** for offline local device search.)*

---

## Realistic use cases in 2026

It is a 2015 phone with a dual-core 1.5 GHz Krait CPU, 2 GB RAM, and Android 4.3, so heavy modern social apps and banking/messaging apps requiring Android 6+ (such as Signal or WhatsApp) will not run. Where it genuinely shines:

- **Pocket e-reader & document viewer:** KOReader v2026.07.1 on a sharp 5-inch 720p screen with microSD storage and multi-day standby battery.
- **Offline media player & bedside white-noise machine:** VLC 3.7.1 with hardware 1080p H.264 decode, 3.5 mm headphone jack, and Chroma Doze 4.4.
- **Smooth YouTube & distraction-free modern web:** Native **AL Browser** (TLS 1.3, 30 fps 480p/720p NEON YouTube with portrait/landscape auto-rotation and large native fullscreen controls, ad/font blockers, Reader Mode, zero-RAM tabs) plus **BlackBerry Hub** for standard IMAP email without modern smartphone clutter.
- **Simple camera, voice notes, and offline utilities:** Open Camera, Voice Recorder, offline calculator/notes, and classic ARMv7 Android 4.x apps.

---

## Quick Start

### 1. First-time flash and full restore (tested on Linux)
Once you have downloaded the prerequisites below into `leap/firmware/` and `leap/v4root/`:

```sh
# 1. Flash stock OS + radio, then build and flash hardened AutoRoot v4.5 (reboots a powered-on
#    USB-connected phone in normal 0fca:8017 mode into BootROM hands-free without unplugging;
#    guards password attempts; bakes /var/addons/afterlife, USB-only SSH, default Do Not Disturb,
#    Amazon blocker, Mozilla 2026 CAs, TLS 1.2 shim, and a unique SSH host key)
leap/scripts/flash-bb10.sh --all --pubkey ~/.ssh/bb10_leap.pub

# 2. One-command post-flash setup (--wait polls for USB SSH automatically after first boot;
#    add --reset-known-host if you generated a fresh AutoRoot host key;
#    runs hardening, Android + native 2026 CAs, TLS 1.2 shim, debloat 16 dead apps + Amazon block,
#    clock/TZ sync + default Do Not Disturb, optional AL Browser, auto-installs any APKs in
#    common/apks/ + leap/apks/ and term51 if present (gracefully skipping if absent), and applies layout)
leap/scripts/setup-bb10.sh --wait --with-al-browser --apply-layout bb10
```

> **Hands-free flashing note:** When the Leap is powered on and connected over USB in normal OS mode (`0fca:8017`, not mass-storage `0fca:8014`), `bb10mt` automatically reboots it into BootROM and starts flashing without unplugging or pressing any buttons (watch for the green LED). Only power-cycle manually if the phone is off, stuck in BootROM, or in mass-storage mode.

### Approximate timing (measured on Leap STR100-2)

**Start-to-finish total:** **~15-16 minutes** if already on BB10 `10.3.3.3216` (`~22-25 minutes` if flashing stock `10.3.3.3216` first with `--all`). Plan **~30-45 minutes** the very first time from scratch including downloading and splitting the 3.07 GB autoloader (plus ~25-45 min if compiling AL Browser's WPE WebKit from source).

| Stage | Approx. Time | Notes |
| --- | ---: | --- |
| Split stock autoloader (`al_inspect.py`, first time only) | **~10-20 s** | Splits `3.07 GB` `.exe` into OS + radio `.signed` images |
| Build hardened AutoRoot v4.5 `.0.unsigned` (first time only) | **~45 s - 2 min** | Measured `47 s` on NVMe SSD; cached in `leap/firmware/rooted-v45/` |
| Flash Stock OS + Radio (`flash-bb10.sh --stock`, if needed) | **~5 min** | Required once if phone is not already on `10.3.3.3216` (`3.01 GB` OS + `55 MB` radio) |
| Flash AutoRoot v4.5 + Radio (`flash-bb10.sh --root`) | **~3.5-4 min** | Measured `3m 30s` hands-free over USB (`bb10mt` v0.6) |
| First boot after AutoRoot v4.5 flash (USB SSH + `afterlife-v4-init`) | **~3-3.5 min** | Measured `3m 20s` (`140 s` to USB SSH + `60 s` init); `setup-bb10.sh --wait` polls automatically |
| One-command setup (`setup-bb10.sh --with-al-browser --apply-layout`) | **~4-4.5 min** | Measured `4m 13s` with AL Browser, `term51`, 9 APKs via collaborative `pm install`, 6.7 MB static F-Droid DB, layout, and health check |
| Post-layout cold reboot to ready (`afterlife-v4-init` done) | **~3.5-4 min** | Measured `4m 10s` (`1243 MB` free RAM, persistent root, no PC required) |
| **Total: AutoRoot v4.5 flash -> full restore + reboot (on 10.3.3.3216)** | **~15-16 min** | `3m 30s` flash + `3m 20s` first boot + `4m 13s` setup + `4m 10s` layout reboot |
| **Total: full wipe (`--all` stock 10.3.3.3216 + v4.5 -> full restore)** | **~22-25 min** | Adds `~5 min` stock OS/radio flash + one boot |
| **Total: first time from scratch (downloads + image build)** | **~30-45 min** | Depends on 3.07 GB download speed (add ~25-45 min if building AL Browser from source) |

> **What you will see on the Leap screen:** During `flash-bb10.sh` the screen stays black with only the **green LED** lit until the phone reboots. During `setup-bb10.sh` (~4-4.5 min) there is no on-phone progress bar; watch the Linux terminal until `ALL CHECKS PASSED (0 warnings)` and wait for the clean reboot after `--apply-layout`.
> **F-Droid 1.12.1:** Whenever `org.fdroid.fdroid_1012051.apk` is installed (from `common/apks/`, `leap/apks/`, or an explicit path), `setup-bb10.sh` automatically builds and deploys the ~6.7 MB static Android 4.3-only F-Droid catalog (`3,087` compatible apps, dark mode, Wi-Fi icons/screenshots, `UpdateService` disabled) via [../common/scripts/build_fdroid_static_db.py](../common/scripts/build_fdroid_static_db.py).

#### Tested Android 4.3 APKs & BB10 addons

| App / Addon | Tested Version / File | Source |
| --- | --- | --- |
| **F-Droid** | `1.12.1` (`org.fdroid.fdroid_1012051.apk`) | [F-Droid Archive (old Android docs)](https://f-droid.org/en/docs/Running_on_old_Android_versions/) |
| **Fennec F-Droid** | `68.12.0` (`org.mozilla.fennec_fdroid_689400.apk`) | [F-Droid Archive (`org.mozilla.fennec_fdroid`)](https://f-droid.org/packages/org.mozilla.fennec_fdroid/) |
| **VLC** | `3.7.1` ARMv7 (`org.videolan.vlc_13070105.apk`) | [F-Droid (`org.videolan.vlc`)](https://f-droid.org/packages/org.videolan.vlc/) |
| **KOReader** | `v2026.07.1` ARM (`koreader-android-arm-*.apk`) | [GitHub `koreader/koreader` releases](https://github.com/koreader/koreader/releases) |
| **Open Camera** | `1.53.1` (`net.sourceforge.opencamera_90.apk`) | [F-Droid (`net.sourceforge.opencamera`)](https://f-droid.org/packages/net.sourceforge.opencamera/) |
| **Chroma Doze** | `4.4` (`net.pmarks.chromadoze_30.apk` / `_25.apk`) | [F-Droid (`net.pmarks.chromadoze`)](https://f-droid.org/packages/net.pmarks.chromadoze/) |
| **`term51`** (native BB10 terminal) | `v0.0.2` (`io.github.xiazy.term51.bar`) | [GitHub `bb10root/term51`](https://github.com/bb10root/term51) |

> **APK folder convention (optional, zero forced apps):** Drop any Android 4.3 `.apk` files you want on both Leap and PlayBook into git-ignored `common/apks/`, and Leap-only apps (like `org.mozilla.fennec_fdroid_689400.apk` and `io.github.xiazy.term51.bar`) into `leap/apks/`. `setup-bb10.sh` installs whatever is present and gracefully skips anything you did not download (pass `--skip-apks` / `--skip-term51` to opt out, or pass explicit `.apk` paths to override).

Or run the base setup and optional components step by step:

```sh
# Base setup (hardening, 2026 CAs, TLS 1.2 shim, debloat, clock/TZ sync, health check)
leap/scripts/setup-bb10.sh bb10

# Optional: build & deploy AL Browser (shared native WPE WebKit 2.36.8 + TLS 1.3 browser)
common/al-browser/deploy.sh bb10

# Optional: install any compatible Android 4.3 APKs headlessly over SSH
# (auto-extracts package, launcher activity, display name, icons, and BB10 hardware permissions)
leap/scripts/install-apk.sh --host bb10 /path/to/koreader.apk /path/to/vlc.apk /path/to/opencamera.apk

# Optional: apply clean Home Screen layout (triggers clean reboot) and verify health
leap/scripts/apply-layout.sh bb10
leap/scripts/check-health.sh bb10
```

---

## Known limitations

- **Android 4.3 (API 18) ceiling:** Apps requiring Android 5.0+ or Google Play Services (e.g., Signal, modern WhatsApp, banking apps) cannot run.
- **3G/VoLTE carrier sunset:** In regions where 2G/3G networks are shut down, BB10 phones work best as Wi-Fi devices (cellular voice on non-VoLTE networks may not connect).
- **2012 video silicon:** MSM8960 decodes H.264, MPEG-4, H.263, and VC-1/WMV in hardware; VP8, VP9, HEVC, and AV1 decode on CPU in VLC.
- **First-time flashing wipes all data:** Always back up anything on the device before flashing.

---

## Reproducing from scratch (flashing & rooting on Linux)

Download these public prerequisites into git-ignored folders:

| Prerequisite | Place in | Source | Verification |
| --- | --- | --- | --- |
| Stock autoloader `Z30_10.3.3.3216_STA100.exe` (3.07 GB, shared by Z30, Classic, and Leap; use your model's 10.3.3 autoloader for Z10/Q10/Passport) | `leap/firmware/` | [Internet Archive (`z30-10333216-sta100`)](https://archive.org/details/z30-10333216-sta100) | MD5 `497e5a918a214c09f944fb921d3c8c19` |
| AutoRoot v4.5 toolkit (`autoroot_v4.zip` + `v4.5.zip` overlay) | `leap/v4root/` | [bb10.root.sx](https://bb10.root.sx/blog/autoroot-back-to-the-roots) | Includes [`bb10mt`](https://github.com/bb10root/bb10mt) v0.6 (`batch` mode), `libscs.so.1`, `libslog2.so.1`, and `/var/rootdata/installer` |
| [Psyden57](https://github.com/Psyden57) GCC 9.3 toolchain *(optional: only needed to build `tls12_unlock.so` or AL Browser from source instead of running `common/scripts/fetch-prebuilt.sh`)* | `playbook/sdk/psyden-gcc9/playbook-gcc9/` | [Psyden57/BB-PlayBook-gcc-9.3.0](https://github.com/Psyden57/BB-PlayBook-gcc-9.3.0) | See [../playbook/README.md](../playbook/README.md) |

High-level Linux flash & root steps (full walkthrough in [notes/flashing-bb10-from-linux.md](notes/flashing-bb10-from-linux.md)):

1. **Pre-built open-source binaries (recommended, skips cross-compiling):** Run `common/scripts/fetch-prebuilt.sh` to download `libtls12_unlock.so` and AL Browser from [GitHub Releases](https://github.com/veerman/blackberry-afterlife/releases) (or pass `--core-only` if you do not want AL Browser).
2. **Host setup:** Install `fuse2` and `libusb`, copy [../common/51-blackberry.rules](../common/51-blackberry.rules) to `/etc/udev/rules.d/`, and add a `bb10` host block to `~/.ssh/config` (`HostName 169.254.0.1`, `User root`, `IdentityFile ~/.ssh/bb10_leap`, `Ciphers aes128-ctr`, `HostKeyAlgorithms +ssh-rsa`, `PubkeyAcceptedAlgorithms +ssh-rsa`; see [notes/flashing-bb10-from-linux.md](notes/flashing-bb10-from-linux.md)).
3. **Preflight check:** Run `leap/scripts/flash-bb10.sh --check` (verifies `bb10mt`, `libfuse.so.2`, Leap ID `06002e0a=LDR_29` in `bb10mt.ini`, and `patch.txt`).
4. **Flash stock + AutoRoot v4.5:** Run `leap/scripts/flash-bb10.sh --all --pubkey ~/.ssh/bb10_leap.pub` (or `--stock` and `--root` separately). It splits the autoloader, generates a unique PEM RSA host key, bakes `/var/addons/afterlife` + USB-only SSH + default Do Not Disturb + Mozilla 2026 CAs + TLS 1.2 shim into the `.0.unsigned` AutoRoot image, and flashes hands-free over USB with automatic BootROM retries and wrong-password abort protection.
5. **Run Quick Start above (`leap/scripts/setup-bb10.sh`).**

---

## Scripts and engineering docs

| Path | Purpose |
| --- | --- |
| [notes/engineering-notes.md](notes/engineering-notes.md) | **For developers & AI agents:** consolidated BB10 pitfalls, dead ends, benchmarks, cold-boot architecture, AL Browser QNX 8.0 fixes, and headless APK mechanics |
| [notes/flashing-bb10-from-linux.md](notes/flashing-bb10-from-linux.md) | Step-by-step Linux flashing guide and troubleshooting |
| [scripts/flash-bb10.sh](scripts/flash-bb10.sh), [scripts/setup-bb10.sh](scripts/setup-bb10.sh) | One-command Linux flasher/AutoRoot v4.5 builder (with BootROM retry + password-attempt guard) and one-command post-flash setup orchestrator |
| [scripts/deploy-hardening.sh](scripts/deploy-hardening.sh), [scripts/afterlife-v4-init.sh](scripts/afterlife-v4-init.sh), [scripts/sshd-usb.sh](scripts/sshd-usb.sh) | Persistent hardened AutoRoot v4.5 addon (`/var/addons/afterlife`), USB-only key-only `sshd` (`ifwatchd`), dead-daemon cleanup, RAM-only overlays, and AL Browser `pathtrust` |
| [scripts/sync-cacerts.sh](scripts/sync-cacerts.sh), [src/tls12_unlock.c](src/tls12_unlock.c), [scripts/deploy-tls12.sh](scripts/deploy-tls12.sh) | Android 4.3 + native BB10 OpenSSL Mozilla 2026 CA store + clean-room TLS 1.2 & ECDHE-GCM shim |
| [scripts/debloat-dead-apps.sh](scripts/debloat-dead-apps.sh) | Uninstalls 16 dead cloud apps via `on -u upd /bin/sh` (14 also stripped at image-build time in `--v4`, preserving `sys.appworld` and `sys.smartcard` required by AutoRoot v4.5) and blocks Amazon reinstall |
| [scripts/install-apk.sh](scripts/install-apk.sh) | Headless CLI `.apk` installer using BB10's official collaborative `QNXInstallerService` (`on -u 810:10011` `pm install -r`), atomically registering `/data/data/<pkg>` in Android `PackageManager` and waiting for the async `/apps/<pkg>.*` Home Screen wrapper |
| [scripts/apply-layout.sh](scripts/apply-layout.sh), [layout/core.personal](layout/core.personal) | Applies the clean Home Screen layout: Page 1 holds optional AL Browser (tile 1), all installed Android APKs, optional `term51`, then F-Droid, Dev Mode (`settings://devmode`), and Settings; Page 2+ holds all native BlackBerry 10 apps starting with Clock, Calculator, Calendar, File Manager, Pictures, Videos, Music, Remember, Docs To Go, and Hub; reboots cleanly |
| [scripts/check-health.sh](scripts/check-health.sh) | Read-only pass/skip/warn verification (non-zero exit on warnings) of clock, AutoRoot v4.5, USB SSH, hardening, dead daemons, Amazon block, Android + native CAs, TLS 1.2 shim, optional AL Browser, optional `term51`, and optional F-Droid static Android 4.3 catalog |
