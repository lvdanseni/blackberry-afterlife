#!/bin/sh
# Deploy hardened AutoRoot v3 scripts and USB-only sshd_config to an already-rooted BB Leap.
# Preserves original files in /var/rootdata/orig-backup/ and updates btool in-place to keep
# its PathTrust inode valid on the live boot.
set -eu

HOST="${1:-bb10}"
HERE="$(cd "$(dirname "$0")" && pwd)"

echo "=== Backing up originals on ${HOST} ==="
ssh -o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 "$HOST" '
set -e
BK=/var/rootdata/orig-backup
if [ ! -d "$BK" ]; then
    mkdir -p "$BK"
    cp -p /var/rootdata/install.sh "$BK/install.sh"
    cp -p /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/xbin/btool "$BK/btool"
    cp -p /var/etc/ssh/sshd_config "$BK/sshd_config"
    cp -p /var/etc/autostart.conf "$BK/autostart.conf"
    chmod -R go-w "$BK"
    echo "Backed up originals to $BK"
else
    echo "Backup $BK already exists"
fi
'

echo "=== Uploading hardened scripts to ${HOST} ==="
scp -O "${HERE}/install.sh" "${HOST}:/var/rootdata/install.sh.new"
scp -O "${HERE}/btool" "${HOST}:/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/xbin/btool.new"
scp -O "${HERE}/sshd-usb.sh" "${HOST}:/var/rootdata/sshd-usb.sh"
scp -O "${HERE}/sshd-usb-down.sh" "${HOST}:/var/rootdata/sshd-usb-down.sh"
scp -O "${HERE}/sshd_config" "${HOST}:/var/etc/ssh/sshd_config.new"

echo "=== Validating, installing in-place, and testing on ${HOST} ==="
ssh -o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 "$HOST" '
set -e
BTOOL=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/xbin/btool

# Syntax checks before replacing live files
/bin/sh -n < /var/rootdata/install.sh.new
/bin/ksh -n < "${BTOOL}.new"
/bin/sh -n < /var/rootdata/sshd-usb.sh
/bin/sh -n < /var/rootdata/sshd-usb-down.sh
/usr/sbin/sshd -t -f /var/etc/ssh/sshd_config.new

# In-place copy preserves inode (required for QNX PathTrust on live btool)
cat /var/rootdata/install.sh.new > /var/rootdata/install.sh
rm -f /var/rootdata/install.sh.new
cat "${BTOOL}.new" > "$BTOOL"
rm -f "${BTOOL}.new"
mv /var/etc/ssh/sshd_config.new /var/etc/ssh/sshd_config

touch /var/rootdata/.root_notified

# Tighten root-executed files from 777/666 to 755/644
chown 0:0 /var/rootdata /var/rootdata/install.sh /var/rootdata/launcher_patcher \
    /var/rootdata/sshd-usb.sh /var/rootdata/sshd-usb-down.sh /var/rootdata/use.sshd \
    /var/rootdata/.root_notified /var/etc/autostart.conf /var/etc/system/config/sud.cfg \
    /var/etc/ssh/sshd_config "$BTOOL" \
    /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/bin/r
chmod 755 /var/rootdata /var/rootdata/install.sh /var/rootdata/launcher_patcher \
    /var/rootdata/sshd-usb.sh /var/rootdata/sshd-usb-down.sh "$BTOOL" \
    /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/bin/r
chmod 644 /var/rootdata/use.sshd /var/rootdata/.root_notified /var/etc/autostart.conf \
    /var/etc/system/config/sud.cfg /var/etc/ssh/sshd_config

if [ -d /var/rootdata/backup ]; then
    chown -R 89:89 /var/rootdata/backup
    chmod 755 /var/rootdata/backup
    [ -f /var/rootdata/backup/start-android-core.sh ] && chmod 644 /var/rootdata/backup/start-android-core.sh
fi
chown 89:89 /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/scripts/start-android-core.sh
chmod 755 /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/scripts/start-android-core.sh

# Ensure PathTrust covers updated btool and USB sshd helpers before restarting sshd
/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/bin/r >/dev/null 2>&1 || true
/proc/boot/pathtrust !"$BTOOL"
/proc/boot/pathtrust !/var/rootdata/sshd-usb.sh
/proc/boot/pathtrust !/var/rootdata/sshd-usb-down.sh

# Restart only the sshd listener (preserves active sshd -R sessions) via btool
for p in $(pidin -F "%a %A" | awk "\$2 == \"/usr/sbin/sshd\" && NF == 2 {print \$1}"); do
    kill "$p" 2>/dev/null || true
done
rm -f /tmp/btool.started /tmp/btool.done /tmp/btool.log
/base/scripts/ota_info_pps.sh --force

w=0
while [ "$w" -lt 30 ] && ! grep -q "btool worker finished" /tmp/btool.log 2>/dev/null; do
    sleep 1
    w=$((w + 1))
done
echo "Deploy complete. Checking health..."
'
"${HERE}/check-health.sh" "$HOST"
