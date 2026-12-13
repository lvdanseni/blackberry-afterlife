#!/usr/bin/env bash
# Restore the user's saved PlayBook home-screen layout (5 dock + 11 single-page grid),
# update /var/etc/default_dock and /var/etc/default_order as persistent defaults,
# install the Dev Mode and fast.com home-screen shortcuts (slots 12-13 on Page 1),
# and replace the Browser's default bookmarks with clean HTTPS bookmarks.
# Requires root SSH (`ssh playbook`) and `playbook/layout/`.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
LAYOUT_ROOT="$(cd "$SCRIPT_DIR/../layout" && pwd)"
LAYOUT_DIR="$LAYOUT_ROOT/2026-10-03"

scp -O "$LAYOUT_DIR/dock" "$LAYOUT_DIR/core.all" "$LAYOUT_DIR/catstate" "$LAYOUT_DIR/userapps" "$LAYOUT_ROOT/devmode-icon-86.png" "$LAYOUT_ROOT/fast-icon-86.png" playbook:/tmp/

ssh -o BatchMode=yes playbook '
set -e
# 1. Install offline Dev Mode redirect HTML + appworld:// -> sys.systemtray deep-link mapping
mkdir -p /accounts/1000/shared/misc
cat > /accounts/1000/shared/misc/devmode.html << "EOF"
<!doctype html>
<html><head><meta charset="utf-8"><title>Dev Mode</title>
<script>location.href="appworld://Security/DevelopmentMode";</script>
</head><body style="background:#111;color:#eee;font-family:sans-serif;text-align:center;padding-top:60px">
<p><a href="appworld://Security/DevelopmentMode" style="color:#4da6ff;font-size:36px">Open Development Mode</a></p>
</body></html>
EOF
chmod 644 /accounts/1000/shared/misc/devmode.html
print "sys.systemtray::settings://,appworld://" >> /pps/system/navigator/urls

# 2. Update persistent default_dock and default_order (include Dev Mode + fast.com on Page 0;
#    if AL Browser (or legacy PB Browser) is installed, place it as slot 1 in the dock before the stock Browser)
AL_APP="com.afterlife.browser.testEAlBrowserWpe2368ArmV7a"
PB_APP="com.local.pbbrowser.testEPbBrowserWpe2368ArmV7a"
DOCK_BROWSER=""
if [ -d "/apps/$AL_APP" ]; then
    DOCK_BROWSER="$AL_APP"
elif [ -d "/apps/$PB_APP" ]; then
    DOCK_BROWSER="$PB_APP"
fi
if [ -n "$DOCK_BROWSER" ]; then
    { echo "$DOCK_BROWSER"; sed "s/,0$//" /tmp/dock; } > /var/etc/default_dock
else
    sed "s/,0$//" /tmp/dock > /var/etc/default_dock
fi
cp /tmp/core.all /var/etc/default_order
A43_APP="com.local.android43.testEAndroid43HostArmV7a001"
if [ -d "/apps/$A43_APP" ]; then
    echo "$A43_APP,0" >> /var/etc/default_order
fi
echo "uri.nav.0001,0" >> /var/etc/default_order
echo "uri.nav.0002,0" >> /var/etc/default_order
chmod 644 /var/etc/default_dock /var/etc/default_order

# 3. Stop navigator, launcher-secure, and SystemTray by exact PID
for pat in "sys.navigator" "launcher-secure" "SystemTray-app.xml"; do
    for p in $(pidin arg | awk "/$pat/ && !/awk/ {print \$1}"); do
        kill -9 "$p" 2>/dev/null || true
    done
done
sleep 1

# 4. Install saved navigator cache + 86x86 shortcut icons with exact apps:nto (89:0) ownership
NAV=/accounts/1000/appdata/sys.navigator/data
if [ -n "$DOCK_BROWSER" ]; then
    { echo "$DOCK_BROWSER,0"; cat /tmp/dock; } > "$NAV/dock"
else
    cp /tmp/dock "$NAV/dock"
fi
cp /tmp/core.all "$NAV/core.all"
if [ -d "/apps/$A43_APP" ]; then
    echo "$A43_APP,0" >> "$NAV/core.all"
