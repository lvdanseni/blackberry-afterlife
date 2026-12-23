#!/usr/bin/env bash
# One-command post-flash setup for a freshly rooted BlackBerry 10 phone
# (Leap, Z30, Z10, Q10, Q5, Classic, Passport) over USB SSH (ssh bb10, 169.254.0.1):
#   1. Hardens AutoRoot v4.5 (/var/addons/afterlife, USB-only key-only sshd)
#   2. Syncs 2026 Mozilla CAs to Android 4.3 and native BB10 OpenSSL (/etc/openssl/certs)
#   3. Builds & deploys the Android 4.3 TLS 1.2 + ECDHE-GCM + PKCS#7 JarUtils shim (RAM-only overlay)
#   4. Debloats 16 officially dead cloud apps and blocks Amazon auto-reinstall
#   5. Syncs clock, IANA timezone, and default Do Not Disturb (mode::alertsoff) from Linux
#   6. Optional: deploys AL Browser (--with-al-browser), installs term51 (--with-term51) & APKs,
#      seeds first-run Android prefs (compat tips + VLC onboarding), applies Home Screen layout
#      (--apply-layout), and runs the health check
#   Reuses a single SSH ControlMaster socket across all steps to avoid repeated RSA handshakes.
#
# Usage:
#   leap/scripts/setup-bb10.sh [options] [ssh-host] [app1.apk app2.apk ...]
#
# Options:
#   --wait [SECONDS]    Wait up to SECONDS (default 300) for SSH to come up after flash
#   --reset-known-host  Clear stale post-flash host key entry before connecting over SSH
#   --with-al-browser   Also build/deploy AL Browser (common/al-browser/deploy.sh)
#   --with-term51       Require term51 install (auto-detected if leap/apks/io.github.xiazy.term51.bar exists)
#   --skip-term51       Do not auto-install term51 even if present in leap/apks/
#   --skip-apks         Do not auto-install APKs from common/apks/ or leap/apks/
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
WITH_TERM51=0
SKIP_TERM51=0
SKIP_APKS=0
REINSTALL_APKS=0
APPLY_LAYOUT=0
SKIP_DEBLOAT=0
SKIP_PREFS=0
SKIP_HEALTH=0
APKS=()

usage() {
    sed -n '2,26p' "$0" | sed 's/^# \{0,1\}//'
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
        --with-term51)
            WITH_TERM51=1
            shift
            ;;
        --skip-term51)
            SKIP_TERM51=1
            shift
            ;;
        --skip-apks)
            SKIP_APKS=1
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

# Auto-detect term51 BAR and shared/device APKs if not explicitly overridden
TERM51_BAR="$LEAP_ROOT/apks/io.github.xiazy.term51.bar"
if [ "$WITH_TERM51" -eq 0 ] && [ "$SKIP_TERM51" -eq 0 ] && [ -f "$TERM51_BAR" ]; then
    WITH_TERM51=1
