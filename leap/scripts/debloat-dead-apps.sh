#!/bin/sh
# Uninstall officially dead cloud apps from a rooted BlackBerry Leap via BB10's official upd/sud
# installer (removing permanent flags first so Home Screen icons and registry stay consistent).
# Keeps half-working / local-only apps (Assistant, Story Maker, BBVE, Docs To Go, Hub, etc.).
# Usage: leap/scripts/debloat-dead-apps.sh [host] [--dry-run]
set -eu

HOST="${1:-bb10}"
DRY_RUN=0
if [ "${2:-}" = "--dry-run" ] || [ "${1:-}" = "--dry-run" ]; then
    DRY_RUN=1
    [ "${1:-}" = "--dry-run" ] && HOST="bb10"
fi

SSH_OPTS="-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2"
[ -n "${BB10_SSH_CONTROL_PATH:-}" ] && SSH_OPTS="$SSH_OPTS -o ControlPath=${BB10_SSH_CONTROL_PATH}"

timeout 240 ssh $SSH_OPTS "$HOST" "DRY_RUN=$DRY_RUN sh -s" << 'REMOTE'
set -e

ensure_sud() {
    _w=0
    while [ "$_w" -lt 3 ]; do
        pidin -F "%a %A" 2>/dev/null | awk '/\/sud\.py/ && !/awk/' | grep -q . && return 0
        sleep 1; _w=$((_w + 1))
    done
    cd / && on -d /base/usr/sbin/sud.sh </dev/null >/dev/null 2>&1
}

DEAD_APPS="
com.amazon.venezia
com.amazon.mShop.android
sys.bbm
sys.fuse
sys.rcse
sys.paymentsystem
sys.wdmcclient
sys.cfs.webdav.todtm
sys.deviceswitch
sys.places.cards
sys.bug_reporter_3
sys.pim.provider.traveler
sys.weather
sys.help
sys.howto
sys.setupbuffet
"

removed=0
skipped=0
failed=0

for pkg in $DEAD_APPS; do
    appdir=""
    for d in /apps/${pkg}.*; do
        if [ -d "$d" ]; then
            appdir="$d"
            break
        fi
    done

    if [ -z "$appdir" ]; then
        echo "SKIP (not installed): $pkg"
        skipped=$((skipped + 1))
        continue
    fi

    pkg_id=$(awk -F': ' '/^Package-Id:/ {gsub(/\r/, "", $2); print $2; exit}' "$appdir/META-INF/MANIFEST.MF")
    if [ -z "$pkg_id" ]; then
        echo "FAIL (missing Package-Id in $appdir/META-INF/MANIFEST.MF): $pkg"
        failed=$((failed + 1))
        continue
    fi

    if [ "$DRY_RUN" -eq 1 ]; then
        echo "DRY-RUN would uninstall: $pkg ($pkg_id)"
        continue
    fi

    echo "Uninstalling $pkg ($pkg_id)..."
    on -u upd /bin/sh << EOF
JOB=/pps/system/installer/upd/current/job.${pkg_id}
rm -f "\$JOB"
print "action::update_app_metadata\npackage_id::${pkg_id}\nmetadata:json:{\"permanent\":\"\"}\n" > "\$JOB"
EOF
    ensure_sud
    out=$(on -u upd /bin/sh << EOF
JOB=/pps/system/installer/upd/current/job.${pkg_id}
i=0
while [ "\$i" -lt 20 ]; do
    grep -q "^result::" "\$JOB" 2>/dev/null && break
    sleep 1; i=\$((i+1))
done
r1=\$(grep "^result::" "\$JOB" 2>/dev/null || echo "result::timeout")
rm -f "\$JOB"
if [ "\$r1" != "result::success" ]; then
    echo "META_FAIL \$r1"
    exit 0
fi
print "action::uninstall\npackage_id::${pkg_id}\n" > "\$JOB"
echo "META_OK"
EOF
)
    if [ "$out" != "META_OK" ]; then
        echo "  FAIL: $pkg -> $out"
        failed=$((failed + 1))
        continue
    fi
    ensure_sud
    out2=$(on -u upd /bin/sh << EOF
JOB=/pps/system/installer/upd/current/job.${pkg_id}
i=0
while [ "\$i" -lt 45 ]; do
    grep -q "^result::" "\$JOB" 2>/dev/null && break
    sleep 1; i=\$((i+1))
done
r2=\$(grep "^result::" "\$JOB" 2>/dev/null || echo "result::timeout")
rm -f "\$JOB"
if [ "\$r2" != "result::success" ]; then
    echo "UNINST_FAIL \$r2"
    exit 0
fi
echo "OK"
EOF
)
    if echo "$out2" | grep -qx "OK"; then
        echo "  OK: removed $pkg"
        removed=$((removed + 1))
    else
        echo "  FAIL: $pkg -> $out2"
        failed=$((failed + 1))
    fi
done

echo "=== Summary: removed=$removed skipped=$skipped failed=$failed ==="

# Block /base/scripts/barops.sh (barops_apk_install) from reinstalling /base/usr/apk/com.amazon.*
# at Runlevel 0 on future boots: placing a 0-byte read-only regular file at /var/android/<app>
# causes 'cp -r /base/usr/apk/<app> /var/android/' and upd install_apk to fail harmlessly.
if [ "$DRY_RUN" -eq 0 ]; then
    for amz in com.amazon.venezia com.amazon.mShop.android; do
        rm -rf "/var/android/${amz}"
        : > "/var/android/${amz}"
        chown 0:0 "/var/android/${amz}"
        chmod 444 "/var/android/${amz}"
        echo "Blocked boot-time reinstall: /var/android/${amz}"
    done
    touch /var/rootdata/block.amazon
    chmod 644 /var/rootdata/block.amazon
fi

[ "$failed" -eq 0 ]
REMOTE
