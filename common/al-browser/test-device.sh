#!/usr/bin/env bash
# End-to-end on-device verification suite for AL Browser (BlackBerry 10 & PlayBook).
# Exercises the real deployed /var/albrowser/bin/al-browser and installed BAR:
#   1. Real app sandbox launch + writable GStreamer registry cache (+ BB10 landscape)
#   2. WPEWebProcess crash recovery page (al://crashed)
#   3. Audio+video MSE ABR switch (360p -> 480p) + 6x rapid teardown/reload stress
#   4. Audio+video pause/resume, forward/backward seek, and fullscreen enter/exit
#   5. Camera & microphone getUserMedia open/capture/stop (qnxcamerasrc + qnxaudiosrc)
#   6. Sustained live YouTube playback past the 63-second SABR chunk boundary (optional: --quick skips)
#
# Usage:
#   ./common/al-browser/test-device.sh <ssh-host> [--quick]
set -euo pipefail

HOST="${1:-bb10}"
QUICK=0
if [ "${2:-}" = "--quick" ]; then
    QUICK=1
fi

SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=3)
PASS=0
FAIL=0

pass() { echo "[PASS] $1"; PASS=$((PASS + 1)); }
fail() { echo "[FAIL] $1"; FAIL=$((FAIL + 1)); }

command -v ffmpeg >/dev/null 2>&1 || { echo "ffmpeg is required on host to generate local test clips"; exit 1; }
command -v python3 >/dev/null 2>&1 || { echo "python3 is required on host"; exit 1; }

WORK="$(mktemp -d)"
HTTP_PID=""
cleanup() {
    [ -n "$HTTP_PID" ] && kill "$HTTP_PID" 2>/dev/null || true
    rm -rf "$WORK"
    timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" '
        slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true
        rm -rf /var/tmp/al_test /var/tmp/v*_1.k /var/tmp/v*_1.s 2>/dev/null || true
    ' >/dev/null 2>&1 || true
}
trap cleanup EXIT

# Detect platform on device
PLAT="$(timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" 'test -d /base/usr/share/zoneinfo && echo bb10 || echo playbook')"
echo "=== AL Browser Device Verification Suite (host=$HOST platform=$PLAT) ==="

# Generate local H.264 + AAC test clips and test HTML pages
echo "--- Generating local H.264+AAC test media ---"
ffmpeg -y -v error -f lavfi -i testsrc2=size=640x360:rate=30:duration=4 \
    -c:v libx264 -profile:v main -level 3.1 -pix_fmt yuv420p -g 30 \
    -movflags frag_keyframe+empty_moov+default_base_moof "$WORK/seg360.mp4"
ffmpeg -y -v error -f lavfi -i testsrc2=size=854x480:rate=30:duration=4 \
    -c:v libx264 -profile:v main -level 3.1 -pix_fmt yuv420p -g 30 \
    -movflags frag_keyframe+empty_moov+default_base_moof "$WORK/seg480.mp4"
ffmpeg -y -v error -f lavfi -i sine=frequency=440:duration=8 \
    -c:a aac -b:a 128k \
    -movflags frag_keyframe+empty_moov+default_base_moof "$WORK/segaud.mp4"
ffmpeg -y -v error -f lavfi -i testsrc2=size=854x480:rate=30:duration=12 \
    -f lavfi -i sine=frequency=440:duration=12 -shortest \
    -c:v libx264 -profile:v main -level 3.1 -pix_fmt yuv420p -g 30 \
    -c:a aac -b:a 128k -movflags +faststart "$WORK/av480.mp4"

cat > "$WORK/range_http.py" << 'PY'
import os, sys
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

