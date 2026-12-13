#!/bin/sh
# Build and deploy the clean-room Android 4.3 TLS 1.2 + ECDHE-GCM unlock shim to a rooted BB Leap.
# Keeps /apps/sys.android 100% untouched on disk (preserving META-INF/MANIFEST.MF for cold boots):
#   - installs libtls12_unlock.so at /var/rootdata/libtls12_unlock.so
#   - generates /var/rootdata/init.cfg from stock init.cfg with setenv LD_PRELOAD under service zygote
#   - overlays /apps/sys.android.../native/init.cfg in RAM only via 'ln -sPf' (reapplied by btool on boot)
#   - restarts the Android runtime and verifies zygote and system_server map the shim
set -eu

HOST="${1:-bb10}"
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT_SO="${HERE}/../out/libtls12_unlock.so"

python3 "${HERE}/build-tls12.py"

scp -O "$OUT_SO" "${HOST}:/var/rootdata/libtls12_unlock.so.new"

ssh -o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 "$HOST" '
set -e
APP=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns
RD=/var/rootdata
LIB="$RD/libtls12_unlock.so"
STOCK_INIT="$APP/native/init.cfg"
OVERLAY_INIT="$RD/init.cfg"

if [ -f "$LIB" ]; then
    cat "${LIB}.new" > "$LIB"
    rm -f "${LIB}.new"
else
    mv "${LIB}.new" "$LIB"
fi
chown 0:0 "$LIB"
chmod 755 "$LIB"
"$APP/native/system/bin/r" >/dev/null 2>&1 || true
/proc/boot/pathtrust !"$LIB"
/proc/boot/pathtrust !"$APP/native/scripts/start-android-core.sh"

mkdir -p "$RD/orig-backup"
if [ ! -L "$STOCK_INIT" ]; then
    if [ ! -f "$RD/orig-backup/init.cfg" ]; then
        cp -p "$STOCK_INIT" "$RD/orig-backup/init.cfg"
    fi
    awk '\''
        /^service zygote / { in_z=1 }
        in_z && /^$/ {
            print "    setenv LD_PRELOAD /var/rootdata/libtls12_unlock.so"
            in_z=0
        }
        { print }
    '\'' "$STOCK_INIT" > "${OVERLAY_INIT}.tmp" && mv "${OVERLAY_INIT}.tmp" "$OVERLAY_INIT"
    chown 89:10011 "$OVERLAY_INIT"
    chmod 644 "$OVERLAY_INIT"
fi

ln -sPf "$OVERLAY_INIT" "$STOCK_INIT"

echo "Restarting Android runtime..."
tries=0
while [ "$tries" -lt 8 ] && [ "$(ls -ld /proc/[0-9]*/as 2>/dev/null | grep -c " android_")" -gt 0 ]; do
    [ -e /dev/android/lowmemorykiller ] && echo shrink:-20 > /dev/android/lowmemorykiller || true
    sleep 1
    slay -f init 2>/dev/null || true
    slay -f shrimp 2>/dev/null || true
    sleep 2
    tries=$((tries + 1))
done
print "msg::start\ndat::sys.android.gYABgKAOw1czN6neiAT72SGO.ns,ORIENTATION=0\nid::deploy_tls" > /pps/services/launcher/control

w=0
while [ "$w" -lt 25 ]; do
    if grep -q "state::running" /pps/services/android/status 2>/dev/null; then
        break
    fi
    sleep 1
    w=$((w + 1))
done
echo "Android runtime ready in ${w}s:"
cat /pps/services/android/status | grep -E "state::|mode::"

zpid=$(pidin -F "%a %A" | awk "/zygote/ && !/awk/ {print \$1; exit}")
spid=$(pidin -F "%a %A" | awk "/system_server/ && !/awk/ {print \$1; exit}")
echo "zygote ($zpid):"
pidin -p "$zpid" mem | grep tls12
echo "system_server ($spid):"
pidin -p "$spid" mem | grep tls12
'
