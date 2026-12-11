#!/bin/sh
# On-device root + hardened SSH + OpenSSL 1.0.2u TLS 1.2 activation script.
# Triggered as root by start-android-core.sh when the Android runtime starts.
# Runs at most once per boot (guarded by /tmp/pb-on-boot-root.done).
export PATH=/base/bin:/base/usr/bin:/base/sbin:/base/usr/sbin:/proc/boot:/accounts/devuser/bin
export LD_LIBRARY_PATH=/base/usr/lib:/base/lib/dll:/base/lib:/base/lib/dll/font:/base/usr/photon/lib:/radio/usr/lib:/radio/lib/dll:/radio/lib:/proc/boot:/base/opt/lib
export GRAPHICS_ROOT=/usr/lib/graphics/omap4430
export PPSDIR=/var/pps

FLAG=/tmp/pb-on-boot-root.done
[ -e "$FLAG" ] && exit 0
touch "$FLAG"

mkdir -p /accounts/devuser/tls-new
exec >> /accounts/devuser/tls-new/on-boot-root.log 2>&1
echo "=== on-boot-root $(date) uid=$(id)"

# Let Android runtime finish starting core daemons first
sleep 3

# 1. Mount /accounts/devuser overlays (no qconn port 9090!)
ln -sPf /accounts/devuser/opt/ /base/opt/
ln -sPf /accounts/devuser/.ssh /root/.ssh
ln -sPf /accounts/devuser/.profile /root/.profile
cp /accounts/devuser/sshd_config /var/etc/ssh/sshd_config

# 2. Start hardened key-only sshd (kill restricted sshd by exact PID only, never slay)
RESTRICTED_PID=$(pidin arg | grep '/usr/sbin/sshd' | grep 'DenyUsers=root' | awk '{print $1}')
for p in $RESTRICTED_PID; do
    echo "Stopping restricted sshd PID $p"
    kill "$p" 2>/dev/null
done
sleep 1
if ! pidin arg | grep '/usr/sbin/sshd' | grep -v 'DenyUsers=root' | grep -v grep >/dev/null; then
    echo "Starting hardened sshd"
    on -d /usr/sbin/sshd -D
fi

# 3. Start hardened 10s watchdog if not already running
if ! pidin arg | grep '/accounts/devuser/sshd-watchdog.sh' | grep -v grep >/dev/null; then
    echo "Starting sshd-watchdog.sh"
    on -d /bin/sh /accounts/devuser/sshd-watchdog.sh
fi

# 4. Apply Psyden /base overlays (patched deckard installer + launcher-secure)
/bin/sh /accounts/devuser/symlink.sh

# 5. Apply OpenSSL 1.0.2u + CA overlay for the Browser (idempotent, restarts airfork)
cd / && on -d /bin/sh /accounts/devuser/tls-new/tls-switch.sh

echo "=== on-boot-root done $(date)"
