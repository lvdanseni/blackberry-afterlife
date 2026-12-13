#!/bin/bash
# Headlessly install any Android .apk onto a rooted BlackBerry 10 device over SSH
# using BB10's native upd action::install_apk wrapper (same mechanism as barops.sh).
# Usage: leap/scripts/install-apk.sh <path/to/app.apk> <package_name> <main_activity> <display_name> [host]
# Example:
#   leap/scripts/install-apk.sh koreader.apk org.koreader.launcher org.koreader.launcher.MainActivity KOReader bb10
set -euo pipefail

if [ "$#" -lt 4 ]; then
    echo "Usage: $0 <apk-file> <package-name> <main-activity> <app-name> [ssh-host]" >&2
    exit 1
fi

APK="$1"
PKG="$2"
ACT="$3"
NAME="$4"
HOST="${5:-bb10}"

if [ ! -f "$APK" ]; then
    echo "ERROR: APK not found: $APK" >&2
    exit 1
fi

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

python3 - "$APK" "$PKG" "$ACT" "$NAME" "$STAGE" << 'PYEOF'
import base64, hashlib, os, shutil, struct, sys, zipfile

apk, pkg, act, name, stage_root = sys.argv[1:6]
stage = os.path.join(stage_root, pkg)
os.makedirs(os.path.join(stage, "META-INF"), exist_ok=True)
os.makedirs(os.path.join(stage, "android"), exist_ok=True)

def sha512_b64url(data):
    return base64.urlsafe_b64encode(hashlib.sha512(data).digest()).decode("ascii").rstrip("=")

def make_id(prefix, seed):
    h = base64.urlsafe_b64encode(hashlib.sha256(seed.encode()).digest()[:16]).decode("ascii").rstrip("=")
    return prefix + h

# Pick largest square launcher-sized PNG icons inside the APK
cand = {}
with zipfile.ZipFile(apk) as z:
    for n in z.namelist():
        if not n.endswith(".png") or n.endswith(".9.png"):
            continue
        d = z.read(n)
        if d[:8] != b"\x89PNG\r\n\x1a\n" or len(d) < 800:
            continue
        w, h = struct.unpack(">II", d[16:24])
        if w == h and w in (48, 72, 96, 144, 192):
            if w not in cand or len(d) > len(cand[w]):
                cand[w] = d

dpi_map = [(192, "480"), (144, "320"), (96, "240"), (72, "160"), (48, "120")]
icon_entries = []
assets = []
for sz, dpi in dpi_map:
    if sz in cand:
        rel = f"android/res/{dpi}/ic_launcher.png"
        full = os.path.join(stage, rel)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "wb") as f:
            f.write(cand[sz])
        icon_entries.append(f"{{{sz}x{sz}}}{rel}")
        assets.append((rel, sha512_b64url(cand[sz])))

apk_base = os.path.basename(apk)
apk_rel = f"android/{apk_base}"
shutil.copy2(apk, os.path.join(stage, apk_rel))
apk_sha = sha512_b64url(open(apk, "rb").read())
assets.append((apk_rel, apk_sha))

lines = [
    "Archive-Manifest-Version: 1.5",
    "Archive-Created-By: Embedded Apk2Bar version 1.0",
    "",
    f"Package-Author: {name}",
    f"Package-Author-Id: {make_id('andrA', pkg + ':author')}",
    f"Package-Name: {pkg}",
    f"Package-Description: {pkg}",
    f"Package-Id: {make_id('andrB', pkg)}",
    "Package-Version: 1.0.0.1",
    f"Package-Version-Id: {make_id('andrC', pkg + ':1.0.0.1')}",
    "Package-Type: application",
    "Package-Architecture: armle-v7",
    "",
    f"Application-Name: {name}",
    f"Application-Description: {name}",
    f"Application-Id: {make_id('andrD', pkg + ':app')}",
    "Application-Version: 1.0.0.1",
    f"Application-Version-Id: {make_id('andrE', pkg + ':1.0.0.1')}",
    "",
    f"Entry-Point-Name: {name}",
]
if icon_entries:
    lines.append("Entry-Point-Icon: " + ":".join(icon_entries))
lines += [
    "Entry-Point-Type: Qnx/Android",
    f"Entry-Point: android://{pkg}?activity-name={act}",
    "Entry-Point-User-Actions: access_shared,access_internet,play_audio,post_notification,set_audio_volume",
    "",
]
for rel, digest in assets:
    lines.append(f"Archive-Asset-Name: {rel}")
    lines.append(f"Archive-Asset-SHA-512-Digest: {digest}")
    lines.append("")

with open(os.path.join(stage, "META-INF", "MANIFEST.MF"), "wb") as f:
    f.write("\r\n".join(lines).encode("utf-8"))
PYEOF

echo "=== Streaming $PKG wrapper to $HOST:/var/android/$PKG ==="
tar -C "$STAGE" -cf - "$PKG" | ssh -o ConnectTimeout=5 -o ServerAliveInterval=5 "$HOST" "
set -e
rm -rf /var/android/$PKG
tar -xf - -C /var/android
chown -R android_system:upd /var/android/$PKG
chmod -R a+rX /var/android/$PKG
__upd << 'EOF'
JOB=/pps/system/installer/upd/current/job.${PKG}
rm -f \"\$JOB\"
print \"action::install_apk\npackage_location::/var/android/${PKG}\nextras::source::apk\n\" > \"\$JOB\"
i=0
while [ \"\$i\" -lt 60 ]; do
    if [ ! -e \"\$JOB\" ] || grep -q \"^result::\" \"\$JOB\" 2>/dev/null; then
        break
    fi
    sleep 1; i=\$((i+1))
done
[ -e \"\$JOB\" ] && cat \"\$JOB\" || true
rm -f \"\$JOB\"
EOF
rm -rf /var/android/$PKG
ls -ld /apps/${PKG}.*
"
