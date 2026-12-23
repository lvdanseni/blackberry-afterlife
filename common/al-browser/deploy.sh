#!/bin/bash
# Deploy AL Browser (shared WPE WebKit 2.36.8 + OpenSSL 3.5.0 browser) to any
# rooted BlackBerry 10 phone (Leap, Z10, Z30, Q10, Q5, Classic, Passport) or
# rooted BlackBerry PlayBook over SSH.
# Usage: common/al-browser/deploy.sh [ssh-host]   (default: bb10)
set -euo pipefail

HOST="${1:-bb10}"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
PB_ROOT="$REPO_ROOT/playbook"
DIST="${AL_BROWSER_DIST:-$PB_ROOT/webkit/pb-browser/dist}"
SYS="$PB_ROOT/webkit/sysroot"
SDK_GCC_LIB="$PB_ROOT/sdk/psyden-gcc9/playbook-gcc9/qnx650/arm-blackberry-qnx8eabi/lib"
OUT="$SCRIPT_DIR/build"

if [ ! -f "$OUT/bin/al-browser" ] || [ ! -f "$OUT/al-browser-bb10.bar" ]; then
    if [ ! -d "$DIST/lib" ]; then
        echo "ERROR: AL Browser binaries not found ($OUT/bin/al-browser, $DIST/lib)." >&2
        echo "Run common/scripts/fetch-prebuilt.sh to download pre-built binaries, or build WPE WebKit from source (see playbook/WPE-WEBKIT-BUILD-GUIDE.md)." >&2
        exit 1
    fi
    echo "Build outputs missing; running common/al-browser/build.sh..."
    "$SCRIPT_DIR/build.sh"
fi
if [ ! -f "$DIST/bin/WPEWebProcess" ]; then
    echo "ERROR: WPE WebKit runtime missing at $DIST/bin/WPEWebProcess." >&2
    echo "Run common/scripts/fetch-prebuilt.sh to download pre-built AL Browser binaries." >&2
    exit 1
fi

SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2)
[ -n "${BB10_SSH_CONTROL_PATH:-}" ] && SSH_OPTS+=(-o "ControlPath=${BB10_SSH_CONTROL_PATH}")

echo "=== Detecting target platform on $HOST ==="
PLATFORM=$(timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" \
    'if [ -d /base/usr/share/zoneinfo ]; then echo bb10; else echo playbook; fi')
echo "Target platform: $PLATFORM"

# Stage a clean runtime tree locally before streaming over SSH
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE/bin" "$STAGE/lib/gio/modules"

cp "$OUT/bin/al-browser" "$STAGE/bin/al-browser"
cp "$DIST/bin/WPEWebProcess" "$STAGE/bin/WPEWebProcess"
cp "$DIST/bin/WPENetworkProcess" "$STAGE/bin/WPENetworkProcess"
cp "$OUT/lib/libWPEBackend-al.so" "$STAGE/lib/libWPEBackend-al.so"
cp "$DIST/lib/gio/modules/libgioopenssl.so" "$STAGE/lib/gio/modules/"
cp "$DIST/lib/gio/modules/giomodule.cache" "$STAGE/lib/gio/modules/"
if [ -d "$DIST/lib/gstreamer-1.0" ]; then
    mkdir -p "$STAGE/lib/gstreamer-1.0"
    if [ "$PLATFORM" = "bb10" ]; then
        for f in "$DIST/lib/gstreamer-1.0/"*.so; do
            [ -f "$f" ] || continue
            base="$(basename "$f")"
            if [ -f "$DIST/lib-bb10/gstreamer-1.0/$base" ]; then
                cp "$DIST/lib-bb10/gstreamer-1.0/$base" "$STAGE/lib/gstreamer-1.0/$base"
            elif [ -f "$SYS/lib/gstreamer-1.0/$base" ]; then
                cp -L "$SYS/lib/gstreamer-1.0/$base" "$STAGE/lib/gstreamer-1.0/$base"
            else
                cp -a "$f" "$STAGE/lib/gstreamer-1.0/$base"
            fi
        done
    else
        cp -a "$DIST/lib/gstreamer-1.0/"*.so "$STAGE/lib/gstreamer-1.0/"
    fi
fi

if [ "$PLATFORM" = "bb10" ]; then
    # BB10 QNX 8.0 ldqnx.so.2 misparses stripped ELF sonames on a few libs
    # (libwebp, libgpg-error, libcairo, libgcc_s); stage unstripped sysroot libs
    # and keep dist's rebuilt libsqlite3.so.1 (ICU-71) and GCC 9 libstdc++.so.6.
    for f in "$DIST/lib/"*.so*; do
        base="$(basename "$f")"
        case "$base" in
            libWPEBackend-*|libGLESv2.so.2|libgcc_s.so.1) continue ;;
            libstdc++.so.6|libsqlite3.so.1|libWPEWebKit-*)
                cp -a "$f" "$STAGE/lib/$base"
                ;;
            *)
                if [ -f "$DIST/lib-bb10/$base" ]; then
                    cp "$DIST/lib-bb10/$base" "$STAGE/lib/$base"
                elif [ -f "$SYS/lib/$base" ] && [ ! -L "$SYS/lib/$base" ]; then
                    cp "$SYS/lib/$base" "$STAGE/lib/$base"
                elif [ -e "$SYS/lib/$base" ]; then
                    cp -L "$SYS/lib/$base" "$STAGE/lib/$base"
                else
                    cp -a "$f" "$STAGE/lib/$base"
                fi
                ;;
        esac
    done
    # ICU 71 data library has a nonstandard soname "libicudataso.71" (no dot
    # before "so") so it is NOT matched by the *.so* glob above. WebKit
    # DT_NEEDEDs it explicitly; without it the browser fails with
    # "Could not load library libicudataso.71" at startup.
    if [ -f "$SYS/lib/libicudataso.71.1" ]; then
        cp -L "$SYS/lib/libicudataso.71.1" "$STAGE/lib/libicudataso.71"
    elif [ -f "$DIST/lib/libicudataso.71" ]; then
        cp -a "$DIST/lib/libicudataso.71" "$STAGE/lib/libicudataso.71"
    fi
    if [ -f "$DIST/lib-bb10/libgcc_s.so.1" ]; then
        cp "$DIST/lib-bb10/libgcc_s.so.1" "$STAGE/lib/libgcc_s.so.1"
    elif [ -f "$SDK_GCC_LIB/libgcc_s.so.1" ]; then
        cp -L "$SDK_GCC_LIB/libgcc_s.so.1" "$STAGE/lib/libgcc_s.so.1"
    else
        cp -L "$DIST/lib/libgcc_s.so.1" "$STAGE/lib/libgcc_s.so.1"
    fi
    BAR_FILE="$OUT/al-browser-bb10.bar"