fi
if [ "$SKIP_APKS" -eq 0 ] && [ "${#APKS[@]}" -eq 0 ]; then
    SEEN_APKS=" "
    for dir in "$REPO_ROOT/common/apks" "$LEAP_ROOT/apks"; do
        [ -d "$dir" ] || continue
        for f in "$dir"/*.apk; do
            [ -f "$f" ] || continue
            bn="$(basename "$f")"
            case "$SEEN_APKS" in
                *" $bn "*) continue ;;
            esac
            SEEN_APKS="${SEEN_APKS}${bn} "
            APKS+=("$f")
        done
    done
fi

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

# Open one reusable SSH ControlMaster socket for all subsequent steps & helper scripts
CTRL_DIR="$(mktemp -d)"
CTRL_SOCK="$CTRL_DIR/mux"
STAGE=""
cleanup_all() {
    [ -S "$CTRL_SOCK" ] && ssh -S "$CTRL_SOCK" -O exit "$HOST" >/dev/null 2>&1 || true
    rm -rf "$CTRL_DIR"
    [ -n "$STAGE" ] && rm -rf "$STAGE"
}
trap cleanup_all EXIT
if timeout 15 ssh "${SSH_OPTS[@]}" -fNM -S "$CTRL_SOCK" "$HOST" 2>/dev/null; then
    export BB10_SSH_CONTROL_PATH="$CTRL_SOCK"
    SSH_OPTS+=(-o "ControlPath=$CTRL_SOCK")
    echo "SSH ControlMaster active (reusing single USB connection across steps)."
fi

# If AutoRoot v4.5's first-boot afterlife addon is still running in the background,
# wait for it to finish so it cannot restart sys.android mid-setup.
timeout 75 ssh "${SSH_OPTS[@]}" "$HOST" '
if [ -x /var/addons/afterlife/init/start.sh ] && [ ! -f /tmp/afterlife-init.done ]; then
    echo "Waiting for first-boot afterlife-v4-init to finish..."
    w=0
    while [ "$w" -lt 60 ] && [ ! -f /tmp/afterlife-init.done ]; do
        sleep 2
        w=$((w + 2))
    done
    if [ -f /tmp/afterlife-init.done ]; then
        echo "afterlife-v4-init finished after ${w}s."
    else
        echo "WARNING: /tmp/afterlife-init.done not seen after 60s; continuing."
    fi
fi
'

echo ""
echo "=== 1. Hardening AutoRoot (USB-only sshd, boot addon) ==="
"$SCRIPT_DIR/deploy-hardening.sh" "$HOST" --skip-health --no-restart

echo ""
echo "=== 2. Syncing 2026 Mozilla CAs (Android 4.3 + native BB10 OpenSSL) ==="
"$SCRIPT_DIR/sync-cacerts.sh" "$HOST"

echo ""
echo "=== 3. Deploying Android 4.3 TLS 1.2 + ECDHE-GCM + PKCS#7 JarUtils shim ==="
if [ "$APPLY_LAYOUT" -eq 1 ] && [ "$SKIP_HEALTH" -eq 1 ]; then
    "$SCRIPT_DIR/deploy-tls12.sh" "$HOST" --no-restart
else
    "$SCRIPT_DIR/deploy-tls12.sh" "$HOST"
fi

if [ "$SKIP_DEBLOAT" -eq 0 ]; then
    echo ""
    echo "=== 4. Removing dead cloud apps and blocking Amazon reinstall ==="
    "$SCRIPT_DIR/debloat-dead-apps.sh" "$HOST"
else
    echo ""
    echo "=== 4. Skipping debloat (--skip-debloat) ==="
fi

echo ""
echo "=== 5. Syncing clock, timezone, and default Do Not Disturb ==="
"$REPO_ROOT/common/scripts/sync-time.sh" "$HOST"
timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" '
if [ ! -e /var/rootdata/.dnd_applied ] && [ -e /pps/services/notify/settings/global ]; then
    print "mode::alertsoff\nmodeid::alertsoff" >> /pps/services/notify/settings/global 2>/dev/null || true
    cat /pps/.flush >/dev/null 2>&1 || true
    touch /var/rootdata/.dnd_applied 2>/dev/null || true
    chmod 644 /var/rootdata/.dnd_applied 2>/dev/null || true
    echo "Set default Do Not Disturb (mode::alertsoff)."
fi
'

if [ "$WITH_AL_BROWSER" -eq 1 ]; then
    echo ""
    echo "=== 6. Deploying AL Browser ==="
    "$REPO_ROOT/common/al-browser/deploy.sh" "$HOST"
fi

if [ "$WITH_TERM51" -eq 1 ]; then
    echo ""
    echo "=== 6b. Installing term51 and removing Term49 ==="
    TERM51_BAR="$LEAP_ROOT/apks/io.github.xiazy.term51.bar"
    if [ ! -f "$TERM51_BAR" ]; then
        echo "ERROR: term51 BAR not found at $TERM51_BAR" >&2
        exit 1
    fi
    cat "$TERM51_BAR" | timeout 90 ssh "${SSH_OPTS[@]}" "$HOST" '
set -e
cat > /var/tmp/term51.bar
on -u upd /bin/sh << "EOF"
JOB=/pps/system/installer/upd/current/job.term51
rm -f "$JOB"
print "action::install\npackage_location::/var/tmp/term51.bar\nextras::source::developer\n" > "$JOB"
EOF
_w=0
while [ "$_w" -lt 3 ]; do
    pidin -F "%a %A" 2>/dev/null | awk "/\\/sud\\.py/ && !/awk/" | grep -q . && break
    sleep 1; _w=$((_w + 1))
done
if ! pidin -F "%a %A" 2>/dev/null | awk "/\\/sud\\.py/ && !/awk/" | grep -q .; then
    cd / && on -d /base/usr/sbin/sud.sh </dev/null >/dev/null 2>&1
fi
on -u upd /bin/sh << "EOF"
JOB=/pps/system/installer/upd/current/job.term51
i=0
while [ "$i" -lt 45 ]; do
    grep -q "^result::" "$JOB" 2>/dev/null && break
    sleep 1; i=$((i+1))
done
grep -E "^(result|actual_dname)::" "$JOB" 2>/dev/null || true
rm -f "$JOB"
EOF
rm -f /var/tmp/term51.bar
FOUND=0
for f in /apps/io.github.xiazy.term51.*/native/term51 \
         /apps/io.github.xiazy.term51.*/native/busybox/busybox \
         /apps/io.github.xiazy.term51.*/native/dropbear/dropbearmulti; do
    if [ -f "$f" ]; then
        chmod 755 "$f"
        [ -x /proc/boot/pathtrust ] && /proc/boot/pathtrust !"$f" 2>/dev/null || true
        FOUND=1
    fi
