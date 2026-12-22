# AL Browser (Afterlife Browser)

**AL Browser** is a purpose-built, standalone modern web browser for **BlackBerry 10 phones** (Leap, Z30, Z10, Q10, Q5, Classic, Passport) and the **BlackBerry PlayBook**, powered by **WPE WebKit 2.36.8**, **OpenSSL 3.5.0**, and **GStreamer 1.20.7 + ARMv7 NEON FFmpeg 5.1.4**. Releases are versioned by **build date** (`YYYY-MM-DD`, shown in `al://settings`).

It replaces aging 2012-era stock BlackBerry browsers with a native QNX browser that speaks **TLS 1.3 + post-quantum ML-KEM**, HTTP/2, ES2022 (with ARMv7 JIT), CSS Grid/Flexbox, SVG, WebP, HTML5 `<video>`/`<audio>`, MediaSource Extensions (MSE), WebAudio, and `getUserMedia` camera/microphone capture, composited directly by the device GPU (Adreno 225/320/330 or PowerVR SGX540/544) with zero Android runtime overhead. While heavy JavaScript pages take a few seconds to load on 2011-2015 hardware, once video starts it delivers arguably the cleanest, smoothest YouTube and modern web video experience available on a PlayBook or BlackBerry 10 device.

> [!NOTE]
> **Root required:** Stock (unrooted) BB10 and PlayBook devices reject unsigned native QNX `.bar` packages, and BlackBerry shut down its signing and debug-token servers in 2022. AL Browser requires a rooted BB10 phone or rooted PlayBook (and `pathtrust` on boot on BB10).

## Highlights

- **One shared codebase for all devices:** Queries display dimensions (`SCREEN_PROPERTY_SIZE`) and RAM (`PHY_RAM_SIZE_KB`) at startup, scaling the toolbar, touch deadzones, and memory limits automatically across `720x1280` (Leap/Z30), `768x1280` (Z10), `720x720` (Q10/Q5/Classic), `1440x1440` (Passport), and `1024x600` (PlayBook).
- **Built-in performance and privacy protections (ON by default):**
  - **Native WebKit DFA Ad & Tracker Blocker:** Drops major ad networks, analytics, tracking pixels, and consent banners at the network layer before download or parse.
  - **Heavy Web-Font Blocker:** Skips remote web-font downloads to save RAM and speed up first paint (toggleable in Settings).
  - **Lazy Image Loading:** Defers decoding offscreen images until scrolled near them, avoiding viewport tiling artifacts while keeping memory low.
- **Zero-RAM Frozen Tabs:** Up to 16 tabs (`al://tabs`) with a single `WPEWebProcess`. Switching tabs saves the outgoing tab's URL, title, scroll position, and Mobile/Desktop mode, drops its DOM, and restores scroll position when you return.
- **Bookmarks, History, Cookies, and Settings:**
  - Categorized mobile-first Home page (`al://home`) with DuckDuckGo (Lite), Google, Wikipedia Mobile, CNN Lite, Reddit, Hacker News, Internet Archive, `m.youtube.com`, WhatsApp Web (pre-seeded to Desktop UA), Facebook Mobile, Instagram, plus quick-test public-domain video links (NASA / Monterey Bay Aquarium).
  - One-tap **Star** toolbar button to save/remove bookmarks, compact searchable **History** (`al://history`), persistent cookies (`cookies.txt`) with 3rd-party cookie blocking by default, configurable max video quality cap (360p / 480p / 720p / Unlimited), and one-tap Clear Cache / Cookies / History in `al://settings`.
  - Clean fresh-start behavior: closing and reopening the browser always starts cleanly at `al://home` with memory cleared.