else
    # PlayBook QNX 6.5 uses the compact stripped dist/ bundle directly
    for f in "$DIST/lib/"*.so*; do
        base="$(basename "$f")"
        case "$base" in
            libWPEBackend-*|libGLESv2.so.2) continue ;;
            *) cp -a "$f" "$STAGE/lib/$base" ;;
        esac
    done
    # ICU 71 data soname is "libicudataso.71" (no dot before "so") so the
    # *.so* glob above misses it. WebKit DT_NEEDEDs it explicitly; without it
    # the browser fails with "Could not load library libicudataso.71".
    if [ -f "$SYS/lib/libicudataso.71.1" ]; then
        cp -L "$SYS/lib/libicudataso.71.1" "$STAGE/lib/libicudataso.71"
    elif [ -f "$DIST/lib/libicudataso.71" ]; then
        cp -a "$DIST/lib/libicudataso.71" "$STAGE/lib/libicudataso.71"
    fi
    BAR_FILE="$OUT/al-browser-playbook.bar"
fi

echo "=== Streaming runtime to /var/albrowser on $HOST ==="
if [ "$PLATFORM" = "bb10" ]; then
    tar -C "$STAGE" -cf - bin lib | timeout 120 ssh "${SSH_OPTS[@]}" "$HOST" '
set -e
mkdir -p /var/albrowser
tar -xf - -C /var/albrowser
'
else
    # PlayBook Tablet OS 2.1 ships Info-ZIP unzip 6.00 (no tar/gzip/cpio).
    # Use store-only symlink-preserving zip so transfer + unpack stay fast.
    (cd "$STAGE" && zip -0 -q -r -y "$STAGE/albrowser.zip" bin lib)
    cat "$STAGE/albrowser.zip" | timeout 120 ssh "${SSH_OPTS[@]}" "$HOST" '
set -e
mkdir -p /var/albrowser
cat > /var/tmp/albrowser.zip
unzip -oq /var/tmp/albrowser.zip -d /var/albrowser
rm -f /var/tmp/albrowser.zip
'
fi

timeout 45 ssh "${SSH_OPTS[@]}" "$HOST" '
set -e
rm -f /var/albrowser/lib/libGLESv2.so.2
chmod -R a+rX /var/albrowser
ln -sf libWPEBackend-al.so /var/albrowser/lib/libWPEBackend-default.so
if [ -d /base/usr/share/zoneinfo ]; then
    ln -sf /base/usr/lib/libGLESv2.so.1 /var/albrowser/lib/libGLESv2.so.2
else
    ln -sf /usr/lib/libGLESv2.so.1 /var/albrowser/lib/libGLESv2.so.2