done
if [ "$FOUND" -ne 1 ]; then
    echo "ERROR: term51 BAR did not install" >&2
    exit 1
fi
# Uninstall Term49 if installed and mark it skipped for future boots
touch /var/rootdata/term49.installed && chmod 644 /var/rootdata/term49.installed
T49=$(ls -d /apps/com.example.Term49.* 2>/dev/null | sed -n "1p")
if [ -n "$T49" ]; then
    T49_ID=$(awk -F": " "/^Package-Id:/ {gsub(/\r/, \"\", \$2); print \$2; exit}" "$T49/META-INF/MANIFEST.MF")
    if [ -n "$T49_ID" ]; then
        on -u upd /bin/sh << EOF
JOB=/pps/system/installer/upd/current/job.uninst_term49
rm -f "\$JOB"
print "action::uninstall\npackage_id::${T49_ID}\n" > "\$JOB"
EOF
        _w=0
        while [ "$_w" -lt 3 ]; do
            pidin -F "%a %A" 2>/dev/null | awk "/\\/sud\\.py/ && !/awk/" | grep -q . && break
            sleep 1; _w=$((_w + 1))
        done
        if ! pidin -F "%a %A" 2>/dev/null | awk "/\\/sud\\.py/ && !/awk/" | grep -q .; then
            cd / && on -d /base/usr/sbin/sud.sh </dev/null >/dev/null 2>&1
        fi
        on -u upd /bin/sh << "EOF"
JOB=/pps/system/installer/upd/current/job.uninst_term49
i=0
while [ "$i" -lt 30 ]; do
    grep -q "^result::" "$JOB" 2>/dev/null && break
    sleep 1; i=$((i+1))
done
grep -E "^result::" "$JOB" 2>/dev/null || true
rm -f "$JOB"
EOF
        echo "Removed Term49 ($T49_ID)."
    fi
