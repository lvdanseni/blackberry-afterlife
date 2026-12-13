#!/bin/sh
# Wrapper around common/scripts/sync-time.sh (default host: playbook).
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
exec "$HERE/../../common/scripts/sync-time.sh" "${1:-playbook}"
