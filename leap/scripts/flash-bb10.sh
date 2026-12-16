#!/usr/bin/env bash
# Flash stock BB10 10.3.3 firmware and/or build + flash a hardened AutoRoot v4.5
# (mount-based root, default when leap/v4root/ is present) or legacy AutoRoot v3
# image from Linux using bb10mt + common/scripts/bb10mt_pw_guard.py.
#
# Features:
#   - Auto-selects AutoRoot v4.5 (leap/v4root/, mount-based root via libscs.so.1 +
#     bb10mt batch) or falls back to AutoRoot v3 (leap/v3root/)
#   - Auto-splits the stock autoloader .exe into leap/firmware/stock/
#   - Ensures bb10mt has libfuse.so.2 and Leap hardware ID 06002e0a=LDR_29
#   - Bakes USB-only key-only sshd_config + ifwatchd helpers, expanded stop.services,
#     and Afterlife boot addon (/var/addons/afterlife/init/start.sh on v4.5;
#     hardened install.sh + btool on v3) directly into the AutoRoot image
#   - Replaces the toolkit's public SSH host key with a unique PEM RSA-2048 host key
#     and refuses to ship the toolkit author's authorized_keys2
#   - Auto-retries BootROM detection and guards against wrong device passwords
#
# Usage:
#   leap/scripts/flash-bb10.sh --stock       [options]   Flash stock OS + radio
#   leap/scripts/flash-bb10.sh --root        [options]   Build (if needed) & flash AutoRoot + radio
#   leap/scripts/flash-bb10.sh --all         [options]   Flash stock, then AutoRoot
#   leap/scripts/flash-bb10.sh --build-only  [options]   Prepare/build AutoRoot image without flashing
#   leap/scripts/flash-bb10.sh --check       [options]   Verify prerequisites and paths only
#
# Options:
#   --v4                Force AutoRoot v4.5 mode (leap/v4root/, default if present)
#   --v3                Force legacy AutoRoot v3 mode (leap/v3root/)
#   --autoloader PATH   Path to stock autoloader .exe
#                       (default: leap/firmware/Z30_10.3.3.3216_STA100.exe)
#   --pubkey PATH       SSH public key to install into AutoRoot
#                       (default: ~/.ssh/bb10_leap.pub if present)
#   --rebuild           Force rebuilding AutoRoot .0.unsigned image
#   -h, --help          Show this help
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
LEAP_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$LEAP_ROOT/.." && pwd)"
PW_GUARD="$REPO_ROOT/common/scripts/bb10mt_pw_guard.py"

STOCK_AUTH_SHA="d0fe783ce6b9aa8d94512311d12bf57f6fcd9e0db71d62c723c6ec6ea2f53efb"
STOCK_HOST_SHA="17f6efd1b76dfaf5cba8de3ca9f6c44cfb0b1ad3534db62f3979afc0b00eacf6"

MODE=""
AR_VER=""
AUTOLOADER="$LEAP_ROOT/firmware/Z30_10.3.3.3216_STA100.exe"
PUBKEY="${BB_PUBKEY:-$HOME/.ssh/bb10_leap.pub}"
PUBKEY_EXPLICIT=0
REBUILD=0

usage() {
    sed -n '2,32p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --stock|--root|--all|--build-only|--check)
            MODE="${1#--}"
            shift
            ;;
        --v4)
            AR_VER="v4"
            shift
            ;;
        --v3)
            AR_VER="v3"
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

if [ -z "$AR_VER" ]; then
    if [ -x "$LEAP_ROOT/v4root/bb10mt" ] && [ -f "$LEAP_ROOT/v4root/patchdata/libscs.so.1" ]; then
        AR_VER="v4"
    else
        AR_VER="v3"
    fi
fi

if [ "$AR_VER" = "v4" ]; then
    VROOT="$LEAP_ROOT/v4root"
    ROOTED_DIR="$LEAP_ROOT/firmware/rooted-v45"
    AR_LABEL="AutoRoot v4.5"
