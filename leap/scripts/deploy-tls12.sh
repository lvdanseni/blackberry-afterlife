#!/bin/sh
# Build and deploy the clean-room Android 4.3 TLS 1.2 + ECDHE-GCM unlock shim to a rooted BB Leap.
# Keeps /apps/sys.android 100% untouched on disk (preserving META-INF/MANIFEST.MF for cold boots):
#   - installs libtls12_unlock.so at /var/rootdata/libtls12_unlock.so
#   - generates /var/rootdata/init.cfg from stock init.cfg with setenv LD_PRELOAD under service zygote
#   - overlays /apps/sys.android.../native/init.cfg in RAM only via 'ln -sPf' (reapplied by afterlife-v4-init on boot)
#   - restarts the Android runtime and verifies zygote and system_server map the shim
set -eu

HOST="bb10"
NO_RESTART=0
for arg in "$@"; do
    case "$arg" in
        --no-restart) NO_RESTART=1 ;;
        *) HOST="$arg" ;;
    esac
done
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT_SO="${HERE}/../out/libtls12_unlock.so"
SSH_OPTS="-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2"
[ -n "${BB10_SSH_CONTROL_PATH:-}" ] && SSH_OPTS="$SSH_OPTS -o ControlPath=${BB10_SSH_CONTROL_PATH}"

python3 "${HERE}/build-tls12.py"

timeout 20 scp -O $SSH_OPTS "$OUT_SO" "${HOST}:/var/rootdata/libtls12_unlock.so.new"

timeout 90 ssh $SSH_OPTS "$HOST" "NO_RESTART=$NO_RESTART sh -s" << 'REMOTE_TLS'
set -e
APP=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns
RD=/var/rootdata
LIB="$RD/libtls12_unlock.so"
STOCK_INIT="$APP/native/init.cfg"
OVERLAY_INIT="$RD/init.cfg"

CHANGED=0
if [ -f "$LIB" ] && [ "$(cksum < "${LIB}.new" 2>/dev/null)" = "$(cksum < "$LIB" 2>/dev/null)" ]; then
    rm -f "${LIB}.new"
else
    mv -f "${LIB}.new" "$LIB"
    CHANGED=1
fi
chown 0:0 "$LIB"
chmod 755 "$LIB"
"$APP/native/system/bin/r" >/dev/null 2>&1 || true
/proc/boot/pathtrust !"$LIB"
/proc/boot/pathtrust !"$APP/native/scripts/start-android-core.sh"

for cf in "$APP/native/default.cfg" "$APP/native/autolaunch.cfg" "$APP/native/system/build.cfg"; do
    [ -f "$cf" ] && chmod 644 "$cf"
done
[ -f "$STOCK_INIT" ] && [ ! -L "$STOCK_INIT" ] && chmod 644 "$STOCK_INIT"

mkdir -p "$RD/orig-backup"
if [ ! -L "$STOCK_INIT" ]; then
    if [ ! -f "$RD/orig-backup/init.cfg" ]; then
        cp -p "$STOCK_INIT" "$RD/orig-backup/init.cfg"
    fi
    awk '
        /^service zygote / { in_z=1 }
        in_z && /^$/ {
            print "    setenv LD_PRELOAD /var/rootdata/libtls12_unlock.so"
            in_z=0
        }
        { print }
    ' "$STOCK_INIT" > "${OVERLAY_INIT}.tmp" && mv "${OVERLAY_INIT}.tmp" "$OVERLAY_INIT"
    chown 89:10011 "$OVERLAY_INIT"
    chmod 644 "$OVERLAY_INIT"
    CHANGED=1
fi

ln -sPf "$OVERLAY_INIT" "$STOCK_INIT"

zpid=$(pidin -F "%a %A" | awk "/zygote/ && !/awk/ {print \$1; exit}")
if [ "$NO_RESTART" -eq 1 ]; then
    echo "Skipping Android restart (--no-restart); shim will load on next Android start or reboot."
elif [ "$CHANGED" -eq 0 ] && [ -n "$zpid" ] && pidin -p "$zpid" mem 2>/dev/null | grep -q "libtls12_unlock.so"; then
    echo "libtls12_unlock.so unchanged and already loaded in zygote ($zpid); skipping Android restart."
else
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
    print "msg::start\ndat::sys.android.gYABgKAOw1czN6neiAT72SGO.ns,ORIENTATION=0\nid::deploy_tls" >> /pps/services/launcher/control

    w=0
    while [ "$w" -lt 45 ]; do
        zpid=$(pidin -F "%a %A" | awk "/zygote/ && !/awk/ {print \$1; exit}")
        spid=$(pidin -F "%a %A" | awk "/system_server/ && !/awk/ {print \$1; exit}")
        if [ -n "$zpid" ] && [ -n "$spid" ] && grep -q "state::running" /pps/services/android/status 2>/dev/null; then
            break
        fi
        sleep 1
        w=$((w + 1))
    done
    echo "Android runtime ready in ${w}s:"
    cat /pps/services/android/status 2>/dev/null | grep -E "state::|mode::" || true
fi

zpid=$(pidin -F "%a %A" | awk "/zygote/ && !/awk/ {print \$1; exit}")
spid=$(pidin -F "%a %A" | awk "/system_server/ && !/awk/ {print \$1; exit}")
if [ "$NO_RESTART" -eq 0 ]; then
    echo "zygote ($zpid):"
    pidin -p "$zpid" mem | grep tls12
    echo "system_server ($spid):"
    pidin -p "$spid" mem | grep tls12
fi
REMOTE_TLS