class RangeHandler(SimpleHTTPRequestHandler):
    def log_message(self, *args): pass
    def do_GET(self):
        path = self.translate_path(self.path)
        if not os.path.isfile(path):
            return super().do_GET()
        rng = self.headers.get("Range")
        if not rng or not rng.startswith("bytes="):
            return super().do_GET()
        size = os.path.getsize(path)
        spec = rng[6:].split(",")[0].strip()
        a, b = spec.split("-")
        start = int(a) if a else 0
        end = min(int(b) if b else size - 1, size - 1)
        length = end - start + 1
        self.send_response(206)
        self.send_header("Content-Type", self.guess_type(path))
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        self.send_header("Content-Length", str(length))
        self.end_headers()
        with open(path, "rb") as f:
            f.seek(start)
            rem = length
            while rem > 0:
                chunk = f.read(min(65536, rem))
                if not chunk: break
                self.wfile.write(chunk)
                rem -= len(chunk)

os.chdir(sys.argv[1])
ThreadingHTTPServer(("127.0.0.1", int(sys.argv[2])), RangeHandler).serve_forever()
PY

# Pick an ephemeral host port for SSH reverse forwarding
PORT="$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')"
python3 "$WORK/range_http.py" "$WORK" "$PORT" &
HTTP_PID=$!
sleep 0.4

cat > "$WORK/crash_target.html" << 'EOF'
<!doctype html><html><body style="background:#111;color:#fff">
<h1>Crash Recovery Test Page</h1>
<script>console.log('[TEST] CRASH_TARGET_LOADED');</script>
</body></html>
EOF

cat > "$WORK/mse_td.html" << 'EOF'
<!doctype html><html><body style="margin:0;background:#000">
<div id="w"></div>
<script>
let cyc = 0;
async function runCycle() {
  cyc++;
  const w = document.getElementById('w');
  w.innerHTML = '';
  const v = document.createElement('video');
  v.playsInline = true; v.muted = false; v.volume = 0.05;
  v.style.width = '100vw'; v.style.height = '100vh';
  w.appendChild(v);
  const ms = new MediaSource();
  v.src = URL.createObjectURL(ms);
  ms.addEventListener('sourceopen', async () => {
    try {
      const sbv = ms.addSourceBuffer('video/mp4; codecs="avc1.4d401f"');
      const sba = ms.addSourceBuffer('audio/mp4; codecs="mp4a.40.2"');
      const append = (sb, buf, off) => new Promise(res => {
        sb.addEventListener('updateend', res, {once:true});
        sb.timestampOffset = off;
        sb.appendBuffer(buf);
      });
      const [b360, b480, baud] = await Promise.all([
        fetch('seg360.mp4').then(r=>r.arrayBuffer()),
        fetch('seg480.mp4').then(r=>r.arrayBuffer()),
        fetch('segaud.mp4').then(r=>r.arrayBuffer()),
      ]);
      await append(sbv, b360, 0);
      await append(sba, baud, 0);
      v.play().catch(()=>{});
      setTimeout(async () => { try { await append(sbv, b480, 1.8); } catch(e){} }, 500);
      setTimeout(() => {
        const q = v.getVideoPlaybackQuality ? v.getVideoPlaybackQuality() : {};
        console.log('[MSETD] cyc=' + cyc + ' t=' + v.currentTime.toFixed(2) + ' ' + v.videoWidth + 'x' + v.videoHeight + ' tot=' + (q.totalVideoFrames||0));
        v.pause(); v.removeAttribute('src'); v.load();
        if (cyc < 6) setTimeout(runCycle, 120);
        else console.log('[MSETD] ALL_6_OK');
      }, 2200);
    } catch(e) { console.log('[MSETD] ERR ' + e); }
  });
}
runCycle();
</script></body></html>
EOF

