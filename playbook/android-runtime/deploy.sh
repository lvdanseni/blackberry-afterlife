#!/usr/bin/env bash
# One-command deployer for the BB10 Android 4.3 runtime port on a rooted PlayBook.
# Builds any missing shims/BAR/APK outputs, tunes init.cfg/default.cfg for 1 GB RAM
# (48m/64m Dalvik heaps), stages /var/bb10rt/ with all required permissions and
# phase2/images symlinks, installs android43-host.bar, boots Android 4.3, installs
# PBLauncher + any APK paths passed as extra arguments, and configures qnx_settings.db,
# screen_off_timeout, and VLC Ducati hardware decode prefs.
#
# Usage:
#   PB_PASSWORD=yourpw playbook/android-runtime/deploy.sh [--clean] [ssh-host] [extra.apk ...]
# Options:
#   --clean      Wipe /var/bb10rt/data (installed Android APKs, app data, dalvik-cache) before deploy.
#                Without --clean, existing /var/bb10rt/data is preserved while runtime/shims/BAR update.
#   -h, --help   Show this help
# Defaults: ssh-host=playbook, PB_IP=169.254.0.1
set -euo pipefail

HOST="playbook"
HOST_SET=0
CLEAN=0
EXTRA_APKS=()

usage() {
    sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --clean)
            CLEAN=1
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
            shift
            ;;
        *)
            if [ "$HOST_SET" -eq 0 ]; then
                HOST="$1"
                HOST_SET=1
                shift
            else
                EXTRA_APKS+=("$1")
                shift
            fi
            ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PB_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT="$SCRIPT_DIR/out"
BB10_NATIVE="${BB10_NATIVE:-$PB_ROOT/analysis/bb10rt/bb10-apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native}"
PB_IP="${PB_IP:-169.254.0.1}"

if [ ! -d "$BB10_NATIVE/system" ]; then
    echo "ERROR: BB10 sys.android native tree not found at $BB10_NATIVE" >&2
    echo "Extract sys.android from your BB10 10.3.3 firmware first (see playbook/android-runtime/README.md)." >&2
    exit 1
fi

if [ -z "${PB_PASSWORD:-}" ]; then
    read -r -s -p "PlayBook Development Mode password (for installing android43-host.bar): " PB_PASSWORD
    echo ""
fi
export PB_PASSWORD PB_IP

SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2)
[ -n "${BB10_SSH_CONTROL_PATH:-}" ] && SSH_OPTS+=(-o "ControlPath=${BB10_SSH_CONTROL_PATH}")

echo "=== 1. Ensuring all shims, patched syslibs, BAR, PBLauncher, keymaps, and CAs are built ==="
if [ ! -f "$OUT/shims/libbb10_compat.so.1" ] || [ ! -f "$OUT/bin/android43_ctl" ] || [ ! -f "$OUT/android43-host.bar" ] || [ ! -f "$OUT/PBLauncher.apk" ]; then
    echo "Tip: run common/scripts/fetch-prebuilt.sh to download pre-built binaries and skip cross-compiling."
fi
[ -f "$OUT/shims/libbb10_compat.so.1" ] && [ -f "$OUT/bin/android43_ctl" ] || python3 "$SCRIPT_DIR/build_shims.py"
[ -f "$OUT/patched_syslib/libdvm.so" ] || python3 "$SCRIPT_DIR/patch_rel32.py"
[ -f "$OUT/android43-host.bar" ] || python3 "$SCRIPT_DIR/package_bar.py"
[ -f "$OUT/PBLauncher.apk" ] || python3 "$SCRIPT_DIR/build_launcher.py"
[ -f "$OUT/keymaps/BlackBerry.kl" ] || python3 "$SCRIPT_DIR/gen_keymaps.py"
[ -d "$OUT/cacerts" ] || python3 "$SCRIPT_DIR/sync_cacerts.py"

echo "=== 2. Assembling PlayBook-tuned /var/bb10rt archive ==="
# The private mktemp directory protects host staging. Installed runtime paths
# require traversal by Android processes running with non-root service IDs.
umask 022
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE/bb10rt/phase2" "$STAGE/bb10rt/shims" "$STAGE/bb10rt/logs" "$STAGE/bb10rt/data/misc/keychain/cacerts-added"

