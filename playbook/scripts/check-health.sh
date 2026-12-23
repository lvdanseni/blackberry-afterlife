#!/usr/bin/env bash
# Read-only health check for a rooted BlackBerry PlayBook over USB SSH.
# Usage: playbook/scripts/check-health.sh [ssh-host]   (default: playbook)
set -euo pipefail

HOST="${1:-playbook}"
SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2)
[ -n "${BB10_SSH_CONTROL_PATH:-}" ] && SSH_OPTS+=(-o "ControlPath=${BB10_SSH_CONTROL_PATH}")

timeout 30 ssh "${SSH_OPTS[@]}" "$HOST" '
WARNS=0
ok()   { echo "  [OK]   $1"; }
skip() { echo "  [SKIP] $1"; }
warn() { echo "  [WARN] $1"; WARNS=$((WARNS + 1)); }

echo "=== SYSTEM ==="
pidin info | sed -n "1,4p"
TZ_NOW=$(getconf TIMEZONE 2>/dev/null || echo unset)
YEAR_NOW=$(date +%Y 2>/dev/null || echo 0)
echo "Clock: $(date) | TZ: $TZ_NOW | Runlevel: $(cat /dev/shmem/runlevel 2>/dev/null || echo unknown)"
if [ "$YEAR_NOW" -ge 2025 ] 2>/dev/null && [ "$TZ_NOW" != "unset" ] && [ -n "$TZ_NOW" ]; then
    ok "clock and timezone set ($TZ_NOW)"
else
    warn "clock or timezone looks unset (year=$YEAR_NOW, TZ=$TZ_NOW; run common/scripts/sync-time.sh)"
fi

echo "=== LOCKOUT SAFETY & RECOVERY DOOR ==="
SAC=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/scripts/start-android-core.sh
SAC_LS=$(ls -la "$SAC" 2>/dev/null || true)
case "$SAC_LS" in
    -rwxrwxrwx*" 1016 "*) ok "start-android-core.sh is stock 1016 bytes and 0777" ;;
    *) warn "start-android-core.sh unexpected state: $SAC_LS" ;;
esac
if ls /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/scripts/start-android-core.sh.* >/dev/null 2>&1; then
    warn "extra backup file in sys.android native/scripts/ (breaks cold-boot MANIFEST.MF!)"
else
    ok "no extra files in sys.android native/scripts/"
fi
SSH_DIR=$(ls -ld /accounts/devuser/.ssh 2>/dev/null || true)
case "$SSH_DIR" in
    drwx------*" devuser "*) ok "/accounts/devuser/.ssh owned by devuser (recovery door ready)" ;;
    *) warn "/accounts/devuser/.ssh ownership/mode: $SSH_DIR" ;;
esac

echo "=== HARDENING, SHUTDOWN & DAEMON TRIM ==="
if pidin arg | awk "/qconn/ && !/qconnDoor/ && !/awk/" | grep -q .; then
    warn "qconn is running (unauthenticated port 9090)"
else
    ok "qconn not running"
fi
if mount | grep -q " on /q "; then
    warn "/q loopback mount active (can hang PlayBook power-off)"
else
    ok "/q not mounted"
fi
if grep -qi "waitberry" /pps/system/ota/serverurls /pps/services/bbads/configuration 2>/dev/null; then
    warn "third-party waitberry URL still present in PPS"
else
    ok "zero waitberry URLs in PPS"
fi
if grep -q "^PasswordAuthentication no" /accounts/devuser/sshd_config 2>/dev/null && grep -q "^PermitEmptyPasswords no" /accounts/devuser/sshd_config 2>/dev/null; then
    ok "sshd_config hardened (key-only, no empty passwords)"
else
    warn "sshd_config missing PasswordAuthentication no or PermitEmptyPasswords no"
fi
if pidin arg | awk "/\\/usr\\/sbin\\/sshd/ && /DenyUsers=root/" | grep -q .; then
    warn "sshd running with stock DenyUsers=root args"
else
    ok "sshd running in hardened root mode"
fi
if pidin arg | grep -q "[s]shd-watchdog.sh"; then
    ok "sshd-watchdog.sh running"
else
    warn "sshd-watchdog.sh not running"
fi
UNWANTED=$(pidin arg | grep -E "pimmain|ema\.pyc|EBMService|printd|bbidd|bbio-|PaymentSystem|paymentsystem|appupdatenotifier|AppUpdateNotifier" | grep -v grep || true)
if [ -n "$UNWANTED" ]; then
    warn "unused or dead-cloud PlayBook daemons running"
else
    ok "unused and dead-cloud PlayBook daemons stopped"
fi

echo "=== SANDBOX /tmp, TLS 1.2 & AL BROWSER ==="
TMP_LS=$(ls -ld /tmp/ 2>/dev/null || true)
case "$TMP_LS" in
    drwxrwxrwt*|drwxrwxrwx*) ok "/tmp/ is world-writable" ;;
    *) warn "/tmp/ is not world-writable (blocks android43_host at 92%): $TMP_LS" ;;
esac
if ls -la /base/usr/lib/libssl.so.2 2>/dev/null | grep -q "/var/tls102/libssl.so.2"; then
    TLS_CERTS=$(ls /var/tls102/certs/*.0 2>/dev/null | awk "END{print NR+0}")
    ok "stock Browser OpenSSL 1.0.2u active ($TLS_CERTS CAs)"
else
    warn "stock Browser OpenSSL 1.0.2u overlay NOT active"
fi
if [ -d /var/albrowser ] || ls -d /apps/com.afterlife.browser.* >/dev/null 2>&1; then
    AL_BIN=$(ls -la /apps/com.afterlife.browser.*/native/al-launcher 2>/dev/null || true)
    case "$AL_BIN" in
        -rwx*) ok "AL Browser launcher has +x and /var/albrowser present" ;;
        "") warn "AL Browser /var/albrowser present but BAR not installed" ;;
        *) warn "AL Browser launcher missing +x (causes error 13): $AL_BIN" ;;
    esac
    DOCK1=$(sed -n "1p" /var/etc/default_dock 2>/dev/null || true)
    if [ "$DOCK1" = "com.afterlife.browser.testEAlBrowserWpe2368ArmV7a" ]; then
        ok "AL Browser in dock slot #1"
    else
        warn "dock slot #1 is: ${DOCK1:-unset}"
    fi