- **Graceful Crash Recovery (`al://crashed`):** If a heavy site ever terminates `WPEWebProcess`, AL Browser automatically respawns the renderer and shows a clean recovery page keeping the crashed URL ready for one-tap **Reload Page** or **Go Home**, with bookmarks and settings intact.
- **Reader Mode & Mobile/Desktop memory:** One-tap **Reader Mode** toolbar button strips clutter into a clean dark reading view. The **Mobile/Desktop** button remembers per-site overrides automatically (defaults to Mobile on both PlayBook and BB10).
- **Instant halt and page jettison:** Tapping the address bar immediately stops active downloads and JS timers so the CPU is free while you type. Navigating, switching tabs, or toggling view mode flushes WebKit's in-memory cache cleanly.
- **Full BB10 Auto-Rotation (Portrait <-> Landscape):** Seamlessly rotates both browsing and fullscreen video on BlackBerry 10 phones using QNX `SCREEN_USAGE_ROTATION` and synchronized EGL buffer recreation between WebKit surface resize hooks (verified across 6 consecutive fullscreen YouTube rotations with 0 `EGL_BAD_ALLOC` and 0 MB RAM leak).
- **Hardware-accelerated & NEON-tuned Video, Audio, Camera, Microphone, and GPS:**
  - HTML5 `<video>` and `<audio>` (H.264, VP8, VP9, MPEG-4, AAC, MP3, Opus, Vorbis, FLAC), MSE (`MediaSource`), WebAudio (`AudioContext` / `OfflineAudioContext`), and YouTube mobile playback (`m.youtube.com`) past the 63-second chunk boundary.
  - **PlayBook Ducati IVA-HD Hardware H.264 Decoding (`qnxducatih264dec`):** Automatically uses PlayBook's native OMAP4430 IVA-HD DSP (`/usr/lib/libdce.so.1` + `/usr/lib/libmemmgr.so.1`, `6.0 ms` decode) with **dual-core ARMv7 NEON** TILER NV12-to-`BGRx` conversion straight into WebKit's video sink, non-blocking compositor texture uploads, `60 ms` sink lateness tolerance, custom QoS handling (zero blackout after page-load hiccups), and a **triple-buffered opaque `RGBX8888` direct-scanout viewport** (`1.6 - 1.8 ms` render).
  - **BlackBerry 10 ARMv7 NEON Video Pipeline:** Multi-threaded NEON `avdec_h264` paired with our custom **ARMv7 NEON `videoconvert`** fast path (`0007-gst-plugins-base-1.20.7-neon-videoconvert.patch`, 7.7x faster color conversion than scalar GStreamer) and non-blocking compositor video uploads, delivering locked **30.0 fps** at 360p, 480p, and 720p on BlackBerry Leap.
  - **Native Fullscreen Video Controls & Inline `[ Fullscreen ]` Pill:** Whenever a playable video is visible on a page, AL Browser floats a crisp native **`[ Fullscreen ]`** pill at the bottom-right so you never have to chase YouTube's tiny or laggy controls. In fullscreen, double-buffered native overlays provide a top-right **`X Exit`** button and a large bottom playback bar (**`-10s`**, **Play/Pause**, **`+10s`**, **Sound/Muted**, interactive scrub bar, 7-second auto-hide, tap-to-toggle, instant visual press feedback, anti-misclick transition lockout, auto-resume, and `SCREEN_IDLE_MODE_KEEP_AWAKE`; Escape also exits on physical keyboards).
  - Native QNX GStreamer plugin (`libgstqnxmedia.so`) bridging QNX `libasound` (thread-safe `qnxaudiosink`, `qnxaudiosrc`) and BlackBerry `libcamapi` (`qnxcamerasrc`, `qnxdeviceprovider`) for `navigator.mediaDevices.getUserMedia()`.
  - BlackBerry BPS GPS geolocation bridge (`<bps/geolocation.h>` -> `WebKitGeolocationManager`), opt-in under Settings.
