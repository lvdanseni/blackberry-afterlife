#!/bin/sh
# Build and deploy the clean-room Android 4.3 TLS 1.2 + ECDHE-GCM unlock shim to a rooted BB Leap.
# Backs up init.cfg to /var/rootdata/orig-backup/init.cfg, adds setenv LD_PRELOAD to service zygote
# (keeping init.cfg mode 644), restarts the Android runtime, and verifies zygote/system_server map it.
set -eu

HOST="${1:-bb10}"
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT_SO="${HERE}/../out/libtls12_unlock.so"

python3 "${HERE}/build-tls12.py"

scp -O "$OUT_SO" "${HOST}:/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/lib/libtls12_unlock.so.new"

ssh -o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 "$HOST" '
set -e
LIB=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/lib/libtls12_unlock.so
INIT_CFG=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/init.cfg

if [ -f "$LIB" ]; then
    cat "${LIB}.new" > "$LIB"
    rm -f "${LIB}.new"
else
    mv "${LIB}.new" "$LIB"
fi
chown 89:10011 "$LIB"
chmod 755 "$LIB"
/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/bin/r >/dev/null 2>&1 || true
/proc/boot/pathtrust !"$LIB"
/proc/boot/pathtrust !/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/scripts/start-android-core.sh

mkdir -p /var/rootdata/orig-backup
if [ ! -f /var/rootdata/orig-backup/init.cfg ]; then
    cp -p "$INIT_CFG" /var/rootdata/orig-backup/init.cfg
fi

if ! grep -q "libtls12_unlock.so" "$INIT_CFG"; then
    awk "
        /^service zygote / { print; print \"    setenv LD_PRELOAD /system/lib/libtls12_unlock.so\"; next }
        { print }
    " "$INIT_CFG" > "${INIT_CFG}.new"
    mv "${INIT_CFG}.new" "$INIT_CFG"
fi
chown 89:10011 "$INIT_CFG"
chmod 644 "$INIT_CFG"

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
print "msg::start_system\ndat::sys.android.gYABgKAOw1czN6neiAT72SGO.ns\n" >> /pps/services/launcher/control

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
