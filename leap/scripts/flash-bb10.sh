#!/usr/bin/env bash
# Flash stock BB10 10.3.3 firmware and/or build + flash a patched AutoRoot v3
# image from Linux using bb10mt + common/scripts/bb10mt_pw_guard.py.
#
# Features:
#   - Auto-splits the stock autoloader .exe into leap/firmware/stock/
#   - Ensures bb10mt has libfuse.so.2 and Leap hardware ID 06002e0a=LDR_29
#   - Applies leap/autoroot-v3-patch.txt.diff (Android *.cfg 0644 + SSH keys)
#   - Bakes hardened install.sh, btool, sshd-usb*.sh, and USB-only sshd_config into
#     the AutoRoot image so first boot comes up hardened without stock 30s timeouts
#   - Replaces v3root's public SSH host key with a unique PEM RSA-2048 host key
#     and refuses to ship the toolkit author's authorized_keys2
#   - Auto-retries BootROM detection and guards against wrong device passwords
#
# Usage:
#   leap/scripts/flash-bb10.sh --stock       [options]   Flash stock OS + radio
#   leap/scripts/flash-bb10.sh --root        [options]   Build (if needed) & flash AutoRoot v3 + radio
#   leap/scripts/flash-bb10.sh --all         [options]   Flash stock, then AutoRoot v3
#   leap/scripts/flash-bb10.sh --build-only  [options]   Prepare/build AutoRoot v3 image without flashing
#   leap/scripts/flash-bb10.sh --check       [options]   Verify prerequisites and paths only
#
# Options:
#   --autoloader PATH   Path to stock autoloader .exe
#                       (default: leap/firmware/Z30_10.3.3.3216_STA100.exe)
#   --pubkey PATH       SSH public key to install into AutoRoot v3
#                       (default: ~/.ssh/bb10_leap.pub if present)
#   --rebuild           Force rebuilding AutoRoot v3 .unsigned image
#   -h, --help          Show this help
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
LEAP_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$LEAP_ROOT/.." && pwd)"
V3ROOT="$LEAP_ROOT/v3root"
BB10MT="$V3ROOT/bb10mt"
PW_GUARD="$REPO_ROOT/common/scripts/bb10mt_pw_guard.py"

STOCK_AUTH_SHA="d0fe783ce6b9aa8d94512311d12bf57f6fcd9e0db71d62c723c6ec6ea2f53efb"
STOCK_HOST_SHA="17f6efd1b76dfaf5cba8de3ca9f6c44cfb0b1ad3534db62f3979afc0b00eacf6"

MODE=""
AUTOLOADER="$LEAP_ROOT/firmware/Z30_10.3.3.3216_STA100.exe"
PUBKEY="${BB_PUBKEY:-$HOME/.ssh/bb10_leap.pub}"
PUBKEY_EXPLICIT=0
REBUILD=0

usage() {
    sed -n '2,28p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --stock|--root|--all|--build-only|--check)
            MODE="${1#--}"
            shift
            ;;
        --autoloader)
            AUTOLOADER="$2"
            shift 2
            ;;
        --pubkey)
            PUBKEY="$2"
            PUBKEY_EXPLICIT=1
            shift 2
            ;;
        --rebuild)
            REBUILD=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "ERROR: Unknown option: $1" >&2
            usage >&2
            exit 1
            ;;
    esac
done

if [ -z "$MODE" ]; then
    usage >&2
    exit 1
fi

check_prereqs() {
    if [ ! -x "$BB10MT" ]; then
        echo "ERROR: bb10mt not found or not executable at $BB10MT" >&2
        echo "Download v3root.zip from https://bb10.root.sx/blog/pre-rooted-autoloaders-v3 into leap/v3root/." >&2
        exit 1
    fi
    if ldd "$BB10MT" 2>&1 | grep -q "not found"; then
        echo "ERROR: bb10mt has missing shared libraries (install fuse2 / libfuse2 and libusb):" >&2
        ldd "$BB10MT" | grep "not found" >&2
        exit 1
    fi
    if [ ! -f "$PW_GUARD" ]; then
        echo "ERROR: missing password guard script at $PW_GUARD" >&2
        exit 1
    fi
    if [ ! -f "$AUTOLOADER" ]; then
        echo "ERROR: autoloader not found: $AUTOLOADER" >&2
        exit 1
    fi
    if [ -f "$V3ROOT/bb10mt.ini" ] && ! grep -qi "^06002e0a=" "$V3ROOT/bb10mt.ini"; then
        echo "Adding Leap hardware ID (06002e0a=LDR_29) to $V3ROOT/bb10mt.ini..."
        if grep -q "^07002e0a=LDR_29" "$V3ROOT/bb10mt.ini"; then
            python3 - "$V3ROOT/bb10mt.ini" <<'PY'
import sys
p = sys.argv[1]
txt = open(p).read()
txt = txt.replace("07002e0a=LDR_29\n", "07002e0a=LDR_29\n06002e0a=LDR_29\n", 1)
open(p, "w").write(txt)
PY
        else
            printf '\n06002e0a=LDR_29\n' >> "$V3ROOT/bb10mt.ini"
        fi
    fi
}