- **Native integration:** Virtual and physical BlackBerry keyboards, smooth 60 fps momentum scrolling, top-bezel swipe to focus the URL bar (or exit fullscreen), and proper Home Screen launcher `.bar` packages (automatically pinned to dock slot #1 on PlayBook).

## Benchmarked Video Performance

| Device | Video Workload | Rendered FPS | CPU (`WPEWebProcess`, % of 1 core) | Drops |
| --- | --- | --- | --- | --- |
| **PlayBook** *(OMAP4430, 1 GB RAM)* | 360p H.264 (30 fps) | **28.7 fps** | 38.3% (main thread 0.3%) | 0 / 337 |
| **PlayBook** | 480p H.264 (30 fps, fullscreen) | **26.0 - 27.6 fps** | 72.8% (main thread 0.5%) | 0 / 620 in/after FS (`1.6 - 1.8 ms` direct scanout) |
| **PlayBook** | Live YouTube 480p (`m.youtube.com`) | **17 - 24 fps** *(720p also playable)* | 79.0% (incl. YouTube JS) | 0 after hydration |
| **BlackBerry Leap** *(MSM8960, 2 GB RAM)* | 360p / 480p H.264 (30 fps) | **30.0 fps** | 61.6% at 480p (main thread 0.5%) | 0 |
| **BlackBerry Leap** | 720p H.264 (30 fps) | **30.0 fps** | 116.1% across 2 cores (58% total) | 0 |
| **BlackBerry Leap** | Live YouTube 480p (`m.youtube.com`, 6 rotations & 80s soak) | **28.5 - 34.3 fps** | Steady past 63s chunk boundary | 0 `EGL_BAD_ALLOC`, 0 MB RAM leak |

## Files

| File | Role |
| --- | --- |
| `al_browser.c`, `al_browser.h` | UI process: scaled Cairo top bar (Back, Forward, Reload/Stop, URL, Reader, Star, Tabs, Mobile/Desktop, Home), double-buffered native fullscreen controls + inline `[ Fullscreen ]` pill, BB10 auto-rotation, touch/momentum input, keyboard bridge, zero-RAM tabs, crash recovery, BPS GPS geolocation, permission gates, instant halt/jettison |
| `al_profile.c` | Atomic persistent storage for `settings.ini`, `bookmarks.tsv`, `tabs.tsv`, `history.tsv`, and per-site `sites.tsv` |
| `al_content.c` | Native WebKit DFA ad/tracker + web-font blockers, document-start lazy-image + media UI bridge scripts, and on-demand Reader Mode script |
| `al_pages.c` | Built-in `al://home`, `al://tabs`, `al://history`, `al://settings`, and `al://crashed` pages plus trusted-origin JS-to-C bridge |
| `gst_qnx_media.c`, `gst_qnx_ducati.c` | Native QNX 6.5 / BB10 GStreamer 1.0 plugin (thread-safe `qnxaudiosink`, `qnxaudiosrc`, `qnxcamerasrc`, `qnxdeviceprovider`, plus PlayBook Ducati IVA-HD hardware H.264 decoder `qnxducatih264dec`) |
| `wpe_backend_qnx.c`, `al_wpe_backend.h` | Minimal QNX `libscreen` + EGL `libwpe` backend (zero `SCM_RIGHTS`, `dlopen RTLD_GLOBAL` for QNX 6.5 and QNX 8.0 EGL/GLESv2, synchronized `SCREEN_WAIT_IDLE` buffer rotation, EGL error logging) |
| `al_launcher.c` | Tiny native `.bar` entry-point stub that auto-detects BB10 vs PlayBook, creates writable sandbox cache/GStreamer registry dirs, and `execv()`s in-place |
| `make_icon.py` | Pure-Python generator for crisp anti-aliased 86/110/144 px PNG launcher icons |
| `build.sh` | Cross-compiles `libWPEBackend-al.so`, `al-browser`, `al-launcher`, `libgstqnxmedia.so` and packages `build/al-browser-bb10.bar` and `build/al-browser-playbook.bar` |
| `deploy.sh` | Auto-detects BB10 vs PlayBook over SSH, streams the runtime (including GStreamer plugins) to `/var/albrowser/`, registers `pathtrust` (and cold-boot init) on BB10, installs the `.bar`, and keeps AL Browser in PlayBook dock slot #1 |
| `test-device.sh` | Automated on-device verification suite (`./common/al-browser/test-device.sh <bb10\|playbook> [--quick]`): sandbox launch, crash recovery, 6x MSE ABR teardown, pause/seek/fullscreen, camera+mic `getUserMedia`, and optional live YouTube soak |

## Building and Deploying

Prerequisites: the compiled [WPE WebKit](https://wpewebkit.org/) 2.36.8 + [OpenSSL](https://github.com/openssl/openssl) 3.5.0 runtime (`playbook/webkit/pb-browser/dist/` and `playbook/webkit/sysroot/`) and [Psyden57's GCC 9.3 toolchain](https://github.com/Psyden57/BB-PlayBook-gcc-9.3.0) (`playbook/sdk/psyden-gcc9/`). Or download pre-built open-source binaries via `common/scripts/fetch-prebuilt.sh`. To compile WPE WebKit 2.36.8 and the GStreamer media stack from upstream source tarballs, follow [../../playbook/WPE-WEBKIT-BUILD-GUIDE.md](../../playbook/WPE-WEBKIT-BUILD-GUIDE.md).

```sh
# 1. Cross-compile AL Browser and package both BB10 and PlayBook .bar files
common/al-browser/build.sh

# 2. Deploy to any rooted BB10 phone (default SSH host: bb10)
common/al-browser/deploy.sh bb10

# Or deploy to a rooted PlayBook
common/al-browser/deploy.sh playbook
```

On BB10, make sure our Afterlife AutoRoot v4.5 boot addon ([../../leap/scripts/afterlife-v4-init.sh](../../leap/scripts/afterlife-v4-init.sh)) is deployed so `/var/albrowser/` and `al-launcher` are re-trusted with `/proc/boot/pathtrust` automatically on every cold boot.
