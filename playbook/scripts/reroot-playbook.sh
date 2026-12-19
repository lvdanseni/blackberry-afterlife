#!/usr/bin/env bash
# One-command, non-interactive tethered re-root for BlackBerry PlayBook 2.1.0.1917.
#
# After a reboot:
#   1. Tap the Dev Mode shortcut on PlayBook and connect USB.
#   2. Run: ./playbook/scripts/reroot-playbook.sh
#
# Password lookup order (never stored in git):
#   1. --password <pw>
#   2. PB_DEV_PASSWORD environment variable
#   3. playbook/.local-devmode.env  (untracked, mode 0600, e.g. PB_DEV_PASSWORD="...")
#   4. Hidden interactive prompt
#
# What it does:
#   - Skips cycling sys.android if PlayBook is already rooted over SSH.
#   - Waits up to --wait seconds for PlayBook Dev Mode HTTPS (169.254.0.1:443).
#   - Runs PlayBook-root-setup-V3.py non-interactively with loud failure checks
#     (verifying start-android-core.sh was restored cleanly).
#   - Waits for hardened root SSH, verifies start-android-core.sh is stock 1016 B
#     0777, syncs clock & timezone via common/scripts/sync-time.sh, and optionally
#     starts Android 4.3 (--start-android43).

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PB_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$PB_ROOT/.." && pwd)"
ROOT_SCRIPT="$PB_ROOT/third-party/psyden/PlayBook-root-setup-V3.py"
LOCAL_ENV="$PB_ROOT/.local-devmode.env"

HOST="playbook"
IP="169.254.0.1"
PASSWORD="${PB_DEV_PASSWORD:-}"
WAIT_SECS=30
START_ANDROID43=0
SKIP_TIME=0

usage() {
    cat <<'EOF'
Usage: reroot-playbook.sh [options]

Options:
  --host <ssh-alias>   SSH host alias (default: playbook)
  --ip <ip>            PlayBook USB Dev Mode IP (default: 169.254.0.1)
  --password <pw>      Dev Mode password (prefer PB_DEV_PASSWORD or playbook/.local-devmode.env)
  --wait <seconds>     Wait up to N seconds for USB Dev Mode / SSH (default: 30)
  --start-android43    Launch Android 4.3 automatically after re-root
  --skip-time          Skip syncing PlayBook clock and timezone
  -h, --help           Show this help
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --host) HOST="$2"; shift 2 ;;
        --ip) IP="$2"; shift 2 ;;
        --password) PASSWORD="$2"; shift 2 ;;
        --wait) WAIT_SECS="$2"; shift 2 ;;
        --start-android43) START_ANDROID43=1; shift ;;
        --skip-time) SKIP_TIME=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

SSH_OPTS=(-o ConnectTimeout=5 -o BatchMode=yes -o StrictHostKeyChecking=accept-new)

# Load untracked local password file if present and no password supplied yet
if [ -z "$PASSWORD" ] && [ -f "$LOCAL_ENV" ]; then
    # shellcheck disable=SC1090
    source "$LOCAL_ENV"
    PASSWORD="${PB_DEV_PASSWORD:-}"
fi

# 1. Fast path: already rooted?
if timeout 8 ssh "${SSH_OPTS[@]}" "$HOST" 'id | grep -qE "uid[=:]0"' >/dev/null 2>&1; then
    echo "[OK] PlayBook ($HOST) is already rooted over SSH."
