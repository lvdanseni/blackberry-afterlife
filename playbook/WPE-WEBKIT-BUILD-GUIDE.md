# WPE WebKit 2.36.8 Engine Build Guide (QNX 6.5 / 8.0 for AL Browser)

This guide documents how to cross-compile the **WPE WebKit 2.36.8 + OpenSSL 3.5.0** browser engine from upstream source tarballs on Linux for **BlackBerry PlayBook (QNX 6.5)** and **BlackBerry 10 (QNX 8.0)**, plus all 12 QNX 6.5 / PlayBook bugs solved along the way so nobody has to debug them twice.

The browser UI, QNX `libscreen` + EGL backend, launcher `.bar` packaging, and deployment script live in the shared **[../common/al-browser/](../common/al-browser/)** codebase (**AL Browser**).

---

## 1. Engine Capabilities and Comparison with Stock Browser

| Feature | Stock PlayBook Browser (2.1.0.1917 + TLS 1.2 patch) | AL Browser (WPE WebKit 2.36.8) |
| --- | --- | --- |
| Rendering engine | 2012 WebKit | WPE WebKit 2.36.8 (2022) |
| JavaScript | ES5 | ES2022 + ARMv7 JIT & DFG JIT |
| TLS / HTTPS | OpenSSL 1.0.2u (TLS 1.2 ceiling) | OpenSSL 3.5.0 (TLS 1.3 + Post-Quantum ML-KEM) |
| HTTP protocol | HTTP/1.1 | HTTP/1.1 + HTTP/2 (`libsoup 3.2.3` + `nghttp2`) |
| Modern CSS & images | Legacy CSS, JPEG/PNG/GIF | CSS Grid, Flexbox, SVG, WebP |
| GPU compositing | Native | PowerVR SGX540 / Adreno GLES 2.0 (`SCREEN_CHILD_WINDOW`, zero pixel copy) |
| Touch & keyboard | Native | 60 fps 1:1 touch drag + momentum glide, virtual + physical keyboards, Mobile/Desktop toggle |
| Typical RAM usage | ~80-120 MB | ~115 MB (`al://home`) to ~180 MB (Wikipedia), ~450 MB free during H.264+AAC playback; 220 MB memory pressure cap on PlayBook |
| Tabs, history & cookies | Persistent SQLite | Zero-RAM frozen tabs (up to 16), persistent bookmarks, history, `cookies.txt` (3rd-party blocked by default), native DFA ad/font blockers, Reader mode |
| Media & sensors | 2012 codecs | HTML5 `<video>`/`<audio>` (H.264, VP8, VP9, AAC, MP3, Opus), MSE, WebAudio, QNX `libasound` mic/audio, BlackBerry `libcamapi` camera (`getUserMedia`), BPS GPS |

### Verified live on PlayBook and BB10 hardware
- `al://home`: Categorized mobile-first home page, saved bookmarks, active DFA ad/tracker + web-font blocker status, zero-RAM tabs.
- `https://www.howsmyssl.com/`: TLS 1.3 Good, Post-Quantum Key Agreement Good.
- `https://lite.duckduckgo.com/lite/`, `https://en.m.wikipedia.org/`, `https://m.youtube.com/`, `https://m.facebook.com/`: Mobile-first layout, persistent `cookies.txt` and `history.tsv`, smooth scrolling.
- In-browser media (PlayBook): HTML5 `<video>` H.264+AAC MP4 playback (verified real decoded frames via canvas readback + `qnxaudiosink` PCM output), MSE (`H.264` + `VP9`), `WebAudio` (`OfflineAudioContext` 440 Hz peak = 1.000), `getUserMedia({ audio: true })` via `qnxaudiosrc` (`QNX Microphone`), and `getUserMedia({ video: true })` via `qnxcamerasrc` (`BlackBerry Front Camera`, `640x480` live frames verified via canvas readback).

