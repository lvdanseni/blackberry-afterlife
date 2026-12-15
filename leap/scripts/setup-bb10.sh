#!/usr/bin/env bash
# One-command post-flash setup for a freshly rooted BlackBerry 10 phone
# (Leap, Z30, Z10, Q10, Q5, Classic, Passport) over USB SSH (ssh bb10, 169.254.0.1):
#   1. Hardens AutoRoot v3 (self-detaching btool, USB-only key-only sshd, dead-daemon cleanup)
#   2. Syncs 2026 Mozilla CAs to Android 4.3 and native BB10 OpenSSL (/etc/openssl/certs)
#   3. Builds & deploys the Android 4.3 TLS 1.2 + ECDHE-GCM shim (RAM-only overlay)
#   4. Debloats 12 officially dead cloud apps and blocks Amazon auto-reinstall
#   5. Syncs clock and IANA timezone from Linux
#   6. Optional: deploys AL Browser (--with-al-browser), installs APKs, seeds first-run
#      Android prefs (compat tips + VLC onboarding), applies Home Screen layout (--apply-layout),
#      and runs the health check
#
# Usage:
#   leap/scripts/setup-bb10.sh [options] [ssh-host] [app1.apk app2.apk ...]
#
# Options:
#   --wait [SECONDS]    Wait up to SECONDS (default 300) for SSH to come up after flash
#   --reset-known-host  Clear stale post-flash host key entry before connecting over SSH
#   --with-al-browser   Also build/deploy AL Browser (common/al-browser/deploy.sh)
#   --reinstall-apks    Pass --reinstall to install-apk.sh when an APK is already installed
#   --apply-layout      Apply leap/layout/core.personal at the end (triggers clean reboot)
#   --skip-debloat      Keep dead BlackBerry/Amazon apps
#   --skip-prefs        Do not seed Android compat-tip / VLC first-run preferences
#   --skip-health       Skip final check-health.sh
#   -h, --help          Show this help
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
LEAP_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$LEAP_ROOT/.." && pwd)"

HOST="bb10"
HOST_SET=0
WAIT_SECS=0
RESET_KNOWN_HOST=0
WITH_AL_BROWSER=0
REINSTALL_APKS=0
APPLY_LAYOUT=0
SKIP_DEBLOAT=0
SKIP_PREFS=0
SKIP_HEALTH=0
APKS=()

usage() {
    sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'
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
        --reset-known-host)
            RESET_KNOWN_HOST=1
            shift
            ;;
        --with-al-browser)
            WITH_AL_BROWSER=1
            shift
            ;;
        --reinstall-apks)
            REINSTALL_APKS=1
            shift
            ;;
        --apply-layout)
            APPLY_LAYOUT=1
            shift
            ;;
        --skip-debloat)
            SKIP_DEBLOAT=1
            shift
            ;;
        --skip-prefs)
            SKIP_PREFS=1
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
            APKS+=("$1")
            shift
            ;;
        *)
            if [ "$HOST_SET" -eq 0 ]; then
                HOST="$1"
                HOST_SET=1
                shift
            else
                echo "ERROR: Unexpected argument (not an .apk): $1" >&2
                usage >&2
                exit 1
            fi
            ;;
    esac
done

SSH_OPTS=(-o BatchMode=yes -o StrictHostKeyChecking=accept-new -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2)

if [ "$RESET_KNOWN_HOST" -eq 1 ]; then
    KH=$(ssh -G "$HOST" 2>/dev/null | awk '$1 == "userknownhostsfile" {print $2; exit}')
    KH="${KH/#\~/$HOME}"
    HN=$(ssh -G "$HOST" 2>/dev/null | awk '$1 == "hostname" {print $2; exit}')
    if [ -n "$KH" ] && [ -f "$KH" ]; then
        echo "Clearing stale host key for $HOST${HN:+ / $HN} in $KH..."
        ssh-keygen -R "$HOST" -f "$KH" >/dev/null 2>&1 || true
        [ -n "$HN" ] && ssh-keygen -R "$HN" -f "$KH" >/dev/null 2>&1 || true
    fi
fi