cp -a "$BB10_NATIVE" "$STAGE/bb10rt/native"
find "$STAGE/bb10rt/native" -type d -exec chmod a+rx {} +
find "$STAGE/bb10rt/native" -type f -exec chmod a+r {} +
# The extracted firmware preserves read-only QNX file modes. Open only
# the staged files and target directories we will replace, keeping the extracted originals intact.
for target_dir in "" system/lib system/usr/keylayout system/usr/keychars system/etc/security/cacerts; do
    [ ! -d "$STAGE/bb10rt/native/$target_dir" ] || chmod u+w "$STAGE/bb10rt/native/$target_dir"
done
for replacement in "$OUT/patched_syslib/"*.so; do
    chmod u+w "$STAGE/bb10rt/native/system/lib/$(basename "$replacement")"
done
for replacement in default.cfg init.cfg system/usr/keylayout/BlackBerry.kl system/usr/keychars/BlackBerry.kcm; do
    [ ! -e "$STAGE/bb10rt/native/$replacement" ] || chmod u+w "$STAGE/bb10rt/native/$replacement"
done
cp "$OUT/patched_syslib/"*.so "$STAGE/bb10rt/native/system/lib/"
cp "$OUT/keymaps/BlackBerry.kl" "$STAGE/bb10rt/native/system/usr/keylayout/BlackBerry.kl"
cp "$OUT/keymaps/BlackBerry.kcm" "$STAGE/bb10rt/native/system/usr/keychars/BlackBerry.kcm"

cp "$OUT/shims/"*.so* "$STAGE/bb10rt/shims/"
cp "$OUT/bin/bb10_exec" "$OUT/bin/android43_ctl" "$OUT/bin/pb_grab" "$STAGE/bb10rt/"
# The ownership repair is included in local source builds. Older prebuilt
# bundles may omit it; their existing deployment workflow remains valid.
if [ -f "$OUT/bin/uid-owner-repair" ]; then
    cp "$OUT/bin/uid-owner-repair" "$STAGE/bb10rt/"
fi
cp "$SCRIPT_DIR/scripts/a43" "$SCRIPT_DIR/scripts/start-android43.sh" "$SCRIPT_DIR/scripts/stop-android43.sh" "$STAGE/bb10rt/"
cp "$OUT/PBLauncher.apk" "$STAGE/bb10rt/"
# Replace the 204 obsolete 2013 stock certs in system/etc/security/cacerts with the clean
# 118 SHA-1 2026 Mozilla roots (eliminates ~4x GnuTLS CA-load overhead in VLC/NDK apps).
rm -f "$STAGE/bb10rt/native/system/etc/security/cacerts/"*.0
cp "$OUT/cacerts/"*.0 "$STAGE/bb10rt/native/system/etc/security/cacerts/"
cp "$OUT/cacerts/"*.0 "$STAGE/bb10rt/data/misc/keychain/cacerts-added/"

# Tune default.cfg and init.cfg for PlayBook's 1 GB non-overcommit QNX RAM (48m/96m heaps)
# and enable true 90-degree Android screen rotation (ro.qnx.rotation_enabled=1).
cp "$STAGE/bb10rt/native/default.cfg" "$STAGE/bb10rt/phase2/default.cfg"
cat <<'EOF' >> "$STAGE/bb10rt/phase2/default.cfg"
dalvik.vm.heapgrowthlimit=48m
dalvik.vm.heapsize=96m
ro.qnx.vm.heapgrowthlimit.low=48m
ro.qnx.vm.heapgrowthlimit=48m
ro.qnx.vm.heapgrowthlimit.high=48m
ro.qnx.vm.heapsize.low=96m
ro.qnx.vm.heapsize=96m
ro.qnx.vm.heapsize.high=96m
ro.qnx.rotation_enabled=1
ro.qnx.rotation.animation=none
EOF