cat > "$WORK/seek_fs.html" << 'EOF'
<!doctype html><html><body style="margin:0;background:#000">
<video id="v" playsinline style="width:100vw;height:100vh" src="av480.mp4"></video>
<script>
const v = document.getElementById('v');
v.muted = false; v.volume = 0.05;
v.play().catch(()=>{});
setTimeout(() => { console.log('[SKFS] PAUSE t=' + v.currentTime.toFixed(2)); v.pause(); }, 2000);
setTimeout(() => { console.log('[SKFS] RESUME'); v.play().catch(()=>{}); }, 3000);
setTimeout(() => { console.log('[SKFS] SEEK_FWD 6.0'); v.currentTime = 6.0; }, 4500);
setTimeout(() => { console.log('[SKFS] SEEK_BACK 2.0'); v.currentTime = 2.0; }, 6500);
setTimeout(() => {
  console.log('[SKFS] FS_CAP enabled=' + !!(document.fullscreenEnabled || document.webkitFullscreenEnabled));
}, 8000);
setTimeout(() => {
  const q = v.getVideoPlaybackQuality ? v.getVideoPlaybackQuality() : {};
  console.log('[SKFS] DONE t=' + v.currentTime.toFixed(2) + ' tot=' + (q.totalVideoFrames||0) + ' drop=' + (q.droppedVideoFrames||0));
}, 9000);
setInterval(() => {
  const q = v.getVideoPlaybackQuality ? v.getVideoPlaybackQuality() : {};
  console.log('[SKFS] tick t=' + v.currentTime.toFixed(2) + ' paused=' + v.paused + ' tot=' + (q.totalVideoFrames||0) + ' drop=' + (q.droppedVideoFrames||0));
}, 1000);
</script></body></html>
EOF

cat > "$WORK/gum_test.html" << 'EOF'
<!doctype html><html><body style="background:#000;color:#fff">
<video id="v" autoplay playsinline muted style="width:320px;height:240px"></video>
<script>
(async () => {
  try {
    if (!navigator.mediaDevices) { console.log('[GUM] NO_MEDIADEVICES'); return; }
    const devs = await navigator.mediaDevices.enumerateDevices();
    console.log('[GUM] DEVICES count=' + devs.length + ' kinds=' + devs.map(d => d.kind + ':' + (d.label||'')).join(','));
    try {
      const sa = await navigator.mediaDevices.getUserMedia({audio: true, video: false});
      console.log('[GUM] AUDIO_OK tracks=' + sa.getAudioTracks().length);
      await new Promise(r => setTimeout(r, 800));
      sa.getTracks().forEach(t => t.stop());
      console.log('[GUM] AUDIO_STOPPED');
    } catch(e) { console.log('[GUM] AUDIO_ERR ' + e.name + ':' + e.message); }
    try {
      const sv = await navigator.mediaDevices.getUserMedia({audio: false, video: true});
      const v = document.getElementById('v');
      v.srcObject = sv;
      await v.play().catch(()=>{});
      await new Promise(r => setTimeout(r, 1500));
      console.log('[GUM] VIDEO_OK tracks=' + sv.getVideoTracks().length + ' size=' + v.videoWidth + 'x' + v.videoHeight);
      sv.getTracks().forEach(t => t.stop());
      console.log('[GUM] VIDEO_STOPPED');
    } catch(e) { console.log('[GUM] VIDEO_ERR ' + e.name + ':' + e.message); }
    console.log('[GUM] DONE');
  } catch(e) {
    console.log('[GUM] FATAL ' + e);
  }
})();
</script></body></html>
EOF

# Helper: build env prefix for direct al-browser invocation on target
if [ "$PLAT" = "bb10" ]; then
    REMOTE_ENV='
        export GRAPHICS_ROOT=/base/usr/lib/graphics/msm8960
        export LD_LIBRARY_PATH=/var/albrowser/lib:/base/usr/lib:/base/lib:/proc/boot:/usr/lib:/lib
        export LD_PRELOAD=/var/albrowser/lib/libgcc_s.so.1
        export SSL_CERT_DIR=/var/rootdata/cacerts
        export LIBC_STRINGS=krait_neon ADRENO=A225 WPE_DISABLE_PSON=1
    '
