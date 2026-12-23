#!/usr/bin/env bash
# Fix BB10 Android 4.3 runtime on physical device (Leap/Classic/Z30/etc.)
# Run this when the device is connected via USB (ssh bb10 works)
# Fixes: TLS 1.2 shim, CA certs, init.cfg overlay, Android runtime restart

set -euo pipefail

HOST="${1:-bb10}"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=10 -o ServerAliveCountMax=3)

echo "=== Fixing BB10 Android 4.3 Runtime on $HOST ==="

# 1. Build TLS 1.2 shim in VM if needed
echo "--- Building TLS 1.2 shim ---"
ssh -i /tmp/vmkey -p 2222 "${SSH_OPTS[@]}" ubuntu@127.0.0.1 "
  cd /work/blackberry-afterlife/leap && python3 scripts/build-tls12.py --force
" || { echo "ERROR: TLS 1.2 shim build failed"; exit 1; }

# 2. Copy TLS 1.2 shim to device
echo "--- Deploying TLS 1.2 shim ---"
ssh -i /tmp/vmkey -p 2222 "${SSH_OPTS[@]}" ubuntu@127.0.0.1 "
  scp -O -P 2222 -i /tmp/vmkey /work/blackberry-afterlife/leap/out/libtls12_unlock.so ubuntu@127.0.0.1:/tmp/
" 2>/dev/null || true

# Direct SCP from Mac to device
scp -O "${SSH_OPTS[@]}" /Volumes/USB/blackberry-afterlife/leap/out/libtls12_unlock.so "${HOST}:/var/rootdata/libtls12_unlock.so.new" 2>/dev/null || {
  # Try via VM
  ssh -i /tmp/vmkey -p 2222 "${SSH_OPTS[@]}" ubuntu@127.0.0.1 "
    scp -O -P 2222 -i /tmp/vmkey /work/blackberry-afterlife/leap/out/libtls12_unlock.so ${HOST}:/var/rootdata/libtls12_unlock.so.new
  "
}

# 3. Deploy and activate TLS 1.2 shim on device
echo "--- Activating TLS 1.2 shim ---"
ssh "${SSH_OPTS[@]}" "${HOST}" 'NO_RESTART=0 sh -s' << 'REMOTE_TLS'
set -e
APP=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns
RD=/var/rootdata
LIB="$RD/libtls12_unlock.so"
STOCK_INIT="$APP/native/init.cfg"
OVERLAY_INIT="$RD/init.cfg"

# Move new shim into place
[ -f "${LIB}.new" ] && mv -f "${LIB}.new" "$LIB"
chown 0:0 "$LIB"
chmod 755 "$LIB"
"$APP/native/system/bin/r" >/dev/null 2>&1 || true
/proc/boot/pathtrust !"$LIB" 2>/dev/null || true
/proc/boot/pathtrust !"$APP/native/scripts/start-android-core.sh" 2>/dev/null || true

# Fix .cfg permissions
for cf in "$APP/native/default.cfg" "$APP/native/autolaunch.cfg" "$APP/native/system/build.cfg"; do
    [ -f "$cf" ] && chmod 644 "$cf"
done
[ -f "$STOCK_INIT" ] && [ ! -L "$STOCK_INIT" ] && chmod 644 "$STOCK_INIT"

# Create overlay init.cfg with LD_PRELOAD for zygote
mkdir -p "$RD/orig-backup"
if [ ! -L "$STOCK_INIT" ]; then
    [ ! -f "$RD/orig-backup/init.cfg" ] && cp -p "$STOCK_INIT" "$RD/orig-backup/init.cfg"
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
fi

# Activate overlay
ln -sPf "$OVERLAY_INIT" "$STOCK_INIT"

# Restart Android runtime
# NOTE: never write "shrink:-20" to /dev/android/lowmemorykiller here. That command
# tells the LMK to kill every process with oom_adj >= -20, which includes
# system_server -- it crashes the runtime we are trying to fix (seen 2026-12-19).
echo "Restarting Android runtime..."
# Stop only the Android runtime core processes by exact name, not a blanket slay.
for proc in init shrimp lowmemorykiller android_resmgr epolld logd binder; do
    slay -f "$proc" 2>/dev/null || true
done
sleep 2
# The stale PPS status (state::initializing) is left behind by a crashed runtime and
# makes launcher refuse a fresh start. Removing it forces android_launcher to
# reinitialize and exec init on the next msg::start. Without this the restart silently
# does nothing and the runtime stays stuck in state::initializing.
rm -f /pps/services/android/status
sleep 1
print "msg::start\ndat::sys.android.gYABgKAOw1czN6neiAT72SGO.ns,ORIENTATION=0\nid::fix_tls" >> /pps/services/launcher/control

w=0
while [ "$w" -lt 60 ]; do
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

