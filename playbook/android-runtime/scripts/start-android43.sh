#!/bin/sh
# Start BB10 Android 4.3 runtime on a rooted PlayBook 2.1.0.1917.
# Keeps /apps and /base untouched; uses RAM-only QNX pathspace symlinks.

export LD_LIBRARY_PATH=/var/bb10rt/shims:/var/bb10rt/native/system/lib:/usr/lib/graphics/omap4430:/proc/boot:/lib:/usr/lib:/lib/dll
export PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin:/var/bb10rt/native/system/bin
export GRAPHICS_ROOT=/usr/lib/graphics/omap4430
export ANDROID_PLAYER_HOME=/var/bb10rt/phase2
export ANDROID_ROOT=/system
export ANDROID_DATA=/data

# 1. Launch the PlayBook host window BAR if not already running
if ! pidin -F "%n" | grep -q "android43_host"; then
    cat <<EOF > /pps/system/navigator/control
msg::launchApp
id::43
dat::com.local.android43.testEAndroid43HostArmV7a001
EOF
    sleep 2
fi

# 2. Wire PlayBook audio and Wi-Fi PPS paths into QNX pathspace
/bin/ln -sPf /dev/snd/pcmC0D1p /dev/snd/defaultp
/bin/ln -sPf /dev/snd/pcmC0D0c /dev/snd/defaultc
/bin/ln -sPf /dev/snd/pcmC0D1p /dev/snd/default
/bin/ln -sPf /pps/services/networking/interfaces/ti0 /pps/services/networking/interfaces/wlan0
chmod 464 /pps/services/wifi/status 2>/dev/null
chmod 444 /pps/services/networking/status 2>/dev/null

# 3. Point /system and /data to staged Android 4.3 trees (RAM-only)
/bin/ln -sPf /var/bb10rt/native/system /system
/bin/ln -sPf /var/bb10rt/data /data

# Ensure logs and writable app dirs exist
mkdir -p /var/bb10rt/logs
: > /var/bb10rt/logs/slog2.log
: > /var/bb10rt/logs/p2-logcat.txt
chmod 666 /var/bb10rt/logs/slog2.log /var/bb10rt/logs/p2-logcat.txt

# Clear stale PPS android status so Zygote does not think system_server is already running
if [ -e /pps/services/android/status ]; then
    cat <<EOF > /pps/services/android/status
state::stopped
mode::stopped
EOF
fi

rm -f /tmp/android43_ready
echo "15|STARTING CORE DAEMONS..." > /tmp/android43_stage
chmod 666 /tmp/android43_stage

# 4. Start the 4 BB10 core daemons (lowmemorykiller intentionally omitted in standalone mode)
/var/bb10rt/bb10_exec /var/bb10rt/native/system/bin/android_resmgr </dev/null >/dev/null 2>&1 &
/var/bb10rt/bb10_exec /var/bb10rt/native/system/bin/epolld </dev/null >/dev/null 2>&1 &
/var/bb10rt/bb10_exec /var/bb10rt/native/system/bin/logd </dev/null >/dev/null 2>&1 &
/var/bb10rt/bb10_exec /var/bb10rt/native/system/bin/binder </dev/null >/dev/null 2>&1 &
sleep 2

echo "35|BOOTING ANDROID 4.3 FRAMEWORK..." > /tmp/android43_stage
chmod 666 /tmp/android43_stage

# 5. Start logcat, host command dispatcher (if not already running), and Android 4.3 init
/var/bb10rt/native/system/bin/logcat -v brief </dev/null >/var/bb10rt/logs/p2-logcat.txt 2>&1 &
if [ -x /var/bb10rt/android43_ctl ] && ! pidin -F "%n" | grep -q "android43_ctl"; then
    /var/bb10rt/android43_ctl </dev/null >/dev/null 2>&1 &
fi
LD_PRELOAD=/var/bb10rt/shims/libbb10_compat.so.1 /var/bb10rt/bb10_exec /var/bb10rt/native/system/bin/init </dev/null >/var/bb10rt/logs/init-p2.log 2>&1 &

# 6. Wait for boot, then wake Android PowerManager if it booted asleep
i=0
while [ $i -lt 65 ]; do
    if grep -q "Boot is finished" /var/bb10rt/logs/p2-logcat.txt 2>/dev/null; then
        break
    fi
    sleep 1
    i=$((i + 1))
done
echo "85|WAKING DISPLAY..." > /tmp/android43_stage
chmod 666 /tmp/android43_stage
sleep 3
if /var/bb10rt/a43 /system/bin/dumpsys power 2>/dev/null | grep -q "mScreenOn=false"; then
    /var/bb10rt/a43 input keyevent 26 >/dev/null 2>&1
fi
echo "95|OPENING ANDROID 4.3 HOME..." > /tmp/android43_stage
chmod 666 /tmp/android43_stage
/var/bb10rt/a43 am start -n com.local.pblauncher/.LauncherActivity >/dev/null 2>&1
sleep 2
echo "100|READY" > /tmp/android43_stage
echo "1" > /tmp/android43_ready
chmod 666 /tmp/android43_stage /tmp/android43_ready
