# BlackBerry Afterlife

If you have an old **BlackBerry 10 phone** or **BlackBerry PlayBook** sitting in a drawer, this project rescues it from the e-waste bin and turns it into a genuinely useful device again, **straight from Linux** (no Windows autoloader required, unlike older guides; experimental macOS and Windows notes are included below).

BlackBerry shut down its backend services on January 4, 2022, leaving stock devices stuck with dead cloud apps, broken setup wizards, expired certificates, and 2012-era browsers that fail on modern websites. **Afterlife** strips out the dead cloud bloat, hardens root access, updates root certificates and TLS, and ships **AL Browser**: a purpose-built native QNX browser with **WPE WebKit 2.36.8**, **TLS 1.3**, built-in ad/font blocking, and **hardware-accelerated video that plays YouTube smoothly** on both PlayBook and BlackBerry 10.

| Device Family | OS | What Afterlife Gives You | Guide |
| --- | --- | --- | --- |
| **BlackBerry 10 Phones** *(tested on Leap STR100-2; scripts and AL Browser designed for Leap, Z30, Z10, Q10, Q5, Classic, Passport)* | BB10 `10.3.3.3216` (QNX 8.0) | Linux flashing, hardened persistent root (USB-only SSH, zero dead cloud daemons), 16 dead apps removed (Amazon reinstall permanently blocked), flagship native **AL Browser** (TLS 1.3, 30 fps 480p/720p NEON YouTube, auto-rotation, native fullscreen video controls, zero-RAM tabs, bookmarks, ad/font blockers), Android 4.3 upgraded to TLS 1.2 + ECDHE-GCM + 2026 Mozilla CAs, headless APK installer, and **F-Droid** | [leap/README.md](leap/README.md) |
| **BlackBerry PlayBook** *(2011 7" Wi-Fi tablet)* | Tablet OS `2.1.0.1917` (QNX 6.5) | Linux flashing + hardened tethered root, 20 dead apps removed, flagship native **AL Browser** (WPE WebKit 2.36.8, TLS 1.3 + ML-KEM, **OMAP4430 Ducati IVA-HD hardware YouTube video + dual-core NEON**, native fullscreen controls, tabs, bookmarks, ad/font blockers), **BB10's Android 4.3 runtime ported to PlayBook** (replacing stock 2.3.3) with ARMv7 NDK + 5-codec Ducati HW decode + clean-room APK installer, and upgraded stock Browser (TLS 1.2 + 236 CAs) | [playbook/README.md](playbook/README.md) |

> [!TIP]
> **Skip cross-compiling (recommended for most users):** Run `common/scripts/fetch-prebuilt.sh` from the repo root to download and SHA-256-verify pre-built open-source binaries (AL Browser, OpenSSL 1.0.2u, PlayBook Android 4.3 shims/launcher, and BB10 `libtls12_unlock.so`) from [GitHub Releases](https://github.com/veerman/blackberry-afterlife/releases). You will not need Podman, Linux cross-compilers, the 2012 BlackBerry Native SDK, or the multi-hour WPE WebKit build. You still bring your own BlackBerry OS autoloader/firmware locally, then run the setup script. Building from source remains optional and fully documented.

---

## Flagship: AL Browser (modern WebKit + smooth YouTube on PlayBook and BB10)

For many owners pulling a PlayBook or BlackBerry 10 phone out of a drawer, **AL Browser alone is the main reason to run Afterlife**. Stock browsers are stuck in 2012-2015, Android 4.3 web/YouTube apps struggle under heavy Java overhead, and Firefox or Chromium cannot be built for QNX 6.5 / 1 GB RAM.

**[AL Browser](common/al-browser/README.md)** is a purpose-built native QNX browser (zero Android runtime overhead) built on **WPE WebKit 2.36.8**, **OpenSSL 3.5.0** (**TLS 1.3 + post-quantum ML-KEM** + current 2026 Mozilla CAs), and **GStreamer 1.20.7 + ARMv7 NEON FFmpeg 5.1.4**. Heavy JavaScript page loads on 2011-2015 silicon still take a few seconds, but once a video starts playing, it delivers arguably the cleanest, smoothest YouTube and modern web video experience available on a PlayBook or BlackBerry 10 device, genuinely saving good hardware from the e-waste bin.

- **Built for low-RAM BlackBerry hardware:** Native WebKit DFA ad & tracker blocker (ON by default), remote web-font blocker (ON by default), lazy image loading, instant page-load halt when you tap the URL bar, **zero-RAM frozen tabs** (up to 16 tabs with a single `WPEWebProcess`), and graceful **crash recovery** (`al://crashed`) if a heavy page ever terminates the renderer.
- **Native fullscreen video UX & BB10 auto-rotation:** Floating inline **`[ Fullscreen ]`** pill on any visible video (no fighting tiny or laggy YouTube overlays), large native fullscreen playback controls (**`X Exit`**, **`-10s`**, **Play/Pause**, **`+10s`**, **Sound/Muted**, interactive scrub bar, 7-second auto-hide, instant touch feedback, keep-screen-awake), and full portrait/landscape **auto-rotation** on BlackBerry 10 with zero screen freezes and zero RAM leaks.
- **Modern daily-driver essentials:** Categorized mobile-first home page (`al://home`, including quick-launch social/reading links and public-domain test videos), one-tap **Star** bookmarks, searchable **History**, persistent **Cookies** with 3rd-party blocking, **Reader Mode**, per-site **Mobile/Desktop** memory, **Settings** (`al://settings`, including max video quality cap and build-date stamp), plus `getUserMedia` camera/microphone and BPS GPS geolocation.
- **Hardware-accelerated & NEON-tuned video pipeline:**
  - **PlayBook:** Custom `qnxducatih264dec` GStreamer decoder drives the OMAP4430 **Ducati IVA-HD DSP** (`6.0 ms` decode) directly into dual-core ARMv7 NEON TILER NV12-to-BGRx conversion, paired with non-blocking compositor video uploads and a triple-buffered opaque `RGBX8888` direct-scanout viewport (`1.6 - 1.8 ms` render).
  - **BlackBerry 10:** Multi-threaded ARMv7 NEON H.264 decoding paired with our custom ARMv7 NEON `videoconvert` fast path (7.7x faster color conversion than stock scalar GStreamer) and non-blocking compositor video uploads.
- **Why root is required for AL Browser:** Unlike Android APKs on BB10, stock (unrooted) BB10 and PlayBook reject unsigned native QNX `.bar` packages, and BlackBerry shut down its signing and debug-token servers in 2022. Rooting once unlocks AL Browser permanently on BB10 (via `pathtrust` on boot) and via tethered root on PlayBook (automatically pinned as icon #1 in the PlayBook dock).

### Measured video performance (real hardware)

| Device | Workload | Rendered FPS | CPU (`WPEWebProcess`, % of 1 core) | Notes |
| --- | --- | --- | --- | --- |
| **BlackBerry PlayBook** *(1 GHz dual-core OMAP4430, 1 GB RAM)* | 360p H.264 (30 fps) | **28.7 fps** | 38.3% (main thread 0.3%) | Ducati IVA-HD + dual-core NEON, 0 drops |
| **BlackBerry PlayBook** | 480p H.264 (30 fps, fullscreen) | **26.0 - 27.6 fps** | 72.8% (main thread 0.5%) | Ducati IVA-HD (`6.0 ms`) + direct scanout (`1.6 - 1.8 ms`), 0 drops across 620 frames |
| **BlackBerry PlayBook** | Live YouTube 480p (`m.youtube.com`) | **17 - 24 fps** *(720p also playable)* | 79.0% (incl. YouTube JS) | 22-24 fps clean player; 17-18 fps with full hydrated UI + captions |
| **BlackBerry Leap** *(1.5 GHz dual-core MSM8960, 2 GB RAM)* | 360p / 480p H.264 (30 fps) | **30.0 fps** | 61.6% at 480p (main thread 0.5%) | NEON H.264 + NEON `videoconvert`, 0 drops |
| **BlackBerry Leap** | 720p H.264 (30 fps) | **30.0 fps** | 116.1% across 2 cores (58% total) | NEON `videoconvert` lifted 720p from 19 fps to 30.0 fps, 0 drops |
| **BlackBerry Leap** | Live YouTube 480p (`m.youtube.com`, 6 rotations & 80s soak) | **28.5 - 34.3 fps** | 149% pre-NEON-vc; steady past 63s | Verified across 6 live fullscreen rotations (`0 / 90 / 270`) with 0 `EGL_BAD_ALLOC` and 0 MB leak |

AL Browser releases are versioned by **build date** (`YYYY-MM-DD`, tagged `vYYYY.MM.DD` in [GitHub Releases](https://github.com/veerman/blackberry-afterlife/releases)). Full feature list and build instructions: [common/al-browser/README.md](common/al-browser/README.md).

---

## Why root is required (security on end-of-life hardware)

On actively supported devices, rooting is usually a security trade-off. On abandoned, end-of-life hardware whose vendor shut down updates and cloud infrastructure in 2022, the reverse is true: leaving a stock PlayBook (2013) or BB10 phone (2018) untouched leaves it either **broken** or **insecure by default** on modern networks.

- **Stock defaults are outdated and exposed:** Stock firmware ships with expired 2012-2016 CA bundles, deprecated TLS 1.0/1.1 defaults (OpenSSL 1.0.0 on PlayBook; TLS 1.1/1.2 disabled by default in Android 4.3), obsolete browser engines, and background cloud daemons polling defunct services.
- **Root is used here strictly for owner-authorized defensive maintenance:** Because BlackBerry no longer ships signed OS updates, root access on your own hardware is the only way to install current 2026 Mozilla root certificates, unlock TLS 1.2/1.3 (OpenSSL 1.0.2u / 3.5.0) and ECDHE-GCM ciphers, remove dead services, and run maintained open-source apps.
- **Community root kits are hardened immediately:** Upstream root toolkits often ship with insecure defaults (wildcard Wi-Fi SSH, shared public keys, empty-password root logins, or unauthenticated `qconn` on port 9090). Afterlife's setup scripts lock those down immediately: replacing default keys with owner-generated keys, enforcing key-only USB SSH (`169.254.0.1`), closing unauthenticated ports, and clearing third-party service URLs.
- **Honest scope and recovery safety:** Hardening dramatically improves transport security and network hygiene, but a 2011-2015 OS kernel is still end-of-life. Treat revived devices as secondary tools (offline media, e-reading, light web lookup) rather than primary banking or credential devices, and keep every change recoverable via stock autoloaders (Afterlife intentionally avoids irreversible RPMB/NVRAM modifications).

---

## What works in 2026

| Capability | BlackBerry 10 (Leap) | BlackBerry PlayBook |
| --- | --- | --- |
| **Flash & root directly from Linux** | Yes ([`bb10mt`](https://github.com/bb10root/bb10mt) + hardened persistent [AutoRoot v4.5](https://bb10.root.sx/blog/autoroot-back-to-the-roots), **~15-16 min** restore / **~22-25 min** full stock+root wipe) | Yes ([`bb10mt`](https://github.com/bb10root/bb10mt) + hardened tethered root by [Psyden57](https://github.com/Psyden57), **~18-20 min** full flash+restore; ~15-20 s after reboot) |
| **Dead cloud bloat removed** | 16 dead apps removed + Amazon reinstall blocked | 20 dead apps removed |
| **Modern HTTPS web browsing** | **AL Browser** (native QNX, WPE WebKit 2.36.8, TLS 1.3 + ML-KEM, 30 fps NEON 480p/720p video, tabs, bookmarks, ad blocker) + Fennec 68.12 | **AL Browser** (WPE WebKit 2.36.8, TLS 1.3 + ML-KEM, Ducati IVA-HD HW YouTube video, tabs, bookmarks, ad blocker) + upgraded stock Browser (TLS 1.2) + Android 4.3 Browser (TLS 1.2) |
| **Android compatibility layer** | Built-in **Android 4.3** (API 18), upgraded to TLS 1.2 + ECDHE-GCM + 236 Mozilla 2026 CAs | **Ported Android 4.3** (API 18) from BB10, with ARMv7 NDK support + TLS 1.2 + 236 CAs |
| **Video & audio decoding** | Stock Qualcomm MSM8960 HW decode (H.264 720p/1080p, MPEG-4, H.263, VC-1/WMV) | Custom 5-codec OMAP4430 Ducati HW plugin + SW VP9 (`libvpx`) & Opus (`libopus`) OMX + `ANativeWindow` Surface RGBA + 44.1 kHz audio fallback |
| **On-device open-source app store** | **F-Droid 1.12.1** pre-seeded with our ~6.7 MB static Android 4.3-only catalog (`3,087` compatible apps, dark mode, auto-updates off) | **F-Droid 1.12.1** with the same ~6.7 MB static Android 4.3-only catalog + clean-room `PBLauncher` APK installer |
| **Realistic daily roles** | Smooth YouTube & modern web browsing (AL Browser), e-book/PDF reader (KOReader), offline media player (VLC), IMAP email (Hub), bedside white-noise machine, travel camera | Dedicated YouTube & media tablet (AL Browser Ducati HW video + VLC + stereo speakers + micro-HDMI), bedside white-noise machine, light web lookup & PDF reader |

---

## Recommended open-source apps

The two core additions that unlock everything else are **AL Browser** (our flagship native TLS 1.3 web and YouTube browser) and **F-Droid** (which opens the door to browsing and installing thousands of Android 4.3-compatible open-source apps directly on the device). Everything else below is completely optional: those are simply example apps I tested for my own personal use cases, not requirements.

We do not host or link directly to third-party APK binaries. Obtain open-source releases from their official project pages or F-Droid and verify with the SHA-256 hash we tested on hardware:

### Core picks
| App | Project / License | Tested Version & Build Date | Why It Matters | Verified APK SHA-256 |
| --- | --- | --- | --- | --- |
| **AL Browser** | Afterlife (MIT / LGPL-2.1) | Build-date releases (`vYYYY.MM.DD`) in [GitHub Releases](https://github.com/veerman/blackberry-afterlife/releases) (or [common/al-browser/](common/al-browser/)) | Flagship native QNX browser (WPE WebKit 2.36.8 + OpenSSL 3.5.0, TLS 1.3 + ML-KEM) with Ducati HW / NEON video acceleration, smooth YouTube playback, native fullscreen video controls, BB10 auto-rotation, zero-RAM tabs, bookmarks, ad/font blockers, and crash recovery | *(open-source; `SHA256SUMS` in Releases)* |
| **F-Droid** | [F-Droid](https://f-droid.org/en/docs/Running_on_old_Android_versions/) (GPL-3.0) | `1.12.1` / `1012051` (`2021-04-28`) | Last F-Droid store for Android 4.0-5.0 (API 14-21), paired with our static Android 4.3-only catalog so you can browse and install other apps directly on-device | `49128b38ccf5cb2676435dba1c6143f78a4e33dcd8bbca91a529881c94528ab5` |

### Optional example apps (tested for personal use cases, not required)
| App | Project / License | Tested Version & Build Date | Example Use Case | Verified APK SHA-256 |
| --- | --- | --- | --- | --- |
| **KOReader** | [KOReader](https://github.com/koreader/koreader) (AGPL-3.0) | `v2026.07.1` (ARMv7, `2026-08-01`) | Actively maintained 2026 e-book & PDF reader (EPUB, PDF, DJVU, MOBI, CBZ) with its own modern OpenSSL stack; still targets Android 4.3 (`minSdk = 18`) | `37c5b72202241ee8e85d186b9147534ffde28d39a98981e3e8f794274ee7df93` |
| **VLC for Android** | [VideoLAN](https://code.videolan.org/videolan/vlc-android) (GPL-3.0) | `3.7.1` / `13070105` (`2026-07-14`) | Actively maintained 2026 media player; uses hardware video decode on both BB10 (MSM8960) and PlayBook (Ducati DSP) | `0c316a06fdb44efbdaa9ba7f39c7fd7d5b4efc0e61b2b7a94a008e7625f699cd` |
| **Chroma Doze** | [ChromaDoze](https://github.com/pmarks-net/chromadoze) (GPL-3.0) | `4.4` / `30` (`2025-07-27`) | Lightweight bedside white-noise generator with customizable spectrum; works smoothly on both BB10 and PlayBook | `79823921cfeb823a750af156d902a067fa013eb404dde7ba44058ac76e8f0e1f` |
| **Open Camera** | [Open Camera](https://sourceforge.net/projects/opencamera/) (GPL-3.0) | `1.53.1` / `90` (`2024-06-04`) | Last Open Camera release supporting Android 4.3; adds manual exposure/ISO/focus and HDR on BB10 phones and PlayBook | `3b58721af4a79f42f5e6f6832a998493719b519f0d65d942d15a9593845049e4` |
| **Fennec F-Droid** | [Mozilla / F-Droid](https://f-droid.org/packages/org.mozilla.fennec_fdroid/) (MPL-2.0) | `68.12.0` / `689400` (`2020-08-28`) | Last Firefox-based browser compiled for Android 4.3; bundles its own NSS TLS 1.3 stack as a backup browser on BB10 | `22ae009aedbe64c528ceb16021a9c23c4f7c68269849cd5a8c7a2f20136217e4` |

*(Optional native BB10 terminal: **[term51](https://github.com/bb10root/term51)** `v0.0.2` adds a local QNX shell, `busybox`, and `dropbear` when placed in `leap/apks/`. **Zero forced apps:** drop any Android 4.3 `.apk` files you want on both devices into git-ignored `common/apks/`, and device-only apps into `leap/apks/` or `playbook/apks/`; both setup scripts install whatever is present and skip gracefully if empty.)*

---

## Repository structure

```text
common/      Shared across BB10 phones and PlayBook:
             - al-browser/     Shared AL Browser source, icon generator, build.sh & deploy.sh
             - fdroid-catalog/ Local web catalog to browse, filter, and save Android 4.3 F-Droid APKs into apks/
             - scripts/        Shared fetch-prebuilt.sh, package-release.sh, bb10mt_pw_guard.py, sync-time.sh, sync_cacerts.py, build_fdroid_static_db.py, sync-fdroid-db.sh, seed_fdroid_defaults.py
             - al_inspect.py, 51-blackberry.rules, root-methods.md

leap/        BlackBerry 10 revival guide & scripts (tested on Leap STR100-2):
             - README.md      Consumer revival guide & Quick Start
             - scripts/       Hardening, CA sync, TLS 1.2 shim, debloat, headless APK installer, layout, health check
             - src/           Clean-room Android 4.3 TLS 1.2 + ECDHE-GCM shim
             - notes/         engineering-notes.md (pitfalls & benchmarks) + flashing-bb10-from-linux.md

playbook/    BlackBerry PlayBook revival guide & ports:
             - README.md      Consumer revival guide & Quick Start
             - android-runtime/  Full BB10 Android 4.3 port + 5-codec Ducati HW decoder + PBLauncher
             - webkit/        WPE WebKit 2.36.8 / GLib / libsoup QNX patches (see WPE-WEBKIT-BUILD-GUIDE.md)
             - openssl/       OpenSSL 1.0.2u TLS 1.2 build for the stock PlayBook Browser
             - notes/         engineering-notes.md (pitfalls & fixes) + rooting-playbook-from-{linux,macos}.md
```

### For developers and AI agents
To avoid repeating solved debugging work or known dead ends, read the consolidated technical notes before modifying code or scripts:
- **BlackBerry 10 (QNX 8.0 / AutoRoot / AL Browser / headless APK install):** [leap/notes/engineering-notes.md](leap/notes/engineering-notes.md)
- **PlayBook (QNX 6.5 / Android 4.3 port / Ducati OMX / HAL shims):** [playbook/notes/engineering-notes.md](playbook/notes/engineering-notes.md)
- **WPE WebKit 2.36.8 cross-compilation from source:** [playbook/WPE-WEBKIT-BUILD-GUIDE.md](playbook/WPE-WEBKIT-BUILD-GUIDE.md) and [common/al-browser/README.md](common/al-browser/README.md)
- **Root persistence comparison (BB10 vs PlayBook):** [common/root-methods.md](common/root-methods.md)

---

## macOS and Windows (experimental)

> [!NOTE]
> **Linux x86_64 is the main tested host OS.** Apple Silicon macOS has one PlayBook flash and setup behind it (see below); the rest of these notes are untested pointers for anyone (or an AI coding agent) adapting this repo on macOS or Windows.

The project splits into two halves with different host requirements:
- **Flashing & SSH deploy** (`bb10mt`, Python 3, `ssh`/`scp`, Bash 3.2-compatible scripts): portable to macOS with minor prerequisites, or to Windows via WSL2. Run `common/scripts/fetch-prebuilt.sh` first to pull pre-built open-source binaries from [GitHub Releases](https://github.com/veerman/blackberry-afterlife/releases) and skip cross-compiling completely.
- **Cross-compiling C/C++ binaries from source (optional)** (`libtls12_unlock.so`, PlayBook Android 4.3 shims/OMX codecs, OpenSSL 1.0.2u, AL Browser / WPE WebKit): only needed if you want to build from source instead of using `fetch-prebuilt.sh`. Requires **Linux x86_64** (or a `linux/amd64` container via Podman/Docker/OrbStack/Colima on macOS, or WSL2 on Windows), because Psyden's GCC 9.3.0 QNX toolchain (`qnx650/x86_64-linux`) is Linux x86_64 only and BlackBerry's 2012 Native SDK 2.1.0 is 32-bit Intel on macOS.

### macOS
- **Apple Silicon, PlayBook:** flashed, rooted, and set up with OpenSSL 1.0.2u + Android 4.3 from an M3 Mac in Dec 2026 (`check-health.sh` passed with 0 warnings; AL Browser not attempted). Walkthrough, a native `bb10mt` build script, a FUSE-free `sys.android` extractor and Podman build scripts: [playbook/notes/rooting-playbook-from-macos.md](playbook/notes/rooting-playbook-from-macos.md). BB10 phones from macOS remain untested.
- **`bb10mt` binaries:** AutoRoot v4.5 (`leap/v4root/`) is described as bundling `bb10mt_aarch64_darwin` (Apple Silicon) and `bb10mt_x64_darwin` (Intel); the AutoRoot downloads reachable in Dec 2026 did not contain a macOS `bb10mt`, so [common/scripts/macos/build-bb10mt-macos.sh](common/scripts/macos/build-bb10mt-macos.sh) builds one. `flash-bb10.sh` and `flash-playbook.sh` auto-select them on macOS; run `chmod +x` (and `xattr -d com.apple.quarantine` if macOS blocks them) and install `libusb` via Homebrew if needed.
- **GNU `timeout`:** Stock macOS lacks `timeout`, which the deploy scripts use for SSH/SCP safety. Install GNU coreutils (`brew install coreutils`) and prepend its `gnubin` directory to `PATH` (e.g., `/opt/homebrew/opt/coreutils/libexec/gnubin`).
- **CA certificates:** `common/scripts/sync_cacerts.py` auto-detects `/etc/ssl/cert.pem`, Homebrew OpenSSL certs, `$AFTERLIFE_CA_BUNDLE`, `$SSL_CERT_FILE`, and Python `certifi` (or pass a Mozilla `cacert.pem` path explicitly).
- **USB networking & verification:** PlayBook **Connect to Mac** mode uses standard CDC-ECM Ethernet (`169.254.0.1`); BB10 USB Ethernet on Apple Silicon is untested. Verify host setup first with `leap/scripts/flash-bb10.sh --check` or `playbook/scripts/flash-playbook.sh --check`.

### Windows (untested)
- **Recommended path (WSL2 + `usbipd-win`):** Run the Linux guides, scripts, and x86_64 cross-compilers directly inside Ubuntu/Debian on WSL2, and forward BlackBerry USB devices (vendor `0fca`) with [`usbipd-win`](https://github.com/dorssel/usbipd-win) (`usbipd attach --wsl --auto-attach`). Expect USB re-enumeration when a device reboots between BootROM and OS/USB Ethernet modes.
- **Native Windows (requires porting):** AutoRoot v4.5 includes `bb10mt.exe` and `PlayBook-root-setup-V3.py` is pure Python, but native Windows needs workarounds for several Linux assumptions: the `.sh` orchestrators need Git Bash/MSYS2 or porting, `common/scripts/bb10mt_pw_guard.py` uses POSIX `pty.fork()`, native Windows OpenSSH does not support `ControlMaster` Unix sockets (scripts fall back to per-command SSH), `common/scripts/sync-time.sh` reads `/etc/localtime`, and Windows 11 needs working BlackBerry USB / WinUSB drivers.

---

## Ground rules, license, and credits

- **Native Linux flashing (no Windows `cap.exe` required):** `common/al_inspect.py` splits autoloader `.exe` archives into raw `.signed` images directly on Linux, and open-source [`bb10mt`](https://github.com/bb10root/bb10mt) flashes them over USB (see the experimental macOS / Windows section above if using another host OS).
- **No third-party binaries in git:** Firmware, toolkits, SDKs, and APKs are excluded via `.gitignore`.
- **No auto-downloading proprietary binaries:** Scripts may only auto-fetch open-source software and official public SDK tools. Proprietary vendor files (firmware, autoloaders, BlackBerry Native SDK) are never fetched by scripts: users download them manually and scripts detect them locally and verify their checksums.
- **License:** Original scripts, source code, and guides are under the [MIT License](LICENSE). Patches to upstream projects keep their original licenses (`playbook/webkit/patches/` follow WebKit's LGPL-2.1/BSD licenses).
- **Disclaimer:** Independent hobby project, not affiliated with or endorsed by BlackBerry Limited. "BlackBerry", "PlayBook", and "Leap" are trademarks used only to identify the hardware. Flashing and rooting erase device data and are done at your own risk.
- **Credits:** [`bb10mt`](https://github.com/bb10root/bb10mt) and [AutoRoot v4.5](https://bb10.root.sx/blog/autoroot-back-to-the-roots) by the [bb10.root.sx](https://bb10.root.sx) team; PlayBook root image ([PlayBook-ROOT-patch](https://archive.org/details/PlayBook-ROOT-patch)), scripts, and [GCC 9.3 PlayBook toolchain](https://github.com/Psyden57/BB-PlayBook-gcc-9.3.0) by [Psyden57](https://github.com/Psyden57); earlier BB10 flashing research by [stanw47/Blackberry-Research](https://github.com/stanw47/Blackberry-Research); [WPE WebKit](https://wpewebkit.org/) and [OpenSSL](https://github.com/openssl/openssl); firmware preserved by the [Internet Archive](https://archive.org/) community.