python3 - "$STAGE/bb10rt/native/init.cfg" "$STAGE/bb10rt/phase2/init.cfg" <<'PY'
import sys
txt = open(sys.argv[1]).read()
txt = txt.replace(
    "    #export GRAPHICS_ROOT /usr/lib/graphics/omap4430",
    "    export GRAPHICS_ROOT /usr/lib/graphics/omap4430\n"
    "    export LD_LIBRARY_PATH /var/bb10rt/shims:/system/lib:/system/vendor/lib:/usr/lib/graphics/omap4430:/proc/boot:/lib:/usr/lib:/lib/dll\n"
    "    export LD_PRELOAD /var/bb10rt/shims/libbb10_compat.so.1",
)
for old, new in [
    ("setprop ro.qnx.vm.heapgrowthlimit.low 128m", "setprop ro.qnx.vm.heapgrowthlimit.low 48m"),
    ("setprop ro.qnx.vm.heapgrowthlimit 256m", "setprop ro.qnx.vm.heapgrowthlimit 48m"),
    ("setprop ro.qnx.vm.heapgrowthlimit.high 384m", "setprop ro.qnx.vm.heapgrowthlimit.high 48m"),
    ("setprop ro.qnx.vm.heapsize.low 128m", "setprop ro.qnx.vm.heapsize.low 96m"),
    ("setprop ro.qnx.vm.heapsize 256m", "setprop ro.qnx.vm.heapsize 96m"),
    ("setprop ro.qnx.vm.heapsize.high 384m", "setprop ro.qnx.vm.heapsize.high 96m"),
    ("setprop ro.qnx.rotation.animation navigator", "setprop ro.qnx.rotation.animation none\n    setprop ro.qnx.rotation_enabled 1"),
]:
    assert old in txt, f"Expected line missing in init.cfg: {old}"
    txt = txt.replace(old, new)
open(sys.argv[2], "w").write(txt)
PY

cp "$STAGE/bb10rt/phase2/init.cfg" "$STAGE/bb10rt/native/init.cfg"
cp "$STAGE/bb10rt/phase2/default.cfg" "$STAGE/bb10rt/native/default.cfg"

(cd "$STAGE" && zip -0 -q -r -y bb10rt.zip bb10rt)

echo "=== 3. Uploading /var/bb10rt to $HOST (via flash-backed /var/tmp) ==="
timeout 150 scp -O "${SSH_OPTS[@]}" "$STAGE/bb10rt.zip" "$HOST:/var/tmp/bb10rt.zip"

timeout 100 ssh "${SSH_OPTS[@]}" "$HOST" "CLEAN=$CLEAN sh -s" <<'REMOTE'
set -e
if [ -x /var/bb10rt/stop-android43.sh ]; then
    /var/bb10rt/stop-android43.sh >/dev/null 2>&1 || true
fi
for p in $(pidin arg | awk "/android43_ctl/ && !/awk/ {print \$1}"); do
    kill -9 "$p" 2>/dev/null || true
done
if [ "$CLEAN" -eq 1 ]; then
    echo "Clean deploy: wiping /var/bb10rt (including data)..."
    rm -rf /var/bb10rt
