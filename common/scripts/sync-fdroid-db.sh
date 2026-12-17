#!/usr/bin/env bash
# Rebuild the compact Android 4.3 F-Droid catalog on this computer from fresh
# F-Droid / Guardian Project indexes and push it to a connected BlackBerry 10
# phone or BlackBerry PlayBook over SSH, keeping heavy index parsing off the
# device and F-Droid auto-updates disabled.
#
# Usage:
#   common/scripts/sync-fdroid-db.sh [ssh-host] [--cached] [--max-apks N] [--seed-prefs] [--dry-run]
#
# Examples:
#   common/scripts/sync-fdroid-db.sh bb10
#   common/scripts/sync-fdroid-db.sh playbook
#   common/scripts/sync-fdroid-db.sh bb10 --cached
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
BUILDER="$REPO_ROOT/common/scripts/build_fdroid_static_db.py"
SEEDER="$REPO_ROOT/common/scripts/seed_fdroid_defaults.py"
CACHE_DIR="$REPO_ROOT/common/fdroid-catalog/data/cache"

HOST="bb10"
HOST_SET=0
USE_CACHE=0
MAX_APKS=2
SEED_PREFS=0
DRY_RUN=0

while [ "$#" -gt 0 ]; do
    case "$1" in
        --cached)
            USE_CACHE=1
            ;;
        --max-apks)
            shift
            [ "$#" -gt 0 ] || { echo "ERROR: --max-apks requires a number" >&2; exit 2; }
            MAX_APKS="$1"
            ;;
        --seed-prefs)
            SEED_PREFS=1
            ;;
        --dry-run)
            DRY_RUN=1
            ;;
        -h|--help)
            sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        -*)
            echo "ERROR: unknown option: $1" >&2
            exit 2
            ;;
        *)
            if [ "$HOST_SET" -eq 0 ]; then
                HOST="$1"
                HOST_SET=1
            else
                echo "ERROR: unexpected argument: $1" >&2
                exit 2
            fi
            ;;
    esac
    shift
done

SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2)
if [ -n "${BB10_SSH_CONTROL_PATH:-}" ]; then
    SSH_OPTS+=(-o "ControlPath=${BB10_SSH_CONTROL_PATH}")
fi

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/sync-fdroid-db.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT
LOCAL_DB="$STAGE/fdroid.db"

BUILD_ARGS=(--out "$LOCAL_DB" --max-apks "$MAX_APKS" --cache-dir "$CACHE_DIR")
if [ "$USE_CACHE" -eq 0 ]; then
    BUILD_ARGS+=(--refresh)
    echo "=== 1. Fetching fresh F-Droid indexes and building Android 4.3 catalog ==="
else
    echo "=== 1. Building Android 4.3 F-Droid catalog (using cached indexes if present) ==="
fi

timeout 120 python3 "$BUILDER" "${BUILD_ARGS[@]}"

LOCAL_BYTES="$(wc -c < "$LOCAL_DB" | tr -d ' ')"
APP_COUNT="$(python3 -c 'import sqlite3,sys; c=sqlite3.connect(sys.argv[1]); print(c.execute("SELECT count(*) FROM fdroid_package").fetchone()[0])' "$LOCAL_DB")"
if [ "$LOCAL_BYTES" -lt 1000000 ] || [ "$APP_COUNT" -lt 500 ]; then
    echo "ERROR: built database looks incomplete ($APP_COUNT apps, $LOCAL_BYTES bytes); aborting before touching device." >&2
    exit 1
fi

if [ "$DRY_RUN" -eq 1 ]; then
    echo "Dry run complete: $LOCAL_DB ($LOCAL_BYTES bytes). No device changes made."
    exit 0
fi

echo ""
echo "=== 2. Detecting device and stopping F-Droid on $HOST ==="
DETECT_OUT="$(timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" '
if [ -d /var/bb10rt/data/data/org.fdroid.fdroid ]; then
    echo "playbook /var/bb10rt/data/data/org.fdroid.fdroid"
elif [ -d /accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/data/org.fdroid.fdroid ]; then
    echo "bb10 /accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/data/org.fdroid.fdroid"
else
    echo "missing -"
fi
')"
DEVICE="$(echo "$DETECT_OUT" | awk '{print $1}')"
FD_DIR="$(echo "$DETECT_OUT" | awk '{print $2}')"

if [ "$DEVICE" = "missing" ] || [ -z "$FD_DIR" ]; then
    echo "ERROR: F-Droid data directory not found on $HOST. Install and open F-Droid once first." >&2
    exit 1
fi
echo "  Detected $DEVICE ($FD_DIR)"

if [ "$DEVICE" = "bb10" ]; then
    timeout 30 ssh "${SSH_OPTS[@]}" "$HOST" "
set -e
on -u 810:10011 /bin/sh -c '
    export LD_LIBRARY_PATH=/system/lib:/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/lib
    export ANDROID_ROOT=/system ANDROID_DATA=/data CLASSPATH=/system/framework/pm.jar
    export BOOTCLASSPATH=/system/framework/core.jar:/system/framework/core-junit.jar:/system/framework/bouncycastle.jar:/system/framework/ext.jar:/system/framework/framework.jar:/system/framework/telephony-common.jar:/system/framework/voip-common.jar:/system/framework/mms-common.jar:/system/framework/android.policy.jar:/system/framework/services.jar:/system/framework/apache-xml.jar
    /system/bin/app_process /system/bin com.android.commands.pm.Pm disable org.fdroid.fdroid/.UpdateService >/dev/null 2>&1 || true
    /system/bin/app_process /system/bin com.android.commands.pm.Pm disable org.fdroid.fdroid/androidx.work.impl.background.systemalarm.SystemAlarmService >/dev/null 2>&1 || true
