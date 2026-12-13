#!/bin/sh
# Wrapper around common/scripts/sync-time.sh (default host: bb10).
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
exec "$HERE/../../common/scripts/sync-time.sh" "${1:-bb10}"