BASE_NAME="$(basename "$AUTOLOADER" .exe)"
STOCK_DIR="$LEAP_ROOT/firmware/stock"
ROOTED_DIR="$LEAP_ROOT/firmware/rooted-ssh"
STOCK_OS="$STOCK_DIR/${BASE_NAME}.0.signed"
STOCK_RADIO="$STOCK_DIR/${BASE_NAME}.1.signed"
ROOTED_OS="$ROOTED_DIR/${BASE_NAME}.0.unsigned"

ensure_split() {
    if [ -f "$STOCK_OS" ] && [ -f "$STOCK_RADIO" ]; then
        return 0
    fi
    echo "=== Splitting $(basename "$AUTOLOADER") into $STOCK_DIR ==="
    mkdir -p "$STOCK_DIR"
    python3 "$REPO_ROOT/common/al_inspect.py" "$AUTOLOADER" "$STOCK_DIR"
    if [ ! -f "$STOCK_OS" ] || [ ! -f "$STOCK_RADIO" ]; then
        echo "ERROR: expected split files not found in $STOCK_DIR" >&2
        exit 1
    fi
}

prepare_autoroot() {
    local ssh_dir="$V3ROOT/patchdata/var/etc/ssh"
    local rd_dir="$V3ROOT/patchdata/var/rootdata"
    local btool_dir="$V3ROOT/patchdata/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/xbin"
    local stock_bk="$V3ROOT/.stock-backup"
    mkdir -p "$ssh_dir" "$rd_dir" "$btool_dir"

    # Preserve stock v3root scripts once before baking hardened versions
    if [ ! -d "$stock_bk" ]; then
        mkdir -p "$stock_bk"
        cp -p "$V3ROOT/patch.txt" "$stock_bk/patch.txt" 2>/dev/null || true
        cp -p "$rd_dir/install.sh" "$stock_bk/install.sh" 2>/dev/null || true
        cp -p "$btool_dir/btool" "$stock_bk/btool" 2>/dev/null || true
        cp -p "$ssh_dir/sshd_config" "$stock_bk/sshd_config" 2>/dev/null || true
    fi

    # 1. Ensure autoroot-v3-patch.txt.diff is applied (Android *.cfg 0644 + SSH key copy)
    if ! grep -q 'chmod 644 "/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/init.cfg"' "$V3ROOT/patch.txt"; then
        echo "Applying leap/autoroot-v3-patch.txt.diff to $V3ROOT/patch.txt..."
        patch -d "$V3ROOT" -p1 < "$LEAP_ROOT/autoroot-v3-patch.txt.diff"
    fi

    # 2. Bake hardened install.sh, btool, USB-only sshd helpers, and sshd_config into patchdata/
    cp "$SCRIPT_DIR/install.sh" "$rd_dir/install.sh"
    cp "$SCRIPT_DIR/btool" "$btool_dir/btool"
    cp "$SCRIPT_DIR/sshd-usb.sh" "$rd_dir/sshd-usb.sh"
    cp "$SCRIPT_DIR/sshd-usb-down.sh" "$rd_dir/sshd-usb-down.sh"
    cp "$SCRIPT_DIR/sshd_config" "$ssh_dir/sshd_config"
    chmod 755 "$rd_dir/install.sh" "$btool_dir/btool" "$rd_dir/sshd-usb.sh" "$rd_dir/sshd-usb-down.sh"
    chmod 644 "$ssh_dir/sshd_config"

    if ! grep -q 'sshd-usb\.sh' "$V3ROOT/patch.txt"; then
        echo "Adding hardened sshd-usb helpers and tightened perms to $V3ROOT/patch.txt..."
        cat <<'EOF' >> "$V3ROOT/patch.txt"

# --- Afterlife hardening (USB-only sshd helpers + tightened root-executed perms) ---
push "patchdata/var/rootdata/sshd-usb.sh" "/var/rootdata/sshd-usb.sh"
push "patchdata/var/rootdata/sshd-usb-down.sh" "/var/rootdata/sshd-usb-down.sh"
chown 0:0 "/var/rootdata/sshd-usb.sh"
chown 0:0 "/var/rootdata/sshd-usb-down.sh"
chmod 755 "/var/rootdata"
chmod 755 "/var/rootdata/install.sh"
chmod 755 "/var/rootdata/launcher_patcher"
chmod 755 "/var/rootdata/sshd-usb.sh"
chmod 755 "/var/rootdata/sshd-usb-down.sh"
chmod 755 "/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/bin/r"
chmod 755 "/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/xbin/btool"
chmod 644 "/var/etc/autostart.conf"
chmod 644 "/var/etc/system/config/sud.cfg"
EOF
    fi

    # 3. Ensure user's own SSH public key is staged (never ship the toolkit author's key)
    if [ "$PUBKEY_EXPLICIT" -eq 1 ]; then
        if [ ! -f "$PUBKEY" ]; then
            echo "ERROR: SSH public key not found: $PUBKEY" >&2
            exit 1
        fi
        cp "$PUBKEY" "$ssh_dir/authorized_keys2"
    elif [ ! -f "$ssh_dir/authorized_keys2" ] || [ "$(sha256sum "$ssh_dir/authorized_keys2" | awk '{print $1}')" = "$STOCK_AUTH_SHA" ]; then
        if [ -f "$PUBKEY" ]; then
            echo "Installing SSH public key $PUBKEY into $ssh_dir/authorized_keys2..."
            cp "$PUBKEY" "$ssh_dir/authorized_keys2"
        else
            echo "ERROR: $ssh_dir/authorized_keys2 still holds the toolkit author's key (or is missing)." >&2
            echo "Pass --pubkey /path/to/your_rsa_key.pub (generate one with: ssh-keygen -t rsa -b 4096 -f ~/.ssh/bb10_leap)." >&2
            exit 1
        fi
    fi
    if [ "$(sha256sum "$ssh_dir/authorized_keys2" | awk '{print $1}')" = "$STOCK_AUTH_SHA" ]; then
        echo "ERROR: refusing to build AutoRoot with the stock public authorized_keys2." >&2
        exit 1
    fi
    chmod 644 "$ssh_dir/authorized_keys2"

    # 4. Ensure a unique PEM RSA-2048 host key (QNX OpenSSH 6.2 requires PEM format)
    if [ ! -f "$ssh_dir/ssh_host_rsa_key" ] || [ "$(sha256sum "$ssh_dir/ssh_host_rsa_key" | awk '{print $1}')" = "$STOCK_HOST_SHA" ]; then
        echo "Generating a unique PEM RSA-2048 SSH host key for the device..."
        rm -f "$ssh_dir/ssh_host_rsa_key" "$ssh_dir/ssh_host_rsa_key.pub"
        ssh-keygen -q -t rsa -b 2048 -m PEM -N "" -C "root@bb10" -f "$ssh_dir/ssh_host_rsa_key"
    fi
    chmod 600 "$ssh_dir/ssh_host_rsa_key"
    chmod 644 "$ssh_dir/ssh_host_rsa_key.pub"
}

