#!/usr/bin/env bash
# Flash Psyden's PlayBook 2.1.0.1917 ROOT V1.4 image (or another .signed image)
# from Linux using bb10mt + pb_flash_pw.py (auto-retries until BootROM connects
# and automatically answers the bootrom password prompt if set).
#
# Usage:
#   PB_PASSWORD=yourpw playbook/scripts/flash-playbook.sh [path/to/image.signed]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PB_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$PB_ROOT/.." && pwd)"
V3ROOT="$REPO_ROOT/leap/v3root"
BB10MT="$V3ROOT/bb10mt"

if [ ! -x "$BB10MT" ]; then
    echo "ERROR: bb10mt not found at $BB10MT" >&2
    echo "Download v3root.zip from https://bb10.root.sx/blog/pre-rooted-autoloaders-v3 into leap/v3root/." >&2
    exit 1
fi

IMAGE="${1:-$PB_ROOT/firmware/split/PlayBook_2.1.0.1917_ROOT_V1.4.0.signed}"
if [ ! -f "$IMAGE" ] && [ $# -eq 0 ]; then
    EXE="$PB_ROOT/firmware/PlayBook_2.1.0.1917_ROOT_V1.4.EXE"
    if [ -f "$EXE" ]; then
        echo "Splitting $EXE into $PB_ROOT/firmware/split/..."
        mkdir -p "$PB_ROOT/firmware/split"
        (cd "$V3ROOT" && ./bb10mt split -i "$EXE" -o "$PB_ROOT/firmware/split")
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
trap 'rm -f "$LOG"' EXIT

echo "=== PlayBook Flash Listener ==="
echo "Image: $IMAGE"
echo ""
echo "1. Unplug the USB cable from the PlayBook."
echo "2. Power the PlayBook completely off."
echo "3. Plug the USB cable back in while the PlayBook is off."
echo ""
echo "Waiting for PlayBook BootROM (green LED when flashing starts, ~7 minutes)..."
echo "Note: 'Signature send error' at the end is harmless on PlayBook ROOT V1.4."

cd "$V3ROOT"
while true; do
    : > "$LOG"
    python3 "$SCRIPT_DIR/pb_flash_pw.py" "$LOG" ./bb10mt flash -i "$IMAGE" &
    WPID=$!
    # Tail progress cleanly while pb_flash_pw.py runs
    tail -n +1 -f "$LOG" --pid="$WPID" 2>/dev/null || true
    wait "$WPID" || true

    if grep -q "Flash completed successfully" "$LOG"; then
        echo ""
        echo "Flash succeeded. Wait for the PlayBook to boot to the Home Screen,"
        echo "then enable Development Mode + USB 'Connect to Mac' and run:"
        echo "  PB_PASSWORD=<pw> playbook/scripts/setup-playbook.sh"
        exit 0
    fi
    if grep -q "wrong password, aborting" "$LOG"; then
        echo "ERROR: Wrong device password (aborted safely before burning attempts)." >&2
        exit 1
    fi
    if grep -q "Failed to connect after maximum attempts" "$LOG"; then
        sleep 2
        continue
    fi
    echo "ERROR: Flash ended unexpectedly. Check output above." >&2
    exit 1
done
