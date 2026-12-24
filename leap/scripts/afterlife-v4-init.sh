#!/bin/sh
# Afterlife AutoRoot v4.5 boot addon (/var/addons/afterlife/init/start.sh).
# Launched automatically in the background by AutoRoot v4.5's C engine (libscs.so.1)
# on every boot (including first boot after flash).
#
# Responsibilities:
#   1. USB-only key-only sshd managed by ifwatchd (169.254.0.1:22 only, never Wi-Fi)
#   2. Silence repeated Hub root notifications after first boot (touch run.silent)
#   3. Stop remaining dead BlackBerry cloud daemons (bbauthengine, bbsanity)
#   4. Enforce Amazon auto-reinstall blocker (if /var/rootdata/block.amazon exists)
#   5. Register PathTrust for AL Browser and libtls12_unlock.so
#   6. Apply RAM-only Mozilla 2026 CA overlays (native /etc/openssl/certs + Android 4.3)
#      and Android 4.3 TLS 1.2 + ECDHE-GCM init.cfg overlay without touching /apps on disk.
#   7. Auto-disable third-party Android 4.3 BOOT_COMPLETED receivers (persists across boots).

LOG=/tmp/afterlife-init.log
DONE=/tmp/afterlife-init.done
# Keep /var/rootdata at 0755: some builds left a sticky bit (drwxr-xr-t), which
# fails hardening checks. Idempotent and safe on every boot.
chmod 755 /var/rootdata 2>/dev/null || true
FORCE=0
NO_RESTART=0
for arg in "$@"; do
    case "$arg" in
        --force) FORCE=1 ;;
        --no-restart) NO_RESTART=1 ;;
    esac
done

if [ "$FORCE" -eq 0 ] && [ -f "$DONE" ]; then
    exit 0
fi

export PATH=/proc/boot:/base/bin:/base/usr/bin:/base/sbin:/base/usr/sbin:/bin:/usr/bin:/sbin:/usr/sbin
log() { echo "$(date '+%H:%M:%S' 2>/dev/null || echo boot) $*" >> "$LOG"; }

log "=== afterlife-v4-init starting ==="

# 1. Trust our USB SSH helpers and start USB-only sshd + ifwatchd
if [ -x /proc/boot/pathtrust ]; then
    [ -f /var/rootdata/sshd-usb.sh ] && /proc/boot/pathtrust !/var/rootdata/sshd-usb.sh 2>/dev/null || true
    [ -f /var/rootdata/sshd-usb-down.sh ] && /proc/boot/pathtrust !/var/rootdata/sshd-usb-down.sh 2>/dev/null || true
fi

if [ -e /var/rootdata/use.usb-sshd ] || [ -e /var/rootdata/use.sshd ]; then
    # Pin USB networking to /var/rootdata/usb.ip (default 169.254.0.1; allows dual-USB setups)
    USB_IP="169.254.0.1"
    if [ -r /var/rootdata/usb.ip ]; then
        _uip=$(sed -n '1s/[[:space:]]//g;1p' /var/rootdata/usb.ip 2>/dev/null)
        [ -n "$_uip" ] && USB_IP="$_uip"
    fi
    w=0
    while [ "$w" -lt 15 ] && [ ! -e /pps/services/usbd/settings ]; do
        sleep 1
        w=$((w + 1))
    done
    usbd_changed=0
    if [ -e /pps/services/usbd/settings ] && ! grep -q "^usbdnet_ipaddr::${USB_IP}\$" /pps/services/usbd/settings 2>/dev/null; then
        echo "usbdnet_ipaddr::${USB_IP}" >> /pps/services/usbd/settings
        usbd_changed=1
        log "pinned usbdnet_ipaddr::${USB_IP}"
    fi

    # Stop any stock restart wrapper around sshd so ifwatchd owns the USB listener cleanly
    for p in $(pidin -F "%a %A" 2>/dev/null | awk '/restart.*\/usr\/sbin\/sshd/ && !/awk/ {print $1}'); do
        kill "$p" 2>/dev/null || true
    done
    for p in $(pidin -F "%a %A" 2>/dev/null | awk '/ifwatchd/ && /sshd-usb\.sh/ && !/awk/ {print $1}'); do
        kill "$p" 2>/dev/null || true
    done
    if [ -x /var/rootdata/sshd-usb.sh ] && [ -x /var/rootdata/sshd-usb-down.sh ]; then
        on -d /base/sbin/ifwatchd -q -u /var/rootdata/sshd-usb.sh -d /var/rootdata/sshd-usb-down.sh -D /var/rootdata/sshd-usb-down.sh rndis0 ecm0 ncm0 </dev/null >/dev/null 2>&1
        log "started /base/sbin/ifwatchd USB sshd watcher"
        /var/rootdata/sshd-usb.sh >/dev/null 2>&1 || true
        if [ "$usbd_changed" -eq 1 ]; then
            sleep 3
            /var/rootdata/sshd-usb.sh >/dev/null 2>&1 || true
            sleep 4
            /var/rootdata/sshd-usb.sh >/dev/null 2>&1 || true
        fi
    fi
