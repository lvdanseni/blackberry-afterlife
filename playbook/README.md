# BlackBerry PlayBook Revival Guide (Linux, 2026)

If you have an old **BlackBerry PlayBook** sitting in a drawer, this project turns it into a more capable tablet than it ever was when BlackBerry sold it, straight from Linux (no Windows autoloader required, unlike older guides).

![Debloated PlayBook Home Screen with AL Browser, upgraded stock Browser, and one-tap Android 4.3](images/home-screen.png)

## A brief history of the device

Released in **April 2011**, the BlackBerry PlayBook had solid hardware for its time:

- **Display:** 7-inch 1024x600 IPS LCD with multitouch
- **SoC / GPU:** Dual-core 1 GHz TI OMAP4430 (ARMv7 Cortex-A9 + NEON), PowerVR SGX 540 GPU, IVA-HD ("Ducati") hardware video DSP
- **Memory & Storage:** 1 GB RAM, 16 / 32 / 64 GB flash
- **Hardware:** 5 MP rear + 3 MP front cameras, stereo speakers, 3.5 mm headphone jack, micro-HDMI, Wi-Fi, Bluetooth 2.1+EDR, TI WL128x GPS
- **OS:** BlackBerry Tablet OS 2.1 (QNX-based)

Its biggest disappointment was software support. PlayBook shipped with an early **Android 2.3.3** compatibility layer that could only run pure-Java apps (no native ARM libraries). BlackBerry promised to bring **BlackBerry 10** and its much better **Android 4.3** runtime to the PlayBook, then canceled the upgrade in **June 2013**. Years of neglect followed, and on **January 4, 2022**, BlackBerry shut down its backend services altogether, leaving stock PlayBooks stuck with dead cloud apps, a TLS 1.0 browser that fails on modern HTTPS sites, and an obsolete 2010 Android layer.

**This repository makes good on the canceled BlackBerry 10 promise** by shipping our flagship native **AL Browser** (modern TLS 1.3 WebKit with **Ducati IVA-HD hardware-accelerated YouTube playback**), porting BlackBerry 10's full Android 4.3 runtime (with native ARMv7 app support and 5-codec hardware video decoding) onto the PlayBook, updating root certificates across the device, hardening the root kit, and stripping out the dead BlackBerry services.

> **Why did BlackBerry never ship this?** PlayBook 2.1 already shared the QNX 6.6 kernel and PowerVR SGX graphics family with BlackBerry 10, so BB10's Android 4.3 runtime runs cleanly on top of Tablet OS 2.1's lighter shell once Dalvik heaps are trimmed for 1 GB RAM (`48m`/`64m`). Running the *full* BlackBerry 10 OS and Android 4.3 together inside 1 GB of non-overcommit QNX RAM (BB10 phones had 2 GB) would have been genuinely tight, and once BlackBerry canceled BB10 for PlayBook in June 2013, they never funded a standalone Android 4.3 backport to Tablet OS 2.1.

---

## Stock PlayBook vs. Revived PlayBook

| Capability | Stock PlayBook (Tablet OS 2.1) | Revived PlayBook (Afterlife) |
| --- | --- | --- |
| **Android runtime** | Android 2.3.3 (API 10), pure-Java only | **Android 4.3 (API 18)** ported from BB10, with **ARMv7 native NDK** support |
| **Android apps** | No VLC, no modern media/NDK apps | Runs compatible APKs including **VLC 3.7.1** (2026), **Chroma Doze 4.4** (2025), **KOReader v2026.07.1** (2026), and **Open Camera 1.53.1** |
| **Web browsing & YouTube** | 2012 Browser stuck on TLS 1.0 / expired CAs / broken video | **3 working browsers, led by flagship AL Browser:** WPE WebKit 2.36.8, TLS 1.3 + ML-KEM, **Ducati IVA-HD hardware YouTube video (26-28 fps)**, native fullscreen controls, zero-RAM tabs, bookmarks, ad/font blockers, Reader Mode, camera/mic/GPS, crash recovery + upgraded stock Browser (TLS 1.2 + 236 CAs) + Android 4.3 Browser (TLS 1.2 + ECDHE-GCM + 236 CAs) |
| **Hardware video playback** | Stock player only | **5 hardware codecs** in VLC via OMAP4430 Ducati DSP (H.264, MPEG-4, H.263, MPEG-2, WMV3/VC-1 up to 720p/1080p) + 360p SW decode for VP8/VP9/HEVC/AV1 |
| **Hardware in Android 4.3** | Limited | Physical touch, PlayBook virtual keyboard, 48 kHz audio + Sound Recorder, Wi-Fi, 5 MP front/rear Camera, GPS, Bluetooth 2.1+EDR |
| **Dead BlackBerry bloat** | 20 broken cloud apps (App World, Bridge, Weather...) | Removed cleanly (keeping `sys.bbbridge` needed by the stock Browser) |
| **Security (rooted)** | Open unauthenticated root shell on port 9090, empty-password SSH | Hardened: port 9090 closed, key-only SSH, third-party key and URLs removed |

