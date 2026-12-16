#!/bin/sh
# Read-only health check for a rooted BlackBerry 10 phone (Leap, Z30, Z10, Q10, Q5, Classic, Passport)
# over USB SSH. Exits non-zero if any check reports a warning.
# Usage: leap/scripts/check-health.sh [ssh-host]   (default: bb10)
set -eu

HOST="${1:-bb10}"
SSH_OPTS="-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2"
[ -n "${BB10_SSH_CONTROL_PATH:-}" ] && SSH_OPTS="$SSH_OPTS -o ControlPath=${BB10_SSH_CONTROL_PATH}"

timeout 30 ssh $SSH_OPTS "$HOST" '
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
/base/bin/boot_region -p 2>/dev/null | grep -E "requested_region|actual_region|boot_count" || true

echo "=== ROOT PERSISTENCE & ANDROID MANIFEST SAFETY ==="
if [ -f /apps/sys.smartcard.gYABgNk7IIG4IwwaZJBWMOiRy6E/public/lib/libscs.so.1 ]; then
    ok "AutoRoot v4.5 mount-based engine (libscs.so.1) present"
    if [ -f /apps/sys.appworld.gYABgNSvaLtte_snIx7wjRsOcyM/native/lib/libslog2.so.1 ]; then
        ok "AutoRoot v4.5 sys.appworld loader (libslog2.so.1) present"
    else
        warn "sys.appworld libslog2.so.1 missing (required for v4.5 root boot)"
    fi
    if [ -f /var/android/recovery/META-INF/MANIFEST.MF ] && [ -f /var/android/rt/META-INF/MANIFEST.MF ]; then
        ok "v4.5 recovery + rt mount packages staged"
    else
        warn "v4.5 /var/android/{recovery,rt} packages missing"
    fi
    if [ -f /tmp/root.done ]; then
        ok "v4.5 boot root completed (/tmp/root.done present)"
    else
        warn "/tmp/root.done missing"
    fi
    if [ -x /var/addons/afterlife/init/start.sh ]; then
        ok "Afterlife v4.5 boot addon (/var/addons/afterlife/init/start.sh) present"
    else
        warn "Afterlife v4.5 boot addon missing (run leap/scripts/deploy-hardening.sh)"
    fi
else
    if mount | grep -q "getroot"; then
        ok "sys.data.getroot mounted (AutoRoot v3)"
    else
        warn "getroot NOT mounted"
    fi
    if [ -f /var/android/getroot/META-INF/MANIFEST.MF ]; then
        ok "/var/android/getroot staged"
    else
        warn "/var/android/getroot/META-INF/MANIFEST.MF missing"
    fi
    if ls /var/pps/system@*/installer@*/upd@*/current@*/getroot.*@88.88.777 >/dev/null 2>&1; then
        ok "next-boot getroot job staged"
    else
        warn "next-boot getroot job NOT staged"
    fi
fi

APP=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns
SAC="$APP/native/scripts/start-android-core.sh"
if [ -f "$SAC" ] && ! grep -q "ota_info_pps.sh" "$SAC" 2>/dev/null; then
    ok "start-android-core.sh clean (no leftover boot-hook injection)"
else
    warn "start-android-core.sh missing or still contains ota_info_pps.sh hook"
fi

BAD_CFG=""
for cf in "$APP/native/default.cfg" "$APP/native/autolaunch.cfg" "$APP/native/system/build.cfg"; do
    mode=$(ls -la "$cf" 2>/dev/null | awk "{print \$1}")
    case "$mode" in
        -rw-r--r--*) ;;
        *) BAD_CFG="$BAD_CFG $(basename "$cf"):${mode:-missing}" ;;
    esac
done
if [ -z "$BAD_CFG" ]; then
    ok "Android *.cfg permissions are 0644 (not world-writable)"
else
    warn "Android *.cfg bad permissions:$BAD_CFG"
fi

echo "=== HARDENING, USB SSH & DEAD DAEMONS ==="
LISTEN22=$(netstat -an 2>/dev/null | grep "\.22 " || true)
if echo "$LISTEN22" | grep -q "169\.254\.0\.1\.22 "; then
    if echo "$LISTEN22" | grep -qE "(\*|0\.0\.0\.0)\.22 "; then
        warn "sshd also listening on wildcard *:22 (Wi-Fi exposed!)"
    else
        ok "sshd bound to USB-only 169.254.0.1:22"
    fi