echo "=== 0. Verifying USB SSH connectivity to $HOST ==="
if [ "$WAIT_SECS" -gt 0 ]; then
    echo "Waiting up to ${WAIT_SECS}s for USB root SSH on $HOST..."
    waited=0
    while [ "$waited" -lt "$WAIT_SECS" ]; do
        SSH_ERR=$(timeout 8 ssh "${SSH_OPTS[@]}" "$HOST" 'true' 2>&1) && { echo "SSH ready after ${waited}s."; break; } || true
        if echo "$SSH_ERR" | grep -q "REMOTE HOST IDENTIFICATION HAS CHANGED"; then
            KH=$(ssh -G "$HOST" 2>/dev/null | awk '$1 == "userknownhostsfile" {print $2; exit}')
            echo "ERROR: BB10 SSH host key changed (normal after rebuilding AutoRoot with a new key)." >&2
            echo "Re-run with --reset-known-host, or clear it manually:" >&2
            echo "  ssh-keygen -R $HOST${KH:+ -f $KH}" >&2
            exit 1
        fi
        sleep 5
        waited=$((waited + 5))
    done
    if [ "$waited" -ge "$WAIT_SECS" ]; then
        echo "ERROR: Timed out after ${WAIT_SECS}s waiting for SSH on $HOST." >&2
        exit 1
    fi
else
    SSH_ERR=$(timeout 10 ssh "${SSH_OPTS[@]}" "$HOST" 'true' 2>&1) || {
        if echo "$SSH_ERR" | grep -q "REMOTE HOST IDENTIFICATION HAS CHANGED"; then
            KH=$(ssh -G "$HOST" 2>/dev/null | awk '$1 == "userknownhostsfile" {print $2; exit}')
            echo "ERROR: BB10 SSH host key changed (normal after rebuilding AutoRoot with a new key)." >&2
            echo "Re-run with --reset-known-host, or clear it manually:" >&2
            echo "  ssh-keygen -R $HOST${KH:+ -f $KH}" >&2
            exit 1
        fi
    }
fi
timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'echo "Connected: $(pidin info | sed -n 2p)"'

echo ""
echo "=== 1. Hardening AutoRoot v3 (btool, install.sh, USB-only sshd) ==="
"$SCRIPT_DIR/deploy-hardening.sh" "$HOST" --skip-health

echo ""
echo "=== 2. Syncing 2026 Mozilla CAs (Android 4.3 + native BB10 OpenSSL) ==="
"$SCRIPT_DIR/sync-cacerts.sh" "$HOST"

echo ""
echo "=== 3. Deploying Android 4.3 TLS 1.2 + ECDHE-GCM shim ==="
"$SCRIPT_DIR/deploy-tls12.sh" "$HOST"

if [ "$SKIP_DEBLOAT" -eq 0 ]; then
    echo ""
    echo "=== 4. Removing 12 dead cloud apps and blocking Amazon reinstall ==="
    "$SCRIPT_DIR/debloat-dead-apps.sh" "$HOST"
else
    echo ""
    echo "=== 4. Skipping debloat (--skip-debloat) ==="
fi

echo ""
echo "=== 5. Syncing clock and timezone ==="
"$REPO_ROOT/common/scripts/sync-time.sh" "$HOST"

if [ "$WITH_AL_BROWSER" -eq 1 ]; then
    echo ""
    echo "=== 6. Deploying AL Browser ==="
    "$REPO_ROOT/common/al-browser/deploy.sh" "$HOST"
fi

if [ "${#APKS[@]}" -gt 0 ]; then
    echo ""
    echo "=== 7. Installing ${#APKS[@]} Android APK(s) ==="
    APK_FLAGS=(--host "$HOST")
    [ "$REINSTALL_APKS" -eq 1 ] && APK_FLAGS+=(--reinstall)
    "$SCRIPT_DIR/install-apk.sh" "${APK_FLAGS[@]}" "${APKS[@]}"
fi

if [ "$SKIP_PREFS" -eq 0 ]; then
    echo ""
    echo "=== 8. Seeding non-intrusive Android first-run prefs (compat tips + VLC onboarding) ==="
    STAGE="$(mktemp -d)"
    trap 'rm -rf "$STAGE"' EXIT
    QNX_DB_REMOTE="/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/data/com.android.systemui/databases/qnx_settings.db"
    if timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" "test -f '$QNX_DB_REMOTE'"; then
        timeout 15 scp -O "${SSH_OPTS[@]}" "${HOST}:${QNX_DB_REMOTE}" "$STAGE/qnx_settings.db"
        python3 - "$STAGE/qnx_settings.db" <<'PY'
