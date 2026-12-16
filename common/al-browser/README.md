# AL Browser (Afterlife Browser)

**AL Browser** is a lightweight, standalone modern web browser for **BlackBerry 10 phones** (Leap, Z30, Z10, Q10, Q5, Classic, Passport) and the **BlackBerry PlayBook**, powered by **WPE WebKit 2.36.8** and **OpenSSL 3.5.0**.

It replaces aging 2012-era stock BlackBerry browsers with a native QNX browser that speaks **TLS 1.3 + post-quantum ML-KEM**, HTTP/2, ES2022 (with ARMv7 JIT), CSS Grid/Flexbox, SVG, and WebP, composited directly by the device GPU (Adreno 225/320/330 or PowerVR SGX540/544) with zero Android runtime overhead.

## Highlights

- **One shared codebase for all devices:** Queries display dimensions (`SCREEN_PROPERTY_SIZE`) and RAM (`PHY_RAM_SIZE_KB`) at startup, scaling the toolbar, touch deadzones, and memory limits automatically across `720x1280` (Leap/Z30), `768x1280` (Z10), `720x720` (Q10/Q5/Classic), `1440x1440` (Passport), and `1024x600` (PlayBook).
- **Mobile / Desktop view toggle:** One tap on the toolbar button next to Home switches between **Mobile mode** (blue phone icon, WebKit mobile User-Agent, ~390 CSS px wide with no horizontal scrolling) and **Desktop mode** (orange monitor icon, desktop User-Agent, ~1024 CSS px wide). Defaults to Mobile on BB10 phones and Desktop on PlayBook.
- **Instant halt and page jettison:** Tapping the address bar immediately stops active downloads and JS timers so the CPU is free while you type. Navigating to a new URL, Home, Back/Forward, or toggling view mode immediately drops the old DOM and flushes WebKit's in-memory cache before loading the next page.
- **Native integration:** Virtual and physical BlackBerry keyboards, smooth 60 fps momentum scrolling, top-bezel swipe to focus the URL bar, and proper Home Screen launcher `.bar` packages.

## Files

| File | Role |
| --- | --- |
| `al_browser.c` | UI process: scaled Cairo top bar, touch/momentum input, virtual/physical keyboard bridge, Mobile/Desktop mode, instant halt/jettison |
| `wpe_backend_qnx.c`, `al_wpe_backend.h` | Minimal QNX `libscreen` + EGL `libwpe` backend (zero `SCM_RIGHTS`, `dlopen RTLD_GLOBAL` for QNX 6.5 and QNX 8.0 EGL/GLESv2) |
| `al_launcher.c` | Tiny native `.bar` entry-point stub that auto-detects BB10 vs PlayBook, clears BB10's `LANG=C`, preserves launcher GPU env, and `execv()`s in-place |
| `make_icon.py` | Pure-Python generator for crisp anti-aliased 86/110/144 px PNG launcher icons |
| `build.sh` | Cross-compiles `libWPEBackend-al.so`, `al-browser`, `al-launcher` and packages `build/al-browser-bb10.bar` and `build/al-browser-playbook.bar` |
| `deploy.sh` | Auto-detects BB10 vs PlayBook over SSH, streams the runtime to `/var/albrowser/`, registers `pathtrust` on BB10, and installs the `.bar` |

## Building and Deploying

Prerequisites: the compiled [WPE WebKit](https://wpewebkit.org/) 2.36.8 + [OpenSSL](https://github.com/openssl/openssl) 3.5.0 runtime (`playbook/webkit/pb-browser/dist/` and `playbook/webkit/sysroot/`) and [Psyden57's GCC 9.3 toolchain](https://github.com/Psyden57/BB-PlayBook-gcc-9.3.0) (`playbook/sdk/psyden-gcc9/`). To compile WPE WebKit 2.36.8 itself from upstream source tarballs, follow [../../playbook/WPE-WEBKIT-BUILD-GUIDE.md](../../playbook/WPE-WEBKIT-BUILD-GUIDE.md).

```sh
# 1. Cross-compile AL Browser and package both BB10 and PlayBook .bar files
common/al-browser/build.sh

# 2. Deploy to any rooted BB10 phone (default SSH host: bb10)
common/al-browser/deploy.sh bb10

# Or deploy to a rooted PlayBook
common/al-browser/deploy.sh playbook
```

On BB10, make sure our Afterlife boot addon ([../../leap/scripts/afterlife-v4-init.sh](../../leap/scripts/afterlife-v4-init.sh) on AutoRoot v4.5, or legacy [../../leap/scripts/btool](../../leap/scripts/btool) on v3) is deployed so `/var/albrowser/` and `al-launcher` are re-trusted with `/proc/boot/pathtrust` automatically on every cold boot.
