#!/bin/sh
# Deploy Afterlife AutoRoot v4.5 boot addon and USB-only key-only sshd_config
# to a rooted BB10 phone (Leap, Z30, Z10, Q10, Q5, Classic, Passport).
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

echo "=== Verifying AutoRoot v4.5 on ${HOST} ==="
if ! timeout 15 ssh $SSH_OPTS "$HOST" 'test -f /apps/sys.smartcard.gYABgNk7IIG4IwwaZJBWMOiRy6E/public/lib/libscs.so.1'; then
    echo "ERROR: AutoRoot v4.5 (libscs.so.1) not found on ${HOST}. Reflash with leap/scripts/flash-bb10.sh --root." >&2
    exit 1
fi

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
# Preserve custom dual-USB IP (/var/rootdata/usb.ip) in sshd_config if configured
if [ -r /var/rootdata/usb.ip ]; then
    _uip=$(sed -n '1s/[[:space:]]//g;1p' /var/rootdata/usb.ip 2>/dev/null)
    if [ -n "$_uip" ] && [ "$_uip" != "169.254.0.1" ]; then
        sed "s/^ListenAddress 169\.254\.0\.1$/ListenAddress ${_uip}/" /var/etc/ssh/sshd_config.new > /var/etc/ssh/sshd_config.tmp && mv /var/etc/ssh/sshd_config.tmp /var/etc/ssh/sshd_config.new
    fi
fi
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
