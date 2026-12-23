#!/bin/bash
# Cross-compile AL Browser (shared codebase for BlackBerry 10 and PlayBook)
# and package unsigned native .bar launchers for both platforms.
# Usage: common/al-browser/build.sh
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
PB_ROOT="$REPO_ROOT/playbook"
SYS="$PB_ROOT/webkit/sysroot"
WPE="$PB_ROOT/webkit/build-wpe"
DIST="$PB_ROOT/webkit/pb-browser/dist"
SDKLIB="$PB_ROOT/sdk/psyden-gcc9/playbook-gcc9/qnx650/arm-blackberry-qnx8eabi"
OUT="$SCRIPT_DIR/build"

if [ ! -f "$PB_ROOT/sdk/psyden-gcc9/playbook-gcc9/env.sh" ]; then
    echo "ERROR: Psyden GCC 9.3 toolchain not found under playbook/sdk/psyden-gcc9/." >&2
    exit 1
fi
if [ ! -f "$DIST/lib/libWPEWebKit-1.1.so.0" ]; then
    echo "ERROR: Built WPE WebKit runtime not found under playbook/webkit/pb-browser/dist/." >&2
    exit 1
fi

# shellcheck disable=SC1091
source "$PB_ROOT/sdk/psyden-gcc9/playbook-gcc9/env.sh"

mkdir -p "$OUT/bin" "$OUT/lib" "$OUT/icons"

echo "=== 1. Building libWPEBackend-al.so ==="
arm-blackberry-qnx8eabi-gcc -O2 -Wall -Wextra -fPIC -shared \
    -I"$SYS/include/wpe-1.0" \
    -I"$SYS/include/glib-2.0" \
    -I"$SYS/lib/glib-2.0/include" \
    -I"$SCRIPT_DIR" \
    "$SCRIPT_DIR/wpe_backend_qnx.c" \
    -o "$OUT/lib/libWPEBackend-al.so" \
    -L"$SYS/lib" -lwpe-1.0 -lglib-2.0 -lscreen -lsocket -lqnxcompat \
    -Wl,-soname,libWPEBackend-al.so

echo "=== 2. Building al-browser ==="
BUILD_DATE="${AL_BROWSER_BUILD_DATE:-$(date +%Y-%m-%d)}"
arm-blackberry-qnx8eabi-gcc -O2 -Wall -Wextra -shared-libgcc \
    -DAL_BROWSER_BUILD_DATE="\"$BUILD_DATE\"" \
    -I"$WPE/DerivedSources/ForwardingHeaders/wpe" \
    -I"$WPE/DerivedSources/WebKit" \
    -I"$WPE/DerivedSources/ForwardingHeaders/wpe-jsc" \
    -I"$WPE/JavaScriptCoreGLib/Headers" \
    -I"$WPE/JavaScriptCoreGLib/DerivedSources" \
    -I"$SYS/include/wpe-1.0" \
    -I"$SYS/include/glib-2.0" \
    -I"$SYS/lib/glib-2.0/include" \
    -I"$SYS/include/cairo" \
    -I"$SYS/include/libsoup-3.0" \
    -I"$SCRIPT_DIR" \
    "$SCRIPT_DIR/al_browser.c" \
    "$SCRIPT_DIR/al_profile.c" \
    "$SCRIPT_DIR/al_content.c" \
    "$SCRIPT_DIR/al_pages.c" \
    -o "$OUT/bin/al-browser" \
    -L"$WPE/lib" -L"$OUT/lib" -L"$DIST/lib" -L"$SYS/lib" \
    -Wl,-rpath-link,"$OUT/lib:$DIST/lib:$SYS/lib:$SDKLIB/lib:$SDKLIB/usr/lib" \
    -lWPEWebKit-1.1 -lWPEBackend-al -lwpe-1.0 -lcairo -lgio-2.0 -lgobject-2.0 -lglib-2.0 -lbps -lscreen -lsocket -lqnxcompat -lm

echo "=== 3. Building al-launcher ==="
arm-blackberry-qnx8eabi-gcc -O2 -Wall -Wextra \
    "$SCRIPT_DIR/al_launcher.c" \
    -o "$OUT/bin/al-launcher"

if [ -d "$SYS/include/gstreamer-1.0" ] && [ -f "$PB_ROOT/webkit/qnx-compat/qnx_media_compat.h" ]; then
    echo "=== 3b. Building libgstqnxmedia.so (QNX audio/mic/camera + PlayBook Ducati IVA-HD) ==="
    mkdir -p "$SYS/lib/gstreamer-1.0" "$DIST/lib/gstreamer-1.0"
    arm-blackberry-qnx8eabi-gcc -O2 -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp \
        -Wall -Wextra -fPIC -shared -shared-libgcc \
        -include "$PB_ROOT/webkit/qnx-compat/qnx_media_compat.h" \
        -I"$SYS/include/gstreamer-1.0" \
        -I"$SYS/include/glib-2.0" \
        -I"$SYS/lib/glib-2.0/include" \
        "$SCRIPT_DIR/gst_qnx_media.c" \
        "$SCRIPT_DIR/gst_qnx_ducati.c" \
        -o "$SYS/lib/gstreamer-1.0/libgstqnxmedia.so" \
        -L"$SYS/lib" -lgstaudio-1.0 -lgstvideo-1.0 -lgstbase-1.0 -lgstreamer-1.0 \
        -lgobject-2.0 -lglib-2.0 -lasound -lcamapi -lm \
        -Wl,-rpath-link,"$SYS/lib:$SDKLIB/lib:$SDKLIB/usr/lib" \
        -Wl,--allow-shlib-undefined
    cp -f "$SYS/lib/gstreamer-1.0/libgstqnxmedia.so" "$DIST/lib/gstreamer-1.0/libgstqnxmedia.so"
    arm-blackberry-qnx8eabi-strip --strip-unneeded "$DIST/lib/gstreamer-1.0/libgstqnxmedia.so"
