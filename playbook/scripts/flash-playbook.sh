#!/usr/bin/env bash
# Flash Psyden's PlayBook 2.1.0.1917 ROOT V1.4 image (or another .signed image)
# from Linux using bb10mt + common/scripts/bb10mt_pw_guard.py (auto-retries until BootROM connects
# and automatically answers the bootrom password prompt if set).
#
# Usage:
#   PB_PASSWORD=yourpw playbook/scripts/flash-playbook.sh [--check] [path/to/image.signed]
# Options:
#   --check      Verify prerequisites (bb10mt, libfuse.so.2, pw guard, image) without flashing
#   -h, --help   Show this help
set -euo pipefail

CHECK_ONLY=0
IMG_ARG=""

usage() {
    sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --check)
            CHECK_ONLY=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        -*)
            echo "ERROR: Unknown option: $1" >&2
            usage >&2
            exit 1
            ;;
        *)
            IMG_ARG="$1"
            shift
            ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PB_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$PB_ROOT/.." && pwd)"
BB10MT_DIR="$REPO_ROOT/leap/v4root"
BB10MT="$BB10MT_DIR/bb10mt"
if [ "$(uname -s)" = "Darwin" ]; then
    case "$(uname -m)" in
        arm64|aarch64) [ -f "$BB10MT_DIR/bb10mt_aarch64_darwin" ] && BB10MT="$BB10MT_DIR/bb10mt_aarch64_darwin" ;;
        x86_64)        [ -f "$BB10MT_DIR/bb10mt_x64_darwin" ] && BB10MT="$BB10MT_DIR/bb10mt_x64_darwin" ;;
    esac
fi
PW_GUARD="$REPO_ROOT/common/scripts/bb10mt_pw_guard.py"

if [ ! -x "$BB10MT" ]; then
    echo "ERROR: bb10mt not found or not executable at $BB10MT" >&2
    echo "Unpack autoroot_v4.zip + v4.5.zip from https://bb10.root.sx/blog/autoroot-back-to-the-roots into leap/v4root/ (chmod +x if needed)." >&2
    exit 1
fi
if command -v ldd >/dev/null 2>&1 && ldd "$BB10MT" 2>&1 | grep -q "not found"; then
    echo "ERROR: bb10mt has missing shared libraries (install fuse2 / libfuse2 and libusb):" >&2
    ldd "$BB10MT" | grep "not found" >&2
    exit 1
fi
if [ ! -f "$PW_GUARD" ]; then
    echo "ERROR: password guard not found at $PW_GUARD" >&2
    exit 1
fi

IMAGE="${IMG_ARG:-$PB_ROOT/firmware/split/PlayBook_2.1.0.1917_ROOT_V1.4.0.signed}"
EXE="$PB_ROOT/firmware/PlayBook_2.1.0.1917_ROOT_V1.4.EXE"
if [ "$CHECK_ONLY" -eq 1 ]; then
    echo "OK: bb10mt ($BB10MT) + libfuse.so.2 + pw guard verified"
    [ -f "$EXE" ] && echo "ROOT EXE:   $EXE (ready)" || echo "ROOT EXE:   not found ($EXE)"
    [ -f "$IMAGE" ] && echo "Signed img: $IMAGE (ready)" || echo "Signed img: not split yet ($IMAGE)"
    exit 0
fi

if [ ! -f "$IMAGE" ] && [ -z "$IMG_ARG" ]; then
    if [ -f "$EXE" ]; then
        echo "Splitting $EXE into $PB_ROOT/firmware/split/..."
        mkdir -p "$PB_ROOT/firmware/split"
        (cd "$BB10MT_DIR" && "$BB10MT" split -i "$EXE" -o "$PB_ROOT/firmware/split")
    fi
fi
if [ ! -f "$IMAGE" ]; then
    echo "ERROR: signed image not found: $IMAGE" >&2
    exit 1
fi
IMAGE="$(cd "$(dirname "$IMAGE")" && pwd)/$(basename "$IMAGE")"

if [ -z "${PB_PASSWORD+x}" ]; then
    read -r -s -p "Device password (leave blank if none): " PB_PASSWORD
    echo ""
fi
export PB_PASSWORD

LOG="$(mktemp /tmp/pb-flash-XXXXXX.log)"
WPID=""
TPID=""
cleanup() {
    if [ -n "$TPID" ]; then
        kill "$TPID" 2>/dev/null || true
    fi
    if [ -n "$WPID" ]; then
        kill "$WPID" 2>/dev/null || true
    fi
    rm -f "$LOG"
}
trap cleanup EXIT INT TERM

echo "=== PlayBook Flash Listener ==="
echo "Image: $IMAGE"
echo ""
echo "If the PlayBook is already powered on and connected over USB, bb10mt will"
echo "reboot it into BootROM automatically (no unplugging needed)."
echo "If it stays at 'Connecting to BootROM...', unplug USB, power completely off,"
echo "and plug USB back in while it is off."
echo ""
echo "Waiting for PlayBook BootROM (green LED when flashing starts, ~7 minutes)..."
echo "Note: 'Signature send error' at the end is harmless on PlayBook ROOT V1.4."

cd "$BB10MT_DIR"
while true; do
    : > "$LOG"
    python3 "$PW_GUARD" "$LOG" "$BB10MT" flash -i "$IMAGE" &
    WPID=$!
    # Tail progress cleanly while bb10mt_pw_guard.py runs
    if [ "$(uname -s)" = "Linux" ]; then
        tail -n +1 -f "$LOG" --pid="$WPID" 2>/dev/null || true
        wait "$WPID" || true
    else
        tail -n +1 -f "$LOG" 2>/dev/null &
        TPID=$!
        wait "$WPID" || true
        kill "$TPID" 2>/dev/null || true
        wait "$TPID" 2>/dev/null || true
        TPID=""
    fi
    WPID=""

    if grep -q "Flash completed successfully" "$LOG"; then
        echo ""
        echo "Flash succeeded. Wait for the PlayBook to boot to the Home Screen (~1 min),"
        echo "then enable Development Mode + USB 'Connect to Mac' and run:"
        echo "  PB_PASSWORD=<pw> playbook/scripts/setup-playbook.sh --wait --reset-known-host playbook"
        exit 0
    fi
    if grep -qE "wrong password, aborting|device requires a password.*aborting" "$LOG"; then
        echo "ERROR: Missing or wrong device password (aborted safely before burning attempts)." >&2
        exit 1
    fi
    if grep -q "Failed to connect after maximum attempts" "$LOG"; then
        sleep 2
        continue
    fi
    echo "ERROR: Flash ended unexpectedly. Check output above." >&2
    exit 1
done