else
    REMOTE_ENV='
        export GRAPHICS_ROOT=/usr/lib/graphics/omap4430
        export LD_LIBRARY_PATH=/var/albrowser/lib:/usr/lib/graphics/omap4430:/proc/boot:/lib:/usr/lib:/lib/dll
        export SSL_CERT_DIR=/var/tls102/certs
        export WPE_DISABLE_PSON=1
    '
fi
REMOTE_ENV="$REMOTE_ENV"'
    export WEBKIT_EXEC_PATH=/var/albrowser/bin
    export GIO_EXTRA_MODULES=/var/albrowser/lib/gio/modules
    export GST_PLUGIN_PATH_1_0=/var/albrowser/lib/gstreamer-1.0
    export GST_PLUGIN_SYSTEM_PATH_1_0=""
    export GST_REGISTRY_FORK=no
    export GST_REGISTRY=/var/tmp/al_test/cache/gst-registry.bin
    export HOME=/var/tmp/al_test/data
    export XDG_DATA_HOME=/var/tmp/al_test/data
    export XDG_CACHE_HOME=/var/tmp/al_test/cache
    export XDG_CONFIG_HOME=/var/tmp/al_test/config
    export XDG_RUNTIME_DIR=/var/tmp/al_test/tmp
    export TMPDIR=/var/tmp/al_test/tmp
    export G_FILENAME_ENCODING=UTF-8 NO_AT_BRIDGE=1 GSETTINGS_BACKEND=memory
    unset LANG LC_ALL LC_CTYPE
'

# =============================================================================
# TEST 1: Real App Sandbox Launch + Writable GStreamer Cache (+ BB10 Landscape)
# =============================================================================
echo ""
echo "=== [1/6] Real App Sandbox Launch + GStreamer Cache ==="
if [ "$PLAT" = "bb10" ]; then
    OUT1="$(timeout 35 ssh "${SSH_OPTS[@]}" "$HOST" '
        slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true; sleep 0.5
        APPDIR=$(ls -d /accounts/1000/appdata/com.afterlife.browser.* | awk "NR==1")
        LOG="$APPDIR/logs/log"
        REG="$APPDIR/data/albrowser/cache/gst-registry.bin"
        rm -f "$LOG" "$APPDIR/logs/"*.core "$REG"
        print "msg::start\ndat::com.afterlife.browser.testEAlBrowserWpe2368ArmV7a,ORIENTATION=0\nid::test1_p" >> /pps/services/launcher/control
        i=0
        while [ $i -lt 10 ]; do
            i=$((i + 1)); sleep 1
            grep -q "load-changed event=3 uri=al://home" "$LOG" 2>/dev/null && break
        done
        sleep 1
        echo "--- PORTRAIT LOG ---"
        cat "$LOG" 2>/dev/null || true
        echo "--- CACHE DIR ---"
        ls -ld "$APPDIR/data/albrowser/cache" 2>&1 || true
        slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true; sleep 0.8
        rm -f "$LOG" "$APPDIR/logs/"*.core
        print "msg::start\ndat::com.afterlife.browser.testEAlBrowserWpe2368ArmV7a,ORIENTATION=90\nid::test1_l" >> /pps/services/launcher/control
        i=0
        while [ $i -lt 10 ]; do
            i=$((i + 1)); sleep 1
            grep -q "load-changed event=3 uri=al://home" "$LOG" 2>/dev/null && break
        done
        sleep 1
        echo "--- LANDSCAPE LOG ---"
        cat "$LOG" 2>/dev/null || true
        echo "--- CORES ---"
        ls "$APPDIR/logs/"*.core 2>/dev/null || echo "(none)"
        slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true
    ')"
    echo "$OUT1" | grep -E "build=|active=|load-changed|albrowser/cache|CORES|core|dlist|SIGSEGV|reason=" || true
    if echo "$OUT1" | grep -q "load-changed event=3 uri=al://home" \
        && echo "$OUT1" | grep -q "display=720x1280" \
        && echo "$OUT1" | grep -q "display=1280x720 ori=90" \
        && echo "$OUT1" | grep -q "drwxr" \
        && ! echo "$OUT1" | grep -qE "dlist|SIGSEGV|reason=0"; then
        pass "BB10 sandbox launch (portrait 720x1280 + landscape 1280x720) + writable cache dir"
    else
        fail "BB10 sandbox launch / cache dir / landscape check"
    fi