elif [ -d /var/bb10rt ]; then
    echo "Preserving existing /var/bb10rt/data (pass --clean for a full reset)..."
    rm -rf /var/bb10rt/native /var/bb10rt/phase2 /var/bb10rt/shims /var/bb10rt/logs
    rm -f /var/bb10rt/data/misc/keychain/cacerts-added/*.0
    rm -f /var/bb10rt/bb10_exec /var/bb10rt/android43_ctl /var/bb10rt/pb_grab \
          /var/bb10rt/uid-owner-repair /var/bb10rt/a43 \
          /var/bb10rt/start-android43.sh /var/bb10rt/stop-android43.sh \
          /var/bb10rt/PBLauncher.apk
fi
unzip -oq /var/tmp/bb10rt.zip -d /var
rm -f /var/tmp/bb10rt.zip

# Symlink phase2 assets (required for EditText cursor PNGs in images/bucket_8/)
for sub in images system sbin scripts; do
    ln -sf "/var/bb10rt/native/$sub" "/var/bb10rt/phase2/$sub"
done

# Permissions: executables, 0644 root:nto on ALL .cfg files (including build.cfg!), sticky /tmp
chmod 1777 /tmp
chmod 755 /var/bb10rt/bb10_exec /var/bb10rt/android43_ctl /var/bb10rt/pb_grab /var/bb10rt/a43 /var/bb10rt/start-android43.sh /var/bb10rt/stop-android43.sh
chmod 755 /var/bb10rt/shims/*.so*
[ ! -f /var/bb10rt/uid-owner-repair ] || chmod 755 /var/bb10rt/uid-owner-repair
chmod 755 /var/bb10rt/native/system/bin/* /var/bb10rt/native/system/xbin/* 2>/dev/null || true
find /var/bb10rt/native /var/bb10rt/phase2 -name "*.cfg" -o -name "*.prop" | while read f; do
    chown 0:0 "$f"
    chmod 644 "$f"
done
mkdir -p /var/bb10rt/data/dalvik-cache /var/bb10rt/data/app /var/bb10rt/data/data /var/bb10rt/data/local/tmp /var/bb10rt/logs
chmod -R 777 /var/bb10rt/data /var/bb10rt/logs
chmod 644 /var/bb10rt/data/misc/keychain/cacerts-added/*.0

cd / && on -d /var/bb10rt/android43_ctl </dev/null >/dev/null 2>&1
sleep 1
pidin arg | grep "[a]ndroid43_ctl"
REMOTE

echo "=== 4. Installing android43-host.bar ==="
timeout 30 python3 "$PB_ROOT/scripts/pb_install.py" "$OUT/android43-host.bar"
timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'chmod 755 /apps/com.local.android43.*/native/android43_host'

echo "=== 5. Booting Android 4.3 (first boot builds dalvik-cache, ~60-90s) ==="
timeout 160 ssh "${SSH_OPTS[@]}" "$HOST" '
cd / && /bin/sh /var/bb10rt/start-android43.sh </dev/null >/tmp/a43-boot.log 2>&1 &
i=0
while [ $i -lt 140 ]; do
    [ -f /tmp/android43_ready ] && break
    sleep 2
    i=$((i + 2))
done
echo "Boot ready in ${i}s (stage: $(cat /tmp/android43_stage 2>/dev/null || echo none))"
grep -E "ro\.build\.id|Boot is finished" /var/bb10rt/logs/p2-logcat.txt | sed -n "1,5p" || true
'

echo "=== 6. Installing PBLauncher + extra APKs ==="
PB_RES=$(timeout 60 ssh "${SSH_OPTS[@]}" "$HOST" '/var/bb10rt/a43 pm install -r /var/bb10rt/PBLauncher.apk')
echo "$PB_RES"
if ! echo "$PB_RES" | grep -q "^Success"; then
    echo "ERROR: PBLauncher.apk install did not report Success" >&2
    exit 1
fi
# macOS /bin/bash 3.2 treats an empty array as unbound under set -u.
for apk in ${EXTRA_APKS[@]+"${EXTRA_APKS[@]}"}; do
    if [ ! -f "$apk" ]; then
        echo "ERROR: APK not found: $apk" >&2
        exit 1
    fi
    base="$(basename "$apk")"
    echo "  Installing $base..."
    timeout 60 scp -O "${SSH_OPTS[@]}" "$apk" "$HOST:/var/bb10rt/data/local/tmp/$base"
    APK_RES=$(timeout 90 ssh "${SSH_OPTS[@]}" "$HOST" "chmod 644 '/var/bb10rt/data/local/tmp/$base' && /var/bb10rt/a43 pm install -r '/data/local/tmp/$base'; rc=\$?; rm -f '/var/bb10rt/data/local/tmp/$base'; exit \$rc")
    echo "    $APK_RES"
    if ! echo "$APK_RES" | grep -q "Success"; then
        echo "ERROR: $base install failed: $APK_RES" >&2
        exit 1
    fi
done

