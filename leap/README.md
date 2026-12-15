# BlackBerry 10 Revival Guide (Linux, 2026)

If you have an old **BlackBerry 10 phone** sitting in a drawer, this guide turns it from abandoned hardware into a clean, fast, useful everyday tool again, using only Linux (no Windows at any step).

![Debloated BlackBerry Leap Home Screen with AL Browser, Fennec F-Droid, VLC, ChromaDoze, Open Camera, KOReader, and Term49](images/home-screen.png)

Everything here was built and cold-boot verified on a **BlackBerry Leap (STR100-2)** running BB10 `10.3.3.3216`, and the browser, scripts, and tooling are written to work across the **BlackBerry 10 family** (Leap, Z30, Z10, Q10, Q5, Classic, and Passport).

---

## Why these phones still matter

BlackBerry 10 phones were built with solid hardware, crisp displays, physical keyboards (on Q10/Q5/Classic/Passport), headphone jacks, microSD slots, and a genuine QNX POSIX OS with a built-in **Android 4.3** compatibility layer. On **January 4, 2022**, BlackBerry shut down its cloud servers, leaving stock BB10 phones stuck on a broken setup wizard, cluttered with dead apps (BBM, Blend, Amazon Appstore, BlackBerry World), and running an Android 4.3 layer locked to TLS 1.0 with expired 2018 certificates.

**Afterlife** cleans up the dead cloud clutter, fixes and hardens persistent root, upgrades Android 4.3 to modern TLS 1.2 + 2026 root certificates, adds our native **AL Browser** (TLS 1.3 + Mobile/Desktop toggle), and lets you install modern open-source Android apps headlessly from Linux.

> **Using another BlackBerry 10 model?** The Leap shares its `Z30` autoloader (`STA100`) with the **Z30** and **Classic**. **Z10**, **Q10/Q5**, and **Passport** use their own model-specific autoloaders and AutoRoot v3 images, but once rooted on BB10 10.3.3, our hardening, CA sync, TLS 1.2 unlock, debloat, headless APK installer, clock sync, and **AL Browser** (which auto-detects screen resolution, GPU driver, and RAM) apply across BB10 10.3.3 devices.

---

## Stock BB10 vs. Revived BB10

| Capability | Stock BB10 10.3.3 (in 2026) | Revived BB10 (Afterlife) |
| --- | --- | --- |
| **Setup & dead bloat** | Broken BBID setup, 12+ dead cloud apps, Amazon Appstore auto-reinstalls on boot | Setup skipped, 12 dead apps uninstalled, Amazon reinstall permanently blocked, **0 dead cloud daemons** |
| **Web browsing** | 2012 stock WebKit1 (breaks on modern JS/CSS) | Native **AL Browser** (WPE WebKit 2.36.8, OpenSSL 3.5.0 TLS 1.3 + ML-KEM, Mobile/Desktop toggle, instant page halt) + **Fennec 68.12** |
| **Android 4.3 HTTPS** | Locked to TLS 1.0 with 204 expired 2018 CAs | **TLS 1.2 + ECDHE-AES-GCM** shim in `zygote` + **428 CAs** (236 Mozilla 2026 + stock), RAM-overlaid so signed `/apps` stays stock |
| **Video playback** | Native Videos app only | **VLC 3.7.1** (2026 build) using Qualcomm MSM8960 hardware decode (**44.7 fps** 720p / **34.5 fps** 1080p H.264, **56.4 fps** MPEG-4) |
| **E-books & PDFs** | Legacy Adobe Reader only | **KOReader v2026.07.1** (2026 build, EPUB/PDF/DJVU/MOBI/CBZ with built-in modern OpenSSL) |
| **Root stability & security** | AutoRoot v3 breaks Android apps (`chmod 777`), `btool` times out at 30 s, runaway 48 MB log loop, Wi-Fi SSH open | **Persistent hardened root:** Android fixed, self-detaching `btool`, `-27.6 s` faster boot (`137.6 s`), `+183 MB` free RAM, **USB-only key-only SSH** (`169.254.0.1`) |
| **App installation** | Tap APKs manually on phone | One-command headless SSH installer ([scripts/install-apk.sh](scripts/install-apk.sh)) |