build_autoroot() {
    prepare_autoroot
    if [ -f "$ROOTED_OS" ] && [ "$REBUILD" -eq 0 ]; then
        echo "Using existing AutoRoot image: $ROOTED_OS (pass --rebuild to regenerate)"
        return 0
    fi
    echo "=== Building patched AutoRoot v3 image (takes ~30s-2 min locally) ==="
    local work_dir
    work_dir="$(mktemp -d "$V3ROOT/work-XXXXXX")"
    trap 'rm -rf "$work_dir"' RETURN
    (cd "$V3ROOT" && ./root_v3.sh "$AUTOLOADER" "$work_dir")
    local ufs built
    ufs="$(find "$work_dir" -maxdepth 1 -name "*.ufs" | head -n 1)"
    if [ -z "$ufs" ] || [ "$(grep -c -a -F 'autorun::0' "$ufs" || true)" -lt 1 ]; then
        echo "ERROR: autorun::0 flag not found in built UFS ($ufs); aborting." >&2
        exit 1
    fi
    if [ "$(grep -c -a -F 'sshd-usb.sh' "$ufs" || true)" -lt 1 ]; then
        echo "ERROR: hardened sshd-usb.sh not found in built UFS ($ufs); aborting." >&2
        exit 1
    fi
    built="$(find "$work_dir" -maxdepth 1 -name "*.0.unsigned" | head -n 1)"
    if [ -z "$built" ] || [ ! -f "$built" ]; then
        echo "ERROR: built .0.unsigned image not found in $work_dir" >&2
        exit 1
    fi
    mkdir -p "$ROOTED_DIR"
    mv "$built" "$ROOTED_OS"
    echo "Built AutoRoot image: $ROOTED_OS"
}

prompt_password() {
    if [ -z "${BB_PASSWORD+x}" ]; then
        read -r -s -p "Device password (leave blank if none): " BB_PASSWORD
        echo ""
    fi
    export BB_PASSWORD
}

