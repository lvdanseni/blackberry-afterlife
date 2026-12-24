#!/usr/bin/env bash
# Build a single-flash complete BlackBerry Q20 / Classic (SQC100-4) package.
#
# The resulting AutoRoot image contains:
#   - Stock BB10 10.3.3.3216 OS patched with AutoRoot v4.5
#   - USB-only hardened sshd, 131 Mozilla 2026 CAs, Android 4.3 TLS 1.2 shim
#   - Afterlife boot addon (Android runtime fix + first-boot AL Browser activation)
#   - Full AL Browser runtime (/var/albrowser, WPE WebKit 2.36.8 + OpenSSL 3
#     TLS dependency closure + ICU 71 data) and its BAR
#
# Proprietary BB10 firmware (autoloader .exe, radio) is NOT downloaded or
# redistributed. Place Z30_10.3.3.3216_STA100.exe in leap/firmware/ yourself.
#
# Usage:
#   leap/scripts/package-full-flash.sh [--check] [--build] [--flash]
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
LEAP_ROOT="$(cd "$HERE/.." && pwd)"
REPO_ROOT="$(cd "$LEAP_ROOT/.." && pwd)"
FLASH_SH="$HERE/flash-bb10.sh"
FW_DIR="$LEAP_ROOT/firmware"
PKG_DIR="$FW_DIR/full-package"
AUTOLOADER="$FW_DIR/Z30_10.3.3.3216_STA100.exe"
STOCK_DIR="$FW_DIR/stock"
ROOTED_DIR="$FW_DIR/rooted-v45"
BASE_NAME="Z30_10.3.3.3216_STA100"
FULL_IMG="$ROOTED_DIR/${BASE_NAME}.0.full.unsigned"
RADIO_IMG="$STOCK_DIR/${BASE_NAME}.1.signed"

DO_CHECK=0
DO_BUILD=0
DO_FLASH=0
for arg in "$@"; do
    case "$arg" in
        --check) DO_CHECK=1 ;;
        --build) DO_BUILD=1 ;;
        --flash) DO_FLASH=1 ;;
        -h|--help) sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "ERROR: unknown option: $arg" >&2; exit 1 ;;
    esac
done

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        shasum -a 256 "$1" | awk '{print $1}'
    fi
}

check_inputs() {
    local missing=0
    for f in "$AUTOLOADER" "$RADIO_IMG" \
             "$REPO_ROOT/common/al-browser/build/bin/al-browser" \
             "$REPO_ROOT/common/al-browser/build/al-browser-bb10.bar" \
             "$REPO_ROOT/playbook/webkit/pb-browser/dist/bin/WPEWebProcess" \
             "$REPO_ROOT/playbook/webkit/pb-browser/dist/lib/libicudataso.71" \
             "$REPO_ROOT/playbook/webkit/pb-browser/dist/lib/gio/modules/libgioopenssl.so" \
             "$LEAP_ROOT/out/libtls12_unlock.so"; do
        if [ -f "$f" ]; then
            printf 'OK   %s\n' "${f#$REPO_ROOT/}"
        else
            printf 'MISS %s\n' "${f#$REPO_ROOT/}" >&2
            missing=1
        fi
    done
    [ "$missing" -eq 0 ] || { echo "ERROR: missing inputs above" >&2; exit 1; }
}

check_inputs
if [ "$DO_CHECK" -eq 1 ] && [ "$DO_BUILD" -eq 0 ] && [ "$DO_FLASH" -eq 0 ]; then
    exit 0
fi

export DYLD_LIBRARY_PATH="$HOME/lzo2/lib:$HOME/libusb/lib${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}"
export PATH="$HOME/homebrew/bin:$PATH"
export BB_PASSWORD="${BB_PASSWORD:-0000}"

if [ "$DO_BUILD" -eq 1 ] || [ ! -f "$FULL_IMG" ]; then
    # Move the previous CA tree aside on the same volume before the rebuild:
    # some host sandboxes block bulk rm of >50 files in one turn.
    local_ca="$LEAP_ROOT/v4root/patchdata/var/rootdata/mozilla-cacerts"
    if [ -d "$local_ca" ]; then
        mv "$local_ca" "$REPO_ROOT/.workbuddy/mozilla-cacerts-pre-fullbuild-$(date +%s)"
    fi
    echo "=== Building single-flash complete AutoRoot image ==="
    bash "$FLASH_SH" --build-only --rebuild --with-al-browser
fi

[ -f "$FULL_IMG" ] || { echo "ERROR: full image missing: $FULL_IMG" >&2; exit 1; }
[ -f "$RADIO_IMG" ] || { echo "ERROR: radio missing: $RADIO_IMG" >&2; exit 1; }

mkdir -p "$PKG_DIR"
link_or_copy() {
    local src="$1" dst="$2"
    rm -f "$dst"
    ln "$src" "$dst" 2>/dev/null || cp "$src" "$dst"
}
link_or_copy "$FULL_IMG" "$PKG_DIR/$(basename "$FULL_IMG")"
link_or_copy "$RADIO_IMG" "$PKG_DIR/$(basename "$RADIO_IMG")"

cat > "$PKG_DIR/flash-full.sh" <<'EOF'
#!/usr/bin/env bash
# Flash the single-flash complete Afterlife image to a rooted-ready Q20 / Classic.
# Requires bb10mt + libusb + libfuse2 and the device in BootROM or USB tether.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$HERE/../../.." && pwd)"
exec bash "$REPO_ROOT/leap/scripts/flash-bb10.sh" --root --with-al-browser "$@"
EOF
chmod 755 "$PKG_DIR/flash-full.sh"

cat > "$PKG_DIR/MANIFEST.txt" <<EOF
Afterlife single-flash complete package
Device: BlackBerry Q20 / Classic (SQC100-4, 9700270A)
OS base: BB10 10.3.3.3216 STA100

Components baked into ${BASE_NAME}.0.full.unsigned:
  - AutoRoot v4.5 mount-based root
  - USB-only hardened sshd + unique host key
  - 131 Mozilla 2026 SHA-1 CA certificates
  - Android 4.3 TLS 1.2 + JarUtils shim (libtls12_unlock.so)
  - Afterlife boot addon (Android runtime fix, no lowmemorykiller shrink)
  - AL Browser / WPE WebKit 2.36.8 + OpenSSL 3 TLS closure + ICU 71 data
  - AL Browser BAR + first-boot pathtrust / BAR installer

Flash both images:
  ${BASE_NAME}.0.full.unsigned (OS)
  ${BASE_NAME}.1.signed (stock radio)

Command:
  leap/scripts/package-full-flash.sh --flash
  or: leap/scripts/flash-bb10.sh --root --with-al-browser

Copyright notice:
  The OS and radio images are derived from proprietary BlackBerry firmware.
  This package is generated locally from a user-supplied autoloader and is
  intended for personal use only. Do not redistribute proprietary firmware.
EOF

(cd "$PKG_DIR" && : > SHA256SUMS && for f in *.unsigned *.signed; do printf '%s  %s\n' "$(sha256_file "$f")" "$f" >> SHA256SUMS; done)
echo "=== Package ready: $PKG_DIR ==="
ls -lh "$PKG_DIR"
echo "=== SHA256SUMS ==="
cat "$PKG_DIR/SHA256SUMS"

if [ "$DO_FLASH" -eq 1 ]; then
    echo "=== Flashing full package to device ==="
    bash "$FLASH_SH" --root --with-al-browser
fi
