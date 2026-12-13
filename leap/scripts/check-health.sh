#!/bin/sh
# Read-only health check for a rooted BlackBerry Leap over USB SSH.
set -eu

HOST="${1:-bb10}"

ssh -o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 "$HOST" '
echo "=== SYSTEM ==="
pidin info | sed -n "1,4p"
echo "Runlevel: $(cat /dev/shmem/runlevel 2>/dev/null || echo unknown)"

echo "=== BOOT REGION ==="
/base/bin/boot_region -p | grep -E "requested_region|actual_region|boot_count"

echo "=== GETROOT MOUNTS & NEXT-BOOT STAGING ==="
mount | grep getroot || echo "WARNING: getroot NOT mounted"
ls -d /var/android/getroot/META-INF/MANIFEST.MF 2>&1 || echo "WARNING: /var/android/getroot missing"
ls -la /var/pps/system@*/installer@*/upd@*/current@*/getroot.*@88.88.777 2>&1 || echo "WARNING: next-boot getroot job not staged"

echo "=== SSH LISTENERS & IFWATCHD ==="
netstat -an | grep "\.22 " || echo "WARNING: port 22 not listening"
pidin -F "%a %A" | grep -E "ifwatchd.*sshd-usb|/usr/sbin/sshd" | grep -v grep

echo "=== DEAD DAEMONS & MIGRATION LOGGING (should be NONE) ==="
pidin -F "%a %A" | grep -E "bbidd|racd|analyticd|bbauthengine|emalauncher|ebmservice|qct_mplogsvc|bbsanity|quip|devb-loopback|slog2info -w|sloginfo -w" | grep -v grep || echo "NONE"
[ -f /var/migration_log.q6fs ] && echo "WARNING: /var/migration_log.q6fs exists" || echo "No migration_log.q6fs"

echo "=== ANDROID RUNTIME, CA CERTS & TLS 1.2 SHIM ==="
cat /pps/services/android/status 2>&1 | grep -E "state::|mode::" || true
USER_CA=/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/misc/keychain/cacerts-added
echo "cacerts-added: $(ls "$USER_CA" 2>/dev/null | wc -l) files"
echo "system cacerts: $(ls /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/etc/security/cacerts 2>/dev/null | wc -l) files"
[ -f "$USER_CA/4042bcee.0" ] && echo "ISRG Root X1 (4042bcee.0): PRESENT" || echo "ISRG Root X1: MISSING"
[ -L /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/init.cfg ] && echo "init.cfg overlay: RAM symlink (on-disk stock)" || echo "init.cfg overlay: NOT active"
zpid=$(pidin -F "%a %A" | awk "/zygote/ && !/awk/ {print \$1; exit}")
if [ -n "$zpid" ] && pidin -p "$zpid" mem 2>/dev/null | grep -q "libtls12_unlock.so"; then
    echo "TLS 1.2 shim (libtls12_unlock.so): LOADED in zygote ($zpid)"
else
    echo "TLS 1.2 shim (libtls12_unlock.so): NOT loaded in zygote"
fi

echo "=== LAST LOGS ==="
echo "-- /tmp/root_update.log (last 8 lines) --"
tail -n 8 /tmp/root_update.log 2>&1 || true
echo "-- /tmp/btool.log (last 12 lines) --"
tail -n 12 /tmp/btool.log 2>&1 || true
'
