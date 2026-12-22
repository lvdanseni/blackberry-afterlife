#!/usr/bin/env bash
# Package pre-built open-source binaries (for both BB10 and PlayBook) into versioned
# GitHub Release tarballs under release-staging/<version>/.
#
# Contains ONLY our compiled open-source code and open-source libraries (MIT / LGPL /
# BSD / OpenSSL). Never includes proprietary BlackBerry firmware, SDKs, or patched
# sys.android libraries (patched_syslib/).
#
# Usage:
#   common/scripts/package-release.sh <version>
# Example:
#   common/scripts/package-release.sh v2026.12.20
set -euo pipefail

if [ $# -ne 1 ] || [ "$1" = "-h" ] || [ "$1" = "--help" ]; then
    sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'
    exit 1
fi

VERSION="$1"
case "$VERSION" in
    v[0-9]*) ;;
    *) echo "ERROR: version tag must start with 'v' (e.g. v2026.12.20)" >&2; exit 1 ;;
esac

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
OUT_DIR="$REPO_ROOT/release-staging/$VERSION"
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

require_file() {
    if [ ! -f "$REPO_ROOT/$1" ]; then
        echo "ERROR: required build output missing: $1" >&2
        exit 1
    fi
}

echo "=== 1. Verifying compiled open-source outputs ==="
CORE_FILES=(
    "leap/out/libtls12_unlock.so"
    "playbook/openssl/out/libcrypto.so.2"
    "playbook/openssl/out/libssl.so.2"
    "playbook/android-runtime/out/android43-host.bar"
    "playbook/android-runtime/out/PBLauncher.apk"
    "playbook/android-runtime/out/bin/android43_ctl"
    "playbook/android-runtime/out/bin/android43_host"
    "playbook/android-runtime/out/bin/bb10_exec"
    "playbook/android-runtime/out/bin/pb_grab"
    "playbook/android-runtime/out/bin/uid-owner-repair"
    "playbook/android-runtime/out/keymaps/BlackBerry.kl"
    "playbook/android-runtime/out/keymaps/BlackBerry.kcm"
)
for f in "${CORE_FILES[@]}"; do
    require_file "$f"
done

