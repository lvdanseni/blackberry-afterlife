# PB Browser / WPE WebKit 2.36.8 Engine Build Guide (BlackBerry PlayBook)

> **Note:** The browser UI, launcher, and `.bar` packaging originally built here as "PB Browser" have been superseded by the unified **AL Browser** in [../common/al-browser/](../common/al-browser/) (shared by both PlayBook and BB10, with Mobile/Desktop toggle and instant page halt/cache clear). This guide remains the authoritative reference for cross-compiling the underlying **WPE WebKit 2.36.8 + OpenSSL 3.5.0** engine and QNX 6.5 patches.

PB Browser was the original standalone modern web browser for the 2011 BlackBerry PlayBook (QNX 6.5, dual-core ARMv7 Cortex-A9 1 GHz, PowerVR SGX540 GPU, 1 GB RAM, 1024x600 screen). It runs WPE WebKit 2.36.8 with ARMv7 JIT enabled, OpenSSL 3.5.0 (TLS 1.3 + post-quantum ML-KEM), HTTP/2, and hardware-accelerated GLES 2.0 compositing directly into PlayBook's `libscreen` window system.

This guide explains what PB Browser does, how to rebuild and deploy it from source on Linux, and every QNX 6.5 / PlayBook bug we hit along the way so nobody has to debug them twice.

---

## 1. Capabilities and Comparison with the Stock Browser

| Feature | Stock PlayBook Browser (2.1.0.1917 + TLS 1.2 patch) | PB Browser (WPE WebKit 2.36.8) |
| --- | --- | --- |
| Rendering engine | 2012 WebKit | WPE WebKit 2.36.8 (2022) |
| JavaScript | ES5 | ES2022 + ARMv7 JIT & DFG JIT |
| TLS / HTTPS | OpenSSL 1.0.2u (TLS 1.2 ceiling) | OpenSSL 3.5.0 (TLS 1.3 + Post-Quantum ML-KEM) |
| HTTP protocol | HTTP/1.1 | HTTP/1.1 + HTTP/2 (`libsoup 3.2.3` + `nghttp2`) |
| Modern CSS & images | Legacy CSS, JPEG/PNG/GIF | CSS Grid, Flexbox, SVG, WebP |
| GPU compositing | Native | PowerVR SGX540 GLES 2.0 (`SCREEN_CHILD_WINDOW`, zero pixel copy) |
| Touch & keyboard | Native | 60 fps 1:1 touch drag + momentum glide, virtual keyboard on URL & page `<input>` fields |
| Typical RAM usage | ~80-120 MB | ~115 MB (`about:home`) to ~180 MB (Wikipedia), 220 MB memory pressure cap |
| History / cookies / cache | Persistent SQLite | In-memory history & cookies; no disk HTTP cache; per-origin `localStorage`/`IndexedDB` in app sandbox |