echo "=== 7. Configuring hide_backbar=1 (qnx_settings.db), screen_off_timeout, VLC, and F-Droid static DB ==="
# Permanently disable F-Droid repo refresh services so pull-to-refresh and background
# alarms never download 100 MB indexes or OOM over our static Android 4.3 catalog.
if timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'test -d /var/bb10rt/data/data/org.fdroid.fdroid'; then
    timeout 25 ssh "${SSH_OPTS[@]}" "$HOST" '/var/bb10rt/a43 pm disable org.fdroid.fdroid/.UpdateService >/dev/null 2>&1 || true; /var/bb10rt/a43 pm disable org.fdroid.fdroid/androidx.work.impl.background.systemalarm.SystemAlarmService >/dev/null 2>&1 || true'
fi
timeout 30 ssh "${SSH_OPTS[@]}" "$HOST" '/var/bb10rt/stop-android43.sh --keep-ctl'

# Build and deploy static Android 4.3 F-Droid DB (Dark mode, API <= 18 only, auto-updates disabled)
if timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'test -d /var/bb10rt/data/data/org.fdroid.fdroid'; then
    FD_PREFS_LOCAL="$STAGE/org.fdroid.fdroid_preferences.xml"
    FD_DB_LOCAL="$STAGE/fdroid.db"
    timeout 15 scp -O "${SSH_OPTS[@]}" "$HOST:/var/bb10rt/data/data/org.fdroid.fdroid/shared_prefs/org.fdroid.fdroid_preferences.xml" "$FD_PREFS_LOCAL" 2>/dev/null || true
    FD_ARGS=(--prefs "$FD_PREFS_LOCAL")
    if python3 "$PB_ROOT/../common/scripts/build_fdroid_static_db.py" --out "$FD_DB_LOCAL" --max-apks 2 --cache-dir "${TMPDIR:-/tmp}/fdroid-index-cache"; then
        FD_ARGS+=(--db "$FD_DB_LOCAL")
    else
        echo "  [WARN] Could not build static F-Droid DB (offline?); applying F-Droid prefs only." >&2
        rm -f "$FD_DB_LOCAL"
    fi
    python3 "$PB_ROOT/../common/scripts/seed_fdroid_defaults.py" "${FD_ARGS[@]}"
    timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'mkdir -p /var/bb10rt/data/data/org.fdroid.fdroid/shared_prefs /var/bb10rt/data/data/org.fdroid.fdroid/databases && rm -f /var/bb10rt/data/data/org.fdroid.fdroid/databases/fdroid-journal /var/bb10rt/data/data/org.fdroid.fdroid/databases/androidx.work.workdb*'
    timeout 15 scp -O "${SSH_OPTS[@]}" "$FD_PREFS_LOCAL" "$HOST:/var/bb10rt/data/data/org.fdroid.fdroid/shared_prefs/org.fdroid.fdroid_preferences.xml"
    if [ -f "$FD_DB_LOCAL" ]; then
        timeout 45 scp -O "${SSH_OPTS[@]}" "$FD_DB_LOCAL" "$HOST:/var/bb10rt/data/data/org.fdroid.fdroid/databases/fdroid"
    fi
    timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'chmod -R 777 /var/bb10rt/data/data/org.fdroid.fdroid/shared_prefs /var/bb10rt/data/data/org.fdroid.fdroid/databases 2>/dev/null || true; chmod 666 /var/bb10rt/data/data/org.fdroid.fdroid/databases/fdroid /var/bb10rt/data/data/org.fdroid.fdroid/shared_prefs/org.fdroid.fdroid_preferences.xml 2>/dev/null || true'
fi

TMPQ="$STAGE/qnx_settings.db"
if timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'test -f /var/bb10rt/data/data/com.android.systemui/databases/qnx_settings.db'; then
    timeout 15 scp -O "${SSH_OPTS[@]}" "$HOST:/var/bb10rt/data/data/com.android.systemui/databases/qnx_settings.db" "$TMPQ"
fi
INSTALLED_PKGS=$(timeout 20 ssh "${SSH_OPTS[@]}" "$HOST" \
    '/var/bb10rt/a43 pm list packages -3 2>/dev/null | sed -n "s/^package://p" | tr -d "\r"' 2>/dev/null || true)
python3 - "$TMPQ" "$INSTALLED_PKGS" <<'PY'
import sqlite3, sys
con = sqlite3.connect(sys.argv[1])
con.execute("""CREATE TABLE IF NOT EXISTS app_settings (
    _id INTEGER PRIMARY KEY,
    application TEXT,
    hide_backbar INTEGER,
    onm_warning_displayed INTEGER,
    compat_tip_displayed INTEGER,
    UNIQUE (application) ON CONFLICT IGNORE)""")