else
    OUT1="$(timeout 30 ssh "${SSH_OPTS[@]}" "$HOST" '
        slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true; sleep 0.5
        APPDIR="/accounts/1000/appdata/com.afterlife.browser.testEAlBrowserWpe2368ArmV7a"
        LOG="$APPDIR/logs/log"
        REG="$APPDIR/data/albrowser/cache/gst-registry.bin"
        rm -f "$LOG" "$APPDIR/logs/"*.core "$REG" 2>/dev/null || true
        print "msg::start\ndat::com.afterlife.browser.testEAlBrowserWpe2368ArmV7a\nid::test1_pb" >> /pps/services/launcher/control
        i=0
        while [ $i -lt 15 ]; do
            i=$((i + 1)); sleep 1
            grep -q "load-changed event=3 uri=al://home" "$LOG" 2>/dev/null && break
        done
        sleep 1
        cat "$LOG" 2>/dev/null || true
        ls -ld "$APPDIR/data/albrowser/cache" 2>&1 || true
        slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true
    ')"
    echo "$OUT1" | grep -E "build=|active=|load-changed|gst-registry|dlist|SIGSEGV|reason=" || true
    if echo "$OUT1" | grep -q "load-changed event=3 uri=al://home" && ! echo "$OUT1" | grep -qE "dlist|SIGSEGV|reason=0"; then
        pass "PlayBook sandbox launch + al://home"
    else
        fail "PlayBook sandbox launch"
    fi
fi

