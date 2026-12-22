#!/bin/sh
# Start BB10 Android 4.3 runtime on a rooted PlayBook 2.1.0.1917.
# Keeps /apps and /base untouched; uses RAM-only QNX pathspace symlinks.

# Single-instance guard (on /var/tmp, NOT /tmp -> /dev/shmem which forbids mkdir)
# so concurrent launches can never stomp /dev/socket/zygote or double-boot Android 4.3.
LOCKDIR=/var/tmp/start-android43.lock
if ! mkdir "$LOCKDIR" 2>/dev/null; then
    if [ -f "$LOCKDIR/pid" ] && kill -0 "$(cat "$LOCKDIR/pid" 2>/dev/null)" 2>/dev/null; then
        exit 0
    fi
    rm -rf "$LOCKDIR" 2>/dev/null || true
    mkdir "$LOCKDIR" 2>/dev/null || exit 0
fi
echo $$ > "$LOCKDIR/pid"
trap 'rm -rf "$LOCKDIR" 2>/dev/null || true' EXIT

export LD_LIBRARY_PATH=/var/bb10rt/shims:/var/bb10rt/native/system/lib:/usr/lib/graphics/omap4430:/proc/boot:/lib:/usr/lib:/lib/dll
export PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin:/var/bb10rt/native/system/bin
export GRAPHICS_ROOT=/usr/lib/graphics/omap4430
export ANDROID_PLAYER_HOME=/var/bb10rt/phase2
export ANDROID_ROOT=/system
export ANDROID_DATA=/data

# 0. Self-heal permissions and phase2 asset symlinks that reset on fresh flash or cold boot
chmod 1777 /tmp 2>/dev/null
rm -f /tmp/android43_ready
echo "5|PREPARING RUNTIME..." > /tmp/android43_stage
chmod 666 /tmp/android43_stage
for sub in images system sbin scripts; do
    [ -e "/var/bb10rt/phase2/$sub" ] || ln -sf "/var/bb10rt/native/$sub" "/var/bb10rt/phase2/$sub" 2>/dev/null