fi

# 2. Mark Term49 installed (libslog2 runs as non-root and cannot write to 0755 /var/rootdata)
#    and silence Hub root notification on subsequent boots
if [ ! -e /var/rootdata/term49.installed ] && ls -d /apps/*Term49* >/dev/null 2>&1; then
    touch /var/rootdata/term49.installed 2>/dev/null || true
    chmod 644 /var/rootdata/term49.installed 2>/dev/null || true
    log "marked Term49 installed"
fi
if [ ! -e /var/rootdata/run.silent ]; then
    touch /var/rootdata/run.silent 2>/dev/null || true
    chmod 644 /var/rootdata/run.silent 2>/dev/null || true
fi

# 2b. Set Do Not Disturb (mode::alertsoff) once on fresh flash unless user changed it later
if [ ! -e /var/rootdata/.dnd_applied ] && [ -e /pps/services/notify/settings/global ]; then
    print "mode::alertsoff\nmodeid::alertsoff" >> /pps/services/notify/settings/global 2>/dev/null || true
    cat /pps/.flush >/dev/null 2>&1 || true
    touch /var/rootdata/.dnd_applied 2>/dev/null || true
    chmod 644 /var/rootdata/.dnd_applied 2>/dev/null || true
    log "set default Do Not Disturb (mode::alertsoff)"
fi

# 3. Stop extra dead BlackBerry cloud daemons not in stock stop.services
for svc in bbauthengine bbsanity; do
    for p in $(pidin -F "%a %A" 2>/dev/null | awk -v s="$svc" '$0 ~ s && !/awk/ {print $1}'); do
        kill "$p" 2>/dev/null || true
    done
done

# 4. Re-assert Amazon auto-reinstall blocker (0-byte 0444 guards in /var/android/)
if [ -e /var/rootdata/block.amazon ]; then
    for amz in com.amazon.venezia com.amazon.mShop.android; do
        p="/var/android/$amz"
        if [ -d "$p" ]; then
            rm -rf "$p" 2>/dev/null || true
        fi
        if [ ! -f "$p" ]; then
            : > "$p" 2>/dev/null || true
        fi
        chown 0:0 "$p" 2>/dev/null || true
        chmod 444 "$p" 2>/dev/null || true
    done
    log "enforced Amazon reinstall blocker"
fi

# 5. Trust AL Browser binaries & libs on every boot (RAM-only PathTrust)
if [ -x /proc/boot/pathtrust ]; then
    if [ -d /var/albrowser ]; then
        for f in /var/albrowser/bin/* /var/albrowser/lib/*.so* /var/albrowser/lib/gio/modules/*.so /var/albrowser/lib/gstreamer-1.0/*.so; do
            if [ -f "$f" ] && [ ! -L "$f" ]; then
                /proc/boot/pathtrust !"$f" 2>/dev/null || true
            fi
        done
    fi
    for f in /apps/com.afterlife.browser.*/native/al-launcher \
             /apps/io.github.xiazy.term51.*/native/term51 \
             /apps/io.github.xiazy.term51.*/native/busybox/busybox \
             /apps/io.github.xiazy.term51.*/native/dropbear/dropbearmulti; do
        [ -f "$f" ] && /proc/boot/pathtrust !"$f" 2>/dev/null || true
    done
    [ -f /var/rootdata/libtls12_unlock.so ] && /proc/boot/pathtrust !/var/rootdata/libtls12_unlock.so 2>/dev/null || true
