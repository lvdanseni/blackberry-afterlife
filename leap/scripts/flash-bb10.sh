#!/usr/bin/env bash
# Flash stock BB10 10.3.3 firmware and/or build + flash a hardened AutoRoot v4.5
# (mount-based root via leap/v4root/) image from Linux using bb10mt +
# common/scripts/bb10mt_pw_guard.py.
#
# Features:
#   - Uses AutoRoot v4.5 (leap/v4root/, mount-based root via libscs.so.1 + bb10mt batch)
#   - Auto-splits the stock autoloader .exe into leap/firmware/stock/
#   - Ensures bb10mt has libfuse.so.2 and Leap hardware ID 06002e0a=LDR_29
#   - Bakes USB-only key-only sshd_config + ifwatchd helpers, expanded stop.services,
#     Amazon reinstall blocker, Mozilla 2026 CAs, Android 4.3 TLS 1.2 shim, and
#     Afterlife boot addon (/var/addons/afterlife/init/start.sh) into the AutoRoot image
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
#   --autoloader PATH   Path to stock autoloader .exe
#                       (default: leap/firmware/Z30_10.3.3.3216_STA100.exe)
#   --pubkey PATH       SSH public key to install into AutoRoot
#                       (default: ~/.ssh/bb10_leap.pub if present)
#   --rebuild           Force rebuilding AutoRoot .0.unsigned image
#   --with-al-browser   Bake AL Browser runtime, BAR and first-boot setup into
#                       the AutoRoot image (single-flash complete package)
#   -h, --help          Show this help
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
LEAP_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$LEAP_ROOT/.." && pwd)"
PW_GUARD="$REPO_ROOT/common/scripts/bb10mt_pw_guard.py"

STOCK_AUTH_SHA="d0fe783ce6b9aa8d94512311d12bf57f6fcd9e0db71d62c723c6ec6ea2f53efb"
STOCK_HOST_SHA="17f6efd1b76dfaf5cba8de3ca9f6c44cfb0b1ad3534db62f3979afc0b00eacf6"

MODE=""
AUTOLOADER="$LEAP_ROOT/firmware/Z30_10.3.3.3216_STA100.exe"
PUBKEY="${BB_PUBKEY:-$HOME/.ssh/bb10_leap.pub}"
PUBKEY_EXPLICIT=0
REBUILD=0
WITH_AL_BROWSER=0

usage() {
    sed -n '2,31p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --stock|--root|--all|--build-only|--check)
            MODE="${1#--}"
            shift
            ;;
        --v4)
            # Accepted for backwards compatibility (v4.5 is the only mode)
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
        --with-al-browser)
            WITH_AL_BROWSER=1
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

VROOT="$LEAP_ROOT/v4root"
ROOTED_DIR="$LEAP_ROOT/firmware/rooted-v45"
AR_LABEL="AutoRoot v4.5"
BB10MT="$VROOT/bb10mt"
if [ "$(uname -s)" = "Darwin" ]; then
    case "$(uname -m)" in
        arm64|aarch64) [ -f "$VROOT/bb10mt_aarch64_darwin" ] && BB10MT="$VROOT/bb10mt_aarch64_darwin" ;;
        x86_64)        [ -f "$VROOT/bb10mt_x64_darwin" ] && BB10MT="$VROOT/bb10mt_x64_darwin" ;;
    esac
fi

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        shasum -a 256 "$1" | awk '{print $1}'
    fi
}