import sqlite3, sys
con = sqlite3.connect(sys.argv[1])
# Only update/insert compat_tip_displayed & onm_warning_displayed; preserve each app's hide_backbar!
cols = {r[1] for r in con.execute("PRAGMA table_info(app_settings)").fetchall()}
if {"application", "compat_tip_displayed", "onm_warning_displayed"}.issubset(cols):
    for pkg in [
        "org.videolan.vlc",
        "org.koreader.launcher",
        "net.sourceforge.opencamera",
        "net.pmarks.chromadoze",
        "org.mozilla.fennec_fdroid",
    ]:
        row = con.execute("SELECT hide_backbar FROM app_settings WHERE application=?", (pkg,)).fetchone()
        if row is not None:
            con.execute(
                "UPDATE app_settings SET onm_warning_displayed=1, compat_tip_displayed=1 WHERE application=?",
                (pkg,),
            )
        else:
            con.execute(
                "INSERT INTO app_settings (application, hide_backbar, onm_warning_displayed, compat_tip_displayed) VALUES (?, 0, 1, 1)",
                (pkg,),
            )
con.commit()
con.close()
PY
        timeout 15 scp -O "${SSH_OPTS[@]}" "$STAGE/qnx_settings.db" "${HOST}:${QNX_DB_REMOTE}.new"
        timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" "
set -e
rm -f '${QNX_DB_REMOTE}-journal'
cat '${QNX_DB_REMOTE}.new' > '${QNX_DB_REMOTE}'
rm -f '${QNX_DB_REMOTE}.new'
"
        echo "  Updated qnx_settings.db (compat_tip_displayed=1, existing hide_backbar preserved)."
    else
        echo "  [SKIP] qnx_settings.db not initialized yet (open any Android app once if desired)."
    fi

    VLC_DIR="/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/data/org.videolan.vlc"
    timeout 40 ssh "${SSH_OPTS[@]}" "$HOST" "
if ls -d /apps/org.videolan.vlc.* >/dev/null 2>&1; then
    # Wait up to 25s for Android background dexopt/PackageManager to create VLC's data dir
    w=0
    while [ \$w -lt 25 ] && [ ! -d '$VLC_DIR' ]; do
        sleep 1
        w=\$((w + 1))
    done
fi
if [ -d '$VLC_DIR' ] && [ ! -f '$VLC_DIR/shared_prefs/org.videolan.vlc_preferences.xml' ]; then
    VLC_OWN=\$(ls -ldn '$VLC_DIR' | awk '{print \$3 \":\" \$4}')
    mkdir -p '$VLC_DIR/shared_prefs'
    cat <<'EOF' > '$VLC_DIR/shared_prefs/org.videolan.vlc_preferences.xml'
<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\" ?>
<map>
    <boolean name=\"first_run\" value=\"false\" />
    <boolean name=\"onboarding_done\" value=\"true\" />
</map>
EOF
    chown -R \"\$VLC_OWN\" '$VLC_DIR/shared_prefs' 2>/dev/null || true
    chmod 771 '$VLC_DIR/shared_prefs' 2>/dev/null || true
    chmod 660 '$VLC_DIR/shared_prefs/org.videolan.vlc_preferences.xml' 2>/dev/null || true
    echo '  Seeded VLC onboarding_done preference.'
elif [ -f '$VLC_DIR/shared_prefs/org.videolan.vlc_preferences.xml' ]; then
    echo '  [OK] VLC preferences already present.'
fi
"
fi

if [ "$SKIP_HEALTH" -eq 0 ]; then
    echo ""
    echo "=== 9. Running health check ==="
    "$SCRIPT_DIR/check-health.sh" "$HOST"
fi

if [ "$APPLY_LAYOUT" -eq 1 ]; then
    echo ""
    echo "=== 10. Applying Home Screen layout (triggers clean reboot) ==="
    "$SCRIPT_DIR/apply-layout.sh" "$HOST"
else
    echo ""
    echo "=== BB10 base setup complete ==="
    echo "Optional next steps:"
    [ "$WITH_AL_BROWSER" -eq 0 ] && echo "  common/al-browser/deploy.sh $HOST"
    [ "${#APKS[@]}" -eq 0 ] && echo "  leap/scripts/install-apk.sh --host $HOST /path/to/app1.apk [app2.apk ...]"
    echo "  leap/scripts/apply-layout.sh $HOST"
fi