fi

# 6. Bootstrap + apply native BB10 OpenSSL CA RAM overlay (/etc/openssl/certs -> /var/rootdata/native-cacerts)
MOZ_CA=/var/rootdata/mozilla-cacerts
if [ -d "$MOZ_CA" ] && ls "$MOZ_CA"/*.0 >/dev/null 2>&1; then
    if [ ! -d /var/rootdata/native-cacerts ] && [ -d /etc/openssl/certs ] && [ ! -L /etc/openssl/certs ]; then
        mkdir -p /var/rootdata/orig-backup/native-cacerts /var/rootdata/native-cacerts
        for f in /etc/openssl/certs/*; do
            [ -f "$f" ] && cp -f "$f" /var/rootdata/orig-backup/native-cacerts/ 2>/dev/null || true
        done
        cp -f "$MOZ_CA"/*.0 /var/rootdata/native-cacerts/ 2>/dev/null || true
        chown -R 0:0 /var/rootdata/native-cacerts 2>/dev/null || true
        chmod 755 /var/rootdata/native-cacerts 2>/dev/null || true
        chmod 644 /var/rootdata/native-cacerts/* 2>/dev/null || true
        log "bootstrapped /var/rootdata/native-cacerts from baked Mozilla CAs"
    fi
fi
if [ -d /var/rootdata/native-cacerts ] && ls /var/rootdata/native-cacerts/*.0 >/dev/null 2>&1; then
    ln -sPf /var/rootdata/native-cacerts /etc/openssl/certs
    log "applied native BB10 OpenSSL CA RAM overlay"
fi

# 7. Bootstrap + apply Android 4.3 RAM overlays (clean SHA-1 2026 Mozilla CAs + TLS 1.2/JarUtils init.cfg) without touching /apps on disk
APP=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns
USER_CA=/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/misc/keychain/cacerts-added
NEED_ANDROID_RESTART=0

if [ -d "$MOZ_CA" ] && ls "$MOZ_CA"/*.0 >/dev/null 2>&1; then
    if [ ! -d /var/rootdata/cacerts ] && [ -d "$APP/native/system/etc/security/cacerts" ] && [ ! -L "$APP/native/system/etc/security/cacerts" ]; then
        mkdir -p /var/rootdata/orig-backup /var/rootdata/cacerts
        [ ! -f /var/rootdata/orig-backup/android-cacerts.tar ] && tar -cf /var/rootdata/orig-backup/android-cacerts.tar -C "$APP/native/system/etc/security/cacerts" . 2>/dev/null || true
        cp -f "$MOZ_CA"/*.0 /var/rootdata/cacerts/ 2>/dev/null || true
        chown -R 89:10011 /var/rootdata/cacerts 2>/dev/null || true
        chmod 755 /var/rootdata/cacerts 2>/dev/null || true
        chmod 644 /var/rootdata/cacerts/*.0 2>/dev/null || true
        log "bootstrapped /var/rootdata/cacerts from baked Mozilla CAs"
    fi
    if [ -d /accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata ] && [ ! -f "$USER_CA/4042bcee.0" ]; then
        mkdir -p "$USER_CA"
        cp -f "$MOZ_CA"/*.0 "$USER_CA/" 2>/dev/null || true
        chown -R 810:810 "$USER_CA" 2>/dev/null || true
        chmod 755 "$USER_CA" 2>/dev/null || true
        chmod 644 "$USER_CA"/*.0 2>/dev/null || true
        log "bootstrapped Android cacerts-added from baked Mozilla CAs"
    fi
fi

if [ -f /var/rootdata/libtls12_unlock.so ] && [ ! -f /var/rootdata/init.cfg ] && [ -f "$APP/native/init.cfg" ] && [ ! -L "$APP/native/init.cfg" ]; then
    mkdir -p /var/rootdata/orig-backup
    [ ! -f /var/rootdata/orig-backup/init.cfg ] && cp -p "$APP/native/init.cfg" /var/rootdata/orig-backup/init.cfg 2>/dev/null || true
    awk '
        /^service zygote / { in_z=1 }
        in_z && /^$/ {
            print "    setenv LD_PRELOAD /var/rootdata/libtls12_unlock.so"
            in_z=0
        }
        { print }
    ' "$APP/native/init.cfg" > /var/rootdata/init.cfg.tmp && mv /var/rootdata/init.cfg.tmp /var/rootdata/init.cfg
    chown 89:10011 /var/rootdata/init.cfg 2>/dev/null || true
    chmod 644 /var/rootdata/init.cfg 2>/dev/null || true
    log "bootstrapped /var/rootdata/init.cfg for baked libtls12_unlock.so"
fi

ANDROID_WAS_ACTIVE=0
if [ "$(ls -ld /proc/[0-9]*/as 2>/dev/null | grep -c ' android_')" -gt 0 ] || grep -qE "state::(initializing|running)" /pps/services/android/status 2>/dev/null; then
    ANDROID_WAS_ACTIVE=1
