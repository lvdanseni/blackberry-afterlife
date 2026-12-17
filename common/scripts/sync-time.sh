#!/bin/sh
# Sync a rooted BlackBerry 10 phone or PlayBook's clock and timezone from the
# host Linux machine over SSH. Auto-detects BB10 (IANA zoneinfo) vs PlayBook
# (POSIX TZ string + /sbin/rtc).
# Usage: common/scripts/sync-time.sh [ssh-host]   (default: bb10)
set -eu

HOST="${1:-bb10}"

# 1. Read canonical IANA timezone ID from /etc/localtime symlink or timedatectl
IANA_TZ=""
if [ -L /etc/localtime ]; then
    REAL_TZ=$(readlink -f /etc/localtime 2>/dev/null || true)
    case "$REAL_TZ" in
        */zoneinfo/*) IANA_TZ="${REAL_TZ#*/zoneinfo/}" ;;
    esac
fi
if [ -z "$IANA_TZ" ] && command -v timedatectl >/dev/null 2>&1; then
    IANA_TZ=$(timedatectl show -p Timezone --value 2>/dev/null || true)
fi
: "${IANA_TZ:=UTC}"
case "$IANA_TZ" in
    US/Eastern)  IANA_TZ="America/New_York" ;;
    US/Central)  IANA_TZ="America/Chicago" ;;
    US/Mountain) IANA_TZ="America/Denver" ;;
    US/Pacific)  IANA_TZ="America/Los_Angeles" ;;
    US/Alaska)   IANA_TZ="America/Anchorage" ;;
    US/Hawaii)   IANA_TZ="Pacific/Honolulu" ;;
esac

# 2. Read POSIX TZ string from the tzfile footer (used by PlayBook Tablet OS 2.1)
POSIX_TZ=$(tail -n 1 /etc/localtime 2>/dev/null | tr -d '\r\n' || true)
if [ -z "$POSIX_TZ" ]; then
    POSIX_TZ="UTC0"
fi

# 3. Current UTC time in QNX date(1) touch format (CCYYMMDDhhmm.SS) + epoch
UTC_STAMP=$(date -u +%Y%m%d%H%M.%S)
EPOCH_NOW=$(date -u +%s)

echo "Syncing $HOST to host time: $(date) (IANA=$IANA_TZ, POSIX=$POSIX_TZ)"

SSH_OPTS="-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2"
[ -n "${BB10_SSH_CONTROL_PATH:-}" ] && SSH_OPTS="$SSH_OPTS -o ControlPath=${BB10_SSH_CONTROL_PATH}"

timeout 20 ssh $SSH_OPTS "$HOST" "
set -e
date -u '$UTC_STAMP' >/dev/null
if [ -d /base/usr/share/zoneinfo ]; then
    # BlackBerry 10 (QNX 8.0): uses canonical IANA timezone IDs
    if [ ! -e '/base/usr/share/zoneinfo/$IANA_TZ' ]; then
        echo 'ERROR: timezone not found in /base/usr/share/zoneinfo/$IANA_TZ' >&2
        exit 1
    fi
    setconf _CS_TIMEZONE '$IANA_TZ'
    print -r -- '_CS_TIMEZONE::$IANA_TZ' >> /pps/services/confstr/_CS_TIMEZONE
    print -r -- 'tzDatabaseId::$IANA_TZ' >> /pps/system/settings
    {
        print -r -- 'datechange::$EPOCH_NOW'
        print -r -- 'timezonechange::$IANA_TZ'
    } >> /pps/services/clock/status
    if [ -x /system/bin/setprop ]; then
        /system/bin/setprop persist.sys.timezone '$IANA_TZ' 2>/dev/null || true
    fi
    cat /pps/.flush >/dev/null 2>&1 || true
    echo 'BB10 local time:' \$(TZ='$IANA_TZ' date)
    echo 'BB10 UTC time:  ' \$(date -u)
    echo 'BB10 TIMEZONE:  ' \$(getconf TIMEZONE)
else
    # BlackBerry PlayBook (Tablet OS 2.1): uses POSIX TZ strings
    setconf _CS_TIMEZONE '$POSIX_TZ'
    echo '_CS_TIMEZONE::$POSIX_TZ' >> /pps/services/confstr/_CS_TIMEZONE
    if [ -d /var/bb10rt ]; then
        echo '$IANA_TZ' > /var/bb10rt/timezone
        chmod 644 /var/bb10rt/timezone
    fi
    {
        echo 'datechange::$EPOCH_NOW'
        echo 'timezonechange::$POSIX_TZ'
    } >> /pps/services/clock/status
    /sbin/rtc -s hw 2>/dev/null || true
    if [ -f /tmp/android43_ready ] && [ -x /var/bb10rt/a43 ]; then
        sleep 2
        /var/bb10rt/a43 /system/bin/setprop persist.sys.timezone '$IANA_TZ' 2>/dev/null || true
        /var/bb10rt/a43 am broadcast -a android.intent.action.TIMEZONE_CHANGED --es time-zone '$IANA_TZ' >/dev/null 2>&1 || true
    fi
    echo 'PlayBook local time:' \$(date)
    echo 'PlayBook UTC time:  ' \$(date -u)
    echo 'PlayBook TIMEZONE:  ' \$(getconf TIMEZONE)
fi
"