else
    warn "sshd NOT listening on 169.254.0.1:22"
fi
if pidin -F "%a %A" | grep -q "ifwatchd.*sshd-usb"; then
    ok "ifwatchd watching USB sshd interfaces"
else
    warn "ifwatchd sshd-usb watcher not running"
fi
if grep -q "^ListenAddress 169\.254\.0\.1" /var/etc/ssh/sshd_config 2>/dev/null && grep -q "^PasswordAuthentication no" /var/etc/ssh/sshd_config 2>/dev/null; then
    ok "sshd_config hardened (USB-only, key-only)"
else
    warn "sshd_config missing ListenAddress 169.254.0.1 or PasswordAuthentication no"
fi
RD_MODE=$(ls -ld /var/rootdata 2>/dev/null | awk "{print \$1}")
case "$RD_MODE" in
    drwxr-xr-x*) ok "/var/rootdata permissions tightened ($RD_MODE)" ;;
    *) warn "/var/rootdata permissions unexpected: $RD_MODE" ;;
esac

DEAD=$(pidin -F "%a %A" | grep -E "bbidd|racd|analyticd|bbauthengine|emalauncher|ebmservice|qct_mplogsvc|bbsanity|quip|devb-loopback|slog2info -w|sloginfo -w" | grep -v grep || true)
if [ -z "$DEAD" ]; then
    ok "zero dead BlackBerry daemons or migration loggers running"
else
    warn "dead daemons / migration logging still running"
fi
if [ -f /var/migration_log.q6fs ]; then
    warn "/var/migration_log.q6fs exists"
else
    ok "no /var/migration_log.q6fs"
fi

if [ -e /var/rootdata/block.amazon ]; then
    AMZ_BAD=""
    for amz in com.amazon.venezia com.amazon.mShop.android; do
        p="/var/android/$amz"
        amz_ls=$(ls -la "$p" 2>/dev/null || true)
        case "$amz_ls" in
            -r--r--r--*" 0 "*) ;;
            *) AMZ_BAD="$AMZ_BAD $amz" ;;
        esac
    done
    if [ -z "$AMZ_BAD" ]; then
        ok "Amazon auto-reinstall blocker intact (0-byte 0444 guards)"
    else
        warn "Amazon blocker missing or altered:$AMZ_BAD"
    fi
else
    skip "debloat Amazon blocker not configured (optional)"
fi

echo "=== ANDROID RUNTIME, TLS 1.2 & CA CERTS ==="
if grep -q "state::running" /pps/services/android/status 2>/dev/null; then
    ok "Android 4.3 runtime running"
else
    warn "Android 4.3 runtime not in state::running"
fi