---

## Recommended open-source apps

We do not host or link directly to third-party APK files. Every app below is open-source software verified live on the Leap (obtain from its official project release page or F-Droid and check the SHA-256 hash):

| App | Project / License | Version & Build Date | Why We Include It | Verified APK SHA-256 |
| --- | --- | --- | --- | --- |
| **AL Browser** | Afterlife (MIT / LGPL-2.1) | Native QNX ([common/al-browser/](../common/al-browser/)) | Modern WPE WebKit 2.36.8 + OpenSSL 3.5.0 (TLS 1.3 + ML-KEM), Mobile/Desktop toggle, instant halt & cache clear on navigation, zero Android overhead | *(built from source)* |
| **KOReader** | KOReader (AGPL-3.0) | `v2026.07.1` (`2026-08-01`, ARMv7 `minSdk=18`) | Actively maintained 2026 e-book & PDF reader (EPUB, PDF, DJVU, MOBI, CBZ) with bundled modern OpenSSL; turns a 5" 720p BB10 screen into a crisp pocket reader | `37c5b72202241ee8e85d186b9147534ffde28d39a98981e3e8f794274ee7df93` |
| **VLC for Android** | VideoLAN (GPL-3.0) | `3.7.1` / `13070105` (`2026-07-14`) | Actively maintained 2026 media player; leverages hardware H.264/MPEG-4/VC-1 decode up to 1080p30 | `0c316a06fdb44efbdaa9ba7f39c7fd7d5b4efc0e61b2b7a94a008e7625f699cd` |
| **Open Camera** | Open Camera (GPL-3.0) | `1.53.1` / `90` (`2024-06-04`) | Last Open Camera version supporting Android 4.3; adds manual ISO/exposure/focus, grid overlays, and HDR | `3b58721af4a79f42f5e6f6832a998493719b519f0d65d942d15a9593845049e4` |
| **Chroma Doze** | ChromaDoze (GPL-3.0) | `4.4` / `30` (`2025-07-27`) | Clean open-source bedside white-noise generator with live frequency shaping and low CPU use | `79823921cfeb823a750af156d902a067fa013eb404dde7ba44058ac76e8f0e1f` |
| **Fennec F-Droid** | Mozilla / F-Droid (MPL-2.0) | `68.12.0` / `689400` (`2020-08-28`) | Last Firefox-based browser compiled for Android 4.3; bundles its own NSS TLS 1.3 stack as a backup browser | `22ae009aedbe64c528ceb16021a9c23c4f7c68269849cd5a8c7a2f20136217e4` |

*(Native BlackBerry apps that still work well offline/standard: **BlackBerry Hub** for IMAP/POP/SMTP/Exchange/SMS, **Docs To Go**, **Remember**, **Password Keeper**, **Calculator**, **Clock**, **Calendar**, **Contacts**, **File Manager**, **Pictures/Videos/Music**, and **Assistant** for offline local device search. Optional native terminal: **Term49**.)*

---

## Realistic use cases in 2026

It is a 2015 phone with a dual-core 1.5 GHz Krait CPU, 2 GB RAM, and Android 4.3, so heavy modern social apps and banking/messaging apps requiring Android 6+ (such as Signal or WhatsApp) will not run. Where it genuinely shines:

- **Pocket e-reader & document viewer:** KOReader v2026.07.1 on a sharp 5-inch 720p screen with microSD storage and multi-day standby battery.
- **Offline media player & bedside white-noise machine:** VLC 3.7.1 with hardware 1080p H.264 decode, 3.5 mm headphone jack, and Chroma Doze 4.4.
- **Distraction-free web lookup & IMAP email:** Native **AL Browser** (TLS 1.3, fast Mobile mode) plus **BlackBerry Hub** for standard email/calendar without modern smartphone clutter.
- **Simple camera, voice notes, and offline utilities:** Open Camera, Voice Recorder, offline calculator/notes, and classic ARMv7 Android 4.x apps.

---

## Quick Start

### 1. First-time flash and full restore (Linux only)
Once you have downloaded the prerequisites below into `leap/firmware/` and `leap/v3root/`:

```sh
# 1. Flash stock OS + radio, then build and flash hardened AutoRoot v3 (auto-retries BootROM,
#    guards password attempts, patches Android *.cfg perms, bakes hardened btool/install.sh/USB SSH,
#    and generates a unique SSH host key)
leap/scripts/flash-bb10.sh --all --pubkey ~/.ssh/bb10_leap.pub

# 2. One-command post-flash setup (--wait polls for USB SSH automatically after first boot;
#    add --reset-known-host if you generated a fresh AutoRoot host key;
#    runs hardening, Android + native 2026 CAs, TLS 1.2 shim, debloat 12 dead apps + Amazon block,
#    clock/TZ sync, optional AL Browser / APKs / Home Screen layout + 1-tap Dev Mode shortcut)
leap/scripts/setup-bb10.sh --wait --with-al-browser --apply-layout bb10 [vlc.apk koreader.apk opencamera.apk chromadoze.apk]
```

### Approximate timing (measured on Leap STR100-2)