### Verified live on PlayBook hardware
- `about:home`: 6-link home page (Google, DuckDuckGo, fast.com, How's My SSL?, Wikipedia, BrowserBench), ~114 MB total data across all 3 processes.
- `https://www.howsmyssl.com/`: TLS 1.3 Good, Post-Quantum Key Agreement Good (~122 MB).
- `https://en.wikipedia.org/`: Full layout, images, SVG, smooth scrolling (~179 MB).
- `https://fast.com/` and `https://duckduckgo.com/`: Live speed test and search with virtual keyboard input.

### Intentional limitations (for 1 GB RAM stability)
- Single tab (no tab strip; low memory overhead).
- WebGL, WebAudio, HTML5 `<video>` (GStreamer), and WebAssembly are disabled at build time to keep binary size and RAM low.
- Requires a rooted PlayBook (see [notes/rooting-playbook-from-linux.md](notes/rooting-playbook-from-linux.md)) because the 83 MB shared runtime lives in `/var/pb-browser/` and the unsigned launcher `.bar` is installed via the developer/PPS installer.

---

## 2. Architecture

```text
+-------------------------------------------------------------------+
|  Home Screen Icon ("PB Browser" .bar)                             |
|  /apps/com.local.pbbrowser.../native/pb-launcher                  |
|    -> sets env (LD_LIBRARY_PATH, LD_PRELOAD, GRAPHICS_ROOT,       |
|       WEBKIT_EXEC_PATH, SSL_CERT_DIR, TMPDIR, XDG_*)              |
|    -> execv("/var/pb-browser/bin/pb-browser")  (keeps exact PID)  |
+-------------------------------------------------------------------+
                                |
                                v
+-------------------------------------------------------------------+
|  pb-browser (UI Process)                                          |
|  - 1024x600 libscreen parent window (SCREEN_SENSITIVITY_ALWAYS)   |
|  - 48 px Cairo top bar (vector icons, URL edit, progress bar)     |
|  - BPS loop: touch/scroll/momentum, navigator events, virtual KB  |
+-------------------+---------------------------+-------------------+
                    | AF_UNIX SOCK_STREAM       | AF_UNIX SOCK_STREAM
                    | (zero SCM_RIGHTS)         | (zero SCM_RIGHTS)
                    v                           v
+-----------------------------------+   +---------------------------+
|  WPEWebProcess                    |   |  WPENetworkProcess        |
|  - WebCore + JSC (ARMv7 JIT)      |<->|  - libsoup 3.2.3 (HTTP/2) |
|  - libWPEBackend-playbook.so      |   |  - glib-networking 2.74.0 |
|  - 1024x552 SCREEN_CHILD_WINDOW   |   |  - OpenSSL 3.5.0 (TLS 1.3)|
|    (PowerVR SGX540 GLES 2.0)      |   +---------------------------+
+-----------------------------------+
```

### Repo layout for PB Browser sources and patches
- `playbook/webkit/pb-browser/pb_browser.c`: UI process, Cairo top bar with vector icons, touch/scroll state machine, `PbImContext` virtual keyboard bridge, memory pressure config.
- `playbook/webkit/pb-browser/wpe_backend_playbook.c` and `pb_wpe_backend.h`: Custom `libwpe` backend for QNX `libscreen` + PowerVR EGL (zero Wayland/FDO overhead).
- `playbook/webkit/pb-browser/pb_launcher.c`: Tiny BAR entry-point binary that sets environment variables and `execv()`s `/var/pb-browser/bin/pb-browser` in-place so `sys.navigator` tracks the window under the launcher PID.
- `playbook/webkit/pb-browser/sqlite_icu_shim.c`: ICU 71 shim to rebuild `libsqlite3.so.1` without QNX's `libcpp-ne.so.4`.
- `playbook/webkit/qnx-compat/qnx_compat.h`: Force-included QNX 6.5 compatibility header.
- `playbook/webkit/playbook-toolchain.cmake` and `playbook/webkit/playbook-meson.cross.in`: Cross-compilation definitions.
- `playbook/webkit/patches/`:
  - `0001-PlayBook-QNX-6.5-ARMv7-port-JSCOnly-builds-with-GCC-.patch`: Base QNX 6.5 ARMv7 WebKit port.
  - `0002-wpewebkit-2.36.8-playbook-browser-runtime.patch`: ARMv7 JIT, `posix_spawn`, `StackBounds`, `WordLock`, `WEBKIT_EXEC_PATH`, zero-`SCM_RIGHTS` IPC (`ConnectionUnix.cpp`, `SharedMemoryUnix.cpp`, `AuxiliaryProcess.cpp`), and WPE runtime fixes.
  - `0003-glib-2.74.7-qnx65.patch`: NULL-safe `vasnprintf` `strnlen` guard and `calloc` + QNX `EBUSY` retry in `gthread-posix.c`.
  - `0004-libsoup-3.2.3-http2-qnx65.patch`: HTTP/2 NULL-query `printf` fix and graceful `GOAWAY(NO_ERROR)` fix.

---

## 3. Prerequisites

### Host machine (Linux x86_64)
- Standard build tools: `cmake`, `ninja`, `meson`, `python3`, `perl`, `ruby`, `bison`, `flex`, `gperf`, `pkg-config`, `zip`, `tar`, `patch`.
- **Psyden GCC 9.3 QNX 6.5 ARMv7 cross-toolchain** unpacked into `playbook/sdk/psyden-gcc9/playbook-gcc9/` (see [README.md](README.md#reproducing-from-scratch) for download links and checksums).
- **Rooted PlayBook** reachable via `ssh playbook` (USB `169.254.0.1`) with the 201-cert CA bundle in `/var/tls102/certs/` (created by the repo's TLS setup).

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
```

2. Configure with CMake and build with Ninja (~15-20 minutes on a multi-core Linux host):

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
  -DENABLE_VIDEO=OFF \
  -DENABLE_WEB_AUDIO=OFF \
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

## 6. Building `libWPEBackend-playbook.so`, `pb-browser`, and `pb-launcher`

```bash
SYS="$PB_ROOT/webkit/sysroot"
WPE="$PB_ROOT/webkit/build-wpe"
DIST="$PB_ROOT/webkit/pb-browser/dist"
SDKLIB="$PB_ROOT/sdk/psyden-gcc9/playbook-gcc9/qnx650/arm-blackberry-qnx8eabi"
mkdir -p "$DIST/bin" "$DIST/lib/gio/modules"

# 1. WPE PlayBook libscreen + EGL backend
arm-blackberry-qnx8eabi-gcc -O2 -Wall -Wextra -fPIC -shared \
  -I"$SYS/include/wpe-1.0" -I"$SYS/include/glib-2.0" -I"$SYS/lib/glib-2.0/include" \
  -I"$PB_ROOT/webkit/pb-browser" \
  "$PB_ROOT/webkit/pb-browser/wpe_backend_playbook.c" \
  -o "$DIST/lib/libWPEBackend-playbook.so" \
  -L"$SYS/lib" -lwpe-1.0 -lglib-2.0 -lscreen -lsocket \
  -Wl,-soname,libWPEBackend-playbook.so

# 2. PB Browser UI binary
arm-blackberry-qnx8eabi-gcc -O2 -Wall -Wextra -shared-libgcc \
  -I"$WPE/DerivedSources/ForwardingHeaders/wpe" \
  -I"$WPE/DerivedSources/WebKit" \
  -I"$WPE/DerivedSources/ForwardingHeaders/wpe-jsc" \
  -I"$WPE/JavaScriptCoreGLib/Headers" \
  -I"$WPE/JavaScriptCoreGLib/DerivedSources" \
  -I"$SYS/include/wpe-1.0" -I"$SYS/include/glib-2.0" -I"$SYS/lib/glib-2.0/include" \
  -I"$SYS/include/cairo" -I"$SYS/include/libsoup-3.0" \
  -I"$PB_ROOT/webkit/pb-browser" \
  "$PB_ROOT/webkit/pb-browser/pb_browser.c" \
  -o "$DIST/bin/pb-browser" \
  -L"$WPE/lib" -L"$DIST/lib" -L"$SYS/lib" \
  -Wl,-rpath-link,"$DIST/lib:$SYS/lib:$SDKLIB/lib:$SDKLIB/usr/lib" \
  -lWPEWebKit-1.1 -lWPEBackend-playbook -lwpe-1.0 -lcairo -lgobject-2.0 -lglib-2.0 -lbps -lscreen -lsocket

# 3. BAR native launcher (execv's /var/pb-browser/bin/pb-browser)
arm-blackberry-qnx8eabi-gcc -O2 -Wall -Wextra \
  "$PB_ROOT/webkit/pb-browser/pb_launcher.c" \
  -o "$PB_ROOT/webkit/pb-browser/pb-launcher"
```

---

## 7. Staging, Deploying, and Installing the Home Screen App

### Stage and strip `/var/pb-browser/` (~83 MB)
Copy into `$DIST`:
- `bin/`: `pb-browser`, `WPEWebProcess`, `WPENetworkProcess`
- `lib/`: `libWPEWebKit-1.1.so.0`, `libWPEBackend-playbook.so`, all cross-built `.so` dependencies from `$SYS/lib/` (ICU 71, OpenSSL 3.5, GLib/GObject/GIO/GModule, libsoup 3, nghttp2, libpsl, Cairo, Pixman, HarfBuzz, libxml2, libwebp, libtasn1, libgcrypt, libgpg-error, libxkbcommon, libepoxy, libwpe, libffi, PCRE2, `libsqlite3.so.1`, `libintl`, plus GCC 9's `libstdc++.so.6` and `libgcc_s.so.1`).
- `lib/gio/modules/`: `libgioopenssl.so` + a `giomodule.cache` file containing:

```text
libgioopenssl.so: gio-tls-backend
```

Strip all binaries and shared libraries (`arm-blackberry-qnx8eabi-strip --strip-unneeded`), copy `$DIST` to `/var/pb-browser/` on the PlayBook, and create the two required runtime symlinks:

```bash
ssh playbook '
ln -sf libWPEBackend-playbook.so /var/pb-browser/lib/libWPEBackend-default.so
ln -sf /usr/lib/libGLESv2.so.1 /var/pb-browser/lib/libGLESv2.so.2
chmod -R a+rX /var/pb-browser
'
```

### Package and install `pb-browser.bar`
A PlayBook BAR is a standard ZIP archive containing `META-INF/MANIFEST.MF`, `native/pb-launcher`, and `native/icon.png` (86x86 PNG). Note the path quirk: `MANIFEST.MF` sets `Entry-Point: app/native/pb-launcher`, while the file inside the ZIP must be stored at `native/pb-launcher` (no `app/` prefix).

Key `META-INF/MANIFEST.MF` fields (CRLF line endings):
```text
Archive-Manifest-Version: 1.1
Package-Author: Local
Package-Name: com.local.pbbrowser
Package-Id: testEPbBrowserWpe2368ArmV7a
Package-Version: 1.0.0.1
Package-Version-Id: testEPbBrowserWpeVer1000002
Package-Type: application
Package-Architecture: armle-v7
Application-Name: PB Browser
Application-Id: testEPbBrowserWpeApp0000001
Application-Category: core.internet
Application-Requires-System: Tablet OS/2.1.0.0
Application-Development-Mode: true
Entry-Point-Name: PB Browser
Entry-Point-Icon: native/icon.png
Entry-Point-Type: Qnx/Elf
Entry-Point: app/native/pb-launcher
Entry-Point-Orientation: landscape
Entry-Point-User-Actions: access_internet,run_native
Entry-Point-System-Actions: run_native
```

Install directly over SSH using the PlayBook `sud` PPS installer (requires Development Mode / root, no laptop password tool needed):

```bash
scp bars/pb-browser.bar playbook:/var/tmp/pb-browser.bar
ssh playbook '
P=/pps/system/installer/upd/current/external_pbbrowser
touch "$P" && chmod 666 "$P"
printf "action::install\npackage_location::/var/tmp/pb-browser.bar\nextras::source::developer\n" > "$P"
sleep 4
chmod 750 /apps/com.local.pbbrowser.testEPbBrowserWpe2368ArmV7a/native/pb-launcher
'
```

To place **PB Browser** first on the Home Screen dock row next to the stock Browser and sync all 6 bookmarks across both browsers, run `playbook/scripts/restore-layout.sh`.

---

## 8. QNX 6.5 and PlayBook Pitfalls (Root Causes and Fixes)

Every issue below caused a real crash, hang, or device lockup during development. All fixes are already included in `playbook/webkit/patches/` and `playbook/webkit/pb-browser/`.

### 1. QNX `io-pkt-v6-hc` kernel/daemon panic on `SCM_RIGHTS` (kills USB + Wi-Fi + all `AF_UNIX`)
- **Symptom:** After browsing/scrolling and closing PB Browser, USB networking (`169.254.0.1`), Wi-Fi, and all `AF_UNIX` `socketpair()` calls died across the entire tablet until a 5-minute hard reboot. Reopening PB Browser aborted in `socketpair()`.
- **Root cause (proven from `/var/log/io-pkt-v6-hc.core`):** In QNX 6.5's `/sbin/io-pkt-v6-hc`, `soreceive()` caches `nextrecord = m->m_nextpkt` before calling `unp_externalize() -> unp_discard() -> blockop_dispatch()`. `blockop_dispatch()` releases the `io-pkt` stack lock while closing a dup'd `SCM_RIGHTS` fd. If the peer concurrently calls `sendmsg()`, `uipc_usrreq()` appends mbufs without taking `so_rcv.sb_lock`, incrementing `sb_cc` and `sb_mbcnt`. When `soreceive()` wakes up, it overwrites `sb_mb = NULL` from the stale `nextrecord`. Closing the socket later runs `unp_detach -> sorflush -> sbflush -> sbdrop` and triggers `panic("sbdrop")` (`SIGABRT`).
- **Fix:** Eliminated `SCM_RIGHTS` 100% on QNX (`0002` patch + `wpe_backend_playbook.c`). `SharedMemory` passes `/dev/shmem/WK2Shm.<pid>.<seq>` paths (unlinked on receive); child-to-child sockets use short-lived listening `AF_UNIX` sockets + `connect()`. Zero `sendmsg`/`recvmsg` calls remain in the binaries.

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
- **Symptom:** `pb-browser` tried to spawn `WPEWebProcess` from the Linux host build path instead of `/var/pb-browser/bin/`.
- **Fix:** Enabled `WEBKIT_EXEC_PATH` and executable-dir lookup on `OS(QNX)` in `ProcessExecutablePathGLib.cpp`.

### 8. QNX `printf("%s", NULL)` crashes + `libsoup` HTTP/2 `GOAWAY` bug
- **Symptom:** Crashes in `libgio` `g_debug()` and `libsoup` HTTP/2 header formatting (QNX `libc` calls `strlen(NULL)` on `%s` with `NULL`), plus aborted page loads when servers sent graceful `GOAWAY(NO_ERROR)`.
- **Fix:** Enabled gnulib printf in `playbook-meson.cross` (`have_c99_vsnprintf/snprintf/unix98_printf = false`) with a `strnlen` guard in `0003-glib-2.74.7-qnx65.patch`, and fixed both `libsoup` HTTP/2 bugs in `0004-libsoup-3.2.3-http2-qnx65.patch`.

### 9. PowerVR SGX540 EGL/GLESv2 loading and resize quirks
- **Symptom:** `libkhronos` failed to load EGL drivers (`GRAPHICS_ROOT` missing), `libepoxy` failed to `dlopen("libGLESv2.so.2")` (`_gles2_fntbl` unresolved because system `libGLESv2.so.1` lacks `DT_NEEDED libEGL.so.1`), and resizing the child window on keyboard popup caused `wsegl error: screen wsegl resize not supported`.
- **Fix:** Set `GRAPHICS_ROOT=/usr/lib/graphics/omap4430` and `LD_PRELOAD=/usr/lib/libEGL.so.1:/usr/lib/libGLESv2.so.1`, symlink `libGLESv2.so.2 -> /usr/lib/libGLESv2.so.1`, and keep the 1024x552 EGL child window fixed when the system overlay virtual keyboard opens.

### 10. WPE `ThreadedCompositor` dual-core `frame_complete` freeze
- **Symptom:** Scrolling heavy pages like Wikipedia felt choppy and eventually froze the viewport completely while `pb-browser` and `WPEWebProcess` kept loading pages in the background (`GLib-CRITICAL: Source ID ... was not found`).
- **Root cause:** Calling `g_idle_add()` from `egl_target_frame_rendered()` (Compositor thread) ran `frameComplete()` on the main thread (violating `ASSERT(!RunLoop::isMain())`) and raced with the Compositor thread on `frame_idle_id`, leaving `frame_idle_id` permanently non-zero.
- **Fix:** `egl_target_frame_rendered()` now calls `wpe_renderer_backend_egl_target_dispatch_frame_complete()` directly on the Compositor thread right after vsync (`eglSwapBuffers()`).

### 11. `libscreen` touch sensitivity and smooth scrolling
- **Symptom:** Webpage taps were ignored (the parent window had alpha-tested sensitivity while `y >= 48` had `alpha = 0`), dragging into the top bar stuck a touch slot forever, and WPE's built-in `TouchGestureController` had a 40 px deadzone with no momentum.
- **Fix:** Set `SCREEN_SENSITIVITY_ALWAYS` on the parent window and `SCREEN_SENSITIVITY_NEVER` on the child window, track touch IDs across the top-bar boundary, coalesce moves to 60 fps `wpe_input_axis_2d_event` with axis lock + momentum glide, and emit direct pointer clicks for taps (`< 10 px`).

### 12. `sys.navigator` unmanaged windows and BAR packaging
- **Symptom:** Processes started directly over SSH were hidden behind the Home Screen by `sys.navigator`; packaging `app/native/pb-launcher` inside the BAR zip failed to launch; `sud` extracted `pb-launcher` without execute bits.
- **Fix:** Package `native/pb-launcher` in the BAR with `Entry-Point: app/native/pb-launcher`, `chmod 750` after install, and `execv()` `/var/pb-browser/bin/pb-browser` in-place so `sys.navigator` matches the PID.