check_prereqs() {
    if [ ! -x "$BB10MT" ]; then
        echo "ERROR: bb10mt not found or not executable at $BB10MT" >&2
        echo "Unpack autoroot_v4.zip + v4.5.zip from https://bb10.root.sx/blog/autoroot-back-to-the-roots into leap/v4root/ (chmod +x if needed)." >&2
        exit 1
    fi
    if command -v ldd >/dev/null 2>&1 && ldd "$BB10MT" 2>&1 | grep -q "not found"; then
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
if [ "$WITH_AL_BROWSER" -eq 1 ]; then
    ROOTED_OS="$ROOTED_DIR/${BASE_NAME}.0.full.unsigned"
    AR_LABEL="AutoRoot v4.5 + AL Browser (full flash)"
fi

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
    elif [ ! -f "$ssh_dir/authorized_keys2" ] || [ "$(sha256_file "$ssh_dir/authorized_keys2")" = "$STOCK_AUTH_SHA" ]; then
        if [ -f "$PUBKEY" ]; then
            echo "Installing SSH public key $PUBKEY into $ssh_dir/authorized_keys2..."
            cp "$PUBKEY" "$ssh_dir/authorized_keys2"
        else
            echo "ERROR: $ssh_dir/authorized_keys2 still holds the toolkit author's key (or is missing)." >&2
            echo "Pass --pubkey /path/to/your_rsa_key.pub (generate one with: ssh-keygen -t rsa -b 4096 -f ~/.ssh/bb10_leap)." >&2
            exit 1
        fi
    fi
    if [ "$(sha256_file "$ssh_dir/authorized_keys2")" = "$STOCK_AUTH_SHA" ]; then
        echo "ERROR: refusing to build AutoRoot with the stock public authorized_keys2." >&2
        exit 1
    fi
    chmod 644 "$ssh_dir/authorized_keys2"

    # Ensure a unique PEM RSA-2048 host key (QNX OpenSSH 6.2 requires PEM format)
    if [ ! -f "$ssh_dir/ssh_host_rsa_key" ] || [ "$(sha256_file "$ssh_dir/ssh_host_rsa_key")" = "$STOCK_HOST_SHA" ]; then
        echo "Generating a unique PEM RSA-2048 SSH host key for the device..."
        rm -f "$ssh_dir/ssh_host_rsa_key" "$ssh_dir/ssh_host_rsa_key.pub"
        ssh-keygen -q -t rsa -b 2048 -m PEM -N "" -C "root@bb10" -f "$ssh_dir/ssh_host_rsa_key"
    fi
    if [ "$(sha256_file "$ssh_dir/ssh_host_rsa_key")" = "$STOCK_HOST_SHA" ]; then
        echo "ERROR: refusing to build AutoRoot with the stock public ssh_host_rsa_key." >&2
        exit 1
    fi
    chmod 600 "$ssh_dir/ssh_host_rsa_key"
    chmod 644 "$ssh_dir/ssh_host_rsa_key.pub"
}