fi
'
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
    QNX_DB_REMOTE="/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/data/com.android.systemui/databases/qnx_settings.db"
    if timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" "test -f '$QNX_DB_REMOTE'"; then
        INSTALLED_PKGS=$(timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" '
for d in /apps/*.andrB*; do
    [ -d "$d" ] || continue
    bn="${d#/apps/}"
    case "$bn" in sys.*) continue ;; esac
    echo "${bn%.andrB*}"
done
' || true)
        timeout 15 scp -O "${SSH_OPTS[@]}" "${HOST}:${QNX_DB_REMOTE}" "$STAGE/qnx_settings.db"
        python3 - "$STAGE/qnx_settings.db" "$INSTALLED_PKGS" <<'PY'
import sqlite3, sys
con = sqlite3.connect(sys.argv[1])
# Only update/insert compat_tip_displayed & onm_warning_displayed; preserve each app's hide_backbar!
cols = {r[1] for r in con.execute("PRAGMA table_info(app_settings)").fetchall()}
if {"application", "compat_tip_displayed", "onm_warning_displayed"}.issubset(cols):
    pkgs = {
        "org.videolan.vlc",
        "org.koreader.launcher",
        "net.sourceforge.opencamera",
        "net.pmarks.chromadoze",
        "org.mozilla.fennec_fdroid",
        "org.fdroid.fdroid",
    }
    for line in sys.argv[2].splitlines():
        p = line.strip()
        if p:
            pkgs.add(p)
    for pkg in sorted(pkgs):
        want_hide = 1 if pkg == "org.videolan.vlc" else 0
        row = con.execute("SELECT hide_backbar FROM app_settings WHERE application=?", (pkg,)).fetchone()
        if row is not None:
            if pkg == "org.videolan.vlc":
                con.execute(
                    "UPDATE app_settings SET hide_backbar=1, onm_warning_displayed=1, compat_tip_displayed=1 WHERE application=?",
                    (pkg,),
                )
            else:
                con.execute(
                    "UPDATE app_settings SET onm_warning_displayed=1, compat_tip_displayed=1 WHERE application=?",
                    (pkg,),
                )
        else:
            con.execute(
                "INSERT INTO app_settings (application, hide_backbar, onm_warning_displayed, compat_tip_displayed) VALUES (?, ?, 1, 1)",
                (pkg, want_hide),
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
    timeout 60 ssh "${SSH_OPTS[@]}" "$HOST" "
if ls -d /apps/org.videolan.vlc.* >/dev/null 2>&1; then
    # Wait up to 45s for Android background dexopt/PackageManager to create VLC's data dir
    w=0
    while [ \$w -lt 45 ] && [ ! -d '$VLC_DIR' ]; do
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
    <string name=\"opengl\">0</string>
    <string name=\"hardware_acceleration\">2</string>
    <string name=\"custom_libvlc_options\">--gnutls-priorities=NORMAL:-CHACHA20-POLY1305</string>
    <int name=\"first_run\" value=\"13070105\" />
    <int name=\"video_hud_timeout_in_s\" value=\"8\" />
    <boolean name=\"onboarding_done\" value=\"true\" />
    <boolean name=\"app_onboarding_done\" value=\"true\" />
    <boolean name=\"auto_rescan\" value=\"false\" />
    <boolean name=\"enable_seek_buttons\" value=\"true\" />
    <boolean name=\"video_player_tips_shown\" value=\"true\" />
    <boolean name=\"audioplayer_tips_shown\" value=\"true\" />
    <boolean name=\"playlist_tips_shown\" value=\"true\" />
    <int name=\"pref_restore_video_tips_shown\" value=\"99\" />
    <boolean name=\"widgets_tips_shown\" value=\"true\" />
    <boolean name=\"pref_show_video_settings_disclaimer\" value=\"false\" />
</map>
EOF
    chown -R \"\$VLC_OWN\" '$VLC_DIR/shared_prefs' 2>/dev/null || true
    chmod 771 '$VLC_DIR/shared_prefs' 2>/dev/null || true
    chmod 660 '$VLC_DIR/shared_prefs/org.videolan.vlc_preferences.xml' 2>/dev/null || true
    echo '  Seeded VLC onboarding/tips/auto_rescan preferences.'
elif [ -f '$VLC_DIR/shared_prefs/org.videolan.vlc_preferences.xml' ]; then
    VLC_XML='$VLC_DIR/shared_prefs/org.videolan.vlc_preferences.xml'
    VLC_MOD=0
    if grep -q '<boolean name=\"first_run\"' \"\$VLC_XML\" 2>/dev/null; then
        sed 's|<boolean name=\"first_run\"[^>]*/>|<int name=\"first_run\" value=\"13070105\" />|g' \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
        VLC_MOD=1
        echo '  Repaired VLC first_run preference type (boolean -> int).'
    fi
    if grep -q '<boolean name=\"pref_restore_video_tips_shown\"' \"\$VLC_XML\" 2>/dev/null; then
        sed 's|<boolean name=\"pref_restore_video_tips_shown\"[^>]*/>|<int name=\"pref_restore_video_tips_shown\" value=\"99\" />|g' \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
        VLC_MOD=1
    elif ! grep -q 'name=\"pref_restore_video_tips_shown\"' \"\$VLC_XML\" 2>/dev/null; then
        awk '/<\/map>/ { print \"    <int name=\\\"pref_restore_video_tips_shown\\\" value=\\\"99\\\" />\" } { print }' \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
        VLC_MOD=1
    fi
    if ! grep -q 'name=\"custom_libvlc_options\"' \"\$VLC_XML\" 2>/dev/null; then
        awk '/<\/map>/ { print \"    <string name=\\\"custom_libvlc_options\\\">--gnutls-priorities=NORMAL:-CHACHA20-POLY1305</string>\" } { print }' \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
        VLC_MOD=1
    fi
    if grep -q '<string name=\"hardware_acceleration\">1</string>' \"\$VLC_XML\" 2>/dev/null; then
        sed 's|<string name=\"hardware_acceleration\">1</string>|<string name=\"hardware_acceleration\">2</string>|g' \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
        VLC_MOD=1
    fi
    for kv in auto_rescan=false video_player_tips_shown=true audioplayer_tips_shown=true playlist_tips_shown=true widgets_tips_shown=true pref_show_video_settings_disclaimer=false app_onboarding_done=true; do
        k=\${kv%%=*}
        v=\${kv#*=}
        if ! grep -q \"name=\\\"\${k}\\\"\" \"\$VLC_XML\" 2>/dev/null; then
            awk -v k=\"\$k\" -v v=\"\$v\" '/<\\/map>/ { printf \"    <boolean name=\\\"%s\\\" value=\\\"%s\\\" />\\n\", k, v } { print }' \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
            VLC_MOD=1
        fi
    done
    if [ \"\$VLC_MOD\" -eq 1 ]; then
        VLC_OWN=\$(ls -ldn '$VLC_DIR' | awk '{print \$3 \":\" \$4}')
        chown \"\$VLC_OWN\" \"\$VLC_XML\" 2>/dev/null || true
        chmod 660 \"\$VLC_XML\" 2>/dev/null || true
        echo '  Updated VLC preferences (auto_rescan=false, tips suppressed).'
    else
        echo '  [OK] VLC preferences already present.'
    fi
fi
"

    # Build and deploy static Android 4.3 F-Droid DB (Dark mode, API <= 18 only, auto-updates disabled)
    FD_DIR="/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/data/org.fdroid.fdroid"
    if timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" "ls -d /apps/org.fdroid.fdroid.* >/dev/null 2>&1"; then
        timeout 90 ssh "${SSH_OPTS[@]}" "$HOST" "
w=0
while [ \$w -lt 60 ] && [ ! -d '$FD_DIR' ]; do
    sleep 1
    w=\$((w + 1))
done
if [ ! -d '$FD_DIR' ]; then
    echo 'ERROR: F-Droid data dir did not appear within 60s ($FD_DIR)' >&2
    exit 1
fi
# Permanently disable F-Droid repo refresh services so pull-to-refresh and background
# alarms never re-download indexes over our static Android 4.3 catalog.
pm_out=\$(on -u 810:10011 /bin/sh -c '
    export LD_LIBRARY_PATH=/system/lib:/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/lib
    export ANDROID_ROOT=/system ANDROID_DATA=/data CLASSPATH=/system/framework/pm.jar
    export BOOTCLASSPATH=/system/framework/core.jar:/system/framework/core-junit.jar:/system/framework/bouncycastle.jar:/system/framework/ext.jar:/system/framework/framework.jar:/system/framework/telephony-common.jar:/system/framework/voip-common.jar:/system/framework/mms-common.jar:/system/framework/android.policy.jar:/system/framework/services.jar:/system/framework/apache-xml.jar
    /system/bin/app_process /system/bin com.android.commands.pm.Pm disable org.fdroid.fdroid/.UpdateService 2>&1
    /system/bin/app_process /system/bin com.android.commands.pm.Pm disable org.fdroid.fdroid/androidx.work.impl.background.systemalarm.SystemAlarmService 2>&1
')
echo \"\$pm_out\" | sed 's/^/  /'
if ! echo \"\$pm_out\" | grep -q 'UpdateService.*disabled'; then
    echo 'ERROR: failed to disable F-Droid UpdateService' >&2
    exit 1
fi
for p in \$(pidin -F '%a %A' | awk '/org\.fdroid\.fdroid/ && !/awk/ {print \$1}'); do kill -9 \"\$p\" 2>/dev/null || true; done
"
        FD_PREFS_LOCAL="$STAGE/org.fdroid.fdroid_preferences.xml"
        FD_DB_LOCAL="$STAGE/fdroid.db"
        timeout 15 scp -O "${SSH_OPTS[@]}" "${HOST}:${FD_DIR}/shared_prefs/org.fdroid.fdroid_preferences.xml" "$FD_PREFS_LOCAL" 2>/dev/null || true
        FD_ARGS=(--prefs "$FD_PREFS_LOCAL")
        if python3 "$REPO_ROOT/common/scripts/build_fdroid_static_db.py" --out "$FD_DB_LOCAL" --max-apks 2 --cache-dir "${TMPDIR:-/tmp}/fdroid-index-cache"; then
            FD_ARGS+=(--db "$FD_DB_LOCAL")
        else
            echo "  [WARN] Could not build static F-Droid DB (offline?); applying F-Droid prefs only." >&2
            rm -f "$FD_DB_LOCAL"
        fi
        python3 "$REPO_ROOT/common/scripts/seed_fdroid_defaults.py" "${FD_ARGS[@]}"
        timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" "mkdir -p '$FD_DIR/shared_prefs' '$FD_DIR/databases'"
        timeout 15 scp -O "${SSH_OPTS[@]}" "$FD_PREFS_LOCAL" "${HOST}:${FD_DIR}/shared_prefs/org.fdroid.fdroid_preferences.xml"
        if [ -f "$FD_DB_LOCAL" ]; then
            timeout 45 scp -O "${SSH_OPTS[@]}" "$FD_DB_LOCAL" "${HOST}:${FD_DIR}/databases/fdroid.new"
        fi
        timeout 20 ssh "${SSH_OPTS[@]}" "$HOST" "
set -e
FD_OWN=\$(ls -ldn '$FD_DIR' | awk '{print \$3 \":\" \$4}')
if [ -f '$FD_DIR/databases/fdroid.new' ]; then
    rm -f '$FD_DIR/databases/fdroid-journal' '$FD_DIR/databases/androidx.work.workdb'*
    mv -f '$FD_DIR/databases/fdroid.new' '$FD_DIR/databases/fdroid'
    chown -R \"\$FD_OWN\" '$FD_DIR/databases'
    chmod 771 '$FD_DIR/databases'
    chmod 660 '$FD_DIR/databases/fdroid'
fi
chown -R \"\$FD_OWN\" '$FD_DIR/shared_prefs'
chmod 771 '$FD_DIR/shared_prefs'
chmod 660 '$FD_DIR/shared_prefs/org.fdroid.fdroid_preferences.xml'
echo '  Deployed static Android 4.3 F-Droid catalog and dark-mode prefs.'
"
    fi

    # Disable third-party Android 4.3 BOOT_COMPLETED receivers so installed apps never pre-boot into RAM
    echo "  Disabling third-party Android BOOT_COMPLETED receivers..."
    timeout 90 ssh "${SSH_OPTS[@]}" "$HOST" '
PR_XML=/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/system/users/0/package-restrictions.xml
USER_BOOT_COMPS=$(on -u 810:10011 /bin/sh -c "
    export LD_LIBRARY_PATH=/system/lib:/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/lib
    export ANDROID_ROOT=/system ANDROID_DATA=/data
    /system/bin/dumpsys package resolvers 2>/dev/null
" | awk "
    /android\\.intent\\.action\\.BOOT_COMPLETED:/ { in_boot=1; next }
    in_boot && /^      [^ ]/ { in_boot=0 }
    in_boot && NF >= 2 {
        comp = \$2
        if (comp ~ /^android\// || comp ~ /^com\\.android\\./ || comp ~ /^com\\.qnx\\./ || comp ~ /^com\\.rim\\./) next
        if (comp ~ /\//) print comp
    }
" | sort -u)
cnt=0
for comp in $USER_BOOT_COMPS; do
    pkg=$(echo "$comp" | cut -d"/" -f1)
    cls=$(echo "$comp" | cut -d"/" -f2)
    case "$cls" in .*) cls="${pkg}${cls}" ;; esac
    if [ -r "$PR_XML" ] && awk -v p="$pkg" -v c="$cls" '\''
        index($0, "<pkg name=\"" p "\"") > 0 { in_pkg=1; in_dis=0; next }
        in_pkg && index($0, "</pkg>") > 0 { in_pkg=0; in_dis=0 }
        in_pkg && index($0, "<disabled-components>") > 0 { in_dis=1; next }
        in_pkg && index($0, "</disabled-components>") > 0 { in_dis=0 }
        in_dis && index($0, "name=\"" c "\"") > 0 { found=1; exit 0 }
        END { exit(found ? 0 : 1) }
    '\'' "$PR_XML"; then
        continue
    fi
    on -u 810:10011 /bin/sh -c "
        export LD_LIBRARY_PATH=/system/lib:/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/lib
        export ANDROID_ROOT=/system ANDROID_DATA=/data CLASSPATH=/system/framework/pm.jar
        export BOOTCLASSPATH=/system/framework/core.jar:/system/framework/core-junit.jar:/system/framework/bouncycastle.jar:/system/framework/ext.jar:/system/framework/framework.jar:/system/framework/telephony-common.jar:/system/framework/voip-common.jar:/system/framework/mms-common.jar:/system/framework/android.policy.jar:/system/framework/services.jar:/system/framework/apache-xml.jar
        /system/bin/app_process /system/bin com.android.commands.pm.Pm disable '\''$comp'\'' >/dev/null 2>&1
    " || true
    cnt=$((cnt + 1))
done
echo "  Disabled $cnt new third-party BOOT_COMPLETED receiver(s)."
'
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
