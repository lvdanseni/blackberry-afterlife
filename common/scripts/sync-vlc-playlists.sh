#!/usr/bin/env bash
# Push curated VLC M3U playlists (common/vlc/*.m3u) to a connected BlackBerry 10
# phone or BlackBerry PlayBook over SSH so they appear under Movies (/sdcard/Movies)
# and VLC's Playlists/Browse views.
#
# Usage:
#   common/scripts/sync-vlc-playlists.sh [ssh-host]
#
# Examples:
#   common/scripts/sync-vlc-playlists.sh bb10
#   common/scripts/sync-vlc-playlists.sh playbook
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
PLAYLIST_DIR="$REPO_ROOT/common/vlc"

HOST="${1:-bb10}"
if [ "$HOST" = "-h" ] || [ "$HOST" = "--help" ]; then
    sed -n '2,11p' "$0" | sed 's/^# \{0,1\}//'
    exit 0
fi

SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2)
if [ -n "${BB10_SSH_CONTROL_PATH:-}" ]; then
    SSH_OPTS+=(-o "ControlPath=${BB10_SSH_CONTROL_PATH}")
fi

shopt -s nullglob
FILES=("$PLAYLIST_DIR"/*.m3u)
if [ "${#FILES[@]}" -eq 0 ]; then
    echo "ERROR: no .m3u files found in $PLAYLIST_DIR" >&2
    exit 1
fi

echo "=== 1. Detecting target videos directory on $HOST ==="
DETECT_OUT="$(timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" '
if [ -d /accounts/1000/shared/videos ]; then
    if [ -d /var/bb10rt ]; then
        echo "playbook /accounts/1000/shared/videos"
    else
        echo "bb10 /accounts/1000/shared/videos"
    fi
else
    echo "missing -"
fi
')"
DEVICE="$(echo "$DETECT_OUT" | awk '{print $1}')"
REMOTE_DIR="$(echo "$DETECT_OUT" | awk '{print $2}')"

if [ "$DEVICE" = "missing" ] || [ -z "$REMOTE_DIR" ]; then
    echo "ERROR: /accounts/1000/shared/videos not found on $HOST" >&2
    exit 1
fi
echo "  Detected $DEVICE ($REMOTE_DIR)"

echo ""
echo "=== 2. Uploading ${#FILES[@]} playlist(s) to $HOST:$REMOTE_DIR ==="
for f in "${FILES[@]}"; do
    base="$(basename "$f")"
    local_bytes="$(wc -c < "$f" | tr -d ' ')"
    timeout 20 scp -O "${SSH_OPTS[@]}" "$f" "${HOST}:${REMOTE_DIR}/${base}.new"
    remote_bytes="$(timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" "
set -e
mv -f '${REMOTE_DIR}/${base}.new' '${REMOTE_DIR}/${base}'
if [ '$DEVICE' = 'bb10' ]; then
    DIR_OWN=\$(ls -ldn '${REMOTE_DIR}' | awk '{print \$3 \":\" \$4}')
    chown \"\$DIR_OWN\" '${REMOTE_DIR}/${base}' 2>/dev/null || true
    chmod 664 '${REMOTE_DIR}/${base}'
else
    chmod 666 '${REMOTE_DIR}/${base}'
fi
ls -ln '${REMOTE_DIR}/${base}' | awk '{print \$5}'
" | tr -d ' \r\n')"
    if [ "$remote_bytes" != "$local_bytes" ]; then
        echo "ERROR: size mismatch for $base (local=$local_bytes, remote=$remote_bytes)" >&2
        exit 1
    fi
    echo "  OK: $base ($remote_bytes bytes)"
done

echo ""
echo "=== 3. Updating VLC prefs (disable auto_rescan + suppress tips) ==="
timeout 20 ssh "${SSH_OPTS[@]}" "$HOST" "
set -e
if [ '$DEVICE' = 'playbook' ]; then
    VLC_DIR='/var/bb10rt/data/data/org.videolan.vlc'
else
    VLC_DIR='/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/data/org.videolan.vlc'
fi
if [ ! -d \"\$VLC_DIR\" ]; then
    echo '  [SKIP] VLC data dir not found yet (open VLC once if needed).'
    exit 0
fi
for p in \$(pidin -F '%a %A' | awk '/org\.videolan\.vlc/ && !/awk/ {print \$1}'); do
    kill -9 \"\$p\" 2>/dev/null || true
done
mkdir -p \"\$VLC_DIR/shared_prefs\"
VLC_XML=\"\$VLC_DIR/shared_prefs/org.videolan.vlc_preferences.xml\"
if [ ! -f \"\$VLC_XML\" ]; then
    cat <<'EOF' > \"\$VLC_XML\"
<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\" ?>
<map>
    <string name=\"opengl\">0</string>
    <string name=\"hardware_acceleration\">1</string>
    <string name=\"custom_libvlc_options\">--gnutls-priorities=NORMAL:-CHACHA20-POLY1305</string>
    <int name=\"first_run\" value=\"13070105\" />
    <int name=\"video_hud_timeout_in_s\" value=\"8\" />
    <boolean name=\"onboarding_done\" value=\"true\" />
    <boolean name=\"app_onboarding_done\" value=\"true\" />
    <boolean name=\"auto_rescan\" value=\"false\" />
    <boolean name=\"enable_seek_buttons\" value=\"true\" />
    <boolean name=\"video_player_tips_shown\" value=\"true\" />
    <boolean name=\"audioplayer_tips_shown\" value=\"true\" />
    <boolean name=\"playlist_tips_shown\" value=\"true\" />
    <int name=\"pref_restore_video_tips_shown\" value=\"99\" />
    <boolean name=\"widgets_tips_shown\" value=\"true\" />
    <boolean name=\"pref_show_video_settings_disclaimer\" value=\"false\" />
</map>
EOF
else
    for ikv in pref_restore_video_tips_shown=99 video_hud_timeout_in_s=8; do
        k=\${ikv%%=*}
        v=\${ikv#*=}
        if grep -q \"name=\\\"\${k}\\\"\" \"\$VLC_XML\" 2>/dev/null; then
            sed \"s|<[a-z]* name=\\\"\${k}\\\"[^>]*/>|<int name=\\\"\${k}\\\" value=\\\"\${v}\\\" />|g\" \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
        else
            awk -v k=\"\$k\" -v v=\"\$v\" '/<\\/map>/ { printf \"    <int name=\\\"%s\\\" value=\\\"%s\\\" />\\n\", k, v } { print }' \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
        fi
    done
    for skv in opengl=0 hardware_acceleration=1 custom_libvlc_options=--gnutls-priorities=NORMAL:-CHACHA20-POLY1305; do
        k=\${skv%%=*}
        v=\${skv#*=}
        if grep -q \"name=\\\"\${k}\\\"\" \"\$VLC_XML\" 2>/dev/null; then
            sed \"s|<string name=\\\"\${k}\\\">[^<]*</string>|<string name=\\\"\${k}\\\">\${v}</string>|g\" \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
        else
            awk -v k=\"\$k\" -v v=\"\$v\" '/<\\/map>/ { printf \"    <string name=\\\"%s\\\">%s</string>\\n\", k, v } { print }' \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
        fi
    done
    for kv in auto_rescan=false enable_seek_buttons=true video_player_tips_shown=true audioplayer_tips_shown=true playlist_tips_shown=true widgets_tips_shown=true pref_show_video_settings_disclaimer=false onboarding_done=true app_onboarding_done=true; do
        k=\${kv%%=*}
        v=\${kv#*=}
        if grep -q \"name=\\\"\${k}\\\"\" \"\$VLC_XML\" 2>/dev/null; then
            sed \"s|<boolean name=\\\"\${k}\\\"[^>]*/>|<boolean name=\\\"\${k}\\\" value=\\\"\${v}\\\" />|g\" \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
        else
            awk -v k=\"\$k\" -v v=\"\$v\" '/<\\/map>/ { printf \"    <boolean name=\\\"%s\\\" value=\\\"%s\\\" />\\n\", k, v } { print }' \"\$VLC_XML\" > \"\${VLC_XML}.tmp\" && mv \"\${VLC_XML}.tmp\" \"\$VLC_XML\"
        fi
    done
fi
if [ '$DEVICE' = 'bb10' ]; then
    VLC_OWN=\$(ls -ldn \"\$VLC_DIR\" | awk '{print \$3 \":\" \$4}')
    chown -R \"\$VLC_OWN\" \"\$VLC_DIR/shared_prefs\" 2>/dev/null || true
    chmod 771 \"\$VLC_DIR/shared_prefs\" 2>/dev/null || true
    chmod 660 \"\$VLC_XML\" 2>/dev/null || true
else
    chmod 777 \"\$VLC_DIR/shared_prefs\" 2>/dev/null || true
    chmod 666 \"\$VLC_XML\" 2>/dev/null || true
fi
echo '  OK: VLC auto_rescan disabled and all playback/playlist/widget tips suppressed.'
"

echo ""
echo "Done: synced ${#FILES[@]} VLC playlist(s) to $HOST ($DEVICE, $REMOTE_DIR)."
echo "In VLC on the device: Browse -> Internal memory -> Movies (or refresh Playlists)."