### Intentional limitations (for 1 GB RAM stability)
- Only the active tab stays live in `WPEWebProcess` (background tabs freeze to URL + scroll offset, using ~0 RAM).
- WebGL, WebRTC, and WebAssembly are disabled at build time to keep binary size and RAM low.
- H.264 video on PlayBook uses **Ducati IVA-HD hardware decoding** (`qnxducatih264dec` via `/usr/lib/libdce.so.1` + `/usr/lib/libmemmgr.so.1`) with ARMv7 NEON direct `BGRx` conversion into Cairo; VP8/VP9 and BB10 H.264 use ARMv7 NEON FFmpeg 5.1.4 software decoding.
- Requires a rooted device (see [notes/rooting-playbook-from-linux.md](notes/rooting-playbook-from-linux.md) or [../leap/README.md](../leap/README.md)) because the ~99 MB shared runtime lives in `/var/albrowser/` and the unsigned launcher `.bar` is installed via the developer/PPS installer.

---

## 2. Architecture

```text
+-------------------------------------------------------------------+
|  Home Screen Icon ("AL Browser" .bar)                             |
|  /apps/com.afterlife.browser.../native/al-launcher                |
|    -> auto-detects BB10 vs PlayBook, sets env (LD_LIBRARY_PATH,   |
|       WEBKIT_EXEC_PATH, SSL_CERT_DIR, TMPDIR, XDG_*)              |
|    -> execv("/var/albrowser/bin/al-browser")  (keeps exact PID)   |
+-------------------------------------------------------------------+
                                |
                                v
+-------------------------------------------------------------------+
|  al-browser (UI Process)                                          |
|  - libscreen parent window (auto-scaled to PlayBook / BB10 LCD)   |
|  - Cairo top bar (vector icons, Mobile/Desktop toggle, URL edit)  |
|  - BPS loop: touch/scroll/momentum, navigator events, keyboard    |
+-------------------+---------------------------+-------------------+
                    | AF_UNIX SOCK_STREAM       | AF_UNIX SOCK_STREAM
                    | (zero SCM_RIGHTS)         | (zero SCM_RIGHTS)
                    v                           v
+-----------------------------------+   +---------------------------+
|  WPEWebProcess                    |   |  WPENetworkProcess        |
|  - WebCore + JSC (ARMv7 JIT)      |<->|  - libsoup 3.2.3 (HTTP/2) |
|  - libWPEBackend-al.so            |   |  - glib-networking 2.74.0 |
|  - SCREEN_CHILD_WINDOW (GLES 2.0) |   |  - OpenSSL 3.5.0 (TLS 1.3)|
+-----------------------------------+   +---------------------------+
```

