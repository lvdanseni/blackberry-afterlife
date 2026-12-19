#!/bin/sh
# Stop BB10 Android 4.3 processes by exact PID and restore stock PlayBook 2.1 symlinks.
# Never touches launcher-secure or sys.navigator.

if [ "$1" = "--keep-ctl" ]; then
    PAT="bb10rt/native|android43_host|system/bin/app_process|system/bin/servicemanager|system/bin/mediaserver|system/bin/installd|system/bin/keystore|system/bin/logcat"
else
    PAT="bb10rt/native|bb10rt/android43_ctl|android43_host|system/bin/app_process|system/bin/servicemanager|system/bin/mediaserver|system/bin/installd|system/bin/keystore|system/bin/logcat"
fi

PIDS=$(pidin -F "%a %n" | grep -E "$PAT" | awk '{print $1}')
if [ -n "$PIDS" ]; then
    echo "Stopping Android 4.3 PIDs: $PIDS"
    kill $PIDS 2>/dev/null
    sleep 2
    kill -9 $PIDS 2>/dev/null
fi

rm -rf /var/tmp/start-android43.lock
rm -f /tmp/android43_group /tmp/android43_cmd /tmp/android43_cmd.tmp /tmp/android43_stop /tmp/android43_kb /tmp/android43_stage /tmp/android43_ready /tmp/android_core_started_by_player /pps/services/android/status
/bin/ln -sPf /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system /system
/bin/ln -sPf /accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data /data
echo "Restored stock PlayBook 2.1 /system and /data symlinks."
pidin -F "%a %n" | grep -E "launcher-secure|sys.navigator"