'
for p in \$(pidin -F '%a %A' | awk '/org\.fdroid\.fdroid/ && !/awk/ {print \$1}'); do
    kill -9 \"\$p\" 2>/dev/null || true
done
mkdir -p '$FD_DIR/databases'
"
else
    timeout 30 ssh "${SSH_OPTS[@]}" "$HOST" "
set -e
if [ -f /tmp/android43_ready ] && [ -x /var/bb10rt/a43 ]; then
    /var/bb10rt/a43 pm disable org.fdroid.fdroid/.UpdateService >/dev/null 2>&1 || true
    /var/bb10rt/a43 pm disable org.fdroid.fdroid/androidx.work.impl.background.systemalarm.SystemAlarmService >/dev/null 2>&1 || true
    /var/bb10rt/a43 am force-stop org.fdroid.fdroid >/dev/null 2>&1 || true
fi
for p in \$(pidin -F '%a %A' | awk '/org\.fdroid\.fdroid/ && !/awk/ {print \$1}'); do
    kill -9 \"\$p\" 2>/dev/null || true
done
mkdir -p '$FD_DIR/databases'
"
fi

echo ""
echo "=== 3. Uploading and swapping catalog database ($LOCAL_BYTES bytes) ==="
timeout 45 scp -O "${SSH_OPTS[@]}" "$LOCAL_DB" "${HOST}:${FD_DIR}/databases/fdroid.new"

if [ "$SEED_PREFS" -eq 1 ]; then
    LOCAL_PREFS="$STAGE/org.fdroid.fdroid_preferences.xml"
    timeout 15 scp -O "${SSH_OPTS[@]}" "${HOST}:${FD_DIR}/shared_prefs/org.fdroid.fdroid_preferences.xml" "$LOCAL_PREFS" 2>/dev/null || true
    python3 "$SEEDER" --prefs "$LOCAL_PREFS" --db "$LOCAL_DB"
    timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" "mkdir -p '$FD_DIR/shared_prefs'"
    timeout 15 scp -O "${SSH_OPTS[@]}" "$LOCAL_PREFS" "${HOST}:${FD_DIR}/shared_prefs/org.fdroid.fdroid_preferences.xml"
fi

if [ "$DEVICE" = "bb10" ]; then
    REMOTE_BYTES="$(timeout 20 ssh "${SSH_OPTS[@]}" "$HOST" "
set -e
FD_OWN=\$(ls -ldn '$FD_DIR' | awk '{print \$3 \":\" \$4}')
rm -f '$FD_DIR/databases/fdroid-journal' '$FD_DIR/databases/androidx.work.workdb'*
mv -f '$FD_DIR/databases/fdroid.new' '$FD_DIR/databases/fdroid'
chown -R \"\$FD_OWN\" '$FD_DIR/databases'
chmod 771 '$FD_DIR/databases'
chmod 660 '$FD_DIR/databases/fdroid'
if [ '$SEED_PREFS' -eq 1 ] && [ -f '$FD_DIR/shared_prefs/org.fdroid.fdroid_preferences.xml' ]; then
    chown -R \"\$FD_OWN\" '$FD_DIR/shared_prefs'
    chmod 771 '$FD_DIR/shared_prefs'
    chmod 660 '$FD_DIR/shared_prefs/org.fdroid.fdroid_preferences.xml'
fi
wc -c < '$FD_DIR/databases/fdroid' | tr -d ' '
")"
else
    REMOTE_BYTES="$(timeout 20 ssh "${SSH_OPTS[@]}" "$HOST" "
set -e
rm -f '$FD_DIR/databases/fdroid-journal' '$FD_DIR/databases/androidx.work.workdb'*
mv -f '$FD_DIR/databases/fdroid.new' '$FD_DIR/databases/fdroid'
chmod 777 '$FD_DIR/databases' 2>/dev/null || true
chmod 666 '$FD_DIR/databases/fdroid' 2>/dev/null || true
if [ '$SEED_PREFS' -eq 1 ] && [ -f '$FD_DIR/shared_prefs/org.fdroid.fdroid_preferences.xml' ]; then
    chmod 777 '$FD_DIR/shared_prefs' 2>/dev/null || true
    chmod 666 '$FD_DIR/shared_prefs/org.fdroid.fdroid_preferences.xml' 2>/dev/null || true
fi
wc -c < '$FD_DIR/databases/fdroid' | tr -d ' '
")"
fi

if [ "$REMOTE_BYTES" != "$LOCAL_BYTES" ]; then
    echo "ERROR: size mismatch after swap (local=$LOCAL_BYTES, remote=$REMOTE_BYTES)" >&2
    exit 1
fi

echo "Done: updated F-Droid catalog on $HOST ($DEVICE, $REMOTE_BYTES bytes verified). Reopen F-Droid on the device to see new releases."