| Stage | Approx. Time | Notes |
| --- | --- | --- |
| Split stock autoloader (`al_inspect.py`, first time only) | **~10-20 s** | Splits `3.07 GB` `.exe` into OS + radio `.signed` images |
| Build hardened AutoRoot v3 `.0.unsigned` (first time only) | **~30 s - 2 min** | Measured `28 s` on NVMe SSD; cached in `leap/firmware/rooted-ssh/` |
| Flash Stock OS + Radio (`flash-bb10.sh --stock`, if needed) | **~5 min** | Required once if phone is not already on `10.3.3.3216` (`3.01 GB` OS + `55 MB` radio) |
| Flash AutoRoot v3 + Radio (`flash-bb10.sh --root`) | **~3 min** | Measured `3m 3s` over USB |
| First boot after AutoRoot flash (root + USB SSH come up) | **~3-4 min** | `setup-bb10.sh --wait` polls automatically until SSH is ready |
| One-command setup (`setup-bb10.sh --with-al-browser --apply-layout` + 4-5 APKs) | **~3-4 min** | Hardening, 428 Android + 330 native CAs, TLS 1.2, debloat, AL Browser, APKs, layout reboot |
| **Total: AutoRoot flash -> full restore (already on 10.3.3.3216)** | **~10-12 min** | Add `~5 min` + one boot if flashing stock 10.3.3.3216 first (`--all`) |
| **Normal cold reboot after setup (hands-free, persistent root)** | **~2-2.5 min** | Measured `137.6 s` (`-27.6 s` vs stock AutoRoot), no PC required |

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
| AutoRoot v3 toolkit (`v3root.zip`) | `leap/v3root/` | [bb10.root.sx](https://bb10.root.sx/blog/pre-rooted-autoloaders-v3) | Includes [`bb10mt`](https://github.com/bb10root/bb10mt) and `root_v3.sh` |
| [Psyden57](https://github.com/Psyden57) GCC 9.3 toolchain (only needed to rebuild `tls12_unlock.so` or AL Browser) | `playbook/sdk/psyden-gcc9/playbook-gcc9/` | [Psyden57/BB-PlayBook-gcc-9.3.0](https://github.com/Psyden57/BB-PlayBook-gcc-9.3.0) | See [../playbook/README.md](../playbook/README.md) |

High-level Linux flash & root steps (full walkthrough in [notes/flashing-bb10-from-linux.md](notes/flashing-bb10-from-linux.md)):

1. **Host setup:** Install `fuse2` and `libusb`, and copy [../common/51-blackberry.rules](../common/51-blackberry.rules) to `/etc/udev/rules.d/`.
2. **Preflight check:** Run `leap/scripts/flash-bb10.sh --check` (verifies `bb10mt`, `libfuse.so.2`, Leap ID `06002e0a=LDR_29` in `bb10mt.ini`, and `patch.txt`).
3. **Flash stock + AutoRoot v3:** Run `leap/scripts/flash-bb10.sh --all --pubkey ~/.ssh/bb10_leap.pub` (or `--stock` and `--root` separately). It splits the autoloader, applies [autoroot-v3-patch.txt.diff](autoroot-v3-patch.txt.diff), generates a unique PEM RSA host key, builds the `.0.unsigned` AutoRoot image, and flashes with automatic BootROM retries and wrong-password abort protection.
4. **Run Quick Start above (`leap/scripts/setup-bb10.sh`).**

---

## Scripts and engineering docs

| Path | Purpose |
| --- | --- |
| [notes/engineering-notes.md](notes/engineering-notes.md) | **For developers & AI agents:** consolidated BB10 pitfalls, dead ends, benchmarks, cold-boot architecture, AL Browser QNX 8.0 fixes, and headless APK mechanics |
| [notes/flashing-bb10-from-linux.md](notes/flashing-bb10-from-linux.md) | Step-by-step Linux flashing guide and troubleshooting |
| [autoroot-v3-patch.txt.diff](autoroot-v3-patch.txt.diff) | Fixes AutoRoot v3's `chmod 777` bug that breaks Android apps |
| [scripts/flash-bb10.sh](scripts/flash-bb10.sh), [scripts/setup-bb10.sh](scripts/setup-bb10.sh) | One-command Linux flasher/AutoRoot builder (with BootROM retry + password-attempt guard) and one-command post-flash setup orchestrator |
| [scripts/deploy-hardening.sh](scripts/deploy-hardening.sh), [scripts/install.sh](scripts/install.sh), [scripts/btool](scripts/btool), [scripts/sshd-usb.sh](scripts/sshd-usb.sh) | Persistent hardened root, USB-only key-only `sshd` (`ifwatchd`), dead-daemon & migration-log cleanup, RAM-only overlays, and AL Browser `pathtrust` |
| [scripts/sync-cacerts.sh](scripts/sync-cacerts.sh), [src/tls12_unlock.c](src/tls12_unlock.c), [scripts/deploy-tls12.sh](scripts/deploy-tls12.sh) | Android 4.3 + native BB10 OpenSSL Mozilla 2026 CA store + clean-room TLS 1.2 & ECDHE-GCM shim |
| [scripts/debloat-dead-apps.sh](scripts/debloat-dead-apps.sh) | Uninstalls 12 dead cloud apps via `__upd` and blocks Amazon reinstall |
| [scripts/install-apk.sh](scripts/install-apk.sh) | Headless CLI `.apk` installer via BB10 `upd` (`action::install_apk`) with automatic `AndroidManifest.xml` / `resources.arsc` parsing and BB10 hardware permission mapping |
| [scripts/apply-layout.sh](scripts/apply-layout.sh), [layout/core.personal](layout/core.personal) | Applies the saved 20+9 Home Screen layout (resolving `/apps/<pkg>.*` across install methods), adds a native 1-tap `settings://devmode` **Dev Mode** shortcut, and reboots cleanly |
| [scripts/check-health.sh](scripts/check-health.sh) | Read-only pass/skip/warn verification (non-zero exit on warnings) of clock, `getroot`, USB SSH, hardening, dead daemons, Amazon block, Android + native CAs, TLS 1.2 shim, and optional AL Browser |