# Verify shim loaded
zpid=$(pidin -F "%a %A" | awk "/zygote/ && !/awk/ {print \$1; exit}")
spid=$(pidin -F "%a %A" | awk "/system_server/ && !/awk/ {print \$1; exit}")
echo "zygote ($zpid):"
pidin -p "$zpid" mem | grep tls12
echo "system_server ($spid):"
pidin -p "$spid" mem | grep tls12
REMOTE_TLS

# 4. Sync CA certificates
echo "--- Syncing CA certificates ---"
ssh -i /tmp/vmkey -p 2222 "${SSH_OPTS[@]}" ubuntu@127.0.0.1 "
  cd /work/blackberry-afterlife/playbook/android-runtime && python3 sync_cacerts.py /tmp/cacerts
" 2>/dev/null || true

# Generate CA bundle locally and deploy
python3 /Volumes/USB/blackberry-afterlife/common/scripts/sync_cacerts.py "" /tmp/cacerts_local 2>/dev/null || true

scp -O "${SSH_OPTS[@]}" /tmp/cacerts_local/*.0 "${HOST}:/tmp/new_cacerts/" 2>/dev/null || {
  ssh -i /tmp/vmkey -p 2222 "${SSH_OPTS[@]}" ubuntu@127.0.0.1 "
    scp -O -P 2222 -i /tmp/vmkey /tmp/cacerts/*.0 ${HOST}:/tmp/new_cacerts/
  "
}

ssh "${SSH_OPTS[@]}" "${HOST}" '
set -e
APP=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns
USER_CA=/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/misc/keychain/cacerts-added
OVERLAY_CA=/var/rootdata/cacerts
NATIVE_SYS_CA=/etc/openssl/certs
NATIVE_OVERLAY_CA=/var/rootdata/native-cacerts

mkdir -p "$USER_CA" "$OVERLAY_CA" "$NATIVE_OVERLAY_CA"
cp -f /tmp/new_cacerts/*.0 "$USER_CA/"
chown -R 810:810 "$USER_CA"
chmod 755 "$USER_CA"
chmod 644 "$USER_CA"/*.0

rm -rf "$OVERLAY_CA"
mkdir -p "$OVERLAY_CA"
if [ -f /var/rootdata/orig-backup/android-cacerts.tar ]; then
    tar -xf /var/rootdata/orig-backup/android-cacerts.tar -C "$OVERLAY_CA"
else
    cp -f "$APP/native/system/etc/security/cacerts"/*.0 "$OVERLAY_CA/" 2>/dev/null || true
fi
cp -f /tmp/new_cacerts/*.0 "$OVERLAY_CA/"
chown -R 89:10011 "$OVERLAY_CA"
chmod 755 "$OVERLAY_CA"
chmod 644 "$OVERLAY_CA"/*.0
ln -sPf "$OVERLAY_CA" "$APP/native/system/etc/security/cacerts"

if [ -d "$NATIVE_SYS_CA" ]; then
    if [ ! -d /var/rootdata/orig-backup/native-cacerts ]; then
        CUR_TGT=$(ls -ld "$NATIVE_SYS_CA" 2>/dev/null | awk "{print \$NF}")
        if [ "$CUR_TGT" != "$NATIVE_OVERLAY_CA" ]; then
            mkdir -p /var/rootdata/orig-backup/native-cacerts
            for f in "$NATIVE_SYS_CA"/*; do [ -f "$f" ] && cp -f "$f" /var/rootdata/orig-backup/native-cacerts/ 2>/dev/null || true; done
        fi
    fi
    rm -rf "$NATIVE_OVERLAY_CA"
    mkdir -p "$NATIVE_OVERLAY_CA"
    if [ -d /var/rootdata/orig-backup/native-cacerts ]; then
        cp -f /var/rootdata/orig-backup/native-cacerts/* "$NATIVE_OVERLAY_CA/" 2>/dev/null || true
    else
        for f in "$NATIVE_SYS_CA"/*; do [ -f "$f" ] && cp -f "$f" "$NATIVE_OVERLAY_CA/" 2>/dev/null || true; done
    fi
    cp -f /tmp/new_cacerts/*.0 "$NATIVE_OVERLAY_CA/"
    chown -R 0:0 "$NATIVE_OVERLAY_CA"
    chmod 755 "$NATIVE_OVERLAY_CA"
    chmod 644 "$NATIVE_OVERLAY_CA"/* 2>/dev/null || true
    ln -sPf "$NATIVE_OVERLAY_CA" "$NATIVE_SYS_CA"
fi

rm -rf /tmp/new_cacerts
echo "CA certificates synced successfully"
'

# 5. Run health check
echo "=== Running health check ==="
/Volumes/USB/blackberry-afterlife/leap/scripts/check-health.sh "${HOST}"

echo "=== Fix complete ==="