done
for cfg in /var/bb10rt/phase2/*.cfg /var/bb10rt/native/*.cfg /var/bb10rt/native/system/build.cfg; do
    if [ -f "$cfg" ]; then
        chown 0:0 "$cfg" 2>/dev/null
        chmod 644 "$cfg" 2>/dev/null
    fi
done

# 1. Launch the PlayBook host window BAR if not already running
if ! pidin -F "%n" | grep -q "android43_host"; then
    cat <<EOF > /pps/system/navigator/control
msg::launchApp
id::43
dat::com.local.android43.testEAndroid43HostArmV7a001
EOF
    sleep 2
fi

# 2. Wire PlayBook audio, Wi-Fi, and camera PPS paths into QNX pathspace
/bin/ln -sPf /dev/snd/pcmC0D1p /dev/snd/defaultp
/bin/ln -sPf /dev/snd/pcmC0D0c /dev/snd/defaultc
/bin/ln -sPf /dev/snd/pcmC0D1p /dev/snd/default
/bin/ln -sPf /pps/services/networking/interfaces/ti0 /pps/services/networking/interfaces/wlan0
chmod 464 /pps/services/wifi/status 2>/dev/null
chmod 444 /pps/services/networking/status 2>/dev/null
touch /pps/services/android/camera 2>/dev/null
chmod 666 /pps/services/android/camera 2>/dev/null
chmod 666 /pps/services/geolocation/control 2>/dev/null
echo 'status:json:{"location_manager_location_on":true,"location_manager_location_gnss_on":true,"location_manager_battery_save_on":false}' > /pps/services/geolocation/status 2>/dev/null
chmod 666 /pps/services/geolocation/status 2>/dev/null
chmod 666 /pps/services/bluetooth/control /pps/services/bluetooth/settings /pps/services/bluetooth/status 2>/dev/null
chmod 777 /pps/services/bluetooth/remote_devices 2>/dev/null
# Bridge PlayBook battery PPS (/pps/services/power/battery) into BB10's BattMgr path
# so Android BatteryService posts sticky ACTION_BATTERY_CHANGED (needed by Open Camera, etc.)
mkdir -p /pps/services/BattMgr 2>/dev/null
PB_SOC=$(sed -n 's/^StateOfCharge:n://p' /pps/services/power/battery 2>/dev/null | sed -n '1p')
[ -n "$PB_SOC" ] || PB_SOC=85
PB_CHG="NOT_CHARGING"
if grep -qiE "Charging|USB|Wall" /pps/services/power/charger 2>/dev/null; then
    PB_CHG="PLUGGED"
fi
cat <<EOF > /pps/services/BattMgr/status 2>/dev/null
BatteryInfo:json:{"BatteryState":"READY","StateOfCharge":$PB_SOC}
ChargerInfo:json:{"ChargerState":"$PB_CHG"}
EOF
chmod 666 /pps/services/BattMgr/status 2>/dev/null

# 2b. Stop stock PlayBook Android 2.3 core if running (e.g. after tethered re-root)
if [ -x /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/scripts/kill-android-core.sh ]; then
    SYS_TGT=$(ls -ld /system 2>/dev/null || true)
    if pidin -F "%n" | grep -qE "lowmemorykiller|android_fsys" || { [ -e /dev/binder ] && ! echo "$SYS_TGT" | grep -q "/var/bb10rt/"; }; then
        echo "10|STOPPING STOCK ANDROID 2.3..." > /tmp/android43_stage
        chmod 666 /tmp/android43_stage
        /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/scripts/kill-android-core.sh >/dev/null 2>&1
        sleep 1
    fi
fi

# 3. Point /system and /data to staged Android 4.3 trees (RAM-only)
/bin/ln -sPf /var/bb10rt/native/system /system
/bin/ln -sPf /var/bb10rt/data /data

# 3b. Register PlayBook OMAP4430 IVA-HD Ducati hardware decoders in media_codecs.xml (idempotent)
#     and strip dead BB10 Qualcomm / broken TI Ducati entries so MediaCodecList does not probe them.
MC_XML=/var/bb10rt/native/system/etc/media_codecs.xml
if [ -f "$MC_XML" ] && [ -f /var/bb10rt/shims/libstagefrighthw.so ]; then
    [ -f "${MC_XML}.orig" ] || cp "$MC_XML" "${MC_XML}.orig"
    if grep -qE 'OMX\.qcom\.|OMX\.TI\.DUCATI1\.' "$MC_XML"; then
        awk '
            /<MediaCodec[[:space:]]+name="OMX\.(qcom|TI\.DUCATI1)\./ {
                if ($0 !~ /\/>/) skip = 1
                next
            }
            skip {
                if ($0 ~ /<\/MediaCodec>/) skip = 0
                next
            }
            { print }
        ' "$MC_XML" > "${MC_XML}.tmp" && mv "${MC_XML}.tmp" "$MC_XML"
    fi
    for entry in \
        "OMX.playbook.video.decoder.avc|video/avc" \
        "OMX.playbook.video.decoder.mpeg4|video/mp4v-es" \
        "OMX.playbook.video.decoder.h263|video/3gpp" \
        "OMX.playbook.video.decoder.mpeg2|video/mpeg2" \
        "OMX.playbook.video.decoder.vc1|video/wvc1,video/x-ms-wmv" \
        "OMX.playbook.video.decoder.vp9|video/x-vnd.on2.vp9" \
        "OMX.playbook.audio.decoder.opus|audio/opus"
    do
        cname=$(echo "$entry" | cut -d'|' -f1)
        cmimes=$(echo "$entry" | cut -d'|' -f2)
        if ! grep -q "$cname" "$MC_XML"; then
            awk -v cn="$cname" -v cms="$cmimes" '{
                print
                if (!done && $0 ~ /<Decoders>/) {
                    print "        <MediaCodec name=\"" cn "\" >"
                    n = split(cms, arr, ",")
                    for (i = 1; i <= n; i++) {
                        print "            <Type name=\"" arr[i] "\" />"
                    }
                    if (cn !~ /\.audio\./) {
                        print "            <Quirk name=\"requires-allocate-on-input-ports\" />"
                        print "            <Quirk name=\"requires-allocate-on-output-ports\" />"
                    }
                    print "        </MediaCodec>"
                    done = 1
                }
            }' "$MC_XML" > "${MC_XML}.tmp" && mv "${MC_XML}.tmp" "$MC_XML"
        fi
    done
fi

# 3c. Grant Android BLUETOOTH processes PlayBook's bt_remotedevices GID (301)
# so com.android.bluetooth can read remote device names/CoD/RSSI under /pps/services/bluetooth/remote_devices
PLAT_XML=/var/bb10rt/native/system/etc/permissions/platform.xml
if [ -f "$PLAT_XML" ] && ! grep -q 'gid="301"' "$PLAT_XML"; then
    [ -f "${PLAT_XML}.orig" ] || cp "$PLAT_XML" "${PLAT_XML}.orig"
    awk '{
        print
        if (!done && $0 ~ /permission\.BLUETOOTH"/) {
            print "        <group gid=\"301\" />"
            done = 1
        }
    }' "$PLAT_XML" > "${PLAT_XML}.tmp" && mv "${PLAT_XML}.tmp" "$PLAT_XML"
fi

# Ensure logs and writable app dirs exist
mkdir -p /var/bb10rt/logs
: > /var/bb10rt/logs/slog2.log
: > /var/bb10rt/logs/p2-logcat.txt
chmod 666 /var/bb10rt/logs/slog2.log /var/bb10rt/logs/p2-logcat.txt

# Preserve PlayBook's current speaker volume across Android AudioService startup
SAVED_SPK_VOL=$(sed -n 's/^output\.speaker\.volume:n://p' /pps/services/audio/status 2>/dev/null | sed -n '1p')

# Clear stale PPS android status so Zygote does not think system_server is already running
if [ -e /pps/services/android/status ]; then
    cat <<EOF > /pps/services/android/status
state::stopped
mode::stopped
EOF
fi

# Refresh /pps/services/clock/status datechange to the current QNX epoch before Android
# init starts so BB10's QNXSettingsSync never rewinds the system clock to an old
# timestamp left behind by a previous sync-time.sh run.
if [ -w /pps/services/clock/status ]; then
    NOW_EPOCH=$(date -u +%s 2>/dev/null || true)
    if [ -n "$NOW_EPOCH" ] && [ "$NOW_EPOCH" -gt 1700000000 ] 2>/dev/null; then
        echo "datechange::$NOW_EPOCH" >> /pps/services/clock/status 2>/dev/null || true
    fi
fi

# Auto-populate hide_backbar=1 in qnx_settings.db (app_settings table) for every
# installed package before SystemUI starts, reclaiming 47 px and preventing
# SGX 540 wsegl-screen.so NavigationBar resize crashes when switching apps.
QNX_DB=/var/bb10rt/data/data/com.android.systemui/databases/qnx_settings.db
if [ -x /base/usr/bin/python2.7 ] && [ -d /var/bb10rt/data/data ]; then
    mkdir -p /var/bb10rt/data/data/com.android.systemui/databases 2>/dev/null
    rm -f "${QNX_DB}-journal" 2>/dev/null
    /base/usr/bin/python2.7 - "$QNX_DB" <<'PY' 2>/dev/null || true
import os, sqlite3, sys
db = sys.argv[1]
con = sqlite3.connect(db)
con.execute("""CREATE TABLE IF NOT EXISTS app_settings (
    _id INTEGER PRIMARY KEY,
    application TEXT,
    hide_backbar INTEGER,
    onm_warning_displayed INTEGER,
    compat_tip_displayed INTEGER,
    UNIQUE (application) ON CONFLICT IGNORE)""")
pkgs = set(["com.local.pblauncher", "com.android.settings"])
for name in os.listdir("/var/bb10rt/data/data"):
    if "." in name and os.path.isdir("/var/bb10rt/data/data/" + name):
        pkgs.add(name)
for pkg in sorted(pkgs):
    con.execute(
        "INSERT OR REPLACE INTO app_settings (application, hide_backbar, onm_warning_displayed, compat_tip_displayed) VALUES (?, 1, 1, 1)",
        (pkg,),
    )
con.commit()
con.close()
PY
    chmod 666 "$QNX_DB" 2>/dev/null || true
fi

rm -f /tmp/android43_ready
echo "15|STARTING CORE DAEMONS..." > /tmp/android43_stage
chmod 666 /tmp/android43_stage

# Repair data-directory owners left as android_root by failed installd chown.
# Run under real QNX root before init, using Bionic's actual UID translation.
if [ -x /var/bb10rt/uid-owner-repair ]; then
    (umask 077; LD_PRELOAD=/var/bb10rt/shims/libbb10_compat.so.1 \
        /var/bb10rt/uid-owner-repair --apply > /var/bb10rt/uid-ownership.log 2>&1) ||
        echo "Warning: see /var/bb10rt/uid-ownership.log for ownership repair status"
fi

# 4. Start the 4 BB10 core daemons (lowmemorykiller intentionally omitted in standalone mode)
/var/bb10rt/bb10_exec /var/bb10rt/native/system/bin/android_resmgr </dev/null >/dev/null 2>&1 &
/var/bb10rt/bb10_exec /var/bb10rt/native/system/bin/epolld </dev/null >/dev/null 2>&1 &
/var/bb10rt/bb10_exec /var/bb10rt/native/system/bin/logd </dev/null >/dev/null 2>&1 &
/var/bb10rt/bb10_exec /var/bb10rt/native/system/bin/binder </dev/null >/dev/null 2>&1 &
sleep 2

echo "35|BOOTING FRAMEWORK..." > /tmp/android43_stage
chmod 666 /tmp/android43_stage

# 5. Start logcat, host command dispatcher (if not already running), and Android 4.3 init
/var/bb10rt/native/system/bin/logcat -v brief </dev/null >/var/bb10rt/logs/p2-logcat.txt 2>&1 &
if [ -x /var/bb10rt/android43_ctl ] && ! pidin -F "%n" | grep -q "android43_ctl"; then
    /var/bb10rt/android43_ctl </dev/null >/dev/null 2>&1 &
fi
LD_PRELOAD=/var/bb10rt/shims/libbb10_compat.so.1 /var/bb10rt/bb10_exec /var/bb10rt/native/system/bin/init </dev/null >/var/bb10rt/logs/init-p2.log 2>&1 &

# 6. Wait for boot (up to 150s so dexopt + QNXSettingsSync finish before timezone sync)
# Stream honest stage updates to /tmp/android43_stage as Android 4.3 advances.
i=0
STAGE_SENT=0
while [ $i -lt 150 ]; do
    if grep -q "Boot is finished" /var/bb10rt/logs/p2-logcat.txt 2>/dev/null; then
        break
    fi
    if [ "$STAGE_SENT" -lt 3 ] && grep -q "Running dexopt on:" /var/bb10rt/logs/p2-logcat.txt 2>/dev/null; then
        echo "72|OPTIMIZING APPS..." > /tmp/android43_stage
        chmod 666 /tmp/android43_stage
        STAGE_SENT=3
    elif [ "$STAGE_SENT" -lt 2 ] && grep -q "Package Manager" /var/bb10rt/logs/p2-logcat.txt 2>/dev/null; then
        echo "60|SCANNING APPS..." > /tmp/android43_stage
        chmod 666 /tmp/android43_stage
        STAGE_SENT=2
    elif [ "$STAGE_SENT" -lt 1 ] && grep -q "Entered the Android system server" /var/bb10rt/logs/p2-logcat.txt 2>/dev/null; then
        echo "48|STARTING SERVICES..." > /tmp/android43_stage
        chmod 666 /tmp/android43_stage
        STAGE_SENT=1
    fi
    sleep 1
    i=$((i + 1))
done
echo "85|SYNCING CLOCK AND DISPLAY..." > /tmp/android43_stage
chmod 666 /tmp/android43_stage
sleep 2

# 7. Map PlayBook's timezone to a canonical Android tzdata ID. BB10's QNXSettingsSync
# pushes the raw POSIX string (e.g. EST05EDT04,M3.2.0/2,M11.1.0/2) from
# /pps/services/clock/status, which Java TimeZone rejects and falls back to UTC.
AND_TZ=""
if [ -r /var/bb10rt/timezone ]; then
    AND_TZ=$(sed -n '1s/\r//g;1p' /var/bb10rt/timezone 2>/dev/null)
fi
if [ -z "$AND_TZ" ]; then
    PB_TZ=""
    if [ -r /pps/services/clock/status ]; then
        PB_TZ=$(sed -n 's/^timezonechange:[^:]*://p' /pps/services/clock/status | sed -n '1p')
    fi
    case "$PB_TZ" in
        EST05EDT*|EST5EDT*) AND_TZ="America/New_York" ;;
        CST06CDT*|CST6CDT*) AND_TZ="America/Chicago" ;;
        MST07MDT*|MST7MDT*) AND_TZ="America/Denver" ;;
        PST08PDT*|PST8PDT*) AND_TZ="America/Los_Angeles" ;;
        EST05|EST5)         AND_TZ="EST" ;;
        MST07|MST7)         AND_TZ="MST" ;;
        HST*)               AND_TZ="Pacific/Honolulu" ;;
        CET*)               AND_TZ="Europe/Berlin" ;;
        EET*)               AND_TZ="Europe/Athens" ;;
        WET*)               AND_TZ="Europe/London" ;;
        MET*)               AND_TZ="MET" ;;
        UTC*|GMT*)          AND_TZ="UTC" ;;
        *)
            OFF=$(date +%z 2>/dev/null)
            SIGN=$(echo "$OFF" | sed 's/^\([+-]\).*/\1/')
            HRS=$(echo "$OFF" | sed 's/^[+-]0*\([0-9][0-9]*\)..$/\1/')
            MINS=$(echo "$OFF" | sed 's/^[+-]..\([0-9][0-9]\)$/\1/')
            if [ "$MINS" = "00" ] && [ -n "$HRS" ]; then
                if [ "$HRS" = "0" ]; then
                    AND_TZ="UTC"
                elif [ "$SIGN" = "-" ]; then
                    AND_TZ="Etc/GMT+$HRS"
                elif [ "$SIGN" = "+" ]; then
                    AND_TZ="Etc/GMT-$HRS"
                fi
            fi
            ;;
    esac