USER_CA=/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/misc/keychain/cacerts-added
USER_CA_CNT=$(ls "$USER_CA"/*.0 2>/dev/null | awk "END{print NR+0}")
if [ "$USER_CA_CNT" -ge 100 ] && [ -f "$USER_CA/4042bcee.0" ]; then
    ok "Android cacerts-added synced ($USER_CA_CNT files, ISRG Root X1 present)"
else
    warn "Android cacerts-added low or missing ISRG Root X1 ($USER_CA_CNT files)"
fi
if [ -L "$APP/native/system/etc/security/cacerts" ]; then
    SYS_CA_CNT=$(ls "$APP/native/system/etc/security/cacerts"/*.0 2>/dev/null | awk "END{print NR+0}")
    ok "Android system cacerts RAM overlay active ($SYS_CA_CNT files, on-disk stock)"
else
    warn "Android system cacerts RAM overlay NOT active"
fi

if [ -d /var/rootdata/native-cacerts ]; then
    NAT_TGT=$(ls -ld /etc/openssl/certs 2>/dev/null | awk "{print \$NF}")
    NAT_CNT=$(ls /etc/openssl/certs/*.0 2>/dev/null | awk "END{print NR+0}")
    if [ "$NAT_TGT" = "/var/rootdata/native-cacerts" ] && [ "$NAT_CNT" -ge 100 ]; then
        ok "native BB10 OpenSSL CA RAM overlay active ($NAT_CNT .0 certs)"
    else
        warn "native BB10 CA overlay staged but not active (target=$NAT_TGT, count=$NAT_CNT)"
    fi
else
    skip "native BB10 OpenSSL CA overlay not staged (run leap/scripts/sync-cacerts.sh)"
fi

if [ -L "$APP/native/init.cfg" ]; then
    ok "init.cfg RAM overlay active (on-disk stock preserved)"
else
    warn "init.cfg RAM overlay NOT active"
fi
zpid=$(pidin -F "%a %A" | awk "/zygote/ && !/awk/ {print \$1; exit}")
if [ -n "$zpid" ] && pidin -p "$zpid" mem 2>/dev/null | grep -q "libtls12_unlock.so"; then
    ok "TLS 1.2 shim (libtls12_unlock.so) loaded in zygote ($zpid)"
else
    warn "TLS 1.2 shim (libtls12_unlock.so) NOT loaded in zygote"
fi

echo "=== OPTIONAL: AL BROWSER, TERM51 & F-DROID ==="
if [ -d /var/albrowser ] || ls -d /apps/com.afterlife.browser.* >/dev/null 2>&1; then
    AL_BIN=$(ls -la /apps/com.afterlife.browser.*/native/al-launcher 2>/dev/null || true)
    case "$AL_BIN" in
        -rwx*)
            if [ -x /var/albrowser/bin/al-browser ]; then
                ok "AL Browser launcher (+x) and /var/albrowser runtime present"
            else
                warn "AL Browser BAR installed but /var/albrowser/bin/al-browser missing"
            fi
            ;;
        "") warn "AL Browser /var/albrowser present but BAR not installed" ;;
        *) warn "AL Browser launcher missing +x: $AL_BIN" ;;
    esac
else
    skip "AL Browser not installed (optional)"
fi

if ls -d /apps/io.github.xiazy.term51.* >/dev/null 2>&1; then
    T51_BIN=$(ls -la /apps/io.github.xiazy.term51.*/native/term51 2>/dev/null | sed -n "1p" || true)
    case "$T51_BIN" in
        -rwx*) ok "term51 installed with +x" ;;
        *) warn "term51 missing +x: $T51_BIN" ;;
    esac
else
    skip "term51 not installed (optional)"
fi

if ls -d /apps/org.fdroid.fdroid.* >/dev/null 2>&1; then
    FD_DIR=/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/data/org.fdroid.fdroid
    FD_DB="$FD_DIR/databases/fdroid"
    FD_PREFS="$FD_DIR/shared_prefs/org.fdroid.fdroid_preferences.xml"
    if [ -f "$FD_DB" ] && [ -f "$FD_PREFS" ]; then
        FD_SZ=$(ls -l "$FD_DB" | awk "{print \$5}")
        if [ "$FD_SZ" -ge 1000000 ] && [ "$FD_SZ" -le 15000000 ] && grep -q "<string name=\"theme\">dark</string>" "$FD_PREFS" 2>/dev/null && grep -q "name=\"updateIntervalSeekBarPosition\" value=\"0\"" "$FD_PREFS" 2>/dev/null; then
            ok "F-Droid static Android 4.3 catalog active (${FD_SZ} B, dark mode, auto-updates off)"
        else
            warn "F-Droid DB or prefs not using static catalog (size=${FD_SZ} B; re-run setup-bb10.sh)"
        fi
    else
        warn "F-Droid installed but static DB or prefs missing"
    fi
else
    skip "F-Droid not installed (optional)"
fi

if [ "$WARNS" -gt 0 ]; then
    echo "=== RECENT LOGS (because warnings were found) ==="
    for lf in /tmp/root_install.log /tmp/root_install_x.log /tmp/afterlife-init.log /tmp/root_update.log /tmp/btool.log; do
        if [ -f "$lf" ]; then
            echo "-- $lf (last 10 lines) --"
            tail -n 10 "$lf" 2>&1 || true
        fi
    done
fi

echo "=== SUMMARY ==="
if [ "$WARNS" -eq 0 ]; then
    echo "ALL CHECKS PASSED (0 warnings)"
else
    echo "FINISHED WITH $WARNS WARNING(S)"
    exit 1
fi
'