else
    skip "AL Browser not installed (optional)"
fi

echo "=== ANDROID 4.3 RUNTIME ==="
if [ -d /var/bb10rt ] || ls -d /apps/com.local.android43.* >/dev/null 2>&1; then
    if pidin arg | grep -q "[a]ndroid43_ctl"; then
        ok "android43_ctl running"
    else
        warn "android43_ctl not running"
    fi
    HOST_BIN=$(ls -la /apps/com.local.android43.*/native/android43_host 2>/dev/null || true)
    case "$HOST_BIN" in
        -rwx*) ok "android43_host has +x" ;;
        "") warn "android43-host BAR not installed" ;;
        *) warn "android43_host missing +x (causes error 13): $HOST_BIN" ;;
    esac
    if [ -d /var/bb10rt/phase2/images/bucket_8 ]; then
        ok "/var/bb10rt/phase2/images present (EditText cursors intact)"
    else
        warn "/var/bb10rt/phase2/images missing (Calculator/EditText will crash)"
    fi
    BCFG=$(ls -la /var/bb10rt/native/system/build.cfg 2>/dev/null || true)
    case "$BCFG" in
        -rw-r--r--*) ok "build.cfg is 0644" ;;
        *) warn "build.cfg permissions not 0644 (causes sdk=0): $BCFG" ;;
    esac
    if grep -q "ro.qnx.vm.heapgrowthlimit 48m" /var/bb10rt/phase2/init.cfg 2>/dev/null; then
        ok "phase2/init.cfg tuned to 48m/96m heaps"
    else
        warn "phase2/init.cfg missing 48m/96m PlayBook heap tuning"
    fi
    A43_CAS=$(ls /var/bb10rt/data/misc/keychain/cacerts-added/*.0 2>/dev/null | awk "END{print NR+0}")
    if [ "$A43_CAS" -ge 100 ]; then
        ok "Android 4.3 Mozilla CAs staged ($A43_CAS files)"
    else
        warn "Android 4.3 cacerts-added low or missing ($A43_CAS files)"
    fi
    QNX_DB=/var/bb10rt/data/data/com.android.systemui/databases/qnx_settings.db
    if [ -f "$QNX_DB" ]; then
        HIDE_PB=$(/base/usr/bin/python2.7 -c "import sqlite3; c=sqlite3.connect(\"$QNX_DB\"); r=c.execute(\"SELECT hide_backbar FROM app_settings WHERE application=?\", (\"com.local.pblauncher\",)).fetchone(); print(r[0] if r else \"\")" 2>/dev/null || true)
        if [ "$HIDE_PB" = "1" ]; then
            ok "qnx_settings.db app_settings hide_backbar=1 for PBLauncher"
        else
            warn "qnx_settings.db missing app_settings hide_backbar=1 for com.local.pblauncher (got: ${HIDE_PB:-empty})"
        fi
    else
        warn "qnx_settings.db missing"
    fi
    if [ -x /var/bb10rt/uid-owner-repair ] && [ -f /var/bb10rt/data/system/packages.xml ]; then
        UID_OUT=$(LD_LIBRARY_PATH=/var/bb10rt/shims:/var/bb10rt/native/system/lib:/usr/lib/graphics/omap4430:/proc/boot:/lib:/usr/lib:/lib/dll \
            LD_PRELOAD=/var/bb10rt/shims/libbb10_compat.so.1 \
            /var/bb10rt/uid-owner-repair --check 2>&1 || true)
        UID_SUM=$(echo "$UID_OUT" | grep "^Packages " | awk "END{print}")
        case "$UID_SUM" in
            *"eligible 0; changed 0; errors 0"*) ok "Android package UIDs consistent ($UID_SUM)" ;;
            *) warn "Android package UID mismatch or repair check failed (${UID_SUM:-$UID_OUT})" ;;
        esac
    else
        skip "uid-owner-repair check skipped (helper or packages.xml not present)"
    fi
    if [ -f /var/bb10rt/logs/p2-logcat.txt ]; then
        UID_WARN=$(grep -iE "System UIDs|uidErrors|Mismatched uid" /var/bb10rt/logs/p2-logcat.txt 2>/dev/null | awk "NR<=3" || true)
        if [ -n "$UID_WARN" ]; then
            warn "PackageManager UID warnings in p2-logcat.txt: $UID_WARN"
        else
            ok "zero PackageManager UID warnings in last Android logcat"
        fi
    fi
    echo "Running Android 4.3 processes:"
    if [ -f /tmp/android43_ready ] || pidin arg | grep -q "[a]ndroid43_host"; then
        pidin -F "%a %A" | grep -E "zygote|system_server|systemapps|pblauncher" | grep -v grep || echo "  (starting...)"
    else
        echo "  (idle / stopped)"
    fi
else
    skip "Android 4.3 runtime not installed (optional)"
fi

echo "=== SUMMARY ==="
if [ "$WARNS" -eq 0 ]; then
    echo "ALL CHECKS PASSED (0 warnings)"
else
    echo "FINISHED WITH $WARNS WARNING(S)"
    exit 1
fi
'
