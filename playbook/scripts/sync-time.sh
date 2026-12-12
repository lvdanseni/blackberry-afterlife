#!/bin/sh
# Sync the BlackBerry PlayBook's clock and timezone from the host laptop over SSH.
# Works with any laptop timezone: extracts the POSIX TZ rule from /etc/localtime,
# the canonical IANA zone ID, and the current UTC time.
set -eu

HOST="${1:-playbook}"

# 1. Read canonical IANA timezone ID from /etc/localtime symlink (e.g. America/New_York)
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

# 2. Read POSIX TZ string from the tzfile footer (e.g. EST5EDT,M3.2.0,M11.1.0)
POSIX_TZ=$(tail -n 1 /etc/localtime 2>/dev/null | tr -d '\r\n' || true)
if [ -z "$POSIX_TZ" ]; then
    POSIX_TZ="UTC0"
fi

# 3. Current UTC time in QNX date(1) touch format (CCYYMMDDhhmm.SS) + epoch
UTC_STAMP=$(date -u +%Y%m%d%H%M.%S)
EPOCH_NOW=$(date -u +%s)

echo "Syncing $HOST to laptop time: $(date) (IANA=$IANA_TZ, POSIX=$POSIX_TZ)"

ssh -o BatchMode=yes "$HOST" "
set -e
date -u '$UTC_STAMP' >/dev/null
setconf _CS_TIMEZONE '$POSIX_TZ'
echo '_CS_TIMEZONE::$POSIX_TZ' >> /pps/services/confstr/_CS_TIMEZONE
echo 'tzDatabaseId::$IANA_TZ' >> /pps/system/settings
{
    echo 'datechange::$EPOCH_NOW'
    echo 'timezonechange::$POSIX_TZ'
} >> /pps/services/clock/status
/sbin/rtc -s hw 2>/dev/null || true
echo 'PlayBook local time:' \$(date)
echo 'PlayBook UTC time:  ' \$(date -u)
echo 'PlayBook TIMEZONE:  ' \$(getconf TIMEZONE)
"