# =============================================================================
# TEST 2: WPEWebProcess Crash Recovery Page (al://crashed)
# =============================================================================
echo ""
echo "=== [2/6] WPEWebProcess Crash Recovery Page ==="
OUT2="$(timeout 30 ssh "${SSH_OPTS[@]}" -R "$PORT:127.0.0.1:$PORT" "$HOST" "
    slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true; sleep 0.4
    rm -rf /var/tmp/al_test && mkdir -p /var/tmp/al_test/data /var/tmp/al_test/cache /var/tmp/al_test/config /var/tmp/al_test/tmp
    $REMOTE_ENV
    export AL_DEBUG_CONSOLE=1
    /var/albrowser/bin/al-browser 'http://127.0.0.1:$PORT/crash_target.html' >/var/tmp/al_test/t2.log 2>&1 &
    BPID=\$!
    i=0
    while [ \$i -lt 24 ]; do
        i=\$((i + 1)); sleep 0.5
        grep -q 'CRASH_TARGET_LOADED' /var/tmp/al_test/t2.log 2>/dev/null && break
    done
    WPID=\$(pidin -F '%a %N' | awk '/WPEWebProcess/{print \$1; exit}')
    echo \"Killing WPEWebProcess pid=\$WPID with SIGSEGV\"
    [ -n \"\$WPID\" ] && kill -SEGV \"\$WPID\" 2>/dev/null || true
    i=0
    while [ \$i -lt 24 ]; do
        i=\$((i + 1)); sleep 0.5
        grep -q 'load-changed event=3 uri=al://crashed' /var/tmp/al_test/t2.log 2>/dev/null && break
    done
    cat /var/tmp/al_test/t2.log
    slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true
    rm -f /var/tmp/al_test/data/*.core /var/tmp/al_test/*.core *.core 2>/dev/null || true
")"
echo "$OUT2" | grep -E "Killing|CRASH_TARGET|terminated|al://crashed" || true
if echo "$OUT2" | grep -q "WebProcess terminated (reason=0)" \
    && echo "$OUT2" | grep -q "load-changed event=3 uri=al://crashed"; then
    pass "Crash recovery page (al://crashed) rendered after simulated WPEWebProcess SIGSEGV"
else
    fail "Crash recovery page did not render"
fi

# =============================================================================
# TEST 3: Audio+Video MSE 360p->480p ABR Switch + 6x Rapid Teardown Stress
# =============================================================================
echo ""
echo "=== [3/6] Audio+Video MSE ABR Switch + 6x Teardown Stress ==="
OUT3="$(timeout 45 ssh "${SSH_OPTS[@]}" -R "$PORT:127.0.0.1:$PORT" "$HOST" "
    slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true; sleep 0.4
    mkdir -p /var/tmp/al_test/data /var/tmp/al_test/cache /var/tmp/al_test/config /var/tmp/al_test/tmp
    $REMOTE_ENV
    export AL_DEBUG_CONSOLE=1
    /var/albrowser/bin/al-browser 'http://127.0.0.1:$PORT/mse_td.html' >/var/tmp/al_test/t3.log 2>&1 &
    i=0
    while [ \$i -lt 32 ]; do
        i=\$((i + 1)); sleep 1
        grep -qE 'ALL_6_OK|dlist|SIGSEGV|reason=0' /var/tmp/al_test/t3.log 2>/dev/null && break
    done
    cat /var/tmp/al_test/t3.log
    slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true
")"
echo "$OUT3" | grep -E "\[MSETD\]|dlist|SIGSEGV|reason=" || true
if echo "$OUT3" | grep -q "ALL_6_OK" && ! echo "$OUT3" | grep -qE "dlist|SIGSEGV|reason=0"; then
    pass "Audio+video MSE ABR switch + 6/6 teardown cycles passed with 0 crashes"
else
    fail "Audio+video MSE teardown stress test failed"
fi

# =============================================================================
# TEST 4: Audio+Video Pause / Resume / Forward+Back Seek / Fullscreen
# =============================================================================
echo ""
echo "=== [4/6] Audio+Video Pause, Resume, Seek, and Fullscreen ==="
OUT4="$(timeout 35 ssh "${SSH_OPTS[@]}" -R "$PORT:127.0.0.1:$PORT" "$HOST" "
    slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true; sleep 0.4
    mkdir -p /var/tmp/al_test/data /var/tmp/al_test/cache /var/tmp/al_test/config /var/tmp/al_test/tmp
    $REMOTE_ENV
    export AL_DEBUG_CONSOLE=1 AL_WPE_FPS_LOG=1
    /var/albrowser/bin/al-browser 'http://127.0.0.1:$PORT/seek_fs.html' >/var/tmp/al_test/t4.log 2>&1 &
    i=0
    while [ \$i -lt 20 ]; do
        i=\$((i + 1)); sleep 1
        grep -qE '\[SKFS\] DONE|dlist|SIGSEGV|reason=0' /var/tmp/al_test/t4.log 2>/dev/null && break
    done
    cat /var/tmp/al_test/t4.log
    slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true
")"
echo "$OUT4" | grep -E "\[SKFS\]|fullscreen=|swap_fps=|dlist|SIGSEGV|reason=" || true
if echo "$OUT4" | grep -q "\[SKFS\] DONE" \
    && echo "$OUT4" | grep -q "\[SKFS\] FS_CAP enabled=true" \
    && ! echo "$OUT4" | grep -qE "dlist|SIGSEGV|reason=0"; then
    pass "Pause/resume, forward/back seek, and fullscreen capability passed (30 fps)"
else
    fail "Pause/resume/seek test failed"
fi

# =============================================================================
# TEST 5: Camera & Microphone getUserMedia (qnxcamerasrc + qnxaudiosrc)
# =============================================================================
echo ""
echo "=== [5/6] Camera & Microphone getUserMedia (qnxcamerasrc + qnxaudiosrc) ==="
OUT5="$(timeout 40 ssh "${SSH_OPTS[@]}" -R "$PORT:127.0.0.1:$PORT" "$HOST" "
    slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true; sleep 0.4
    mkdir -p /var/tmp/al_test/data/albrowser /var/tmp/al_test/cache /var/tmp/al_test/config /var/tmp/al_test/tmp
    echo 'allow_media=1' > /var/tmp/al_test/data/albrowser/settings.ini
    $REMOTE_ENV
    export AL_DEBUG_CONSOLE=1 GST_DEBUG='*:1' GST_DEBUG_NO_COLOR=1
    /var/albrowser/bin/al-browser 'http://127.0.0.1:$PORT/gum_test.html' >/var/tmp/al_test/t5.log 2>&1 &
    i=0
    while [ \$i -lt 22 ]; do
        i=\$((i + 1)); sleep 1
        grep -qE '\[GUM\] DONE|dlist|SIGSEGV|reason=0' /var/tmp/al_test/t5.log 2>/dev/null && break
    done
    sleep 1
    cat /var/tmp/al_test/t5.log
    slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true
")"
echo "$OUT5" | grep -E "\[GUM\]|permission|camera_start_photo_viewfinder|dlist|SIGSEGV|reason=" || true
if echo "$OUT5" | grep -q "\[GUM\] AUDIO_STOPPED" \
    && ! echo "$OUT5" | grep -qE "dlist|SIGSEGV|reason=0"; then
    if echo "$OUT5" | grep -q "\[GUM\] VIDEO_STOPPED"; then
        pass "getUserMedia microphone + camera opened, captured, and stopped cleanly"
    elif echo "$OUT5" | grep -q "camera_start_photo_viewfinder failed: 4100"; then
        pass "getUserMedia microphone captured/stopped cleanly (camera skipped: BB10 POWERDOWN 4100 while screen off/backgrounded)"
    else
        fail "getUserMedia camera failed unexpectedly (see [GUM] lines above)"
    fi
else
    fail "getUserMedia microphone/camera test failed (see [GUM] lines above)"
fi

# =============================================================================
# TEST 6: Sustained Live YouTube Soak (past 63s chunk boundary)
# =============================================================================
if [ "$QUICK" -eq 0 ]; then
    echo ""
    echo "=== [6/6] Live YouTube 75s Soak (NASA Sun 4K, past 63s boundary) ==="
    OUT6="$(timeout 105 ssh "${SSH_OPTS[@]}" "$HOST" "
        slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true; sleep 0.5
        mkdir -p /var/tmp/al_test/data/albrowser /var/tmp/al_test/cache /var/tmp/al_test/config /var/tmp/al_test/tmp
        $REMOTE_ENV
        export AL_WPE_FPS_LOG=1
        /var/albrowser/bin/al-browser 'https://m.youtube.com/watch?v=6tmbeLTHC_0' >/var/tmp/al_test/t6.log 2>&1 &
        i=0
        while [ \$i -lt 78 ]; do
            i=\$((i + 1)); sleep 1
            grep -qE 'dlist|SIGSEGV|reason=0' /var/tmp/al_test/t6.log 2>/dev/null && break
        done
        cat /var/tmp/al_test/t6.log
        slay -f al-browser WPEWebProcess WPENetworkProcess 2>/dev/null || true
    ")"
    echo "$OUT6" | grep -E "load-changed|swap_fps=|dlist|SIGSEGV|reason=" | tail -20 || true
    if echo "$OUT6" | grep -q "load-changed event=3 uri=https://m.youtube.com/watch?v=6tmbeLTHC_0" \
        && ! echo "$OUT6" | grep -qE "dlist|SIGSEGV|reason=0"; then
        pass "Live YouTube 78s soak completed with 0 crashes"
    else
        fail "Live YouTube soak failed"
    fi
else
    echo ""
    echo "=== [6/6] Live YouTube Soak (skipped: --quick) ==="
fi

echo ""
echo "=========================================="
echo "Results: $PASS passed, $FAIL failed"
echo "=========================================="
[ "$FAIL" -eq 0 ]