fi

if [ -d /var/rootdata/cacerts ] && ls /var/rootdata/cacerts/*.0 >/dev/null 2>&1; then
    if [ ! -L "$APP/native/system/etc/security/cacerts" ]; then
        ln -sPf /var/rootdata/cacerts "$APP/native/system/etc/security/cacerts"
        [ "$ANDROID_WAS_ACTIVE" -eq 1 ] && NEED_ANDROID_RESTART=1
        log "applied Android system cacerts RAM overlay"
    fi
fi

if [ -f /var/rootdata/init.cfg ] && [ -f /var/rootdata/libtls12_unlock.so ]; then
    if [ ! -L "$APP/native/init.cfg" ]; then
        ln -sPf /var/rootdata/init.cfg "$APP/native/init.cfg"
        [ "$ANDROID_WAS_ACTIVE" -eq 1 ] && NEED_ANDROID_RESTART=1
        log "applied Android init.cfg TLS 1.2 RAM overlay"
    fi
    zpid=$(pidin -F "%a %A" 2>/dev/null | awk '/zygote/ && !/awk/ {print $1; exit}')
    if [ -n "$zpid" ] && ! pidin -p "$zpid" mem 2>/dev/null | grep -q "libtls12_unlock.so"; then
        NEED_ANDROID_RESTART=1
    fi
fi

if [ "$NEED_ANDROID_RESTART" -eq 1 ] && [ "$NO_RESTART" -eq 0 ]; then
    # Wait for Android runtime to finish initializing before restarting it cleanly
    w=0
    while [ "$w" -lt 45 ]; do
        grep -q "state::running" /pps/services/android/status 2>/dev/null && break
        sleep 2
        w=$((w + 2))
    done
    # Re-check: if zygote already booted with our shim after symlinks were placed, skip restart
    zpid=$(pidin -F "%a %A" 2>/dev/null | awk '/zygote/ && !/awk/ {print $1; exit}')
    if [ -n "$zpid" ] && pidin -p "$zpid" mem 2>/dev/null | grep -q "libtls12_unlock.so" && grep -q "state::running" /pps/services/android/status 2>/dev/null; then
        log "Android runtime already running with libtls12_unlock.so (zygote=$zpid); skipping restart"
    else
        log "restarting Android runtime so zygote loads TLS 1.2 shim + CAs"
        # NEVER write "shrink:-20" to /dev/android/lowmemorykiller: it makes LMK kill
        # every process with oom_adj >= -20 (incl. system_server) and crashes the runtime.
        tries=0
        while [ "$tries" -lt 8 ] && [ "$(ls -ld /proc/[0-9]*/as 2>/dev/null | grep -c ' android_')" -gt 0 ]; do
            # Only skip killing if BB10 already finished auto-respawning a healthy runtime
            zpid=$(pidin -F "%a %A" 2>/dev/null | awk '/zygote/ && !/awk/ {print $1; exit}')
            if [ -n "$zpid" ] && pidin -p "$zpid" mem 2>/dev/null | grep -q "libtls12_unlock.so" && grep -q "state::running" /pps/services/android/status 2>/dev/null; then
                log "Android runtime auto-respawned cleanly with libtls12_unlock.so (zygote=$zpid)"
                break
            fi
            sleep 1
            for proc in init shrimp lowmemorykiller android_resmgr epolld logd binder; do
                slay -f "$proc" 2>/dev/null || true
            done
            for p in $(pidin -F "%a %A" 2>/dev/null | awk '/zygote|system_server|servicemanager|mediaserver|surfaceflinger|epolld|installd/ && !/awk/ {print $1}'); do
                kill -9 "$p" 2>/dev/null || true
            done
            sleep 2
            tries=$((tries + 1))
        done

        # A crashed runtime leaves a stale state::initializing PPS; launcher refuses a
        # fresh msg::start until it is removed. Delete it so android_launcher reinitializes.
        zpid=$(pidin -F "%a %A" 2>/dev/null | awk '/zygote/ && !/awk/ {print $1; exit}')
        if [ -z "$zpid" ]; then
            rm -f /pps/services/android/status
            sleep 1
        fi
        if ! grep -q "state::running" /pps/services/android/status 2>/dev/null || [ -z "$zpid" ]; then
            print "msg::start\ndat::sys.android.gYABgKAOw1czN6neiAT72SGO.ns,ORIENTATION=0\nid::afterlife_tls" >> /pps/services/launcher/control 2>/dev/null || true
        fi

        # Wait for restarted Android runtime to reach state::running; retry once if wedged
        w=0
        retried=0
        while [ "$w" -lt 45 ]; do
            zpid=$(pidin -F "%a %A" 2>/dev/null | awk '/zygote/ && !/awk/ {print $1; exit}')
            if [ -n "$zpid" ] && grep -q "state::running" /pps/services/android/status 2>/dev/null; then
                log "Android runtime back up in ${w}s (zygote=$zpid)"
                break
            fi
            if [ "$w" -eq 25 ] && [ "$retried" -eq 0 ] && [ -z "$zpid" ]; then
                retried=1
                log "WARN: Android runtime did not start after 25s; resetting PPS status and retrying"
                rm -f /pps/services/android/status
                sleep 1
                print "msg::start\ndat::sys.android.gYABgKAOw1czN6neiAT72SGO.ns,ORIENTATION=0\nid::afterlife_tls_retry" >> /pps/services/launcher/control 2>/dev/null || true
            fi
            sleep 1
            w=$((w + 1))
        done
    fi