fi
for f in /var/albrowser/bin/* /var/albrowser/lib/*.so* /var/albrowser/lib/gio/modules/*.so /var/albrowser/lib/gstreamer-1.0/*.so; do
    if [ -f "$f" ] && [ ! -L "$f" ]; then
        chmod 755 "$f"
        [ -x /proc/boot/pathtrust ] && /proc/boot/pathtrust !"$f" 2>/dev/null || true
    fi
done
# Ensure existing BB10 cold-boot init script trusts GStreamer plugins before first app launch
if [ -f /var/addons/afterlife/init/start.sh ] && ! grep -q "gstreamer-1.0" /var/addons/afterlife/init/start.sh 2>/dev/null; then
    sed "s|/var/albrowser/lib/gio/modules/\*\.so;|/var/albrowser/lib/gio/modules/*.so /var/albrowser/lib/gstreamer-1.0/*.so;|g" \
        /var/addons/afterlife/init/start.sh > /var/addons/afterlife/init/start.sh.tmp \
        && chmod 755 /var/addons/afterlife/init/start.sh.tmp \
        && mv /var/addons/afterlife/init/start.sh.tmp /var/addons/afterlife/init/start.sh
fi
'

echo "=== Installing $(basename "$BAR_FILE") on $HOST ==="
cat "$BAR_FILE" | timeout 60 ssh "${SSH_OPTS[@]}" "$HOST" '
set -e
cat > /var/tmp/al-browser.bar
if [ -d /base/usr/share/zoneinfo ]; then
    on -u upd /bin/sh << "EOF"
JOB=/pps/system/installer/upd/current/job.albrowser
rm -f "$JOB"
print "action::install\npackage_location::/var/tmp/al-browser.bar\nextras::source::developer\n" > "$JOB"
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
JOB=/pps/system/installer/upd/current/job.albrowser
i=0
while [ "$i" -lt 30 ]; do
    grep -q "^result::" "$JOB" 2>/dev/null && break
    sleep 1; i=$((i+1))
done
grep -E "^(result|actual_dname)::" "$JOB" 2>/dev/null || true
rm -f "$JOB"
EOF
else
    pb_upd_job() {
        P=/pps/system/installer/upd/current/external_albrowser
        rm -f "$P"
        touch "$P" && chmod 666 "$P"
        cat > "$P"
        i=0
        while [ "$i" -lt 20 ]; do
            grep -q "^result::" "$P" 2>/dev/null && break
            sleep 1; i=$((i+1))
        done
        cat "$P"
        rm -f "$P"
    }
    RES=$(pb_upd_job << "EOF"
action::install
package_location::/var/tmp/al-browser.bar
extras::source::developer
EOF
)
    echo "$RES" | grep -E "^(result|actual_dname|error_message)::" || true
    # On PlayBook, upgrading a BAR whose permissions changed can fail with
    # 550 ApplicationModeMismatchError and leave navigator with disableAppIcon set.
    # Cleanly uninstall and reinstall in that case.
    if echo "$RES" | grep -q "ApplicationModeMismatchError"; then
        echo "PlayBook 550 ApplicationModeMismatchError: uninstalling previous AL Browser BAR and reinstalling..."
        pb_upd_job << "EOF" | grep -E "^(result|error_message)::" || true
action::uninstall
package_id::testEAlBrowserWpe2368ArmV7a
package_name::com.afterlife.browser
extras::source::developer
EOF
        RES2=$(pb_upd_job << "EOF"
action::install
package_location::/var/tmp/al-browser.bar
extras::source::developer
EOF
)
        echo "$RES2" | grep -E "^(result|actual_dname|error_message)::" || true
        if ! echo "$RES2" | grep -q "^result::success"; then
            echo "ERROR: PlayBook BAR reinstall failed" >&2
            exit 1
        fi
    elif ! echo "$RES" | grep -q "^result::success"; then
        echo "ERROR: PlayBook BAR install failed" >&2
        exit 1
    fi
fi
rm -f /var/tmp/al-browser.bar
FOUND=0
for f in /apps/com.afterlife.browser.*/native/al-launcher; do
    if [ -f "$f" ]; then
        chmod 755 "$f"
        [ -x /proc/boot/pathtrust ] && /proc/boot/pathtrust !"$f" 2>/dev/null || true
        FOUND=1
    fi
done
if [ "$FOUND" -ne 1 ]; then
    echo "ERROR: AL Browser BAR did not install (/apps/com.afterlife.browser.*/native/al-launcher missing)" >&2
    exit 1
fi
'

# On PlayBook, BAR install/reinstall drops AL Browser to the end of core.all.
# Restore the saved Home screen layout so AL Browser stays icon #1 in the dock.
if [ "$PLATFORM" = "playbook" ] && [ -x "$PB_ROOT/scripts/restore-layout.sh" ]; then
    echo "=== Restoring PlayBook Home screen layout (AL Browser icon #1) ==="
    "$PB_ROOT/scripts/restore-layout.sh" "$HOST"
fi

echo "=== AL Browser deployed cleanly to $HOST ($PLATFORM) ==="