fi
# Wake display and open PBLauncher FIRST so no slow/hung broadcast receiver can ever
# leave SurfaceFlinger asleep on a black screen. Never send keyevent 26 twice rapidly
# (KEYCODE_POWER is a toggle and can put the screen back to sleep).
if /var/bb10rt/a43 /system/bin/dumpsys power 2>/dev/null | grep -q "mScreenOn=false"; then
    /var/bb10rt/a43 input keyevent 26 >/dev/null 2>&1 || true
    sleep 2
fi
if [ -n "$AND_TZ" ]; then
    /var/bb10rt/a43 /system/bin/setprop persist.sys.timezone "$AND_TZ" >/dev/null 2>&1 || true
fi
echo "95|OPENING HOME..." > /tmp/android43_stage
chmod 666 /tmp/android43_stage
/var/bb10rt/a43 am start -n com.local.pblauncher/.LauncherActivity >/dev/null 2>&1 || true
# Wait until PBLauncher has actually drawn its first frame before lifting the boot splash
w=0
while [ $w -lt 15 ]; do
    if grep -q "Displayed com.local.pblauncher/.LauncherActivity" /var/bb10rt/logs/p2-logcat.txt 2>/dev/null; then
        break
    fi
    sleep 1
    w=$((w + 1))
done
if /var/bb10rt/a43 /system/bin/dumpsys power 2>/dev/null | grep -q "mScreenOn=false"; then
    /var/bb10rt/a43 input keyevent 26 >/dev/null 2>&1 || true
    sleep 1