fi

# 8. Disable third-party Android 4.3 BOOT_COMPLETED receivers so unused user apps never
#    pre-boot into RAM (persists in package-restrictions.xml; skips already-disabled in <20 ms).
(
    w=0
    while [ "$w" -lt 45 ]; do
        grep -q "state::running" /pps/services/android/status 2>/dev/null && break
        sleep 2
        w=$((w + 2))
    done
    grep -q "state::running" /pps/services/android/status 2>/dev/null || exit 0
    PR_XML=/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/system/users/0/package-restrictions.xml
    USER_BOOT_COMPS=$(on -u 810:10011 /bin/sh -c '
        export LD_LIBRARY_PATH=/system/lib:/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/lib
        export ANDROID_ROOT=/system ANDROID_DATA=/data
        /system/bin/dumpsys package resolvers 2>/dev/null
    ' | awk '
        /android\.intent\.action\.BOOT_COMPLETED:/ { in_boot=1; next }
        in_boot && /^      [^ ]/ { in_boot=0 }
        in_boot && NF >= 2 {
            comp = $2
            if (comp ~ /^android\// || comp ~ /^com\.android\./ || comp ~ /^com\.qnx\./ || comp ~ /^com\.rim\./) next
            if (comp ~ /\//) print comp
        }
    ' | sort -u)
    for comp in $USER_BOOT_COMPS; do
        pkg=$(echo "$comp" | cut -d'/' -f1)
        cls=$(echo "$comp" | cut -d'/' -f2)
        case "$cls" in
            .*) cls="${pkg}${cls}" ;;
        esac
        if [ -r "$PR_XML" ] && awk -v p="$pkg" -v c="$cls" '
            index($0, "<pkg name=\"" p "\"") > 0 { in_pkg=1; in_dis=0; next }
            in_pkg && index($0, "</pkg>") > 0 { in_pkg=0; in_dis=0 }
            in_pkg && index($0, "<disabled-components>") > 0 { in_dis=1; next }
            in_pkg && index($0, "</disabled-components>") > 0 { in_dis=0 }
            in_dis && index($0, "name=\"" c "\"") > 0 { found=1; exit 0 }
            END { exit(found ? 0 : 1) }
        ' "$PR_XML"; then
            continue
        fi
        on -u 810:10011 /bin/sh -c "
            export LD_LIBRARY_PATH=/system/lib:/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/lib
            export ANDROID_ROOT=/system ANDROID_DATA=/data CLASSPATH=/system/framework/pm.jar
            export BOOTCLASSPATH=/system/framework/core.jar:/system/framework/core-junit.jar:/system/framework/bouncycastle.jar:/system/framework/ext.jar:/system/framework/framework.jar:/system/framework/telephony-common.jar:/system/framework/voip-common.jar:/system/framework/mms-common.jar:/system/framework/android.policy.jar:/system/framework/services.jar:/system/framework/apache-xml.jar
            /system/bin/app_process /system/bin com.android.commands.pm.Pm disable '$comp' >/dev/null 2>&1
        " || true
        if ! on -u 810:10011 /bin/sh -c '
            export LD_LIBRARY_PATH=/system/lib:/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/lib
            export ANDROID_ROOT=/system ANDROID_DATA=/data
            /system/bin/dumpsys window windows 2>/dev/null
        ' | grep -E "mCurrentFocus|mFocusedApp" | grep -q "$pkg"; then
            on -u 810:10011 /bin/sh -c "
                export LD_LIBRARY_PATH=/system/lib:/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/lib
                export ANDROID_ROOT=/system ANDROID_DATA=/data CLASSPATH=/system/framework/am.jar
                export BOOTCLASSPATH=/system/framework/core.jar:/system/framework/core-junit.jar:/system/framework/bouncycastle.jar:/system/framework/ext.jar:/system/framework/framework.jar:/system/framework/telephony-common.jar:/system/framework/voip-common.jar:/system/framework/mms-common.jar:/system/framework/android.policy.jar:/system/framework/services.jar:/system/framework/apache-xml.jar
                /system/bin/app_process /system/bin com.android.commands.am.Am force-stop '$pkg' >/dev/null 2>&1
            " || true
        fi
        log "disabled user BOOT_COMPLETED receiver: $comp"
    done
) </dev/null >/dev/null 2>&1 &

# First-boot AL Browser activation (present only in baked full-flash images)
if [ -x /var/rootdata/firstboot-albrowser.sh ] && [ ! -f /var/rootdata/al-browser.baked.done ]; then
    ( /var/rootdata/firstboot-albrowser.sh ) </dev/null >/dev/null 2>&1 &
fi

touch "$DONE"
log "=== afterlife-v4-init finished ==="