else
    VROOT="$LEAP_ROOT/v3root"
    ROOTED_DIR="$LEAP_ROOT/firmware/rooted-ssh"
    AR_LABEL="AutoRoot v3"
fi
BB10MT="$VROOT/bb10mt"

check_prereqs() {
    if [ ! -x "$BB10MT" ]; then
        echo "ERROR: bb10mt not found or not executable at $BB10MT" >&2
        if [ "$AR_VER" = "v4" ]; then
            echo "Unpack autoroot_v4.zip + v4.5.zip from https://bb10.root.sx/blog/ into leap/v4root/." >&2
        else
            echo "Download v3root.zip from https://bb10.root.sx/blog/pre-rooted-autoloaders-v3 into leap/v3root/." >&2
        fi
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
    if [ -f "$VROOT/bb10mt.ini" ] && ! grep -qi "^06002e0a=" "$VROOT/bb10mt.ini"; then
        echo "Adding Leap hardware ID (06002e0a=LDR_29) to $VROOT/bb10mt.ini..."
        if grep -q "^07002e0a=LDR_29" "$VROOT/bb10mt.ini"; then
            python3 - "$VROOT/bb10mt.ini" <<'PY'
import sys
p = sys.argv[1]
txt = open(p).read()
txt = txt.replace("07002e0a=LDR_29\n", "07002e0a=LDR_29\n06002e0a=LDR_29\n", 1)
open(p, "w").write(txt)
PY
        else
            printf '\n06002e0a=LDR_29\n' >> "$VROOT/bb10mt.ini"
        fi
    fi
}

BASE_NAME="$(basename "$AUTOLOADER" .exe)"
STOCK_DIR="$LEAP_ROOT/firmware/stock"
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

ensure_ssh_keys() {
    local ssh_dir="$1"
    # Ensure user's own SSH public key is staged (never ship the toolkit author's key)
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

    # Ensure a unique PEM RSA-2048 host key (QNX OpenSSH 6.2 requires PEM format)
    if [ ! -f "$ssh_dir/ssh_host_rsa_key" ] || [ "$(sha256sum "$ssh_dir/ssh_host_rsa_key" | awk '{print $1}')" = "$STOCK_HOST_SHA" ]; then
        echo "Generating a unique PEM RSA-2048 SSH host key for the device..."
        rm -f "$ssh_dir/ssh_host_rsa_key" "$ssh_dir/ssh_host_rsa_key.pub"
        ssh-keygen -q -t rsa -b 2048 -m PEM -N "" -C "root@bb10" -f "$ssh_dir/ssh_host_rsa_key"
    fi
    if [ "$(sha256sum "$ssh_dir/ssh_host_rsa_key" | awk '{print $1}')" = "$STOCK_HOST_SHA" ]; then
        echo "ERROR: refusing to build AutoRoot with the stock public ssh_host_rsa_key." >&2
        exit 1
    fi
    chmod 600 "$ssh_dir/ssh_host_rsa_key"
    chmod 644 "$ssh_dir/ssh_host_rsa_key.pub"
}