fi
echo "uri.nav.0001,0" >> "$NAV/core.all"
echo "uri.nav.0002,0" >> "$NAV/core.all"
cp /tmp/catstate "$NAV/catstate"
{
    cat /tmp/userapps
    echo "uri.nav.0001"
    echo "uri.nav.0002"
    [ -n "$DOCK_BROWSER" ] && echo "$DOCK_BROWSER" || true
    [ -d "/apps/$A43_APP" ] && echo "$A43_APP" || true
} | sort -u > "$NAV/userapps"
cp /tmp/devmode-icon-86.png "$NAV/uri.nav.0001.png"
cp /tmp/fast-icon-86.png "$NAV/uri.nav.0002.png"
chown 89:0 "$NAV/dock" "$NAV/core.all" "$NAV/catstate" "$NAV/userapps" "$NAV/uri.nav.0001.png" "$NAV/uri.nav.0002.png"
chmod 600 "$NAV/dock" "$NAV/core.all" "$NAV/catstate" "$NAV/userapps"
chmod 644 "$NAV/uri.nav.0001.png" "$NAV/uri.nav.0002.png"
rm -f /tmp/dock /tmp/core.all /tmp/catstate /tmp/userapps /tmp/devmode-icon-86.png /tmp/fast-icon-86.png

# 5. Register persistent uriapps shortcuts and flush PPS
print "uri.nav.0001::/accounts/1000/appdata/sys.navigator/data/uri.nav.0001.png,Dev Mode,core.all,file:///accounts/1000/shared/misc/devmode.html" > /pps/system/navigator/applications/uriapps
print "uri.nav.0002::/accounts/1000/appdata/sys.navigator/data/uri.nav.0002.png,fast.com,core.all,https://fast.com" >> /pps/system/navigator/applications/uriapps
cat /pps/.flush >/dev/null 2>&1 || true

# 6. Relaunch launcher-secure + sys.navigator with full graphics/PPS environment
/bin/sh /accounts/devuser/restart-launcher.sh
sleep 5
pidin arg | grep -E "navigator|launcher-secure|SystemTray|adl -runtime"
'

# 7. Update Browser bookmarks non-destructively (close Browser first!).
# Only removes the 9 stock default URLs and inserts our 4 defaults if missing;
# any bookmarks the user added themselves are preserved. If the Browser has never
# been opened yet after a fresh flash, initializes browser-v1.0.db with the exact schema.
BROWSER_DATA="/accounts/1000/appdata/sys.browser.gYABgJYFHAzbeFMPCCpYWBtHAm0/data"
TMPDB=$(mktemp /tmp/pb-browser-XXXXXX.db)
rm -f "$TMPDB"
if ssh -o BatchMode=yes playbook "test -f $BROWSER_DATA/browser-v1.0.db"; then
    scp -O "playbook:$BROWSER_DATA/browser-v1.0.db" "$TMPDB"
fi
python3 - "$TMPDB" <<'PY'
import sqlite3, sys
con = sqlite3.connect(sys.argv[1])
con.execute("""CREATE TABLE IF NOT EXISTS bookmarks (
    urlId INTEGER PRIMARY KEY AUTOINCREMENT,
    url TEXT UNIQUE NOT NULL,
    title TEXT,
    lastVisit INTEGER NOT NULL DEFAULT 0,
    visitCount INTEGER NOT NULL DEFAULT 1)""")
con.execute("""CREATE TABLE IF NOT EXISTS history (
    urlId INTEGER PRIMARY KEY AUTOINCREMENT,
    url TEXT UNIQUE NOT NULL,
    title TEXT,
    lastVisit INTEGER NOT NULL DEFAULT 0,
    visitCount INTEGER NOT NULL DEFAULT 1)""")

stock_urls = [
    "http://www.blackberry.com/bestof",
    "http://youtube.com",
    "http://mobileweb.ebay.com",
    "http://www.amazon.com/?tag=playbook-pc-us-20",
    "https://www.facebook.com",
    "http://www.yahoo.com",
    "http://google.com",
    "http://bing.com",
    "http://blackberry.com",
    "https://html5test.com",
]
con.executemany("DELETE FROM bookmarks WHERE url = ?", [(u,) for u in stock_urls])

for url, title in [
    ("https://www.google.com", "Google"),
    ("https://duckduckgo.com", "DuckDuckGo"),
    ("https://fast.com", "fast.com"),
    ("https://www.howsmyssl.com", "How's My SSL?"),
    ("https://en.wikipedia.org", "Wikipedia"),
    ("https://browserbench.org", "BrowserBench"),
]:
    con.execute(
        "INSERT OR IGNORE INTO bookmarks (url, title, lastVisit, visitCount) VALUES (?, ?, 0, 1)",
        (url, title),
    )
con.commit()
con.close()
PY
ssh -o BatchMode=yes playbook "mkdir -p $BROWSER_DATA"
scp -O "$TMPDB" "playbook:$BROWSER_DATA/browser-v1.0.db"
rm -f "$TMPDB"
ssh -o BatchMode=yes playbook "chown 100001000:10000 $BROWSER_DATA/browser-v1.0.db && chmod 644 $BROWSER_DATA/browser-v1.0.db"

# 8. Sync PlayBook clock and timezone to the host laptop.
"$SCRIPT_DIR/sync-time.sh" playbook
