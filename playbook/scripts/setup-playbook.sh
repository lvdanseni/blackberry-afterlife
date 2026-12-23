#!/usr/bin/env bash
# One-command post-flash setup for a freshly flashed PlayBook 2.1.0.1917 ROOT V1.4:
#   1. Runs tethered root + installs your SSH public key (via temporary qconn)
#   2. Hardens /accounts/devuser (closes port 9090, key-only SSH, no /q mount,
#      10s runlevel-aware sshd-watchdog, unused daemon trim, devuser .ssh recovery door)
#   3. Fixes stock sys.android permissions (keeping start-android-core.sh 0777)
#   4. Resets third-party waitberry PPS URLs to official defaults
#   5. Uninstalls the 20 dead BlackBerry cloud apps (keeps sys.bbbridge)
#   6. Installs OpenSSL 1.0.2u + Mozilla 2026 CAs for the stock Browser and syncs clock
#
# Usage:
#   PB_PASSWORD=yourpw playbook/scripts/setup-playbook.sh [options] [ssh-host] [pubkey-path | extra.apk ...]
#
# Options:
#   --wait [SECONDS]    Wait up to SECONDS (default 300) for Dev Mode HTTPS on PB_IP:443
#   --pubkey PATH       SSH public key to install (default: ~/.ssh/playbook.pub)
#   --reset-known-host  Clear stale post-flash host key entry before connecting over SSH
#   --with-al-browser   Also deploy AL Browser (common/al-browser/deploy.sh)
#   --with-android43    Also deploy Android 4.3 runtime + any APKs (explicit args, or auto-scanned from common/apks/ + playbook/apks/)
#   --clean-android43   Pass --clean to android-runtime/deploy.sh (implies --with-android43)
#   --skip-apks         Do not auto-install APKs from common/apks/ or playbook/apks/
#   --apply-layout      Apply Home Screen layout + bookmarks (playbook/scripts/restore-layout.sh)
#   --skip-health       Skip final check-health.sh
#   -h, --help          Show this help
# Defaults: ssh-host=playbook, pubkey-path=~/.ssh/playbook.pub, PB_IP=169.254.0.1
set -euo pipefail

HOST="playbook"
HOST_SET=0
PUBKEY="$HOME/.ssh/playbook.pub"
PB_IP="${PB_IP:-169.254.0.1}"
WAIT_SECS=0
RESET_KNOWN_HOST=0
WITH_AL_BROWSER=0
WITH_ANDROID43=0
CLEAN_ANDROID43=0
SKIP_APKS=0
APPLY_LAYOUT=0
SKIP_HEALTH=0
EXTRA_APKS=()

usage() {
    sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --wait)
            if [ $# -ge 2 ] && [[ "$2" =~ ^[0-9]+$ ]]; then
                WAIT_SECS="$2"
                shift 2
            else
                WAIT_SECS=300
                shift
            fi
            ;;
        --pubkey)
            PUBKEY="$2"
            shift 2
            ;;
        --reset-known-host)
            RESET_KNOWN_HOST=1
            shift
            ;;
        --with-al-browser)
            WITH_AL_BROWSER=1
            shift
            ;;
        --with-android43)
            WITH_ANDROID43=1
            shift
            ;;
        --clean-android43)
            WITH_ANDROID43=1
            CLEAN_ANDROID43=1
            shift
            ;;
        --skip-apks)
            SKIP_APKS=1
            shift
            ;;
        --apply-layout)
            APPLY_LAYOUT=1
            shift
            ;;
        --skip-health)
            SKIP_HEALTH=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        -*)
            echo "ERROR: Unknown option: $1" >&2
            usage >&2
            exit 1
            ;;
        *.apk)
            EXTRA_APKS+=("$1")
            WITH_ANDROID43=1
            shift
            ;;
        *.pub)
            PUBKEY="$1"
            shift
            ;;
        *)
            if [ "$HOST_SET" -eq 0 ]; then
                HOST="$1"
                HOST_SET=1
                shift
            else
                PUBKEY="$1"
                shift
            fi
            ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PB_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$PB_ROOT/.." && pwd)"

