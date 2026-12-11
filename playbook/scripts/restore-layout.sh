#!/usr/bin/env bash
# Restore the user's saved PlayBook home-screen layout (5 dock + 11 single-page grid)
# and update /var/etc/default_dock and /var/etc/default_order as the persistent defaults.
# Requires root SSH (`ssh playbook`) and `playbook/layout/2026-10-03/`.
set -euo pipefail

LAYOUT_DIR="$(cd "$(dirname "$0")/../layout/2026-10-03" && pwd)"

scp -O "$LAYOUT_DIR/dock" "$LAYOUT_DIR/core.all" "$LAYOUT_DIR/catstate" "$LAYOUT_DIR/userapps" playbook:/tmp/

ssh -o BatchMode=yes playbook '
set -e
# 1. Update persistent default_dock and default_order (strip ",0" for default_dock)
sed "s/,0$//" /tmp/dock > /var/etc/default_dock
cp /tmp/core.all /var/etc/default_order
chmod 644 /var/etc/default_dock /var/etc/default_order

# 2. Stop navigator, launcher-secure, and SystemTray by exact PID
for pat in "sys.navigator" "launcher-secure" "SystemTray-app.xml"; do
    for p in $(pidin arg | awk "/$pat/ && !/awk/ {print \$1}"); do
        kill -9 "$p" 2>/dev/null || true
    done
done
sleep 1

# 3. Install saved navigator cache with exact apps:nto (89:0) ownership and 600 mode
NAV=/accounts/1000/appdata/sys.navigator/data
cp /tmp/dock "$NAV/dock"
cp /tmp/core.all "$NAV/core.all"
cp /tmp/catstate "$NAV/catstate"
cp /tmp/userapps "$NAV/userapps"
chown 89:0 "$NAV/dock" "$NAV/core.all" "$NAV/catstate" "$NAV/userapps"
chmod 600 "$NAV/dock" "$NAV/core.all" "$NAV/catstate" "$NAV/userapps"
rm -f /tmp/dock /tmp/core.all /tmp/catstate /tmp/userapps

# 4. Relaunch launcher-secure + sys.navigator with full graphics/PPS environment
/bin/sh /accounts/devuser/restart-launcher.sh
sleep 5
pidin arg | grep -E "navigator|launcher-secure|SystemTray|adl -runtime"
'