### Repo layout for engine patches and AL Browser sources
- `common/al-browser/`: Unified AL Browser UI (`al_browser.c`, `al_profile.c`, `al_content.c`, `al_pages.c`), QNX `libscreen` + EGL `libwpe` backend (`wpe_backend_qnx.c`, `al_wpe_backend.h`), QNX audio/camera/Ducati GStreamer plugin (`gst_qnx_media.c`, `gst_qnx_ducati.c`), launcher stub (`al_launcher.c`), icon generator (`make_icon.py`), `build.sh`, `deploy.sh`, and `test-device.sh`.
- `playbook/webkit/pb-browser/sqlite_icu_shim.c`: ICU 71 shim to rebuild `libsqlite3.so.1` without QNX's `libcpp-ne.so.4`.
- `playbook/webkit/qnx-compat/qnx_compat.h`: Force-included QNX 6.5 compatibility header.
- `playbook/webkit/playbook-toolchain.cmake` and `playbook/webkit/playbook-meson.cross.in`: Cross-compilation definitions.
- `playbook/webkit/patches/`:
  - `0001-PlayBook-QNX-6.5-ARMv7-port-JSCOnly-builds-with-GCC-.patch`: Base QNX 6.5 ARMv7 WebKit port.
  - `0002-wpewebkit-2.36.8-playbook-browser-runtime.patch`: ARMv7 JIT, `posix_spawn`, `StackBounds`, `WordLock`, `WEBKIT_EXEC_PATH`, zero-`SCM_RIGHTS` IPC (`ConnectionUnix.cpp`, `SharedMemoryUnix.cpp`, `AuxiliaryProcess.cpp`), and WPE runtime fixes.
  - `0003-glib-2.74.7-qnx65.patch`: NULL-safe `vasnprintf` `strnlen` guard and `calloc` + QNX `EBUSY` retry in `gthread-posix.c`.
  - `0004-libsoup-3.2.3-http2-qnx65.patch`: HTTP/2 NULL-query `printf` fix and graceful `GOAWAY(NO_ERROR)` fix.
  - `0005-wpewebkit-2.36.8-qnx-media-cmake4.patch`: CMake 4.x `WebKitMacros.cmake` quoting fix, `CanvasCaptureMediaStreamTrack.cpp` header fix for `ENABLE_MEDIA_STREAM=ON` without WebRTC, and 32-bit ARM `GStreamerVideoCapturer.cpp` `average-period` `uint64` varargs crash fix.
  - `0006-wpewebkit-2.36.8-compositor-video-repaint.patch`: Decouples fallback `webkitVideoSink` frame uploads (`TextureMapperGL`) from the WebKit main thread (uploading and swapping directly on the compositor thread) and raises `webkitVideoSink` `max-lateness` from `5 ms` to `60 ms` so hardware-decoded frames are not dropped at the sink for normal decode/upload jitter.
  - `0007-gst-plugins-base-1.20.7-neon-videoconvert.patch`: Adds an ARMv7 NEON I420/NV12-to-BGRx/BGRA fast path to `gstvideoconvert.c` (replacing GStreamer's single-threaded scalar C pixel loop when built without Orc; cuts Leap 480p `videoconvert` CPU from 57.4% to 7.5% and lifts Leap 720p from 19 fps to 30.0 fps).
  - `0008-wpewebkit-2.36.8-qnx-egl-rotation-resize.patch`: Releases and recreates `GLContextEGL`'s window `EGLSurface` around `ThreadedCompositor` resize on portrait/landscape orientation switches (keeping the `EGLContext` and textures alive) so BB10 Adreno can recreate QNX Screen buffers cleanly without `EGL_BAD_ALLOC`.
- `playbook/webkit/qnx-compat/qnx_media_compat.h`: Force-included header for GStreamer 1.20.7 + FFmpeg 5.1.4 builds (`#define NULL ((void *)0)` for GLib/GStreamer sentinel macros and `strnlen` inline for QNX 6.5 `libc.so.3`).

---

## 3. Prerequisites

### Host machine (Linux x86_64)
- Standard build tools: `cmake`, `ninja`, `meson`, `python3`, `perl`, `ruby`, `bison`, `flex`, `gperf`, `pkg-config`, `zip`, `tar`, `patch`.
- **Psyden GCC 9.3 QNX 6.5 ARMv7 cross-toolchain** unpacked into `playbook/sdk/psyden-gcc9/playbook-gcc9/` (see [README.md](README.md#reproducing-from-scratch) for download links and checksums).
- **Rooted PlayBook** reachable via `ssh playbook` (USB `169.254.0.1`) with the 236-cert CA bundle in `/var/tls102/certs/` (created by the repo's TLS setup).

### Generate the Meson cross file
From the `playbook/` directory:

```bash
PB_ROOT="$(pwd)"
sed "s|@PB_ROOT@|$PB_ROOT|g" webkit/playbook-meson.cross.in > webkit/playbook-meson.cross
source sdk/psyden-gcc9/playbook-gcc9/env.sh
```

All cross-compiled dependencies install into `SYS="$PB_ROOT/webkit/sysroot"`.

---

## 4. Cross-Compiling the Dependency Stack

Download the exact upstream source tarballs into `playbook/webkit/src/` and build into `$SYS` (`--prefix="$SYS"`) in dependency order. All C/C++ builds use `-march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp -shared-libgcc` and `-include $PB_ROOT/webkit/qnx-compat/qnx_compat.h`.

| Order | Package & Version | Build System | Notes |
| --- | --- | --- | --- |
| 1 | `icu4c-71_1` | Autotools (host first, then ARM) | Build host tools in `icu-host/`, then cross-build ARM with `--with-cross-build=.../icu-host` into `$SYS`. |
| 2 | `openssl-3.5.0` | Configure (`linux-armv4` / `arm-blackberry-qnx8eabi-gcc`) | Build shared `libssl.so.3` and `libcrypto.so.3` with `no-asm` or ARMv7 asm, `no-tests`. |
| 3 | `libffi-3.4.6` | Autotools | `--host=arm-blackberry-qnx8eabi --disable-static` |
| 4 | `pcre2-10.44` | Autotools | `--enable-pcre2-8 --enable-unicode` |
| 5 | `stub-intl` | Single C stub | Minimal `libintl.so` stub (`gettext`/`dgettext`/`bindtextdomain` pass-through) for GLib. |
| 6 | `glib-2.74.7` | Meson (`playbook-meson.cross`) | **Apply `0003-glib-2.74.7-qnx65.patch` first.** Cross file sets `have_c99_vsnprintf/snprintf/unix98_printf = false` so gnulib handles NULL `%s` safely. Disable `selinux`, `libmount`, `tests`. |
| 7 | `pixman-0.42.2` | Meson | `-Dtests=disabled -Ddemos=disabled` |
| 8 | `cairo-1.16.0` | Autotools | Use 1.16.0 (avoid 1.18 meson/dwrite extras); link against SDK `libfreetype` and `libfontconfig`. |
| 9 | `harfbuzz-8.3.0` | Meson | `-Dicu=enabled -Dfreetype=enabled -Dglib=enabled -Dtests=disabled` |
| 10 | `libxml2-2.9.14` | Autotools | `--without-python --without-lzma` |
| 11 | `libwebp-1.4.0` | Autotools | `--enable-libwebpdemux` |
| 12 | `libtasn1-4.19.0`, `libgpg-error-1.51`, `libgcrypt-1.10.3` | Autotools | Needed for WebCrypto. |
| 13 | `libpsl-0.21.5`, `nghttp2-1.64.0` | Autotools | Needed for `libsoup 3` and HTTP/2. |
| 14 | `libsoup-3.2.3` | Meson | **Apply `0004-libsoup-3.2.3-http2-qnx65.patch` first.** `-Dtests=false -Dvapi=disabled -Dgssapi=disabled -Dntlm=disabled -Dsysprof=disabled -Dtls_check=false` |
| 15 | `glib-networking-2.74.0` | Meson | `-Dopenssl=enabled -Dgnutls=disabled -Dlibproxy=disabled -Dgnome_proxy=disabled`. Produces `libgioopenssl.so` under `$SYS/lib/gio/modules/`. |
| 16 | `libxkbcommon-1.6.0` | Meson | `-Denable-x11=false -Denable-wayland=false -Denable-docs=false` |
| 17 | `libepoxy-1.5.10` | Meson | `-Dglx=no -Dx11=false -Degl=yes -Dtests=false` |
| 18 | `libwpe-1.14.2` | Meson | Default options; produces `libwpe-1.0.so`. |
| 19 | `gstreamer-1.20.7` | Meson | Use `-include qnx_media_compat.h`. Disable introspection, tests, tools, examples, docs, benchmarks, gst-debug=enabled. |
| 20 | `gst-plugins-base-1.20.7` | Meson | Enable `app`, `audioconvert`, `audiomixer`, `audioresample`, `audiotestsrc`, `gio`, `playback`, `typefind`, `videoconvert`, `videorate`, `videoscale`, `videotestsrc`, `volume`. Disable X11/GL/Wayland/Orc. |
| 21 | `gst-plugins-good-1.20.7` | Meson | Enable `audiofx`, `audioparsers`, `autodetect`, `deinterlace`, `flv`, `id3demux`, `isomp4`, `matroska`, `videofilter`, `wavparse`. |
| 22 | `gst-plugins-bad-1.20.7` | Meson | Enable `dash`, `hls`, `id3tag`, `mpegtsdemux`, `subenc`, `videoparsers`. |
| 23 | `ffmpeg-5.1.4` | Configure (`--arch=arm --cpu=cortex-a9 --enable-neon`) | Shared decoder-only build (`h264`, `vp8`, `vp9`, `mpeg4`, `aac`, `mp3`, `opus`, `vorbis`, `flac`, `pcm*`). |
| 24 | `gst-libav-1.20.7` | Meson | Links against `ffmpeg-5.1.4`, producing `libgstlibav.so`. |
| 25 | `common/al-browser/gst_qnx_media.c` + `gst_qnx_ducati.c` | GCC shared library | Native QNX GStreamer plugin `libgstqnxmedia.so` (`qnxaudiosink`, `qnxaudiosrc`, `qnxcamerasrc`, `qnxdeviceprovider`, plus PlayBook Ducati IVA-HD `qnxducatih264dec` via `dlopen`) linking `-lasound -lcamapi`. |

### Build the ICU-71-backed `libsqlite3.so.1`
**Do not use the PlayBook's system `/usr/lib/libsqlite3.so.1`** (it pulls in ICU 46 and Dinkumware `libcpp-ne.so.4`, which crashes GCC 9 `libstdc++.so.6` at startup). Instead, build a clean shared `libsqlite3.so.1` from the SDK's static `libsqlite3S.a` plus our ICU 71 shim:

```bash
SDK_ARM="$PB_ROOT/sdk/psyden-gcc9/playbook-gcc9/qnx650/arm-blackberry-qnx8eabi"
arm-blackberry-qnx8eabi-gcc -O2 -fPIC -shared -shared-libgcc \
  -I"$SYS/include" \
  webkit/pb-browser/sqlite_icu_shim.c \
  -Wl,--whole-archive "$SDK_ARM/usr/lib/libsqlite3S.a" -Wl,--no-whole-archive \
  -L"$SYS/lib" -licui18n -licuuc -licudata \
  -Wl,-soname,libsqlite3.so.1 \
  -o "$SYS/lib/libsqlite3.so.1"
ln -sf libsqlite3.so.1 "$SYS/lib/libsqlite3.so"
```

---

## 5. Building WPE WebKit 2.36.8

1. Extract `wpewebkit-2.36.8.tar.xz` into `playbook/webkit/wpewebkit-2.36.8/` and apply both patches in order:

```bash
cd "$PB_ROOT/webkit/wpewebkit-2.36.8"
patch -p1 < ../patches/0001-PlayBook-QNX-6.5-ARMv7-port-JSCOnly-builds-with-GCC-.patch
patch -p1 < ../patches/0002-wpewebkit-2.36.8-playbook-browser-runtime.patch
patch -p1 < ../patches/0005-wpewebkit-2.36.8-qnx-media-cmake4.patch
patch -p1 < ../patches/0006-wpewebkit-2.36.8-compositor-video-repaint.patch
```

2. Configure with CMake and build with Ninja (~15-20 minutes on a multi-core Linux host; set `ENABLE_VIDEO`, `ENABLE_WEB_AUDIO`, `ENABLE_MEDIA_SOURCE`, `ENABLE_MEDIA_STREAM` to `ON` with `ENABLE_WEB_RTC=OFF` and `USE_GSTREAMER_GL=OFF` for the media build):

```bash
cd "$PB_ROOT/webkit"
cmake -B build-wpe -S wpewebkit-2.36.8 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$PB_ROOT/webkit/playbook-toolchain.cmake" \
  -DCMAKE_BUILD_TYPE=Release \
  -DPORT=WPE \
  -DENABLE_JIT=ON \
  -DENABLE_DFG_JIT=ON \
  -DENABLE_C_LOOP=OFF \
  -DENABLE_FTL_JIT=OFF \
  -DENABLE_WEBASSEMBLY=OFF \
  -DENABLE_VIDEO=ON \
  -DENABLE_WEB_AUDIO=ON \
  -DENABLE_MEDIA_SOURCE=ON \
  -DENABLE_MEDIA_STREAM=ON \
  -DENABLE_WEB_RTC=OFF \
  -DUSE_GSTREAMER_GL=OFF \
  -DENABLE_WEBGL=OFF \
  -DENABLE_WEBGL2=OFF \
  -DENABLE_GAMEPAD=OFF \
  -DENABLE_ACCESSIBILITY=OFF \
  -DENABLE_BUBBLEWRAP_SANDBOX=OFF \
  -DENABLE_GPU_PROCESS=OFF \
  -DENABLE_MINIBROWSER=OFF \
  -DENABLE_WEBDRIVER=OFF \
  -DENABLE_WPE_QT_API=OFF \
  -DENABLE_GTKDOC=OFF \
  -DUSE_SOUP2=OFF \
  -DUSE_WOFF2=OFF \
  -DUSE_LCMS=OFF \
  -DUSE_OPENJPEG=OFF \
  -DUSE_AVIF=OFF \
  -DUSE_JPEGXL=OFF \
  -DUSE_SYSTEM_MALLOC=ON

ninja -C build-wpe lib/libWPEWebKit-1.1.so bin/WPEWebProcess bin/WPENetworkProcess
```

3. Verify that zero `sendmsg`/`recvmsg` (`SCM_RIGHTS`) imports remain in `libWPEWebKit-1.1.so`:

```bash
arm-blackberry-qnx8eabi-nm -D build-wpe/lib/libWPEWebKit-1.1.so | grep -E ' (sendmsg|recvmsg)$'
# Must print nothing!
```

---

## 6. Building and Deploying AL Browser

Once `WPEWebKit` (`playbook/webkit/build-wpe/`) and its dependencies (`playbook/webkit/sysroot/`) are built above, stage the stripped runtime libraries into `playbook/webkit/pb-browser/dist/` (`bin/WPEWebProcess`, `bin/WPENetworkProcess`, `lib/libWPEWebKit-1.1.so.0`, all cross-built `.so` dependencies from `sysroot/lib/`, and `lib/gio/modules/libgioopenssl.so` + `giomodule.cache` containing `libgioopenssl.so: gio-tls-backend`), then build and deploy **AL Browser** for either PlayBook or BB10 using the shared scripts in [../common/al-browser/](../common/al-browser/README.md):

```bash
common/al-browser/build.sh
common/al-browser/deploy.sh playbook   # or: common/al-browser/deploy.sh bb10
```

---

## 7. QNX 6.5 and PlayBook Pitfalls (Root Causes and Fixes)

Every issue below caused a real crash, hang, or device lockup during development. All fixes are already included in `playbook/webkit/patches/` and `common/al-browser/`.

### 1. QNX `io-pkt-v6-hc` kernel/daemon panic on `SCM_RIGHTS` (kills USB + Wi-Fi + all `AF_UNIX`)
- **Symptom:** After browsing/scrolling and closing the browser, USB networking (`169.254.0.1`), Wi-Fi, and all `AF_UNIX` `socketpair()` calls died across the entire tablet until a 5-minute hard reboot. Reopening aborted in `socketpair()`.
- **Root cause (proven from `/var/log/io-pkt-v6-hc.core`):** In QNX 6.5's `/sbin/io-pkt-v6-hc`, `soreceive()` caches `nextrecord = m->m_nextpkt` before calling `unp_externalize() -> unp_discard() -> blockop_dispatch()`. `blockop_dispatch()` releases the `io-pkt` stack lock while closing a dup'd `SCM_RIGHTS` fd. If the peer concurrently calls `sendmsg()`, `uipc_usrreq()` appends mbufs without taking `so_rcv.sb_lock`, incrementing `sb_cc` and `sb_mbcnt`. When `soreceive()` wakes up, it overwrites `sb_mb = NULL` from the stale `nextrecord`. Closing the socket later runs `unp_detach -> sorflush -> sbflush -> sbdrop` and triggers `panic("sbdrop")` (`SIGABRT`).
- **Fix:** Eliminated `SCM_RIGHTS` 100% on QNX (`0002` patch + `common/al-browser/wpe_backend_qnx.c`). `SharedMemory` passes `/dev/shmem/WK2Shm.<pid>.<seq>` paths (unlinked on receive); child-to-child sockets use short-lived listening `AF_UNIX` sockets + `connect()`. Zero `sendmsg`/`recvmsg` calls remain in the binaries.

### 2. `SOCK_SEQPACKET` rejected + tiny 5 KB `AF_UNIX` send buffers
- **Symptom:** `IPC::Connection::createPlatformConnection()` aborted because QNX headers define `SOCK_SEQPACKET` but `socketpair(AF_UNIX, SOCK_SEQPACKET, ...)` returns `EPROTONOSUPPORT`. Switching to `SOCK_STREAM` exposed partial writes because QNX `unpst_sendspace` defaults to only 5120 bytes (`0x1400`).
- **Fix:** Fall back to `SOCK_STREAM` on `__QNXNTO__`, set `SO_SNDBUF`/`SO_RCVBUF` to 64 KB, and flatten + loop-write full IPC messages so a partial write can never desync `MessageInfo`.

### 3. `libcpp-ne.so.4` / ICU 46 C++ ABI collision
- **Symptom:** Immediate `SIGSEGV` at startup in `_ZNKSt6locale9_GetfacetEj`.
- **Root cause:** PlayBook's system `/usr/lib/libsqlite3.so.1` pulls in ICU 46 and QNX's Dinkumware C++ runtime (`libcpp-ne.so.4`), colliding on 154 symbols with GCC 9's `libstdc++.so.6`.
- **Fix:** Built a clean ICU-71-backed `libsqlite3.so.1` from SDK `libsqlite3S.a` + `sqlite_icu_shim.c`.

### 4. `fork()` forbidden in multithreaded QNX processes
- **Symptom:** Spawning `WPEWebProcess` / `WPENetworkProcess` failed with `Failed to fork (Function not implemented)`.
- **Fix:** Patched `ProcessLauncherGLib.cpp` on `OS(QNX)` to spawn auxiliary processes directly with QNX native `posix_spawn()` + `g_child_watch_add()`.

### 5. QNX kernel sync object `EBUSY` on `std::mutex` and GLib `GRWLock`
- **Symptom:** Random `std::system_error` in `WTF::WordLock::unlockSlow()` and `GLib: Unexpected error during 'pthread_rwlock_init': Resource busy. Aborting.`
- **Root cause:** QNX's kernel tracks mutexes/condvars/rwlocks by virtual address (`SyncCreate`). GCC 9's `std::mutex` uses a no-op destructor (leaking kernel sync objects on stack reuse in `WordLock`), and GLib's `gthread-posix.c` used uninitialized `malloc()` for `pthread_rwlock_t` / `pthread_mutex_t` / `pthread_cond_t`.
- **Fix:** Explicit `pthread_mutex_init`/`destroy` and `pthread_cond_init`/`destroy` in `WordLock.cpp`; `calloc` + fresh-address retry on `EBUSY` in `0003-glib-2.74.7-qnx65.patch`.

### 6. `WTF::StackBounds::newThreadStackBounds` assertion
- **Symptom:** `SIGABRT` on thread creation (`RELEASE_ASSERT(thread == pthread_self())`).
- **Fix:** Patched `StackBounds.cpp` to query `DCMD_PROC_TIDSTATUS` on `/proc/self/as` when inspecting another thread's stack bounds.

### 7. Hardcoded build-host `PKGLIBEXECDIR`
- **Symptom:** The browser UI process tried to spawn `WPEWebProcess` from the Linux host build path instead of `/var/albrowser/bin/`.
- **Fix:** Enabled `WEBKIT_EXEC_PATH` and executable-dir lookup on `OS(QNX)` in `ProcessExecutablePathGLib.cpp`.

### 8. QNX `printf("%s", NULL)` crashes + `libsoup` HTTP/2 `GOAWAY` bug
- **Symptom:** Crashes in `libgio` `g_debug()` and `libsoup` HTTP/2 header formatting (QNX `libc` calls `strlen(NULL)` on `%s` with `NULL`), plus aborted page loads when servers sent graceful `GOAWAY(NO_ERROR)`.
- **Fix:** Enabled gnulib printf in `playbook-meson.cross` (`have_c99_vsnprintf/snprintf/unix98_printf = false`) with a `strnlen` guard in `0003-glib-2.74.7-qnx65.patch`, and fixed both `libsoup` HTTP/2 bugs in `0004-libsoup-3.2.3-http2-qnx65.patch`.

### 9. PowerVR SGX540 EGL/GLESv2 loading and resize quirks
- **Symptom:** `libkhronos` failed to load EGL drivers (`GRAPHICS_ROOT` missing), `libepoxy` failed to `dlopen("libGLESv2.so.2")` (`_gles2_fntbl` unresolved because system `libGLESv2.so.1` lacks `DT_NEEDED libEGL.so.1`), and resizing the child window on keyboard popup caused `wsegl error: screen wsegl resize not supported`.
- **Fix:** Set `GRAPHICS_ROOT=/usr/lib/graphics/omap4430`, load `libEGL.so.1` and `libGLESv2.so.1` via `dlopen(..., RTLD_NOW | RTLD_GLOBAL)` inside `common/al-browser/wpe_backend_qnx.c` (works on both QNX 6.5 and BB10 QNX 8.0 without `LD_PRELOAD` crashes), symlink `libGLESv2.so.2 -> /usr/lib/libGLESv2.so.1`, and keep the EGL child window fixed when the system overlay virtual keyboard opens.

### 10. WPE `ThreadedCompositor` dual-core `frame_complete` freeze
- **Symptom:** Scrolling heavy pages like Wikipedia felt choppy and eventually froze the viewport completely while `al-browser` and `WPEWebProcess` kept loading pages in the background (`GLib-CRITICAL: Source ID ... was not found`).
- **Root cause:** Calling `g_idle_add()` from `egl_target_frame_rendered()` (Compositor thread) ran `frameComplete()` on the main thread (violating `ASSERT(!RunLoop::isMain())`) and raced with the Compositor thread on `frame_idle_id`, leaving `frame_idle_id` permanently non-zero.
- **Fix:** `egl_target_frame_rendered()` now calls `wpe_renderer_backend_egl_target_dispatch_frame_complete()` directly on the Compositor thread right after vsync (`eglSwapBuffers()`).

### 11. `libscreen` touch sensitivity and smooth scrolling
- **Symptom:** Webpage taps were ignored (the parent window had alpha-tested sensitivity while `y >= 48` had `alpha = 0`), dragging into the top bar stuck a touch slot forever, and WPE's built-in `TouchGestureController` had a 40 px deadzone with no momentum.
- **Fix:** Set `SCREEN_SENSITIVITY_ALWAYS` on the parent window and `SCREEN_SENSITIVITY_NEVER` on the child window, track touch IDs across the top-bar boundary, coalesce moves to 60 fps `wpe_input_axis_2d_event` with axis lock + momentum glide, and emit direct pointer clicks for taps (`< 10 px`).

### 12. `sys.navigator` unmanaged windows and BAR packaging
- **Symptom:** Processes started directly over SSH were hidden behind the Home Screen by `sys.navigator`; packaging `app/native/al-launcher` inside the BAR zip failed to launch; Python `zipfile` defaulted to `create_system = 0` (MS-DOS), causing `deckard` to strip execute bits on extraction (`error 13`).
- **Fix:** Package `native/al-launcher` in the BAR with `Entry-Point: app/native/al-launcher`, `create_system = 3` (Unix) + `0100755` permissions in `common/al-browser/build.sh`, and `execv()` `/var/albrowser/bin/al-browser` in-place so `sys.navigator` matches the PID.
