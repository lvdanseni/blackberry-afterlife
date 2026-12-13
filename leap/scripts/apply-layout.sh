#!/bin/sh
# Apply the saved Home Screen icon layout (leap/layout/core.personal) to a rooted BlackBerry Leap.
# Backs up the original core.personal to /var/rootdata/orig-backup/core.personal on first run,
# SIGKILLs sys.navigator so it cannot overwrite core.personal on shutdown, writes the new layout
# with apps:nto (89:0) mode 600, and triggers a clean reboot so launcher/navigator/systemtray
# start together cleanly with the new icon grid.
# Usage: leap/scripts/apply-layout.sh [host] [layout-file] [--no-reboot]
set -eu

HOST="${1:-bb10}"
HERE="$(cd "$(dirname "$0")" && pwd)"
LAYOUT="${2:-${HERE}/../layout/core.personal}"
DO_REBOOT=1
if [ "${2:-}" = "--no-reboot" ]; then
    LAYOUT="${HERE}/../layout/core.personal"
    DO_REBOOT=0
elif [ "${3:-}" = "--no-reboot" ]; then
    DO_REBOOT=0
fi

if [ ! -f "$LAYOUT" ]; then
    echo "ERROR: layout file not found: $LAYOUT" >&2
    exit 1
fi

scp -O "$LAYOUT" "${HOST}:/tmp/core.personal.new"

ssh -o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 "$HOST" "DO_REBOOT=$DO_REBOOT sh -s" << 'REMOTE'
set -e
NAV=/accounts/1000/appdata/sys.navigator/data
TARGET="$NAV/core.personal"

mkdir -p /var/rootdata/orig-backup
if [ ! -f /var/rootdata/orig-backup/core.personal ]; then
    cp -p "$TARGET" /var/rootdata/orig-backup/core.personal
    echo "Backed up original core.personal to /var/rootdata/orig-backup/core.personal"
fi

# Verify every listed app is installed on this device (warn on any missing, keep installed ones)
: > /tmp/core.personal.filtered
while IFS=, read -r appid page; do
    [ -n "$appid" ] || continue
    if [ -d "/apps/$appid" ]; then
        echo "${appid},${page}" >> /tmp/core.personal.filtered
    else
        echo "WARNING: skipping uninstalled app in layout: $appid" >&2
    fi
done < /tmp/core.personal.new

# SIGKILL sys.navigator so it cannot flush its old in-memory layout over core.personal on shutdown
OLD_NAV=$(pidin -F "%a %A" | awk '/^ *[0-9]+ +sys\.navigator/ && !/awk/ {print $1; exit}')
[ -n "$OLD_NAV" ] && kill -9 "$OLD_NAV" 2>/dev/null || true

chown 89:0 /tmp/core.personal.filtered
chmod 600 /tmp/core.personal.filtered
mv -f /tmp/core.personal.filtered "$TARGET"
rm -f /tmp/core.personal.new

echo "=== Installed core.personal on device ==="
awk -F, '{c[$2]++} END {for (k in c) print "  page", k, ":", c[k], "icons"}' "$TARGET"
echo "  total: $(wc -l < "$TARGET") icons"

if [ "$DO_REBOOT" -eq 1 ]; then
    echo "Syncing and triggering clean reboot (Home Screen will reload in ~2.5 min)..."
    sync
    on -d /base/bin/shutdown -S reboot -T 5 </dev/null >/dev/null 2>&1
fi
REMOTE