if [ "$WITH_ANDROID43" -eq 1 ] && [ "$SKIP_APKS" -eq 0 ] && [ "${#EXTRA_APKS[@]}" -eq 0 ]; then
    SEEN_APKS=" "
    for dir in "$REPO_ROOT/common/apks" "$PB_ROOT/apks"; do
        [ -d "$dir" ] || continue
        for f in "$dir"/*.apk; do
            [ -f "$f" ] || continue
            bn="$(basename "$f")"
            case "$SEEN_APKS" in
                *" $bn "*) continue ;;
            esac
            SEEN_APKS="${SEEN_APKS}${bn} "
            EXTRA_APKS+=("$f")
        done
    done
fi

if [ -z "${PB_PASSWORD:-}" ]; then
    read -r -s -p "PlayBook Development Mode password: " PB_PASSWORD
    echo ""
fi
export PB_PASSWORD PB_IP

if [ ! -f "$PUBKEY" ]; then
    echo "ERROR: SSH public key not found: $PUBKEY" >&2
    exit 1
fi

SSH_OPTS=(-o BatchMode=yes -o StrictHostKeyChecking=accept-new -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2)
CTRL_DIR=""
CTRL_SOCK=""
TMPZ=""
cleanup_all() {
    [ -n "$CTRL_SOCK" ] && [ -S "$CTRL_SOCK" ] && ssh -S "$CTRL_SOCK" -O exit "$HOST" >/dev/null 2>&1 || true
    [ -n "$CTRL_DIR" ] && rm -rf "$CTRL_DIR"
    [ -n "$TMPZ" ] && rm -rf "$TMPZ"
}
trap cleanup_all EXIT

if [ "$WAIT_SECS" -gt 0 ]; then
    echo "=== 0. Waiting up to ${WAIT_SECS}s for PlayBook Dev Mode on ${PB_IP}:443 ==="
    waited=0
    while [ "$waited" -lt "$WAIT_SECS" ]; do
        if timeout 5 python3 -c "import socket,sys; s=socket.create_connection((sys.argv[1],443),3); s.close()" "$PB_IP" 2>/dev/null; then
            echo "Dev Mode HTTPS ready after ${waited}s."
            break
        fi
        sleep 5
        waited=$((waited + 5))
    done
    if [ "$waited" -ge "$WAIT_SECS" ]; then
        echo "ERROR: Timed out after ${WAIT_SECS}s waiting for ${PB_IP}:443." >&2
        exit 1
    fi
fi

echo "=== 1. Running initial tethered root ==="
timeout 45 python3 "$PB_ROOT/third-party/psyden/PlayBook-root-setup-V3.py" --ip "$PB_IP" --password "$PB_PASSWORD"
sleep 3

if [ "$RESET_KNOWN_HOST" -eq 1 ]; then
    KH=$(ssh -G "$HOST" 2>/dev/null | awk '$1 == "userknownhostsfile" {print $2; exit}')
    KH="${KH/#\~/$HOME}"
    if [ -n "$KH" ] && [ -f "$KH" ]; then
        echo "Clearing stale host key for $HOST / $PB_IP in $KH..."
        ssh-keygen -R "$HOST" -f "$KH" >/dev/null 2>&1 || true
        ssh-keygen -R "$PB_IP" -f "$KH" >/dev/null 2>&1 || true
    fi
fi

echo "=== 2. Installing your SSH key ($PUBKEY) ==="
SSH_ERR=$(timeout 10 ssh "${SSH_OPTS[@]}" "$HOST" 'true' 2>&1) || true
if echo "$SSH_ERR" | grep -q "REMOTE HOST IDENTIFICATION HAS CHANGED"; then
    KH=$(ssh -G "$HOST" 2>/dev/null | awk '$1 == "userknownhostsfile" {print $2; exit}')
    echo "ERROR: PlayBook SSH host key changed (normal after a fresh flash)." >&2
    echo "Re-run with --reset-known-host, or clear it manually:" >&2
    echo "  ssh-keygen -R $PB_IP${KH:+ -f $KH}" >&2
    exit 1
fi
if ! timeout 10 ssh "${SSH_OPTS[@]}" "$HOST" 'true' 2>/dev/null; then
    timeout 20 python3 "$PB_ROOT/third-party/psyden/QCL.py" --host "$PB_IP" put "$PUBKEY" /accounts/devuser/.ssh/authorized_keys2 || true
    sleep 1
fi
timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'echo "Root SSH connected: $(pidin info | sed -n 2p)"'

echo "=== 3. Hardening /accounts/devuser, fixing sys.android perms, resetting PPS URLs ==="
timeout 20 scp -O "${SSH_OPTS[@]}" "$SCRIPT_DIR/android-perms-fix.sh" "$HOST:/tmp/android-perms-fix.sh"

timeout 60 ssh "${SSH_OPTS[@]}" "$HOST" '
set -e
# Close unauthenticated qconn and remove /q loopback mount
for p in $(pidin arg | awk "/qconn/ && !/qconnDoor/ && !/awk/ {print \$1}"); do kill -9 "$p" 2>/dev/null || true; done
umount -f /q 2>/dev/null || true
chmod 1777 /tmp 2>/dev/null || true

# Key-only sshd_config
cat <<'\''EOF'\'' > /accounts/devuser/sshd_config
PermitRootLogin without-password
PermitEmptyPasswords no
PasswordAuthentication no
ChallengeResponseAuthentication no
StrictModes no
Subsystem sftp /usr/libexec/sftp-server
EOF
cp /accounts/devuser/sshd_config /var/etc/ssh/sshd_config

# 10s sshd watchdog with clean shutdown guard (runlevel 0/1)
cat <<'\''EOF'\'' > /accounts/devuser/sshd-watchdog.sh
#!/bin/sh
while true; do
    if [ -r /dev/shmem/runlevel ]; then
        rl=$(cat /dev/shmem/runlevel 2>/dev/null)
        case "$rl" in 0|1) exit 0 ;; esac
    fi
    pid_output=$(pidin arg 2>/dev/null)
    if ! echo "$pid_output" | grep -q "/usr/sbin/sshd" || echo "$pid_output" | grep -q "DenyUsers=root"; then
        slay -f sshd >/dev/null 2>&1
        /usr/sbin/sshd -D &
    fi
    sleep 10
done
EOF

# Fixed restart-launcher.sh (umask 002, kill -9, PPSDIR=/pps)
cat <<'\''EOF'\'' > /accounts/devuser/restart-launcher.sh
#!/bin/sh
umask 002
export LD_LIBRARY_PATH="/base/usr/lib:/base/lib/dll:/base/lib:/base/lib/dll/font:/base/usr/photon/lib:/radio/usr/lib:/radio/lib/dll:/radio/lib:/proc/boot:/base/opt/lib"
export PATH="/base/bin:/base/usr/bin:/base/sbin:/base/usr/sbin:/base/usr/photon/bin:/base/scripts:/radio/bin:/radio/usr/bin:/radio/sbin:/radio/usr/sbin:/radio/scripts:/proc/boot:/base/opt/bin:/accounts/devuser/bin"
export GRAPHICS_ROOT=/usr/lib/graphics/omap4430
export PPSDIR=/pps
kill_by_arg() {
    for p in $(pidin arg | awk "/$1/ && !/awk/ {print \$1}"); do
        [ -n "$p" ] && kill -9 "$p" 2>/dev/null
    done
}
# Close android43_host before restarting sys.navigator so it cannot orphan above Home
for p in $(pidin -F "%a %n" | awk "/android43_host/ && !/awk/ {print \$1}"); do
    [ -n "$p" ] && kill -9 "$p" 2>/dev/null
done
rm -f /tmp/android43_group
kill_by_arg "sys.navigator"
kill_by_arg "launcher-secure"
kill_by_arg "SystemTray-app.xml"
sleep 2
cd /
on -d /base/sbin/launcher-secure -U 89:0 -m 970 -t 4 -p / -v -b sys.navigator > /dev/null 2>&1
EOF

# Hardened RLogging.cgi (no qconn, no /q, daemon trim, android43_ctl)
cat <<'\''EOF'\'' > /accounts/devuser/opt/www/cgi/RLogging.cgi
#!/bin/sh
slay -f sshd-watchdog.sh >/dev/null 2>&1
echo "red::on" >> /pps/services/led/status
echo "blue::on" >> /pps/services/led/status
pid_output=$(pidin arg 2>/dev/null)
if echo "$pid_output" | grep -q "AllowUsers=devuser -o DenyUsers=root" || ! echo "$pid_output" | grep -q "/usr/sbin/sshd"; then
    touch /tmp/######ROOTED######
    ln -sPf /accounts/devuser/.ssh /root/.ssh
    ln -sPf /accounts/devuser/.profile /root/.profile
    cp /accounts/devuser/sshd_config /var/etc/ssh/sshd_config
    slay -f sshd
    /usr/sbin/sshd -D &
    /accounts/devuser/symlink.sh > /dev/null 2>&1 < /dev/null &
    sleep 2
    cd / && on -d /bin/sh -c "/bin/sh /accounts/devuser/tls-new/tls-switch.sh && /bin/sh /accounts/devuser/restart-launcher.sh"
    sleep 1.5
else
    cp -R /accounts/devuser/.ssh /root/
    sleep 0.5
fi
for svc in ema printd ebm pim bbidd bbio-cm bbio-drp bbio-httpproxy bbio-ippp paymentsystem appupdatenotifier; do
    /base/scripts/startup.sh "$svc" stop >/dev/null 2>&1 || true
done
echo "red::off" >> /pps/services/led/status
echo "blue::off" >> /pps/services/led/status
/accounts/devuser/sshd-watchdog.sh &
if [ -x /var/bb10rt/android43_ctl ] && ! pidin -F "%n" | grep -q "android43_ctl"; then
    cd / && on -d /var/bb10rt/android43_ctl </dev/null >/dev/null 2>&1
fi
EOF

# Hardened root.sh
cat <<'\''EOF'\'' > /accounts/devuser/root.sh
#!/bin/sh
slay -f sshd-watchdog.sh >/dev/null 2>&1
pid_output=$(pidin arg 2>/dev/null)
if echo "$pid_output" | grep -q "AllowUsers=devuser -o DenyUsers=root" || ! echo "$pid_output" | grep -q "/usr/sbin/sshd"; then
    ln -sPf /accounts/devuser/.ssh /root/.ssh
    ln -sPf /accounts/devuser/.profile /root/.profile
    cp /accounts/devuser/sshd_config /var/etc/ssh/sshd_config
    slay -f sshd
    /usr/sbin/sshd -D &
fi
for svc in ema printd ebm pim bbidd bbio-cm bbio-drp bbio-httpproxy bbio-ippp paymentsystem appupdatenotifier; do
    /base/scripts/startup.sh "$svc" stop >/dev/null 2>&1 || true
done
/accounts/devuser/sshd-watchdog.sh &
cd / && on -d /bin/sh /accounts/devuser/tls-new/tls-switch.sh
if [ -x /var/bb10rt/android43_ctl ] && ! pidin -F "%n" | grep -q "android43_ctl"; then
    cd / && on -d /var/bb10rt/android43_ctl </dev/null >/dev/null 2>&1
fi
EOF

chmod 755 /accounts/devuser/sshd-watchdog.sh /accounts/devuser/restart-launcher.sh /accounts/devuser/opt/www/cgi/RLogging.cgi /accounts/devuser/root.sh
chmod -R go-w /accounts/devuser
# After a reboot and Dev Mode re-enable, authorized_keys2 was gone while the root-owned
# mirror below survived. SSH still worked, so step 2 skipped the key upload and the
# chmod below stopped this script under set -e.
[ -f /accounts/devuser/.ssh/authorized_keys2 ] || cp /accounts/devuser/.ssh/authorized_keys /accounts/devuser/.ssh/authorized_keys2
chown -R devuser:devuser /accounts/devuser/.ssh
chmod 700 /accounts/devuser/.ssh
chmod 600 /accounts/devuser/.ssh/authorized_keys2
# Also mirror the key into root-owned authorized_keys so Dev Mode / BerryShell
# overwriting authorized_keys2 on port 4455 never locks out your main SSH key.
cp /accounts/devuser/.ssh/authorized_keys2 /accounts/devuser/.ssh/authorized_keys
chown 0:0 /accounts/devuser/.ssh/authorized_keys
chmod 644 /accounts/devuser/.ssh/authorized_keys

# Fix stock sys.android permissions (keeps native/scripts/ and start-android-core.sh 0777!)
/bin/sh /tmp/android-perms-fix.sh
rm -f /tmp/android-perms-fix.sh

# Reset third-party waitberry PPS URLs
echo "sls::https://cs.sl.blackberry.com/cse" >> /pps/system/ota/serverurls
echo "-dcs_url" >> /pps/system/ota/serverurls
echo "-eula_url" >> /pps/system/ota/serverurls
echo "-push" >> /pps/system/ota/serverurls
echo "-push_appid" >> /pps/system/ota/serverurls
echo "ad_serving_url::http://ad.blackberry.com/" >> /pps/services/bbads/configuration

# Stop unused and dead-cloud PlayBook daemons and restart hardened watchdog
for svc in ema printd ebm pim bbidd bbio-cm bbio-drp bbio-httpproxy bbio-ippp paymentsystem appupdatenotifier; do
    /base/scripts/startup.sh "$svc" stop >/dev/null 2>&1 || true
done
for p in $(pidin arg | awk "/sshd-watchdog\.sh/ && !/awk/ {print \$1}"); do kill -9 "$p" 2>/dev/null || true; done
cd / && on -d /bin/sh /accounts/devuser/sshd-watchdog.sh </dev/null >/dev/null 2>&1
'

# Reload sshd cleanly in the background so hardened sshd_config is active right away
timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'cd / && on -d /bin/sh -c "sleep 1; slay -f sshd >/dev/null 2>&1 || true; /usr/sbin/sshd -D </dev/null >/dev/null 2>&1" </dev/null >/dev/null 2>&1' || true
sleep 3

# Open one reusable SSH ControlMaster socket for all subsequent steps & helper scripts
CTRL_DIR="$(mktemp -d)"
CTRL_SOCK="$CTRL_DIR/mux"
if timeout 15 ssh "${SSH_OPTS[@]}" -fNM -S "$CTRL_SOCK" "$HOST" 2>/dev/null; then
    export BB10_SSH_CONTROL_PATH="$CTRL_SOCK"
    SSH_OPTS+=(-o "ControlPath=$CTRL_SOCK")
    echo "SSH ControlMaster active (reusing single USB connection across steps)."
fi

echo "=== 4. Removing 20 dead BlackBerry cloud apps (keeping sys.bbbridge) ==="
python3 - "$PB_ROOT/third-party/psyden/PlayBook-root-setup-V3.py" "$PB_IP" "$PB_PASSWORD" <<'PY'
import http.client, importlib.util, ssl, sys
rs_path, ip, pw = sys.argv[1], sys.argv[2], sys.argv[3]
spec = importlib.util.spec_from_file_location("rs", rs_path)
rs = importlib.util.module_from_spec(spec); spec.loader.exec_module(rs)
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT); ctx.check_hostname = False; ctx.verify_mode = ssl.CERT_NONE
ctx.set_ciphers("ALL:@SECLEVEL=0"); ctx.minimum_version = ssl.TLSVersion.TLSv1
cookie = rs.perform_cgi_action(ip, pw, "Is Running")
if not cookie:
    sys.exit("ERROR: Development Mode auth failed")
def post(fields):
    conn = http.client.HTTPSConnection(ip, 443, context=ctx)
    body = []
    for k, v in fields:
        body += [f"--{rs.BOUNDARY}", f'Content-Disposition: form-data; name="{k}"', "", v]
    body += [f"--{rs.BOUNDARY}--", ""]
    conn.request("POST", rs.CMD_ENDPOINT, body=rs.CRLF.join(body), headers={
        "User-Agent": rs.USER_AGENT, "Content-Type": f"multipart/form-data; boundary={rs.BOUNDARY}", "Cookie": cookie})
    out = conn.getresponse().read().decode("utf-8", "ignore")
    conn.close()
    return out
bloat = {
    "com.newspaperdirect.PRPlaybook", "sys.appworld",
    "sys.bridgeApp01", "sys.bridgeApp02", "sys.bridgeApp03", "sys.bridgeApp04", "sys.bridgeApp05",
    "sys.bridgeBBM", "sys.bridgeBrowser", "sys.bridgeCalendar", "sys.bridgeContacts",
    "sys.bridgeMemoPad", "sys.bridgeMessages", "sys.bridgeSMS", "sys.bridgeTasks",
    "sys.help", "sys.musicstore", "sys.printoutstogo", "sys.uri.accessories_store", "sys.weather",
}
removed = 0
for line in post([("password", pw), ("command", "List")]).splitlines():
    if "::" not in line:
        continue
    full_id, rest = line.split("::", 1)
    pkg_id = rest.split(",", 1)[0]
    pkg_name = full_id[:-28]
    if pkg_name in bloat:
        res = post([("password", pw), ("command", "Uninstall"), ("package_id", pkg_id), ("package_name", pkg_name)])
        ok = "success" in res.lower()
        print(f"  Uninstall {pkg_name}: {'OK' if ok else res.strip()}")
        if ok:
            removed += 1
print(f"Removed {removed} dead apps.")
PY

echo "=== 5. Staging OpenSSL 1.0.2u + Mozilla 2026 CAs for stock Browser ==="
if [ ! -f "$PB_ROOT/openssl/out/libssl.so.2" ] || [ ! -f "$PB_ROOT/openssl/out/libcrypto.so.2" ]; then
    if [ -f "$PB_ROOT/sdk/bbndk-env.sh" ] && [ -x "$PB_ROOT/openssl/build.sh" ]; then
        echo "OpenSSL 1.0.2u libraries not built yet; running playbook/openssl/build.sh..."
        "$PB_ROOT/openssl/build.sh"
    fi
fi
if [ ! -f "$PB_ROOT/openssl/out/libssl.so.2" ] || [ ! -f "$PB_ROOT/openssl/out/libcrypto.so.2" ]; then
    echo "WARNING: playbook/openssl/out/lib{ssl,crypto}.so.2 not available; skipping /var/tls102 (run common/scripts/fetch-prebuilt.sh to download pre-built binaries)."
else
    if [ ! -d "$PB_ROOT/android-runtime/out/cacerts" ]; then
        python3 "$PB_ROOT/android-runtime/sync_cacerts.py"
    fi
    TMPZ="$(mktemp -d)"
    mkdir -p "$TMPZ/tls102/certs"
    cp "$PB_ROOT/openssl/out/libssl.so.2" "$PB_ROOT/openssl/out/libcrypto.so.2" "$TMPZ/tls102/"
    cp "$PB_ROOT/android-runtime/out/cacerts/"*.0 "$TMPZ/tls102/certs/"
    (cd "$TMPZ" && zip -0 -q -r tls102.zip tls102)
    timeout 30 scp -O "${SSH_OPTS[@]}" "$TMPZ/tls102.zip" "$HOST:/var/tmp/tls102.zip"
    timeout 20 scp -O "${SSH_OPTS[@]}" "$SCRIPT_DIR/tls-switch.sh" "$HOST:/tmp/tls-switch.sh"
    timeout 40 ssh "${SSH_OPTS[@]}" "$HOST" '
set -e
mkdir -p /var /accounts/devuser/tls-new
rm -rf /var/tls102
unzip -oq /var/tmp/tls102.zip -d /var
rm -f /var/tmp/tls102.zip
chmod 755 /var/tls102 /var/tls102/certs /var/tls102/libssl.so.2 /var/tls102/libcrypto.so.2
cp /var/certmgr/web/trusted/*.0 /var/tls102/certs/ 2>/dev/null || true
chmod 644 /var/tls102/certs/*.0
mv /tmp/tls-switch.sh /accounts/devuser/tls-new/tls-switch.sh
chmod 755 /accounts/devuser/tls-new/tls-switch.sh
cd / && /bin/sh /accounts/devuser/tls-new/tls-switch.sh
cd / && /bin/sh /accounts/devuser/restart-launcher.sh
'
fi

echo "=== 6. Syncing clock and timezone ==="
"$REPO_ROOT/common/scripts/sync-time.sh" "$HOST"

if [ "$WITH_AL_BROWSER" -eq 1 ]; then
    echo ""
    echo "=== 7. Deploying AL Browser ==="
    "$REPO_ROOT/common/al-browser/deploy.sh" "$HOST"
fi

if [ "$WITH_ANDROID43" -eq 1 ]; then
    echo ""
    echo "=== 8. Deploying Android 4.3 runtime ==="
    A43_ARGS=()
    [ "$CLEAN_ANDROID43" -eq 1 ] && A43_ARGS+=(--clean)
    A43_ARGS+=("$HOST")
    if [ "${#EXTRA_APKS[@]}" -gt 0 ]; then
        A43_ARGS+=("${EXTRA_APKS[@]}")
    fi
    "$PB_ROOT/android-runtime/deploy.sh" "${A43_ARGS[@]}"
fi

if [ "$APPLY_LAYOUT" -eq 1 ]; then
    echo ""
    echo "=== 9. Applying Home Screen layout & bookmarks ==="
    "$SCRIPT_DIR/restore-layout.sh" "$HOST"
fi

if [ "$SKIP_HEALTH" -eq 0 ]; then
    echo ""
    echo "=== 10. Running health check ==="
    "$SCRIPT_DIR/check-health.sh" "$HOST"
fi

echo ""
echo "=== PlayBook setup complete ==="
if [ "$WITH_AL_BROWSER" -eq 0 ] || [ "$WITH_ANDROID43" -eq 0 ] || [ "$APPLY_LAYOUT" -eq 0 ]; then
    echo "Optional next steps:"
    [ "$WITH_AL_BROWSER" -eq 0 ] && echo "  common/al-browser/deploy.sh $HOST"
    [ "$WITH_ANDROID43" -eq 0 ] && echo "  PB_PASSWORD=<pw> playbook/android-runtime/deploy.sh $HOST [extra.apk ...]"
    [ "$APPLY_LAYOUT" -eq 0 ] && echo "  playbook/scripts/restore-layout.sh $HOST && playbook/scripts/check-health.sh $HOST"
fi
