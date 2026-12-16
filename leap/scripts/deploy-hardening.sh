#!/bin/sh
# Deploy hardened AutoRoot v3 scripts and USB-only sshd_config to an already-rooted BB Leap.
# Preserves original files in /var/rootdata/orig-backup/ and updates btool in-place to keep
# its PathTrust inode valid on the live boot.
set -eu

HOST="bb10"
SKIP_HEALTH=0
NO_RESTART=0
for arg in "$@"; do
    case "$arg" in
        --skip-health) SKIP_HEALTH=1 ;;
        --no-restart) NO_RESTART=1 ;;
        *) HOST="$arg" ;;
    esac
done
HERE="$(cd "$(dirname "$0")" && pwd)"
SSH_OPTS="-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2"
[ -n "${BB10_SSH_CONTROL_PATH:-}" ] && SSH_OPTS="$SSH_OPTS -o ControlPath=${BB10_SSH_CONTROL_PATH}"

echo "=== Detecting AutoRoot version on ${HOST} ==="
AR_VER=$(timeout 15 ssh $SSH_OPTS "$HOST" 'if [ -f /apps/sys.smartcard.gYABgNk7IIG4IwwaZJBWMOiRy6E/public/lib/libscs.so.1 ]; then echo v4; else echo v3; fi')
echo "Detected AutoRoot: ${AR_VER}"

if [ "$AR_VER" = "v4" ]; then
    echo "=== Uploading Afterlife v4.5 addon and USB-only SSH hardening to ${HOST} ==="
    timeout 20 scp -O $SSH_OPTS "${HERE}/afterlife-v4-init.sh" "${HOST}:/tmp/afterlife-v4-init.sh"
    timeout 20 scp -O $SSH_OPTS "${HERE}/sshd-usb.sh" "${HOST}:/var/rootdata/sshd-usb.sh"
    timeout 20 scp -O $SSH_OPTS "${HERE}/sshd-usb-down.sh" "${HOST}:/var/rootdata/sshd-usb-down.sh"
    timeout 20 scp -O $SSH_OPTS "${HERE}/sshd_config" "${HOST}:/var/etc/ssh/sshd_config.new"

    echo "=== Validating and activating v4.5 hardening on ${HOST} ==="
    timeout 60 ssh $SSH_OPTS "$HOST" "NO_RESTART=$NO_RESTART sh -s" << 'REMOTE_V4'
set -e
/bin/sh -n < /tmp/afterlife-v4-init.sh
/bin/sh -n < /var/rootdata/sshd-usb.sh
/bin/sh -n < /var/rootdata/sshd-usb-down.sh
/usr/sbin/sshd -t -f /var/etc/ssh/sshd_config.new

mkdir -p /var/addons/afterlife/init
mv /tmp/afterlife-v4-init.sh /var/addons/afterlife/init/start.sh
cat << "EOF" > /var/addons/afterlife/init/trusted
/var/rootdata/sshd-usb.sh
/var/rootdata/sshd-usb-down.sh
/var/addons/afterlife/init/start.sh
EOF
mv /var/etc/ssh/sshd_config.new /var/etc/ssh/sshd_config

# Switch from wildcard use.sshd to USB-only use.usb-sshd so ifwatchd owns 169.254.0.1:22
rm -f /var/rootdata/use.sshd
touch /var/rootdata/use.usb-sshd /var/rootdata/run.silent

for svc in bbauthengine bbsanity; do
    if [ -f /var/rootdata/stop.services ] && ! grep -q "^${svc}$" /var/rootdata/stop.services; then
        echo "$svc" >> /var/rootdata/stop.services
    fi
done

chown -R 0:0 /var/addons/afterlife /var/rootdata/sshd-usb.sh /var/rootdata/sshd-usb-down.sh /var/rootdata/use.usb-sshd /var/rootdata/run.silent /var/etc/ssh/sshd_config /var/etc/system/config/sud.cfg
chmod 755 /var/rootdata /var/rootdata/sshd-usb.sh /var/rootdata/sshd-usb-down.sh /var/addons /var/addons/afterlife /var/addons/afterlife/init /var/addons/afterlife/init/start.sh
chmod 644 /var/addons/afterlife/init/trusted /var/rootdata/use.usb-sshd /var/rootdata/run.silent /var/etc/ssh/sshd_config /var/etc/system/config/sud.cfg
[ -f /var/rootdata/stop.services ] && chmod 644 /var/rootdata/stop.services

if [ -x /proc/boot/pathtrust ]; then
    /proc/boot/pathtrust !/var/rootdata/sshd-usb.sh 2>/dev/null || true
    /proc/boot/pathtrust !/var/rootdata/sshd-usb-down.sh 2>/dev/null || true
    /proc/boot/pathtrust !/var/addons/afterlife/init/start.sh 2>/dev/null || true
fi

# Restart sshd listener only (preserves active sshd -R sessions) via afterlife-v4-init
for p in $(pidin -F "%a %A" | awk "\$2 == \"/usr/sbin/sshd\" && NF == 2 {print \$1}"); do
    kill "$p" 2>/dev/null || true
done
if [ "$NO_RESTART" -eq 1 ]; then
    /var/addons/afterlife/init/start.sh --force --no-restart
else
    /var/addons/afterlife/init/start.sh --force
fi
echo "v4.5 hardening deploy complete."
REMOTE_V4
    if [ "$SKIP_HEALTH" -eq 0 ]; then
        echo "Checking health..."
        "${HERE}/check-health.sh" "$HOST"
    fi
    exit 0
fi

echo "=== Backing up originals on ${HOST} ==="
timeout 30 ssh $SSH_OPTS "$HOST" '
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
timeout 20 scp -O $SSH_OPTS "${HERE}/install.sh" "${HOST}:/var/rootdata/install.sh.new"
timeout 20 scp -O $SSH_OPTS "${HERE}/btool" "${HOST}:/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/xbin/btool.new"
timeout 20 scp -O $SSH_OPTS "${HERE}/sshd-usb.sh" "${HOST}:/var/rootdata/sshd-usb.sh"
timeout 20 scp -O $SSH_OPTS "${HERE}/sshd-usb-down.sh" "${HOST}:/var/rootdata/sshd-usb-down.sh"
timeout 20 scp -O $SSH_OPTS "${HERE}/sshd_config" "${HOST}:/var/etc/ssh/sshd_config.new"

echo "=== Validating, installing in-place, and testing on ${HOST} ==="
timeout 90 ssh $SSH_OPTS "$HOST" '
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

# Self-heal stock AutoRoot v3 chmod 777 bug on Android *.cfg files (Android init skips world-writable .cfg)
for cf in \
    /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/default.cfg \
    /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/autolaunch.cfg \
    /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/build.cfg; do
    [ -f "$cf" ] && chmod 644 "$cf"
done
STOCK_INIT=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/init.cfg
if [ -L "$STOCK_INIT" ]; then
    rm -f "$STOCK_INIT"
    [ -f "$STOCK_INIT" ] && chmod 644 "$STOCK_INIT"
    [ -f /var/rootdata/init.cfg ] && ln -sPf /var/rootdata/init.cfg "$STOCK_INIT"
elif [ -f "$STOCK_INIT" ]; then
    chmod 644 "$STOCK_INIT"
fi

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
echo "Deploy complete."
'
if [ "$SKIP_HEALTH" -eq 0 ]; then
    echo "Checking health..."
    "${HERE}/check-health.sh" "$HOST"
fi