else
    if [ ! -f "$ROOT_SCRIPT" ]; then
        echo "ERROR: Missing $ROOT_SCRIPT" >&2
        echo "Download PlayBook-ROOT-patch into playbook/third-party/psyden/ (see playbook/README.md)." >&2
        exit 1
    fi

    if [ -z "$PASSWORD" ]; then
        if [ -t 0 ]; then
            read -r -s -p "PlayBook Dev Mode password: " PASSWORD
            echo ""
        else
            echo "ERROR: No Dev Mode password provided (set PB_DEV_PASSWORD or create $LOCAL_ENV)." >&2
            exit 1
        fi
    fi

    # 2. Wait for Dev Mode HTTPS on USB (port 443)
    echo "=== 1. Waiting for PlayBook Dev Mode on $IP:443 (up to ${WAIT_SECS}s) ==="
    elapsed=0
    until python3 -c "import socket, sys; s = socket.create_connection(('$IP', 443), timeout=2); s.close()" 2>/dev/null; do
        if [ "$elapsed" -ge "$WAIT_SECS" ]; then
            echo "ERROR: $IP:443 did not respond within ${WAIT_SECS}s. Is USB connected and Dev Mode turned on?" >&2
            exit 1
        fi
        sleep 1
        elapsed=$((elapsed + 1))
    done
    echo "  [OK] Dev Mode HTTPS reachable on $IP:443."

    # 3. Run Psyden's V3 root script non-interactively with loud checks
    echo "=== 2. Running PlayBook-root-setup-V3.py ==="
    OUT_LOG="$(mktemp)"
    trap 'rm -f "$OUT_LOG"' EXIT
    if ! timeout 90 python3 "$ROOT_SCRIPT" --ip "$IP" --password "$PASSWORD" 2>&1 | tee "$OUT_LOG"; then
        echo "ERROR: PlayBook-root-setup-V3.py exited non-zero." >&2
        exit 1
    fi
    if grep -qE "Aborting\.|Authentication failed|Path traversal failed|Failed to restore original script" "$OUT_LOG"; then
        echo "ERROR: PlayBook-root-setup-V3.py reported a failure (check output above)." >&2
        exit 1
    fi
    if ! grep -q "Original script restored successfully" "$OUT_LOG"; then
        echo "ERROR: Did not see 'Original script restored successfully' confirmation." >&2
        exit 1
    fi

    # 4. Wait for hardened root SSH to come up
    echo "=== 3. Waiting for root SSH on '$HOST' (up to ${WAIT_SECS}s) ==="
    elapsed=0
    until timeout 6 ssh "${SSH_OPTS[@]}" "$HOST" 'id | grep -qE "uid[=:]0"' >/dev/null 2>&1; do
        if [ "$elapsed" -ge "$WAIT_SECS" ]; then
            echo "ERROR: Root SSH on '$HOST' did not come up within ${WAIT_SECS}s." >&2
            exit 1
        fi
        sleep 1
        elapsed=$((elapsed + 1))
    done
    echo "  [OK] Hardened root SSH online."
fi

# 5. Verify lockout guardrail + live status
echo "=== 4. Verifying recovery guardrail and syncing clock ==="
timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" '
S="/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/scripts/start-android-core.sh"
if [ -f "$S" ]; then
    LS="$(ls -la "$S")"
    echo "  start-android-core.sh: $LS"
    case "$LS" in
        -rwxrwxrwx*" 1016 "*) echo "  [OK] start-android-core.sh is stock 1016 bytes and 0777" ;;
        *) echo "  [WARN] start-android-core.sh perms/size unexpected! Fix before next reboot." >&2 ;;
    esac
fi
# Stop leftover stock Android 2.3 core left behind by V3 re-root (only if Android 4.3 is not active)
SYS_TGT="$(ls -ld /system 2>/dev/null || true)"
if ! echo "$SYS_TGT" | grep -q "/var/bb10rt/"; then
    if [ -x /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/scripts/kill-android-core.sh ]; then
        if pidin -F "%n" | grep -qE "lowmemorykiller|android_fsys" || [ -e /dev/binder ]; then
            /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/scripts/kill-android-core.sh >/dev/null 2>&1 || true
            echo "  [OK] Stopped leftover stock Android 2.3 core"
        fi
    fi
fi
# Stop dead BlackBerry cloud daemons and unused PlayBook services
for svc in ema printd ebm pim bbidd bbio-cm bbio-drp bbio-httpproxy bbio-ippp paymentsystem appupdatenotifier; do
    /base/scripts/startup.sh "$svc" stop >/dev/null 2>&1 || true
done
pidin info | grep -i free
pidin -F "%a %n" | grep -E "android43_ctl|sshd" | grep -v grep | awk "{print \"  running:\", \$0}"
'

if [ "$SKIP_TIME" -eq 0 ] && [ -x "$REPO_ROOT/common/scripts/sync-time.sh" ]; then
    "$REPO_ROOT/common/scripts/sync-time.sh" "$HOST"
fi

if [ "$START_ANDROID43" -eq 1 ]; then
    echo "=== 5. Launching Android 4.3 ==="
    timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" '
if pidin -F "%n" | grep -q "android43_host"; then
    echo "  [OK] Android 4.3 host already running."
else
    cat <<EOF > /pps/system/navigator/control
msg::launchApp
id::43
dat::com.local.android43.testEAndroid43HostArmV7a001
EOF
    echo "  [OK] Sent launch request for Android 4.3 (android43_ctl will boot runtime automatically)."
fi
'
fi

echo ""
echo "PlayBook re-root complete."