SHIM_COUNT=0
for f in "$REPO_ROOT"/playbook/android-runtime/out/shims/*.so*; do
    [ -f "$f" ] && SHIM_COUNT=$((SHIM_COUNT + 1))
done
if [ "$SHIM_COUNT" -lt 15 ]; then
    echo "ERROR: expected >= 15 PlayBook Android 4.3 shims in playbook/android-runtime/out/shims/, found $SHIM_COUNT" >&2
    exit 1
fi

BROWSER_FILES=(
    "common/al-browser/build/al-browser-bb10.bar"
    "common/al-browser/build/al-browser-playbook.bar"
    "common/al-browser/build/bin/al-browser"
    "common/al-browser/build/bin/al-launcher"
    "common/al-browser/build/lib/libWPEBackend-al.so"
    "playbook/webkit/pb-browser/dist/bin/WPEWebProcess"
    "playbook/webkit/pb-browser/dist/bin/WPENetworkProcess"
    "playbook/webkit/pb-browser/dist/lib/libWPEWebKit-1.1.so.0"
)
for f in "${BROWSER_FILES[@]}"; do
    require_file "$f"
done

echo "=== 2. Staging blackberry-afterlife-core-$VERSION.tar.xz ==="
CORE_STAGE="$STAGE/core"
for f in "${CORE_FILES[@]}"; do
    mkdir -p "$CORE_STAGE/$(dirname "$f")"
    cp -a "$REPO_ROOT/$f" "$CORE_STAGE/$f"
done
mkdir -p "$CORE_STAGE/playbook/android-runtime/out/shims"
cp -a "$REPO_ROOT"/playbook/android-runtime/out/shims/*.so* "$CORE_STAGE/playbook/android-runtime/out/shims/"

echo "=== 3. Staging blackberry-afterlife-al-browser-$VERSION.tar.xz ==="
BR_STAGE="$STAGE/al-browser"
mkdir -p "$BR_STAGE/common/al-browser/build/bin" \
         "$BR_STAGE/common/al-browser/build/lib" \
         "$BR_STAGE/playbook/webkit/pb-browser"
cp -a "$REPO_ROOT/common/al-browser/build/al-browser-bb10.bar" "$BR_STAGE/common/al-browser/build/"
cp -a "$REPO_ROOT/common/al-browser/build/al-browser-playbook.bar" "$BR_STAGE/common/al-browser/build/"
cp -a "$REPO_ROOT/common/al-browser/build/bin/al-browser" "$BR_STAGE/common/al-browser/build/bin/"
cp -a "$REPO_ROOT/common/al-browser/build/bin/al-launcher" "$BR_STAGE/common/al-browser/build/bin/"
cp -a "$REPO_ROOT/common/al-browser/build/lib/libWPEBackend-al.so" "$BR_STAGE/common/al-browser/build/lib/"

# Copy PlayBook stripped dist/ tree (without any prior lib-bb10/)
cp -a "$REPO_ROOT/playbook/webkit/pb-browser/dist" "$BR_STAGE/playbook/webkit/pb-browser/dist"
rm -rf "$BR_STAGE/playbook/webkit/pb-browser/dist/lib-bb10"

# Add unstripped open-source libs required by BB10 QNX 8.0 ldqnx (skipping byte-identical files like libicudata)
DIST_LIB="$REPO_ROOT/playbook/webkit/pb-browser/dist/lib"
SYS_LIB="$REPO_ROOT/playbook/webkit/sysroot/lib"
SDK_GCC_LIB="$REPO_ROOT/playbook/sdk/psyden-gcc9/playbook-gcc9/qnx650/arm-blackberry-qnx8eabi/lib"
BB10_LIB_OUT="$BR_STAGE/playbook/webkit/pb-browser/dist/lib-bb10"
mkdir -p "$BB10_LIB_OUT"
BB10_COUNT=0
for f in "$DIST_LIB"/*.so*; do
    [ -e "$f" ] || continue
    base="$(basename "$f")"
    case "$base" in
        libWPEBackend-*|libGLESv2.so.2|libgcc_s.so.1|libstdc++.so.6|libsqlite3.so.1|libWPEWebKit-*) continue ;;
    esac
    if [ -e "$SYS_LIB/$base" ] && [ ! -d "$SYS_LIB/$base" ]; then
        if ! cmp -s "$f" "$SYS_LIB/$base"; then
            cp -L "$SYS_LIB/$base" "$BB10_LIB_OUT/$base"
            BB10_COUNT=$((BB10_COUNT + 1))
        fi
    fi
done
if [ -e "$SDK_GCC_LIB/libgcc_s.so.1" ]; then
    cp -L "$SDK_GCC_LIB/libgcc_s.so.1" "$BB10_LIB_OUT/libgcc_s.so.1"
    BB10_COUNT=$((BB10_COUNT + 1))
fi
if [ -d "$DIST_LIB/gstreamer-1.0" ] && [ -d "$SYS_LIB/gstreamer-1.0" ]; then
    mkdir -p "$BB10_LIB_OUT/gstreamer-1.0"
    for f in "$DIST_LIB/gstreamer-1.0/"*.so; do
        [ -e "$f" ] || continue
        base="$(basename "$f")"
        if [ -e "$SYS_LIB/gstreamer-1.0/$base" ] && ! cmp -s "$f" "$SYS_LIB/gstreamer-1.0/$base"; then
            cp -L "$SYS_LIB/gstreamer-1.0/$base" "$BB10_LIB_OUT/gstreamer-1.0/$base"
            BB10_COUNT=$((BB10_COUNT + 1))
        fi
    done
fi
echo "Staged $BB10_COUNT unstripped open-source BB10 libs into dist/lib-bb10/."

echo "=== 4. Building compressed archives + SHA256SUMS ==="
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"

CORE_TAR="blackberry-afterlife-core-$VERSION.tar.xz"
BR_TAR="blackberry-afterlife-al-browser-$VERSION.tar.xz"

tar -C "$CORE_STAGE" --sort=name --owner=0 --group=0 --numeric-owner -cf - \
    leap/out playbook/openssl/out playbook/android-runtime/out \
    | xz -T0 -9 -c > "$OUT_DIR/$CORE_TAR"
tar -C "$BR_STAGE" --sort=name --owner=0 --group=0 --numeric-owner -cf - \
    common/al-browser/build playbook/webkit/pb-browser/dist \
    | xz -T0 -9 -c > "$OUT_DIR/$BR_TAR"

# Safety check: verify zero proprietary paths slipped into either archive
for archive in "$OUT_DIR/$CORE_TAR" "$OUT_DIR/$BR_TAR"; do
    if tar -tJf "$archive" | grep -E 'patched_syslib|sys\.android|firmware|v4root|\.signed|\.exe'; then
        echo "ERROR: proprietary file detected in $archive!" >&2
        exit 1
    fi
done

(cd "$OUT_DIR" && sha256sum "$CORE_TAR" "$BR_TAR" > SHA256SUMS)

cat > "$OUT_DIR/RELEASE_NOTES.md" <<EOF
# BlackBerry Afterlife Pre-Built Open-Source Binaries ($VERSION)

Pre-built open-source binaries for **both BlackBerry 10 and BlackBerry PlayBook** so users on Linux, macOS, and Windows (WSL2) can skip installing cross-compilers, the 2012 BlackBerry Native SDK, Psyden's GCC 9.3 toolchain, Android Build-Tools, and the multi-hour WPE WebKit build.

## Quick install
From the repository root:
\`\`\`bash
common/scripts/fetch-prebuilt.sh          # downloads both archives (~29 MB total) and verifies SHA-256
# or, if you do not want AL Browser:
common/scripts/fetch-prebuilt.sh --core-only
\`\`\`

## What is included (100% open-source, zero BlackBerry proprietary files)
- **\`$CORE_TAR\`** (BB10 + PlayBook core):
  - BB10: \`leap/out/libtls12_unlock.so\` (Android 4.3 TLS 1.2 + ECDHE-GCM shim, MIT)
  - PlayBook: \`playbook/openssl/out/lib{crypto,ssl}.so.2\` (OpenSSL 1.0.2u TLS 1.2, OpenSSL License)
  - PlayBook: \`playbook/android-runtime/out/{shims,bin,keymaps,android43-host.bar,PBLauncher.apk}\` (Android 4.3 HAL shims, Ducati OMX bridge, libvpx/opus SW codecs, host app, PBLauncher; MIT / BSD)
- **\`$BR_TAR\`** (BB10 + PlayBook **AL Browser**):
  - \`common/al-browser/build/\` and \`playbook/webkit/pb-browser/dist/\` (WPE WebKit 2.36.8 + OpenSSL 3.5.0 TLS 1.3 + ML-KEM + GStreamer 1.20.7 + ARMv7 NEON FFmpeg 5.1.4 + PlayBook Ducati IVA-HD HW H.264 decoder + BB10 ARMv7 NEON \`videoconvert\`, native fullscreen video controls & inline \`[ Fullscreen ]\` pill, BB10 portrait/landscape auto-rotation, zero-RAM frozen tabs, native DFA ad/font blockers, Reader Mode, camera/mic/GPS, and \`al://crashed\` recovery; MIT / LGPL-2.1 / BSD / Apache-2.0)

Users still bring their own BlackBerry OS autoloaders/firmware locally (never hosted here).

## SHA-256 checksums
\`\`\`
$(cat "$OUT_DIR/SHA256SUMS")
\`\`\`
EOF

echo ""
echo "=== Release staged in $OUT_DIR ==="
ls -lh "$OUT_DIR"
echo ""
cat "$OUT_DIR/SHA256SUMS"
echo ""
echo "To publish on GitHub Releases:"
echo "  gh release create $VERSION \\"
echo "    \"$OUT_DIR/$CORE_TAR\" \\"
echo "    \"$OUT_DIR/$BR_TAR\" \\"
echo "    \"$OUT_DIR/SHA256SUMS\" \\"
echo "    --title \"Pre-built Open-Source Binaries ($VERSION)\" \\"
echo "    --notes-file \"$OUT_DIR/RELEASE_NOTES.md\""