fi
echo "100|READY" > /tmp/android43_stage
echo "1" > /tmp/android43_ready
chmod 666 /tmp/android43_stage /tmp/android43_ready
if [ -n "$SAVED_SPK_VOL" ] && [ -w /pps/services/audio/control ]; then
    cat <<EOF >> /pps/services/audio/control
msg::set_output_level
id::restore_vol
dat:json:{"name":"speaker","level":$SAVED_SPK_VOL}
EOF
fi

# Run non-critical post-boot broadcasts/cleanup asynchronously with hard 15s caps so
# a slow receiver (e.g. F-Droid BOOT_COMPLETED scan) can never block Android 4.3 startup.
(
    run_capped() {
        "$@" >/dev/null 2>&1 &
        _cpid=$!
        _w=0
        while [ "$_w" -lt 15 ]; do
            kill -0 "$_cpid" 2>/dev/null || return 0
            sleep 1
            _w=$((_w + 1))
        done
        kill -9 "$_cpid" 2>/dev/null || true
    }
    if [ -n "$AND_TZ" ]; then
        run_capped /var/bb10rt/a43 am broadcast -a android.intent.action.TIMEZONE_CHANGED --es time-zone "$AND_TZ"
    fi
    # Leave BB10 background daemon mode so PPSBatteryStateMonitor flushes sticky ACTION_BATTERY_CHANGED
    run_capped /var/bb10rt/a43 am broadcast -a com.qnx.android.intent.action.AP_MODE --ez daemon false
    # Route ACTION_VIEW_DOWNLOADS and ACTION_INSTALL_PACKAGE/UNINSTALL_PACKAGE to clean-room PBLauncher activities
    run_capped /var/bb10rt/a43 pm disable com.android.providers.downloads.ui
    run_capped /var/bb10rt/a43 pm disable com.android.packageinstaller
    # Disable user-app BOOT_COMPLETED receivers so third-party apps never pre-boot into 1 GB RAM
    # (persists in package-restrictions.xml; already-disabled components are skipped in <15 ms).
    PR_XML=/var/bb10rt/data/system/users/0/package-restrictions.xml
    USER_BOOT_COMPS=$(/var/bb10rt/a43 dumpsys package resolvers 2>/dev/null | awk '
        /android\.intent\.action\.BOOT_COMPLETED:/ { in_boot=1; next }
        in_boot && /^      [^ ]/ { in_boot=0 }
        in_boot && NF >= 2 {
            comp = $2
            if (comp ~ /^android\// || comp ~ /^com\.android\./ || comp ~ /^com\.qnx\./ || comp ~ /^com\.rim\./ || comp ~ /^com\.local\.pblauncher\//) next
            if (comp ~ /\//) print comp
        }
    ' | sort -u)
    for comp in $USER_BOOT_COMPS; do
        pkg=$(echo "$comp" | cut -d'/' -f1)
        cls=$(echo "$comp" | cut -d'/' -f2)
        case "$cls" in
            .*) cls="${pkg}${cls}" ;;
        esac
        # Skip if already disabled under this exact <pkg> block in package-restrictions.xml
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
        run_capped /var/bb10rt/a43 pm disable "$comp"
        if ! /var/bb10rt/a43 dumpsys window windows 2>/dev/null | grep -E "mCurrentFocus|mFocusedApp" | grep -q "$pkg"; then
            run_capped /var/bb10rt/a43 am force-stop "$pkg"
        fi
    done
    # Trim boot-cached background Android apps to keep 1 GB PlayBook RAM free for the active app
    for bgpkg in com.android.gallery3d com.android.musicfx com.android.defcontainer com.android.keychain com.android.contacts com.android.providers.contacts com.android.providers.calendar com.android.deskclock com.svox.pico; do
        run_capped /var/bb10rt/a43 am force-stop "$bgpkg"
    done
) </dev/null >/dev/null 2>&1 &