# Bake the full AL Browser runtime + BAR into patchdata so a single AutoRoot
# flash gives a complete working browser without running setup-bb10.sh.
# patch.txt already has `push "patchdata/var" "/var"`, so everything placed
# under patchdata/var lands in the flashed UFS automatically.
bake_albrowser_into_patchdata() {
    local build_dir="$REPO_ROOT/common/al-browser/build"
    local dist_dir="$REPO_ROOT/playbook/webkit/pb-browser/dist"
    local target="$VROOT/patchdata/var/albrowser"
    local bar="$build_dir/al-browser-bb10.bar"
    local rd_dir="$VROOT/patchdata/var/rootdata"

    [ -f "$bar" ] || { echo "ERROR: AL Browser BAR missing: $bar" >&2; exit 1; }
    [ -f "$dist_dir/bin/WPEWebProcess" ] || { echo "ERROR: WPE WebKit runtime missing: $dist_dir/bin" >&2; exit 1; }
    [ -f "$build_dir/bin/al-browser" ] || { echo "ERROR: al-browser binary missing: $build_dir/bin" >&2; exit 1; }

    echo "=== Baking AL Browser runtime into AutoRoot patchdata ==="
    rm -rf "$target"
    mkdir -p "$target/bin" "$target/lib"
    python3 - "$build_dir" "$dist_dir" "$target" <<'PY'
import os, shutil, sys
build, dist, target = sys.argv[1:4]

def put(src, dst):
    # Dereference symlinks: bb10mt's patch push does not preserve symlinks.
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copyfile(os.path.realpath(src), dst)
    os.chmod(dst, 0o755 if "/bin/" in dst or dst.endswith(".so") or ".so." in os.path.basename(dst) else 0o644)

for d in (os.path.join(dist, "bin"), os.path.join(build, "bin")):
    if os.path.isdir(d):
        for name in sorted(os.listdir(d)):
            p = os.path.join(d, name)
            if os.path.isfile(p) or os.path.islink(p):
                put(p, os.path.join(target, "bin", name))

dist_lib = os.path.join(dist, "lib")
for root, dirs, files in os.walk(dist_lib):
    rel = os.path.relpath(root, dist_lib)
    for name in sorted(files + [x for x in dirs if os.path.islink(os.path.join(root, x))]):
        if rel == "." and (name.startswith("libWPEBackend-") or name == "libGLESv2.so.2"):
            continue
        put(os.path.join(root, name), os.path.join(target, "lib", rel, name))

build_lib = os.path.join(build, "lib")
if os.path.isdir(build_lib):
    for name in sorted(os.listdir(build_lib)):
        p = os.path.join(build_lib, name)
        if os.path.isfile(p) or os.path.islink(p):
            put(p, os.path.join(target, "lib", name))
PY
    cp "$bar" "$rd_dir/al-browser-bb10.bar"
    chmod 644 "$rd_dir/al-browser-bb10.bar"

    # First-boot hook: restore runtime symlinks, pathtrust every shipped binary
    # and module (including libicudataso.71 which *.so* misses), install BAR.
    # Guarded by a done marker so it runs exactly once and is safe on reboot.
    cat <<'EOF' > "$rd_dir/firstboot-albrowser.sh"
#!/bin/sh
# First-boot AL Browser activation for baked AutoRoot images.
MARK=/var/rootdata/al-browser.baked.done
BAR=/var/rootdata/al-browser-bb10.bar
[ -f "$BAR" ] || exit 0
[ -f "$MARK" ] && exit 0

# Wait for boot addon to finish Android/zygote startup.
i=0
while [ "$i" -lt 90 ] && [ ! -f /tmp/afterlife-init.done ]; do
    sleep 2
    i=$((i + 1))
done

R=/var/albrowser
chmod -R a+rX "$R" 2>/dev/null || true
ln -sf /base/usr/lib/libGLESv2.so.1 "$R/lib/libGLESv2.so.2"
ln -sf libWPEBackend-al.so "$R/lib/libWPEBackend-default.so"

# Iterate files explicitly: libicudataso.71 has no ".so" substring.
for f in "$R"/bin/* "$R"/lib/* "$R"/lib/gio/modules/* "$R"/lib/gstreamer-1.0/*; do
    [ -f "$f" ] && [ ! -L "$f" ] || continue
    chmod 755 "$f"
    [ -x /proc/boot/pathtrust ] && /proc/boot/pathtrust !"$f" 2>/dev/null || true
done

# Install BAR through BB10's official updater, matching deploy.sh.
JOB=/pps/system/installer/upd/current/job.albrowser
on -u upd /bin/sh << "JOBEOF"
JOB=/pps/system/installer/upd/current/job.albrowser
rm -f "$JOB"
print "action::install\npackage_location::/var/rootdata/al-browser-bb10.bar\nextras::source::developer\n" > "$JOB"
JOBEOF
w=0
while [ "$w" -lt 3 ]; do
    pidin -F "%a %A" 2>/dev/null | awk '/\/sud\.py/ && !/awk/' | grep -q . && break
    sleep 1
    w=$((w + 1))
done
if ! pidin -F "%a %A" 2>/dev/null | awk '/\/sud\.py/ && !/awk/' | grep -q .; then
    cd / && on -d /base/usr/sbin/sud.sh </dev/null >/dev/null 2>&1
fi
on -u upd /bin/sh << "JOBEOF"
JOB=/pps/system/installer/upd/current/job.albrowser
i=0
while [ "$i" -lt 40 ]; do
    grep -q "^result::" "$JOB" 2>/dev/null && break
    sleep 1
    i=$((i + 1))
done
grep -E "^(result|actual_dname)::" "$JOB" 2>/dev/null || true
rm -f "$JOB"
JOBEOF
touch "$MARK"
EOF
    chmod 755 "$rd_dir/firstboot-albrowser.sh"

    cat >> "$VROOT/patch.txt" <<'EOF'

# --- Baked AL Browser runtime (single-flash complete package) ---
chmod 755 "/var/albrowser"
chmod 755 "/var/rootdata/firstboot-albrowser.sh"
chmod 644 "/var/rootdata/al-browser-bb10.bar"
EOF
    echo "Baked $(find "$target" -type f | wc -l | tr -d ' ') files ($(du -sh "$target" | awk '{print $1}')) + BAR"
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

    # Stage clean SHA-1 Mozilla 2026 CAs for instant first-boot bootstrap (native + Android 4.3)
    local sync_py="$REPO_ROOT/common/scripts/sync_cacerts.py"
    if [ -f "$sync_py" ]; then
        rm -rf "$rd_dir/mozilla-cacerts"
        mkdir -p "$rd_dir/mozilla-cacerts"
        if python3 "$sync_py" --sha1-only "" "$rd_dir/mozilla-cacerts" >/dev/null; then
            chmod 755 "$rd_dir/mozilla-cacerts"
            chmod 644 "$rd_dir/mozilla-cacerts"/*.0
        else
            rmdir "$rd_dir/mozilla-cacerts" 2>/dev/null || true
        fi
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

    if [ "$WITH_AL_BROWSER" -eq 1 ]; then
        bake_albrowser_into_patchdata
    fi

    ensure_ssh_keys "$ssh_dir"
}

build_autoroot() {
    prepare_autoroot_v4
    if [ -f "$ROOTED_OS" ] && [ "$REBUILD" -eq 0 ]; then
        echo "Using existing $AR_LABEL image: $ROOTED_OS (pass --rebuild to regenerate)"
        return 0
    fi
    echo "=== Building patched $AR_LABEL image (takes ~45s-2 min locally) ==="
    local work_dir
    work_dir="$(mktemp -d "$VROOT/work-XXXXXX")"
    trap 'rm -rf "$work_dir"' RETURN

    (cd "$VROOT" && "$BB10MT" batch -i "$AUTOLOADER" -s patch.txt -o "$work_dir")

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
    if [ "$(grep -c -a -F 'afterlife-v4-init' "$ufs" || true)" -lt 1 ] || [ "$(grep -c -a -F 'root v4.5' "$ufs" || true)" -lt 1 ]; then
        echo "ERROR: expected v4.5 (libscs.so.1) + afterlife-v4-init markers missing in built UFS ($ufs); aborting." >&2
        exit 1
    fi
    if [ "$WITH_AL_BROWSER" -eq 1 ]; then
        for marker in 'al-browser-bb10.bar' 'libicudataso.71' 'libgioopenssl.so' 'firstboot-albrowser.sh'; do
            if [ "$(grep -c -a -F "$marker" "$ufs" || true)" -lt 1 ]; then
                echo "ERROR: baked AL Browser marker '$marker' missing in built UFS; aborting." >&2
                exit 1
            fi
        done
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
    local log wpid="" tpid=""
    log="$(mktemp /tmp/bb10-flash-XXXXXX.log)"
    trap '[ -n "${tpid:-}" ] && kill "$tpid" 2>/dev/null || true; [ -n "${wpid:-}" ] && kill "$wpid" 2>/dev/null || true; rm -f "$log"' RETURN INT TERM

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
        python3 "$PW_GUARD" "$log" "$BB10MT" flash -i "$img_arg" &
        wpid=$!
        if [ "$(uname -s)" = "Linux" ]; then
            tail -n +1 -f "$log" --pid="$wpid" 2>/dev/null || true
            wait "$wpid" || true
        else
            tail -n +1 -f "$log" 2>/dev/null &
            tpid=$!
            wait "$wpid" || true
            kill "$tpid" 2>/dev/null || true
            wait "$tpid" 2>/dev/null || true
            tpid=""
        fi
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
    [ -f "$VROOT/patchdata/libscs.so.1" ] \
        && echo "v4.5 core:  libscs.so.1 + libslog2.so.1 + installer ready" \
        || echo "v4.5 core:  MISSING libscs.so.1"
    exit 0
fi

case "$MODE" in
    build-only)
        ensure_split
        build_autoroot
        if [ "$WITH_AL_BROWSER" -eq 1 ]; then
            echo "Ready to flash with: leap/scripts/flash-bb10.sh --root --with-al-browser"
        else
            echo "Ready to flash with: leap/scripts/flash-bb10.sh --root"
        fi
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