prepare_autoroot_v4() {
    local ssh_dir="$VROOT/patchdata/var/etc/ssh"
    local rd_dir="$VROOT/patchdata/var/rootdata"
    local addon_init="$VROOT/patchdata/var/addons/afterlife/init"
    local stock_bk="$VROOT/.stock-backup"
    mkdir -p "$ssh_dir" "$rd_dir" "$addon_init"

    if [ ! -f "$VROOT/patchdata/libscs.so.1" ] || [ ! -f "$VROOT/patchdata/libslog2.so.1" ]; then
        echo "ERROR: $VROOT is missing v4.5 libscs.so.1 / libslog2.so.1 (extract autoroot_v4.zip then overlay v4.5.zip)." >&2
        exit 1
    fi

    # Preserve stock v4.5 files once before baking Afterlife hardening
    if [ ! -d "$stock_bk" ]; then
        mkdir -p "$stock_bk"
        cp -p "$VROOT/patch.txt" "$stock_bk/patch.txt"
        cp -p "$ssh_dir/sshd_config" "$stock_bk/sshd_config"
        [ -f "$rd_dir/stop.services" ] && cp -p "$rd_dir/stop.services" "$stock_bk/stop.services"
    fi

    # Bake USB-only sshd helpers, hardened sshd_config, expanded stop.services, Afterlife v4 addon,
    # Amazon reinstall blocker, Mozilla 2026 CAs, and Android 4.3 TLS 1.2 / JarUtils shim.
    cp "$SCRIPT_DIR/sshd-usb.sh" "$rd_dir/sshd-usb.sh"
    cp "$SCRIPT_DIR/sshd-usb-down.sh" "$rd_dir/sshd-usb-down.sh"
    cp "$SCRIPT_DIR/sshd_config" "$ssh_dir/sshd_config"
    cp "$SCRIPT_DIR/afterlife-v4-init.sh" "$addon_init/start.sh"
    mkdir -p "$VROOT/patchdata/var/android"
    : > "$VROOT/patchdata/var/android/com.amazon.venezia"
    : > "$VROOT/patchdata/var/android/com.amazon.mShop.android"
    : > "$rd_dir/block.amazon"

    # Build/stage libtls12_unlock.so (TLS 1.2 + ECDHE-GCM + F-Droid PKCS#7 JarUtils fix)
    if [ -f "$SCRIPT_DIR/build-tls12.py" ]; then
        python3 "$SCRIPT_DIR/build-tls12.py" >/dev/null 2>&1 || true
    fi
    if [ -f "$LEAP_ROOT/out/libtls12_unlock.so" ]; then
        cp "$LEAP_ROOT/out/libtls12_unlock.so" "$rd_dir/libtls12_unlock.so"
        chmod 755 "$rd_dir/libtls12_unlock.so"
    fi

    # Stage 236 Mozilla 2026 CAs for instant first-boot bootstrap (native + Android 4.3)
    local ca_bundle="/etc/ssl/certs/ca-certificates.crt"
    local sync_py="$REPO_ROOT/common/scripts/sync_cacerts.py"
    if [ -f "$ca_bundle" ] && [ -f "$sync_py" ]; then
        rm -rf "$rd_dir/mozilla-cacerts"
        mkdir -p "$rd_dir/mozilla-cacerts"
        python3 "$sync_py" "$ca_bundle" "$rd_dir/mozilla-cacerts" >/dev/null
        chmod 755 "$rd_dir/mozilla-cacerts"
        chmod 644 "$rd_dir/mozilla-cacerts"/*.0
    fi
    cat <<'EOF' > "$addon_init/trusted"
/var/rootdata/sshd-usb.sh
/var/rootdata/sshd-usb-down.sh
/var/addons/afterlife/init/start.sh
EOF
    cat <<'EOF' > "$rd_dir/stop.services"
# Services to terminate during rooting (stock v4.5 + Afterlife dead cloud daemons)
bbidd
analyticd
EBMService
emalauncher
qct_mplogsvc
qxdmlogger-msm8960
racd
quip
bbauthengine
bbsanity
EOF
    chmod 755 "$rd_dir/sshd-usb.sh" "$rd_dir/sshd-usb-down.sh" "$addon_init/start.sh"
    chmod 644 "$ssh_dir/sshd_config" "$addon_init/trusted" "$rd_dir/stop.services" "$rd_dir/block.amazon"

    # Regenerate patch.txt cleanly from stock backup:
    # - Remove all 14 safe dead cloud apps at build time (NEVER touch sys.appworld or sys.smartcard!)
    # - Replace wildcard use.sshd with use.usb-sshd (so ifwatchd owns USB-only 169.254.0.1:22)
    # - Lock Amazon 0-byte 0444 blocker guards, baked libtls12_unlock.so, and Mozilla CAs
    # - Tighten permissions on /var/rootdata, sud.cfg, and /var/addons/afterlife
    python3 - "$stock_bk/patch.txt" "$VROOT/patch.txt" "$rd_dir" <<'PY'
import os, sys
txt = open(sys.argv[1]).read()
rd_dir = sys.argv[3]
txt = txt.replace(
    "#sys.weather sys.bbm",
    "removeapp sys.weather sys.help sys.howto sys.setupbuffet sys.bbm sys.fuse sys.rcse\n"
    "removeapp sys.paymentsystem sys.wdmcclient sys.cfs.webdav.todtm sys.deviceswitch sys.places.cards sys.bug_reporter_3 sys.pim.provider.traveler",
    1,
)
txt = txt.replace(
    "touch /var/rootdata/use.sshd",
    "# Disabled wildcard sshd (Afterlife addon runs USB-only 169.254.0.1:22 via ifwatchd)\n"
    "#touch /var/rootdata/use.sshd\n"
    "touch /var/rootdata/use.usb-sshd",
    1,
)
txt = txt.replace(
    "#touch /var/rootdata/run.silent",
    "touch /var/rootdata/run.silent",
    1,
)
extra = [
    "",
    "# --- Afterlife v4.5 hardening (USB-only sshd addon + Amazon blocker + TLS/CA + tightened perms) ---",
    "touch /var/rootdata/term49.installed",
    'chown 0:0 "/var/android/com.amazon.venezia"',
    'chmod 444 "/var/android/com.amazon.venezia"',
    'chown 0:0 "/var/android/com.amazon.mShop.android"',
    'chmod 444 "/var/android/com.amazon.mShop.android"',
    'chmod 755 "/var/rootdata"',
    'chmod 755 "/var/rootdata/sshd-usb.sh"',
    'chmod 755 "/var/rootdata/sshd-usb-down.sh"',
    'chmod 755 "/var/rootdata/installer"',
    'chmod 644 "/var/rootdata/stop.services"',
    'chmod 644 "/var/rootdata/use.usb-sshd"',
    'chmod 644 "/var/rootdata/term49.installed"',
    'chmod 644 "/var/rootdata/block.amazon"',
    'chmod 644 "/var/etc/system/config/sud.cfg"',
    'chmod 755 "/var/addons"',
    'chmod 755 "/var/addons/afterlife"',
    'chmod 755 "/var/addons/afterlife/init"',
    'chmod 755 "/var/addons/afterlife/init/start.sh"',
    'chmod 644 "/var/addons/afterlife/init/trusted"',
    'chown -R 0:0 "/var/addons/afterlife"',
]
if os.path.isfile(os.path.join(rd_dir, "libtls12_unlock.so")):
    extra.append('chmod 755 "/var/rootdata/libtls12_unlock.so"')
if os.path.isdir(os.path.join(rd_dir, "mozilla-cacerts")):
    extra.append('chmod 755 "/var/rootdata/mozilla-cacerts"')
    extra.append('chmod -R 644 "/var/rootdata/mozilla-cacerts"')
    extra.append('chmod 755 "/var/rootdata/mozilla-cacerts"')
txt = txt.rstrip() + "\n" + "\n".join(extra) + "\n"
open(sys.argv[2], "w").write(txt)
PY

    ensure_ssh_keys "$ssh_dir"
}

prepare_autoroot_v3() {
    local ssh_dir="$VROOT/patchdata/var/etc/ssh"
    local rd_dir="$VROOT/patchdata/var/rootdata"
    local btool_dir="$VROOT/patchdata/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/xbin"
    local stock_bk="$VROOT/.stock-backup"
    mkdir -p "$ssh_dir" "$rd_dir" "$btool_dir"

    if [ ! -d "$stock_bk" ]; then
        mkdir -p "$stock_bk"
        cp -p "$VROOT/patch.txt" "$stock_bk/patch.txt" 2>/dev/null || true
        cp -p "$rd_dir/install.sh" "$stock_bk/install.sh" 2>/dev/null || true
        cp -p "$btool_dir/btool" "$stock_bk/btool" 2>/dev/null || true
        cp -p "$ssh_dir/sshd_config" "$stock_bk/sshd_config" 2>/dev/null || true
    fi

    if ! grep -q 'chmod 644 "/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/init.cfg"' "$VROOT/patch.txt"; then
        echo "Applying leap/autoroot-v3-patch.txt.diff to $VROOT/patch.txt..."
        patch -d "$VROOT" -p1 < "$LEAP_ROOT/autoroot-v3-patch.txt.diff"
    fi

    cp "$SCRIPT_DIR/install.sh" "$rd_dir/install.sh"
    cp "$SCRIPT_DIR/btool" "$btool_dir/btool"
    cp "$SCRIPT_DIR/sshd-usb.sh" "$rd_dir/sshd-usb.sh"
    cp "$SCRIPT_DIR/sshd-usb-down.sh" "$rd_dir/sshd-usb-down.sh"
    cp "$SCRIPT_DIR/sshd_config" "$ssh_dir/sshd_config"
    chmod 755 "$rd_dir/install.sh" "$btool_dir/btool" "$rd_dir/sshd-usb.sh" "$rd_dir/sshd-usb-down.sh"
    chmod 644 "$ssh_dir/sshd_config"

    if ! grep -q 'sshd-usb\.sh' "$VROOT/patch.txt"; then
        echo "Adding hardened sshd-usb helpers and tightened perms to $VROOT/patch.txt..."
        cat <<'EOF' >> "$VROOT/patch.txt"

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

    ensure_ssh_keys "$ssh_dir"
}

build_autoroot() {
    if [ "$AR_VER" = "v4" ]; then
        prepare_autoroot_v4
    else
        prepare_autoroot_v3
    fi
    if [ -f "$ROOTED_OS" ] && [ "$REBUILD" -eq 0 ]; then
        echo "Using existing $AR_LABEL image: $ROOTED_OS (pass --rebuild to regenerate)"
        return 0
    fi
    echo "=== Building patched $AR_LABEL image (takes ~30s-2 min locally) ==="
    local work_dir
    work_dir="$(mktemp -d "$VROOT/work-XXXXXX")"
    trap 'rm -rf "$work_dir"' RETURN

    if [ "$AR_VER" = "v4" ]; then
        (cd "$VROOT" && ./bb10mt batch -i "$AUTOLOADER" -s patch.txt -o "$work_dir")
    else
        (cd "$VROOT" && ./root_v3.sh "$AUTOLOADER" "$work_dir")
    fi

    local ufs built
    ufs="$(find "$work_dir" -maxdepth 2 -name "*.ufs" | head -n 1)"
    if [ -z "$ufs" ] || [ "$(grep -c -a -F 'autorun::0' "$ufs" || true)" -lt 1 ]; then
        echo "ERROR: autorun::0 flag not found in built UFS ($ufs); aborting." >&2
        exit 1
    fi
    if [ "$(grep -c -a -F 'sshd-usb.sh' "$ufs" || true)" -lt 1 ]; then
        echo "ERROR: hardened sshd-usb.sh not found in built UFS ($ufs); aborting." >&2
        exit 1
    fi
    if [ "$AR_VER" = "v4" ]; then
        if [ "$(grep -c -a -F 'afterlife-v4-init' "$ufs" || true)" -lt 1 ] || [ "$(grep -c -a -F 'root v4.5' "$ufs" || true)" -lt 1 ]; then
            echo "ERROR: expected v4.5 (libscs.so.1) + afterlife-v4-init markers missing in built UFS ($ufs); aborting." >&2
            exit 1
        fi
    fi

    built="$(find "$work_dir" -maxdepth 2 -name "*.unsigned" | head -n 1)"
    if [ -z "$built" ] || [ ! -f "$built" ]; then
        echo "ERROR: built .unsigned image not found in $work_dir" >&2
        ls -la "$work_dir" >&2
        exit 1
    fi
    mkdir -p "$ROOTED_DIR"
    mv "$built" "$ROOTED_OS"
    echo "Built $AR_LABEL image: $ROOTED_OS"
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
    echo "If the phone is already powered on and connected over USB (not mass-storage"
    echo "mode), bb10mt will reboot it into BootROM automatically (no unplugging needed)."
    echo "Only if it stays at 'Connecting to BootROM...', unplug USB, power completely"
    echo "off (hold Power 10-15s if needed), and plug USB back in while it is off."
    echo ""
    echo "Waiting for BootROM (green LED when flashing starts, ${eta})..."

    cd "$VROOT"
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
        if grep -qE "wrong password, aborting|device requires a password.*aborting" "$log"; then
            echo "ERROR: Missing or wrong device password (aborted safely before burning attempts)." >&2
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
    echo "OK: bb10mt ($BB10MT, $AR_LABEL) + libfuse.so.2 + pw guard verified"
    echo "Autoloader: $AUTOLOADER"
    [ -f "$STOCK_OS" ] && echo "Stock OS:   $STOCK_OS (ready)" || echo "Stock OS:   not split yet"
    [ -f "$STOCK_RADIO" ] && echo "Radio:      $STOCK_RADIO (ready)" || echo "Radio:      not split yet"
    [ -f "$ROOTED_OS" ] && echo "AutoRoot:   $ROOTED_OS (ready)" || echo "AutoRoot:   not built yet ($AR_LABEL)"
    grep -qi "^06002e0a=" "$VROOT/bb10mt.ini" \
        && echo "bb10mt.ini: Leap ID 06002e0a present" || echo "bb10mt.ini: Leap ID missing"
    if [ "$AR_VER" = "v4" ]; then
        [ -f "$VROOT/patchdata/libscs.so.1" ] \
            && echo "v4.5 core:  libscs.so.1 + libslog2.so.1 + installer ready" \
            || echo "v4.5 core:  MISSING libscs.so.1"
    else
        grep -q 'chmod 644 "/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/init.cfg"' "$VROOT/patch.txt" \
            && echo "patch.txt:  patched (Android *.cfg 0644)" || echo "patch.txt:  unpatched (will patch on build)"
    fi
    exit 0
fi

case "$MODE" in
    build-only)
        ensure_split
        build_autoroot
        echo "Ready to flash with: leap/scripts/flash-bb10.sh --${AR_VER} --root"
        ;;
    stock)
        ensure_split
        prompt_password
        flash_images "Stock OS + Radio" "${STOCK_OS},${STOCK_RADIO}" "~5 minutes"
        echo "Wait for the phone to boot once, then run: leap/scripts/flash-bb10.sh --${AR_VER} --root"
        ;;
    root)
        ensure_split
        build_autoroot
        prompt_password
        flash_images "$AR_LABEL + Stock Radio" "${ROOTED_OS},${STOCK_RADIO}" "~3 minutes"
        echo "Wait for first boot (~3-4 min) until rooted SSH comes up on 169.254.0.1, then run:"
        echo "  leap/scripts/setup-bb10.sh --wait --reset-known-host bb10"
        ;;
    all)
        ensure_split
        build_autoroot
        prompt_password
        flash_images "Step 1/2: Stock OS + Radio" "${STOCK_OS},${STOCK_RADIO}" "~5 minutes"
        echo "Let the phone boot to the Welcome screen, then press Enter to start $AR_LABEL flash..."
        read -r _
        flash_images "Step 2/2: $AR_LABEL + Stock Radio" "${ROOTED_OS},${STOCK_RADIO}" "~3 minutes"
        echo "Wait for first boot (~3-4 min) until rooted SSH comes up on 169.254.0.1, then run:"
        echo "  leap/scripts/setup-bb10.sh --wait --reset-known-host bb10"
        ;;
esac