flash_images() {
    local label="$1"
    local img_arg="$2"
    local eta="${3:-~3-5 minutes}"
    local log wpid=""
    log="$(mktemp /tmp/bb10-flash-XXXXXX.log)"
    trap '[ -n "${wpid:-}" ] && kill "$wpid" 2>/dev/null || true; rm -f "$log"' RETURN INT TERM

    echo ""
    echo "=== BB10 Flash Listener: $label ==="
    echo "Images: $img_arg"
    echo ""
    echo "If the phone is already on and connected over USB (not in mass-storage mode),"
    echo "bb10mt may reboot it into BootROM automatically. Otherwise:"
    echo "1. Unplug the USB cable from the BlackBerry 10 phone."
    echo "2. Power the phone completely off (hold Power 10-15s if needed)."
    echo "3. Plug the USB cable back in while the phone is off (tap Power if needed)."
    echo ""
    echo "Waiting for BootROM (green LED when flashing starts, ${eta})..."

    cd "$V3ROOT"
    while true; do
        : > "$log"
        python3 "$PW_GUARD" "$log" ./bb10mt flash -i "$img_arg" &
        wpid=$!
        tail -n +1 -f "$log" --pid="$wpid" 2>/dev/null || true
        wait "$wpid" || true
        wpid=""

        if grep -q "Flash completed successfully" "$log"; then
            echo ""
            echo "Flash succeeded ($label)."
            return 0
        fi
        if grep -q "wrong password, aborting" "$log"; then
            echo "ERROR: Wrong device password (aborted safely before burning attempts)." >&2
            exit 1
        fi
        if grep -q "Failed to connect after maximum attempts" "$log"; then
            sleep 2
            continue
        fi
        echo "ERROR: Flash ended unexpectedly. Check output above." >&2
        exit 1
    done
}

check_prereqs

if [ "$MODE" = "check" ]; then
    echo "OK: bb10mt ($BB10MT) + libfuse.so.2 + pw guard verified"
    echo "Autoloader: $AUTOLOADER"
    [ -f "$STOCK_OS" ] && echo "Stock OS:   $STOCK_OS (ready)" || echo "Stock OS:   not split yet"
    [ -f "$STOCK_RADIO" ] && echo "Radio:      $STOCK_RADIO (ready)" || echo "Radio:      not split yet"
    [ -f "$ROOTED_OS" ] && echo "AutoRoot:   $ROOTED_OS (ready)" || echo "AutoRoot:   not built yet"
    grep -q 'chmod 644 "/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/init.cfg"' "$V3ROOT/patch.txt" \
        && echo "patch.txt:  patched (Android *.cfg 0644)" || echo "patch.txt:  unpatched (will patch on build)"
    grep -qi "^06002e0a=" "$V3ROOT/bb10mt.ini" \
        && echo "bb10mt.ini: Leap ID 06002e0a present" || echo "bb10mt.ini: Leap ID missing"
    grep -q 'sshd-usb\.sh' "$V3ROOT/patch.txt" \
        && echo "hardening:  baked into patch.txt (install.sh, btool, sshd-usb, 755/644)" \
        || echo "hardening:  not yet baked (will bake on build)"
    exit 0
fi

case "$MODE" in
    build-only)
        ensure_split
        build_autoroot
        echo "Ready to flash with: leap/scripts/flash-bb10.sh --root"
        ;;
    stock)
        ensure_split
        prompt_password
        flash_images "Stock OS + Radio" "${STOCK_OS},${STOCK_RADIO}" "~5 minutes"
        echo "Wait for the phone to boot once, then run: leap/scripts/flash-bb10.sh --root"
        ;;
    root)
        ensure_split
        build_autoroot
        prompt_password
        flash_images "AutoRoot v3 + Stock Radio" "${ROOTED_OS},${STOCK_RADIO}" "~3 minutes"
        echo "Wait for first boot (~3-4 min) until rooted SSH comes up on 169.254.0.1, then run:"
        echo "  leap/scripts/setup-bb10.sh --wait bb10"
        ;;
    all)
        ensure_split
        build_autoroot
        prompt_password
        flash_images "Step 1/2: Stock OS + Radio" "${STOCK_OS},${STOCK_RADIO}" "~5 minutes"
        echo "Let the phone boot to the Welcome screen, then press Enter to start AutoRoot v3 flash..."
        read -r _
        flash_images "Step 2/2: AutoRoot v3 + Stock Radio" "${ROOTED_OS},${STOCK_RADIO}" "~3 minutes"
        echo "Wait for first boot (~3-4 min) until rooted SSH comes up on 169.254.0.1, then run:"
        echo "  leap/scripts/setup-bb10.sh --wait bb10"
        ;;
esac