---

## What it can do now

### 1. Full Android 4.3 with native ARMv7 apps
Ported from BlackBerry 10.3.3 using clean-room QNX compatibility shims, Android 4.3 launches with a single tap from the PlayBook Home Screen into a custom PlayBook-styled home launcher (**PBLauncher**).

![PlayBook-styled Android 4.3 Home Launcher running live at 1024x600](images/android43-launcher.png)

![Android 4.3 top-bezel swipe Controls menu with Home, Close App, Back, Keyboard, Portrait/Landscape rotation lock, Volume controls, and Stop Android](images/android43-controls.png)

- Runs pure-Java and **ARMv7 native NDK** APKs targeting Android 4.3 or older (`minSdkVersion <= 18`).
- Full hardware integration: physical multitouch, PlayBook's on-screen virtual keyboard, 48 kHz stereo speaker and headphone audio, Sound Recorder, Wi-Fi with TLS 1.2 + ECDHE-GCM and 2026 Mozilla root CAs, front and rear Camera (live viewfinder + 5 MP JPEG capture), onboard GPS (TI WL128x), Bluetooth 2.1+EDR discovery/pairing, true 90-degree screen rotation, local timezone sync, and a built-in Downloads viewer.
- Tuned for PlayBook's 1 GB RAM: Dalvik heaps capped at `48m`/`96m`, boot-cached Android apps trimmed automatically, single-app mode auto-stops closed apps on return to PBLauncher, and unused/dead-cloud PlayBook daemons (`ema`, `printd`, `ebm`, `pim`, `bbidd`, `bbio-cm`, `bbio-drp`, `bbio-httpproxy`, `bbio-ippp`, `paymentsystem`, `appupdatenotifier`) are stopped on root. Includes an animated boot splash with live stage progress + `MM:SS` stopwatch and a top-bezel swipe Controls overlay (`HOME`, `CLOSE APP`, `BACK`, `KEYBOARD`, `PORTRAIT`/`LANDSCAPE`, `VOL -`, `VOL +`, and `STOP ANDROID` to fully shut down Android 4.3 and reclaim ~376 MB RAM).
- Full details and build steps: [android-runtime/README.md](android-runtime/README.md).

### 2. Flagship AL Browser (hardware-accelerated YouTube + modern TLS 1.3 web) + two backup browsers
You have three working ways to browse the modern HTTPS web on the PlayBook:

1. **AL Browser (flagship, pinned to dock slot #1):** Arguably the most capable web and YouTube experience available on a BlackBerry PlayBook. Built natively on QNX (zero Android overhead) with **WPE WebKit 2.36.8**, ARMv7 JIT, **OpenSSL 3.5.0 (TLS 1.3 + post-quantum ML-KEM)**, HTTP/2, CSS Grid/Flexbox/SVG/WebP, and **GStreamer 1.20.7 + OMAP4430 Ducati IVA-HD hardware H.264 decoding** (`6.0 ms` DSP decode + dual-core ARMv7 NEON conversion + direct-scanout `RGBX8888` viewport, delivering **28.7 fps** at 360p, **26.0 - 27.6 fps** with 0 drops at 480p fullscreen, and smooth live `m.youtube.com` playback). Includes a floating inline **`[ Fullscreen ]`** pill, large native fullscreen video controls (**`X Exit`**, **`-10s`**, **Play/Pause**, **`+10s`**, **Sound/Muted**, scrub bar, keep-screen-awake), native WebKit DFA ad & tracker blocker, remote web-font blocker, zero-RAM frozen tabs (up to 16), bookmarks, history, Reader Mode, per-site Mobile/Desktop memory, `getUserMedia` camera/mic, BPS GPS geolocation, and graceful crash recovery (`al://crashed`). Full details: [../common/al-browser/README.md](../common/al-browser/README.md) (source build guide: [WPE-WEBKIT-BUILD-GUIDE.md](WPE-WEBKIT-BUILD-GUIDE.md)).
2. **Upgraded stock PlayBook Browser:** Drop-in **OpenSSL 1.0.2u** build unlocking TLS 1.2 plus **236 combined stock + Mozilla root CAs** persisted on `/var`, re-applied automatically on re-root.
3. **Android 4.3 Browser:** Unlocked to **TLS 1.2 + ECDHE-GCM** with **236 2026 Mozilla root CAs** and a PowerVR SGX 540 WebView fence fix so pages render without stalling.

### 3. Hardware and software video/audio playback (VLC, SkyTube, ExoPlayer)
Our clean-room OpenMAX decoder plugin (`libstagefrighthw.so`) exposes **5 Ducati IVA-HD hardware video decoders** (H.264, MPEG-4 ASP, H.263, MPEG-2, WMV3/VC-1) supporting both **ByteBuffer/I420** (VLC) and **`ANativeWindow` / `GraphicBuffer` Surface** output (ExoPlayer / YouTube / SkyTube via dual-core ARM NEON NV12-to-RGBA8888), plus **2 modern software OMX decoders** (**VP9** via NEON `libvpx` and **Opus** via fixed-point `libopus`, auto-built by `build_sw_codecs.py`). A `snd_pcm_plugin_params()` audio fallback also enables 44.1 kHz playback on PlayBook's 48 kHz-only `omap4abe-wm8994` DAC.

Measured live on PlayBook hardware:

| Codec & Resolution | CPU Software Decode | PlayBook `libstagefrighthw.so` | Notes |
| --- | --- | --- | --- |
| **H.264** 720p30 High L4.1 (VLC / Surface) | Stalled (`<2 fps`) | **27.8 fps** (VLC) / **38.5 fps** (Surface) | Full 1280x720 Ducati IVA-HD + NEON |
| **H.264** 1080p30 High L4.1 (VLC / Surface) | Stalled / OOM (`<1 fps`) | **23.9 fps** (VLC) / **29.3 fps** (Surface) | 2x NEON half-scale (`960x540`) |
| **H.264** 1080p60 High L4.2 (VLC) | 5s+ lag flush | **30.3 fps** (`600/600` frames) | Sustained pipeline ceiling |
| **MPEG-4 ASP** 720p30 / 1080p30 (VLC) | Dropped frames (`177-266 ms` late) | **26.9 fps** / **28.6 fps** | Ducati IVA-HD (`150/150` frames) |
| **H.263** 4CIF (704x576 30fps, VLC) | Dropped frames (`56 ms` late) | **29.6 fps** | Ducati IVA-HD (`150/150` frames) |
| **MPEG-2** 720p30 / 1080p30 (VLC) | Dropped frames (`57-158 ms` late) | **26.8 fps** / **28.9 fps** | Ducati IVA-HD (`150/150` frames) |
| **WMV3 / VC-1** 720p30 / 1080p30 (VLC) | CPU `avcodec` | **26.6 fps** / **23.6 fps** | Ducati IVA-HD (`149/149` frames) |
| **VP9** 360p / 480p / 720p (Surface OMX) | *(not in Android 4.3)* | **94.0 fps** / **51.6 fps** / **25.2 fps** | Static NEON `libvpx` (`OMX.playbook.video.decoder.vp9`) |
| **Opus** 48 kHz stereo (Audio OMX) | *(not in Android 4.3)* | **5.5x realtime** (`362 ms` for 2 s) | Static fixed-point `libopus` (`OMX.playbook.audio.decoder.opus`) |

---

## Recommended open-source apps

The two core additions are **AL Browser** (our flagship native TLS 1.3 web and hardware-accelerated YouTube browser) and **F-Droid** (the on-device store that opens the door to installing thousands of compatible Android 4.3 open-source apps). The other apps below are optional examples tested for my own personal use cases, not requirements.

We do not host or link directly to third-party APK binaries. Obtain open-source releases from their official project pages or F-Droid and verify with the SHA-256 hash below:

| App | Project / License | Version & Build Date | Role | Verified APK SHA-256 |
| --- | --- | --- | --- | --- |
| **AL Browser** *(core)* | Afterlife (MIT / LGPL-2.1) | Build-date releases (`vYYYY.MM.DD`, [../common/al-browser/](../common/al-browser/)) | Flagship native QNX browser (WPE WebKit 2.36.8 + OpenSSL 3.5.0, TLS 1.3 + ML-KEM) with Ducati IVA-HD HW YouTube video (26-28 fps), native fullscreen controls, zero-RAM tabs, bookmarks, ad/font blockers, Reader Mode, camera/mic/GPS, and crash recovery | *(pre-built via `fetch-prebuilt.sh` or built from source)* |
| **F-Droid** *(core)* | [F-Droid](https://f-droid.org/en/docs/Running_on_old_Android_versions/) (GPL-3.0) | `1.12.1` / `1012051` (`2021-04-28`) | Last F-Droid client for Android 4.0-5.0 (API 14-21); on-device open-source app store for installing any compatible Android 4.3 apps | `49128b38ccf5cb2676435dba1c6143f78a4e33dcd8bbca91a529881c94528ab5` |
| **VLC for Android** *(optional example)* | [VideoLAN](https://code.videolan.org/videolan/vlc-android) (GPL-3.0) | `3.7.1` / `13070105` (`2026-07-14`) | Actively maintained 2026 media player; drives all 5 OMAP4430 Ducati hardware video codecs | `0c316a06fdb44efbdaa9ba7f39c7fd7d5b4efc0e61b2b7a94a008e7625f699cd` |
| **Chroma Doze** *(optional example)* | [ChromaDoze](https://github.com/pmarks-net/chromadoze) (GPL-3.0) | `4.4` / `30` (`2025-07-27`) | Bedside white-noise generator over PlayBook's stereo speakers with low RAM use | `79823921cfeb823a750af156d902a067fa013eb404dde7ba44058ac76e8f0e1f` |
| **KOReader** *(optional example)* | [KOReader](https://github.com/koreader/koreader) (AGPL-3.0) | `v2026.07.1` (`2026-08-01`, ARMv7 `minSdk=18`) | Actively maintained 2026 e-book & PDF reader (EPUB, PDF, DJVU, MOBI, CBZ) targeting Android 4.3 | `37c5b72202241ee8e85d186b9147534ffde28d39a98981e3e8f794274ee7df93` |
| **Open Camera** *(optional example)* | [Open Camera](https://sourceforge.net/projects/opencamera/) (GPL-3.0) | `1.53.1` / `90` (`2024-06-04`) | Manual exposure/ISO/focus camera app; full-width landscape viewfinder on PlayBook | `3b58721af4a79f42f5e6f6832a998493719b519f0d65d942d15a9593845049e4` |

---

## Realistic use cases in 2026

It is still a 2011 tablet with 1 GB of RAM, so it will not replace a modern iPad for heavy web apps or social media. Where it still genuinely shines:

- **YouTube & modern web video tablet:** Watch YouTube in **AL Browser** with Ducati IVA-HD hardware decoding, large native fullscreen controls, built-in ad blocking, and PlayBook's loud front-facing stereo speakers (arguably the cleanest YouTube experience on a PlayBook).
- **Dedicated offline/LAN media player:** Play local H.264, MPEG-2, MPEG-4, or old `.wmv` files, or stream H.264 from a home Jellyfin/Plex/DLNA/HTTP server in VLC 3.7.1 (with stereo speakers and micro-HDMI output).
- **Bedside white-noise / ambient sound machine:** Chroma Doze 4.4 runs smoothly over PlayBook's surprisingly good stereo speakers with plenty of free RAM.
- **Distraction-free reader & light web lookup:** Wikipedia, documentation, text-heavy sites, PDFs/EPUBs (KOReader, built-in Adobe Reader / Docs To Go), and lightweight search via AL Browser.
- **Simple camera, voice recorder, or retro Android 4.3 apps:** Front/rear 5 MP photos, 48 kHz voice notes, offline calculators/utilities, and classic ARMv7 Android 4.0-4.3 apps or emulators.

---

## Quick Start

### 1. First-time flash, harden, and full restore (tested on Linux)
Once your BlackBerry firmware prerequisites are in place (`playbook/scripts/flash-playbook.sh --check`; see [Reproducing from scratch](#reproducing-from-scratch) below):

0. **Download pre-built open-source binaries (recommended, skips all cross-compiling):**
   ```sh
   common/scripts/fetch-prebuilt.sh          # AL Browser + OpenSSL 1.0.2u + Android 4.3 shims/PBLauncher (~29 MB)
   # or, if you do not want AL Browser:
   common/scripts/fetch-prebuilt.sh --core-only
   ```
   *(Skip this step only if you prefer to install the Linux cross-compilers and build everything from source.)*
1. **Host SSH setup (first time only):** Generate a 4096-bit RSA key with public exponent 3 (`ssh-keygen -t rsa -b 4096 -e 3` is not a `ssh-keygen` flag; use `openssl genrsa -3 4096 > ~/.ssh/playbook && chmod 600 ~/.ssh/playbook && ssh-keygen -y -f ~/.ssh/playbook > ~/.ssh/playbook.pub`) and add a `playbook` entry to `~/.ssh/config` with PlayBook's legacy OpenSSH algorithms (`HostKeyAlgorithms +ssh-rsa`, `PubkeyAcceptedAlgorithms +ssh-rsa`, `KexAlgorithms +diffie-hellman-group14-sha1`, `Ciphers +aes128-ctr`, `MACs +hmac-sha1`, `User root`, `HostName 169.254.0.1`, `IdentityFile ~/.ssh/playbook`). See [notes/rooting-playbook-from-linux.md](notes/rooting-playbook-from-linux.md) for the full block.
2. **Flash Psyden's `ROOT V1.4` image** (if the PlayBook is already powered on and connected over USB, `bb10mt` reboots it into BootROM automatically; only unplug, power off, and replug if it stays at `Connecting to BootROM...`; `"Signature send error"` is harmless on PlayBook):
   ```sh
   playbook/scripts/flash-playbook.sh
   ```
   **Note on the default password:** Psyden's `ROOT V1.4` image comes pre-activated (skipping BlackBerry's dead initial setup wizard) with **`password`** already set as the lock-screen and Development Mode password. You can change it later in *Settings -> Security -> Device Password*.
3. **Enable Development Mode** on the tablet (unlock with `password`, open *Settings -> Security -> Development Mode* and toggle it ON) and set *Settings -> Storage & Sharing -> USB Connections* to **Connect to Mac**.
4. **One-command full restore** (clears stale host key, roots, hardens, removes 20 dead cloud apps, auto-builds/stages OpenSSL 1.0.2u + 236 CAs, syncs clock, deploys AL Browser + Android 4.3 + any `.apk` files placed in `common/apks/` or `playbook/apks/` + pre-filtered static Android 4.3 F-Droid catalog if F-Droid is present, applies Home Screen layout, and runs the health check):
   ```sh
   PB_PASSWORD=password playbook/scripts/setup-playbook.sh \
     --wait --reset-known-host --with-al-browser --with-android43 --apply-layout playbook
   ```
   *(All extra apps are optional: drop any Android 4.3 `.apk` files you want into git-ignored `common/apks/` or `playbook/apks/`, pass explicit `.apk` paths to override, or pass `--skip-apks` to install none.)*

Or run the base setup and optional components step by step (`restore-layout.sh` and `check-health.sh` adapt automatically, and `android-runtime/deploy.sh` preserves existing `/var/bb10rt/data` unless `--clean` is passed):

```sh
# Base setup only (root, harden, debloat, OpenSSL 1.0.2u + CAs, clock sync)
PB_PASSWORD=<device-password> playbook/scripts/setup-playbook.sh --reset-known-host playbook

# Optional: modern TLS 1.3 AL Browser (requires WPE WebKit build)
common/al-browser/deploy.sh playbook

# Optional: Android 4.3 runtime + PBLauncher (pass zero or more APKs; preserves data unless --clean)
PB_PASSWORD=<device-password> playbook/android-runtime/deploy.sh playbook [vlc.apk koreader.apk opencamera.apk chromadoze.apk]

# Apply Home Screen layout and verify everything
playbook/scripts/restore-layout.sh playbook && playbook/scripts/check-health.sh playbook
```

Full step-by-step flashing and initial rooting background is in [notes/rooting-playbook-from-linux.md](notes/rooting-playbook-from-linux.md). Flashing from an Apple Silicon Mac (native `bb10mt` build, Podman builds, getting into BootROM over USB-C) is in [notes/rooting-playbook-from-macos.md](notes/rooting-playbook-from-macos.md).

### Approximate timing (measured on hardware)

**Start-to-finish total:** **~18-20 minutes** for a full flash and restore when using `common/scripts/fetch-prebuilt.sh` or cached builds (`7m 03s` flash + `~1-2 min` boot/Dev Mode + `10m 15s` one-command restore with all 8 APKs). Plan **~45-90 minutes** if you choose to download the SDKs and compile OpenSSL + WPE WebKit (AL Browser) from source yourself.

| Stage | Approx. Time | Notes |
| --- | ---: | --- |
| Flash `ROOT V1.4` (`flash-playbook.sh`) | **~7 min** | Measured `7m 03s` hands-free over USB (`1.15 GB`) |
| Boot to Home Screen + enable Dev Mode | **~1-2 min** | Manual step: unlock (`password`), toggle Dev Mode ON, set USB to Connect to Mac |
| Base restore (`setup-playbook.sh` steps 1-6) | **~1.75 min** | Measured `1m 44s`: root, harden, 20 dead apps, OpenSSL 1.0.2u + 236 CAs, clock sync (add ~3-5 min first time if building OpenSSL from source) |
| Optional: AL Browser (`--with-al-browser`) | **~1.25 min** | Measured `1m 18s`: streams ~85 MB runtime to `/var/albrowser` + installs `.bar` |
| Optional: Android 4.3 + 8 APKs + F-Droid static DB (`--with-android43`) | **~7 min** | Measured `6m 57s` (`~5 min` with 4 APKs): runtime upload (`2 min`), first-boot `dalvik-cache` (`70 s`), `PBLauncher` + 8 APKs (`3m 23s`), static 6.7 MB F-Droid DB (`4 s`) + prefs |
| Optional: Home Screen layout + health check (`--apply-layout`) | **~16 s** | Restarts launcher cleanly and verifies 21 checks |
| **Total: fresh flash -> full restore (cached builds, 8 APKs)** | **~18-20 min** | `7m 03s` flash + `~1-2 min` Dev Mode + `10m 15s` one-command `setup-playbook.sh` |
| **Total: first time from scratch (downloads + WebKit/OpenSSL builds)** | **~45-90 min** | One-time downloads and cross-compiles; cached for all future restores |
| **Subsequent tethered re-root after reboot** | **~15-20 s** | Tap the **Dev Mode** Home Screen shortcut, then run `playbook/scripts/reroot-playbook.sh` |
| **Cold Android 4.3 launch (after reboot or `STOP ANDROID`)** | **~40-50 s** | `~24 s` framework boot (0 dexopt reruns) + `PBLauncher` first frame, with live progress splash and `MM:SS` stopwatch; reopening after swipe-up **X** reattaches in **~1 s** |

> **What you will see on the PlayBook screen (it is not stalled):**
> - **During flashing (~7 min):** The screen stays black and only the **green LED** stays lit until the PlayBook reboots on its own.
> - **During `setup-playbook.sh` (~10 min):** There is no progress bar on the tablet. The PlayBook stays on the Home Screen, briefly flashes the Android 4.3 screen or sits on a **black screen with a small bottom back bar** while Android builds its first-boot `dalvik-cache` and installs APKs (~5-7 min), and then reloads the Home Screen at the end. **Watch the Linux terminal** and wait for `=== PlayBook setup complete ===` and `ALL CHECKS PASSED (0 warnings)`.

### 2. Re-rooting after a reboot (tethered, ~15-20 seconds)
Root on Tablet OS 2.1 is **tethered**: rebooting resets RAM overlays and turns Development Mode off. Stock `launcher-secure` verifies `sys.android`'s `MANIFEST.MF` on first launch after a cold boot and blocks all unsigned `.bar` apps, so neither a standalone "Root" app nor a persistent `start-android-core.sh` edit can run before tethered re-root. After a reboot:

1. On the tablet, turn **Development Mode** back on (tap the **Dev Mode** shortcut or *Settings -> Security -> Development Mode*) and plug in USB.
2. From Linux, run the one-command non-interactive re-root wrapper (waits for USB Dev Mode, runs `PlayBook-root-setup-V3.py` with loud restoration checks, verifies `start-android-core.sh`, and syncs the clock):
   ```sh
   ./playbook/scripts/reroot-playbook.sh
   ```
   To skip the password prompt on future reboots, save your Dev Mode password once in an untracked, gitignored file (`chmod 600`):
   ```sh
   printf 'PB_DEV_PASSWORD="your-dev-password"\n' > playbook/.local-devmode.env && chmod 600 playbook/.local-devmode.env
   ```
   Pass `--start-android43` to also launch Android 4.3 automatically right after re-root.

With [root-kit-hardening.diff](root-kit-hardening.diff) applied, that single command restores key-only root SSH, applies the OpenSSL 1.0.2u TLS 1.2 upgrade for the stock Browser, reloads patched `launcher-secure`, stops leftover stock Android 2.3 and 11 unused/dead-cloud PlayBook daemons (`ema`, `printd`, `ebm`, `pim`, `bbidd`, `bbio-cm`, `bbio-drp`, `bbio-httpproxy`, `bbio-ippp`, `paymentsystem`, `appupdatenotifier`), and starts `android43_ctl` (with one-tap Android 4.3 launch, single-app RAM reclaim, and clean power-off handling).

### 3. Installing & managing Android apps (F-Droid, on-device installer, & Controls)
Once Android 4.3 is running (tap **Android 4.3** on the PlayBook Home Screen; cold boot takes ~40-50 s with a live progress splash and stopwatch, and reopening after swipe-up **X** reattaches in ~1 s):

- **On-device via F-Droid 1.12.1 (recommended):** When `org.fdroid.fdroid_1012051.apk` is included during deploy, `deploy.sh` automatically runs [../common/scripts/build_fdroid_static_db.py](../common/scripts/build_fdroid_static_db.py) on Linux to pre-build a compact **~6.7 MB static Android 4.3-only catalog** (`3,087` compatible apps across F-Droid, F-Droid Archive, Guardian Project, and Guardian Project Archive; incompatible apps discarded), configures dark mode + on-demand Wi-Fi icons/screenshots, and disables `UpdateService` at the OS level so F-Droid never wastes RAM re-downloading 100 MB repo indexes. Tapping **Install** or **Uninstall** inside F-Droid (or tapping any `.apk` in **Downloads**) routes directly to `PBLauncher`'s clean-room **Package Installer** (`InstallActivity` + `android43_ctl`), replacing BB10's broken stock `PackageInstaller`.
- **Top-bezel Quick Controls:** Swipe down from the top bezel inside Android 4.3 to open **HOME**, **CLOSE APP** (graceful Back with `am force-stop` fallback), **BACK**, **KEYBOARD**, **PORTRAIT / LANDSCAPE**, **VOL - / VOL +**, and **STOP ANDROID** (fully shuts down Android 4.3 only, reclaiming ~376 MB RAM and returning to the PlayBook Home Screen without rebooting the tablet).
- **Manual sideloading over SSH:** Pick a compatible APK (`minSdkVersion <= 18`, pure-Java or `armeabi-v7a`, JAR v1 signature, no Google Play Services) and run:
  ```sh
  scp -O myapp.apk playbook:/var/bb10rt/data/local/tmp/
  ssh playbook '/var/bb10rt/a43 pm install -r /data/local/tmp/myapp.apk && rm -f /var/bb10rt/data/local/tmp/myapp.apk'
  ```

The app appears immediately under **Installed Apps** in PBLauncher.

#### Tested Android 4.3 APKs (optional, zero forced apps)

Drop any Android 4.3 `.apk` files you want on both PlayBook and Leap into git-ignored `common/apks/` (or PlayBook-only APKs into `playbook/apks/`). `setup-playbook.sh --with-android43` installs whatever is present and gracefully skips anything you did not download (pass `--skip-apks` to opt out, or pass explicit `.apk` paths to override):

| App | Tested Version / APK | Source |
| --- | --- | --- |
| **F-Droid** | `1.12.1` (`org.fdroid.fdroid_1012051.apk`) | [F-Droid Archive (old Android docs)](https://f-droid.org/en/docs/Running_on_old_Android_versions/) |
| **VLC** | `3.7.1` ARMv7 (`org.videolan.vlc_13070105.apk`) | [F-Droid (`org.videolan.vlc`)](https://f-droid.org/packages/org.videolan.vlc/) |
| **KOReader** | `v2026.07.1` ARM (`koreader-android-arm-*.apk`) | [GitHub `koreader/koreader` releases](https://github.com/koreader/koreader/releases) |
| **Open Camera** | `1.53.1` (`net.sourceforge.opencamera_90.apk`) | [F-Droid (`net.sourceforge.opencamera`)](https://f-droid.org/packages/net.sourceforge.opencamera/) |
| **Chroma Doze** | `4.4` (`net.pmarks.chromadoze_30.apk`) | [F-Droid (`net.pmarks.chromadoze`)](https://f-droid.org/packages/net.pmarks.chromadoze/) |

---

## Known limitations

- **Tethered root across reboots:** Everything runs from `/var` and RAM overlays without modifying `/base` or `/apps`. Re-rooting after a reboot takes ~15 seconds over USB.
- **1 GB RAM ceiling:** Keep one heavy app (AL Browser or VLC) active at a time.
- **2011 video silicon:** No hardware decode for HEVC/H.265, VP9, or AV1 (physical OMAP4430 ASIC limit). VP9 and Opus run in Android 4.3 via our custom NEON `libvpx` + fixed-point `libopus` software OMX decoders (up to 480p); HEVC and AV1 play on CPU at 360p in VLC.
- **Legacy hardware radios:** Bluetooth is 2.1+EDR only (no BLE/GATT; RFCOMM/A2DP audio routing in Android stays stubbed), and the 2011 Wi-Fi PlayBook has no NFC hardware. GPS works via the onboard TI WL128x receiver with clear sky view.

---

## Reproducing from scratch

### Required files (bring your own BlackBerry firmware & tools)
Download these public prerequisites into the git-ignored paths below (not hosted in this repo):

| Prerequisite | Place in | Source | Verification |
| --- | --- | --- | --- |
| Root image `PlayBook_2.1.0.1917_ROOT_V1.4.EXE` | `playbook/firmware/` | [Psyden57](https://github.com/Psyden57) via [Internet Archive (`PlayBook-ROOT-patch`)](https://archive.org/details/PlayBook-ROOT-patch) | MD5 `1897c3fa211bcef627c5afe65b72303a` |
| `PlayBook-root-setup-V3.py`, `BerryShell-V2.py`, `QCL.py` | `playbook/third-party/psyden/` | [Internet Archive (`PlayBook-ROOT-patch`)](https://archive.org/details/PlayBook-ROOT-patch) | Loaded by helper scripts |
| [`bb10mt`](https://github.com/bb10root/bb10mt) + `loaders.dat` | `leap/v4root/` | [`autoroot_v4.zip`](https://bb10.root.sx/blog/autoroot-back-to-the-roots) (`bb10mt` v0.6) | PlayBook ID already mapped |
| BB10 10.3.3 `sys.android` package *(only needed for Android 4.3)* | `playbook/analysis/bb10rt/bb10-apps/` | Extracted from your own BB10 10.3.3 firmware (see [../leap/README.md](../leap/README.md); without FUSE on macOS: [notes/rooting-playbook-from-macos.md](notes/rooting-playbook-from-macos.md#3-extract-bb10s-sysandroid-without-fuse)) | Required to deploy Android 4.3 |
| Official `PlayBook_2.1.0.1917_R1315.signed` *(optional recovery backup)* | `playbook/firmware/official/` | [Internet Archive (`playbook-root-downgrade-1.0`)](https://archive.org/details/playbook-root-downgrade-1.0) | MD5 `794ec09697a45379711cd82e01682a0c` |

Then run `common/scripts/fetch-prebuilt.sh` to download our pre-built open-source binaries (AL Browser, OpenSSL 1.0.2u, Android 4.3 shims/helpers/`PBLauncher.apk`) and skip all SDKs below.

### Optional: SDKs for building from source
Only needed if you want to compile binaries yourself instead of running `common/scripts/fetch-prebuilt.sh`:

| Prerequisite | Place in | Source | Verification |
| --- | --- | --- | --- |
| BlackBerry Native SDK 2.1.0 for Linux | `playbook/sdk/bbndk-2.1.0/` | [Internet Archive (`native-sdk-for-blackberry-tablet`)](https://archive.org/details/native-sdk-for-blackberry-tablet) | MD5 `933c13c934c6312a6ff45b09b790b870` |
| [Psyden57](https://github.com/Psyden57) GCC 9.3 toolchain | `playbook/sdk/psyden-gcc9/playbook-gcc9/` | [Psyden57/BB-PlayBook-gcc-9.3.0](https://github.com/Psyden57/BB-PlayBook-gcc-9.3.0) | Toolchain `fe7c6fc8...dfabf`, libs `8e6f5c9d...ecf0` |
| Android SDK Build-Tools `23.0.3` (`dx`, `aapt`, `zipalign`) + JDK | `playbook/sdk/android-sdk/build-tools/23.0.3/` | Android SDK (`sdkmanager "build-tools;23.0.3"`) | Only needed to rebuild `PBLauncher.apk` |

Build guides for each component:

- **Android 4.3 runtime port (shims, OMX Ducati decoder, host BAR, PBLauncher):** [android-runtime/README.md](android-runtime/README.md)
- **AL Browser / WPE WebKit 2.36.8 + OpenSSL 3.5.0:** [../common/al-browser/README.md](../common/al-browser/README.md) and [WPE-WEBKIT-BUILD-GUIDE.md](WPE-WEBKIT-BUILD-GUIDE.md)
- **Stock Browser OpenSSL 1.0.2u TLS 1.2 upgrade:** run `playbook/openssl/build.sh` (produces `playbook/openssl/out/*.so.2`), stage in `/var/tls102/` on the PlayBook with your CA bundle, and run `scripts/tls-switch.sh`.
- **Deep engineering notes, QNX/BB10 fixes, and pitfalls (for developers & AI agents):** [notes/engineering-notes.md](notes/engineering-notes.md)

---

## Repository layout

| Path | What it contains |
| --- | --- |
| `android-runtime/` | Android 4.3 port: clean-room QNX shims, 5-codec Ducati OMX plugin + NEON VP9/Opus software OMX decoders, `android43-host.bar`, `PBLauncher.apk`, start/stop scripts, and build guide |
| `WPE-WEBKIT-BUILD-GUIDE.md`, `webkit/` | WPE WebKit 2.36.8 / GLib / libsoup QNX 6.5 cross-compile patches and engine build guide (used by shared [../common/al-browser/](../common/al-browser/)) |
| `openssl/` | Reproducible OpenSSL 1.0.2u build script, QNX shim, and HTTPS test |
| `root-kit-hardening.diff` | Security and stability patch for Psyden's root kit (`/accounts/devuser`) |
| `scripts/` | `macos/` Podman build helpers for Apple Silicon hosts; one-command setup and verification (`flash-playbook.sh`, `reroot-playbook.sh`, `setup-playbook.sh`, `check-health.sh`, `restore-layout.sh`, `tls-switch.sh`, `android-perms-fix.sh`, `pb_cgi.py`, `pb_install.py`, `pb_door.py`, `sync-time.sh` wrapper) |
| `layout/` | Saved home-screen layout, 55-app baseline list, and 86x86 shortcut icons |
| `notes/` | [engineering-notes.md](notes/engineering-notes.md) (consolidated pitfalls & technical fixes), [rooting-playbook-from-linux.md](notes/rooting-playbook-from-linux.md), [rooting-playbook-from-macos.md](notes/rooting-playbook-from-macos.md), and [untethered-root-and-bb2droid-research.md](notes/untethered-root-and-bb2droid-research.md) (read-only research on `playbook-linux` & `bb2droid`) |
| `analysis/` | Unresolved BB10-vs-PlayBook symbol list (`bb10rt/unresolved.txt`) consumed by `android-runtime/build_shims.py` |