fi

echo "=== 4. Generating icons ==="
python3 "$SCRIPT_DIR/make_icon.py" "$OUT/icons"

echo "=== 5. Packaging BAR archives (BB10 and PlayBook) ==="
python3 - "$OUT" << 'PYEOF'
import base64
import hashlib
import os
import sys
import zipfile

out = sys.argv[1]


def sha512_b64url(data):
    return base64.urlsafe_b64encode(hashlib.sha512(data).digest()).decode("ascii").rstrip("=")


def build_bar(bar_path, platform):
    launcher = open(os.path.join(out, "bin", "al-launcher"), "rb").read()
    i86 = open(os.path.join(out, "icons", "icon_86.png"), "rb").read()
    i110 = open(os.path.join(out, "icons", "icon_110.png"), "rb").read()
    i144 = open(os.path.join(out, "icons", "icon_144.png"), "rb").read()

    if platform == "bb10":
        assets = [
            ("native/al-launcher", launcher),
            ("native/icon_86.png", i86),
            ("native/icon_110.png", i110),
            ("native/icon_144.png", i144),
        ]
        manifest_lines = [
            "Archive-Manifest-Version: 1.5",
            "Archive-Created-By: Afterlife BAR Packager 1.0",
            "",
            "Package-Type: application",
            "Package-Author: Afterlife",
            "Package-Author-Id: testEAfterlifeAuthor0000001",
            "Package-Name: com.afterlife.browser",
            "Package-Id: testEAlBrowserWpe2368ArmV7a",
            "Package-Version: 1.0.0.2",
            "Package-Version-Id: testEAlBrowserWpeVer1000002",
            "Package-Architecture: armle-v7",
            "",
            "Application-Name: AL Browser",
            "Application-Id: testEAlBrowserWpeApp0000001",
            "Application-Description: Afterlife modern WPE WebKit browser with TLS 1.3",
            "Application-Version: 1.0.0.2",
            "Application-Version-Id: testEAlBrowserWpeVer1000002",
            "Application-Category: core.internet",
            "Application-Requires-System: BlackBerry 10/10.0.9.0",
            "Application-Development-Mode: true",
            "",
            "Entry-Point-Name: AL Browser",
            "Entry-Point-Key: e1",
            "Entry-Point-Icon: {86x86}native/icon_86.png:{110x110}native/icon_110.png:{144x144}native/icon_144.png",
            "Entry-Point-Type: Qnx/Elf",
            "Entry-Point: app/native/al-launcher",
            "Entry-Point-Orientation: auto",
            "Entry-Point-User-Actions: access_internet,read_geolocation,use_camera,record_audio,run_native",
            "Entry-Point-System-Actions: run_native",
            "",
        ]
    else:
        assets = [
            ("native/al-launcher", launcher),
            ("native/icon.png", i86),
        ]
        manifest_lines = [
            "Archive-Manifest-Version: 1.1",
            "Archive-Created-By: Afterlife BAR Packager 1.0",
            "",
            "Package-Type: application",
            "Package-Author: Afterlife",
            "Package-Author-Id: testEAfterlifeAuthor0000001",
            "Package-Name: com.afterlife.browser",
            "Package-Id: testEAlBrowserWpe2368ArmV7a",
            "Package-Version: 1.0.0.2",
            "Package-Version-Id: testEAlBrowserWpeVer1000002",
            "Package-Architecture: armle-v7",
            "",
            "Application-Name: AL Browser",
            "Application-Id: testEAlBrowserWpeApp0000001",
            "Application-Version: 1.0.0.2",
            "Application-Version-Id: testEAlBrowserWpeVer1000002",
            "Application-Category: core.internet",
            "Application-Requires-System: Tablet OS/2.1.0.0",
            "Application-Development-Mode: true",
            "",
            "Entry-Point-Name: AL Browser",
            "Entry-Point-Icon: native/icon.png",
            "Entry-Point-Type: Qnx/Elf",
            "Entry-Point: app/native/al-launcher",
            "Entry-Point-Orientation: landscape",
            "Entry-Point-User-Actions: access_internet,read_geolocation,use_camera,record_audio,run_native",
            "Entry-Point-System-Actions: run_native",
            "",
        ]

    for name, data in assets:
        manifest_lines.append(f"Archive-Asset-Name: {name}")
        manifest_lines.append(f"Archive-Asset-SHA-512-Digest: {sha512_b64url(data)}")
        manifest_lines.append("")

    manifest_bytes = ("\r\n".join(manifest_lines)).encode("utf-8")

    with zipfile.ZipFile(bar_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("META-INF/MANIFEST.MF", manifest_bytes)
        for name, data in assets:
            zi = zipfile.ZipInfo(name)
            zi.create_system = 3
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = (0o100755 if name.endswith("al-launcher") else 0o100644) << 16
            zf.writestr(zi, data)
    print(f"Wrote {bar_path} ({os.path.getsize(bar_path)} bytes)")


build_bar(os.path.join(out, "al-browser-bb10.bar"), "bb10")
build_bar(os.path.join(out, "al-browser-playbook.bar"), "playbook")
PYEOF

echo "=== Build complete ==="
ls -lh "$OUT/bin/al-browser" "$OUT/bin/al-launcher" "$OUT/lib/libWPEBackend-al.so" "$OUT/"*.bar
