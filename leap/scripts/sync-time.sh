#!/bin/sh
# Sync a rooted BlackBerry Leap's clock and timezone from the host laptop over USB SSH.
# Adapts playbook/scripts/sync-time.sh for BB10 10.3.3, which uses canonical IANA timezone IDs
# (e.g. America/New_York) backed by /base/usr/share/zoneinfo rather than raw POSIX TZ strings.
# Usage: leap/scripts/sync-time.sh [host]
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

# 2. Current UTC time in QNX date(1) touch format (CCYYMMDDhhmm.SS) + epoch
UTC_STAMP=$(date -u +%Y%m%d%H%M.%S)
EPOCH_NOW=$(date -u +%s)

echo "Syncing $HOST to laptop time: $(date) (IANA=$IANA_TZ)"

ssh -o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 "$HOST" "
set -e
if [ ! -e '/base/usr/share/zoneinfo/$IANA_TZ' ]; then
    echo 'ERROR: timezone not found in /base/usr/share/zoneinfo/$IANA_TZ' >&2
    exit 1
fi
date -u '$UTC_STAMP' >/dev/null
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
echo 'Leap local time:' \$(TZ='$IANA_TZ' date)
echo 'Leap default date:' \$(date)
echo 'Leap UTC time:   ' \$(date -u)
echo 'Leap TIMEZONE:   ' \$(getconf TIMEZONE)
"