pkgs = {"com.local.pblauncher", "com.android.settings"}
for line in sys.argv[2].splitlines():
    p = line.strip()
    if p:
        pkgs.add(p)
for pkg in sorted(pkgs):
    con.execute(
        "INSERT OR REPLACE INTO app_settings (application, hide_backbar, onm_warning_displayed, compat_tip_displayed) VALUES (?, 1, 1, 1)",
        (pkg,),
    )
con.commit()
con.close()
PY
timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'mkdir -p /var/bb10rt/data/data/com.android.systemui/databases && rm -f /var/bb10rt/data/data/com.android.systemui/databases/qnx_settings.db-journal'
timeout 15 scp -O "${SSH_OPTS[@]}" "$TMPQ" "$HOST:/var/bb10rt/data/data/com.android.systemui/databases/qnx_settings.db"

TMPS="$STAGE/settings.db"
if timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'test -f /var/bb10rt/data/data/com.android.providers.settings/databases/settings.db'; then
    timeout 15 scp -O "${SSH_OPTS[@]}" "$HOST:/var/bb10rt/data/data/com.android.providers.settings/databases/settings.db" "$TMPS"
    python3 - "$TMPS" <<'PY'
import sqlite3, sys
con = sqlite3.connect(sys.argv[1])
con.execute("INSERT OR REPLACE INTO system (name, value) VALUES ('screen_off_timeout', '2147483647')")
con.commit()
con.close()
PY
    timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'rm -f /var/bb10rt/data/data/com.android.providers.settings/databases/settings.db-journal'
    timeout 15 scp -O "${SSH_OPTS[@]}" "$TMPS" "$HOST:/var/bb10rt/data/data/com.android.providers.settings/databases/settings.db"
fi

timeout 20 ssh "${SSH_OPTS[@]}" "$HOST" "CLEAN=$CLEAN sh -s" <<'REMOTE'
set -e
chmod 666 /var/bb10rt/data/data/com.android.systemui/databases/qnx_settings.db 2>/dev/null || true
chmod 666 /var/bb10rt/data/data/com.android.providers.settings/databases/settings.db 2>/dev/null || true
if [ -d /var/bb10rt/data/data/org.videolan.vlc ]; then
    VLC_PREFS=/var/bb10rt/data/data/org.videolan.vlc/shared_prefs/org.videolan.vlc_preferences.xml
    if [ "$CLEAN" -eq 1 ] || [ ! -f "$VLC_PREFS" ]; then
        mkdir -p /var/bb10rt/data/data/org.videolan.vlc/shared_prefs
        cat <<'EOF' > "$VLC_PREFS"
<?xml version="1.0" encoding="utf-8" standalone="yes" ?>
<map>
    <string name="opengl">0</string>
    <string name="hardware_acceleration">2</string>
    <string name="deblocking">-1</string>
    <string name="custom_libvlc_options">--gnutls-priorities=NORMAL:-CHACHA20-POLY1305</string>
    <int name="first_run" value="13070105" />
    <int name="video_hud_timeout_in_s" value="8" />
    <boolean name="onboarding_done" value="true" />
    <boolean name="app_onboarding_done" value="true" />
    <boolean name="auto_rescan" value="false" />
    <boolean name="enable_seek_buttons" value="true" />
    <boolean name="video_player_tips_shown" value="true" />
    <boolean name="audioplayer_tips_shown" value="true" />
    <boolean name="playlist_tips_shown" value="true" />
    <int name="pref_restore_video_tips_shown" value="99" />
    <boolean name="widgets_tips_shown" value="true" />
    <boolean name="pref_show_video_settings_disclaimer" value="false" />
</map>
EOF
        chmod -R 777 /var/bb10rt/data/data/org.videolan.vlc/shared_prefs
    fi
fi
echo "OK: Android 4.3 deployed cleanly. Tap the Android 4.3 icon on your PlayBook Home Screen."
REMOTE
