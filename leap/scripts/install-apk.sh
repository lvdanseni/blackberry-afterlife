#!/usr/bin/env bash
# Headlessly install one or more Android .apk files onto a rooted BlackBerry 10
# device over SSH using BB10's native upd action::install_apk wrapper (same
# mechanism as /base/scripts/barops.sh).
#
# Automatically parses each APK's binary AndroidManifest.xml + resources.arsc
# to extract package name, main launcher activity, display name, launcher icons,
# and Android permissions (mapping CAMERA, RECORD_AUDIO, location, WAKE_LOCK,
# etc. to BB10 Entry-Point-User-Actions).
#
# Usage:
#   leap/scripts/install-apk.sh [--host HOST] [--reinstall] [--inspect] <app1.apk> [app2.apk ...]
#   leap/scripts/install-apk.sh <apk> <package_name> <main_activity> <display_name> [host]
#
# Options:
#   --host HOST   Target SSH host (default: bb10)
#   --reinstall   Uninstall any existing package with the same name first, then reinstall
#   --inspect     Parse manifest, icons, and BB10 permissions locally without touching the phone
#
# Examples:
#   leap/scripts/install-apk.sh leap/apks/net.sourceforge.opencamera_90.apk
#   leap/scripts/install-apk.sh --host bb10 vlc.apk koreader.apk opencamera.apk
#   leap/scripts/install-apk.sh --inspect leap/apks/*.apk
set -euo pipefail

HOST="bb10"
INSPECT=0
REINSTALL=0
OVERRIDE_PKG=""
OVERRIDE_ACT=""
OVERRIDE_NAME=""
APKS=()

usage() {
    sed -n '2,23p' "$0" | sed 's/^# \{0,1\}//'
}

# Detect legacy 4- or 5-argument positional syntax:
#   <apk-file> <package-name> <main-activity> <display-name> [host]
if [ $# -ge 4 ] && [ $# -le 5 ] && [[ "$1" != -* ]] && [[ "$1" == *.apk ]] && [[ "$2" != *.apk ]] && [[ "$3" != *.apk ]]; then
    APKS=("$1")
    OVERRIDE_PKG="$2"
    OVERRIDE_ACT="$3"
    OVERRIDE_NAME="$4"
    HOST="${5:-bb10}"
else
    while [ $# -gt 0 ]; do
        case "$1" in
            --host)
                HOST="$2"
                shift 2
                ;;
            --inspect|--dry-run)
                INSPECT=1
                shift
                ;;
            --reinstall)
                REINSTALL=1
                shift
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            -*)
                echo "ERROR: Unknown option: $1" >&2
                usage >&2
                exit 1
                ;;
            *)
                APKS+=("$1")
                shift
                ;;
        esac
    done
fi

if [ "${#APKS[@]}" -eq 0 ]; then
    usage >&2
    exit 1
fi

SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2)
[ -n "${BB10_SSH_CONTROL_PATH:-}" ] && SSH_OPTS+=(-o "ControlPath=${BB10_SSH_CONTROL_PATH}")

install_one() {
    local apk="$1"
    if [ ! -f "$apk" ]; then
        echo "ERROR: APK not found: $apk" >&2
        return 1
    fi

    local stage
    stage="$(mktemp -d)"
    trap 'rm -rf "$stage"' RETURN

    local pkg
    pkg=$(python3 - "$apk" "$stage" "$INSPECT" "$OVERRIDE_PKG" "$OVERRIDE_ACT" "$OVERRIDE_NAME" << 'PYEOF'
import base64
import hashlib
import os
import shutil
import struct
import sys
import zipfile

apk, stage_root, inspect_flag, ov_pkg, ov_act, ov_name = sys.argv[1:7]
inspect_only = inspect_flag == "1"

RES_STRING_POOL_TYPE = 0x0001
RES_TABLE_TYPE = 0x0002
RES_XML_TYPE = 0x0003
RES_XML_START_ELEMENT_TYPE = 0x0102
RES_XML_END_ELEMENT_TYPE = 0x0103
RES_TABLE_PACKAGE_TYPE = 0x0200
RES_TABLE_TYPE_TYPE = 0x0201

TYPE_REFERENCE = 0x01
TYPE_STRING = 0x03
TYPE_INT_DEC = 0x10
TYPE_INT_HEX = 0x11
TYPE_INT_BOOLEAN = 0x12


def read_u8_len(data, pos):
    b = data[pos]
    if b & 0x80:
        return ((b & 0x7F) << 8) | data[pos + 1], pos + 2
    return b, pos + 1


def read_u16_len(data, pos):
    w = struct.unpack_from("<H", data, pos)[0]
    if w & 0x8000:
        w2 = struct.unpack_from("<H", data, pos + 2)[0]
        return ((w & 0x7FFF) << 16) | w2, pos + 4
    return w, pos + 2


def parse_string_pool(data, start):
    ctype, hdr_size, csize = struct.unpack_from("<HHI", data, start)
    if ctype != RES_STRING_POOL_TYPE:
        return []
    str_count, _, flags, str_start, _ = struct.unpack_from("<5I", data, start + 8)
    is_utf8 = bool(flags & 0x100)
    offsets = struct.unpack_from(f"<{str_count}I", data, start + hdr_size)
    strings = []
    base = start + str_start
    for off in offsets:
        p = base + off
        if is_utf8:
            _, p = read_u8_len(data, p)
            blen, p = read_u8_len(data, p)
            strings.append(data[p : p + blen].decode("utf-8", errors="replace"))
        else:
            clen, p = read_u16_len(data, p)
            strings.append(data[p : p + clen * 2].decode("utf-16le", errors="replace"))
    return strings


def parse_arsc(arsc_bytes):
    """Map resource ID (0xPPTTEEEE) -> (best_string, all_strings) from resources.arsc."""
    if not arsc_bytes or len(arsc_bytes) < 12:
        return {}, {}
    ctype, hdr_size, total_size = struct.unpack_from("<HHI", arsc_bytes, 0)
    if ctype != RES_TABLE_TYPE:
        return {}, {}
    pos = hdr_size
    global_pool = []
    best = {}  # res_id -> (score, value)
    all_vals = {}  # res_id -> [value, ...]

    while pos + 8 <= len(arsc_bytes) and pos < total_size:
        t, h, sz = struct.unpack_from("<HHI", arsc_bytes, pos)
        if sz < 8:
            break
        if t == RES_STRING_POOL_TYPE and not global_pool:
            global_pool = parse_string_pool(arsc_bytes, pos)
        elif t == RES_TABLE_PACKAGE_TYPE:
            pkg_id = struct.unpack_from("<I", arsc_bytes, pos + 8)[0]
            sub = pos + h
            pkg_end = pos + sz
            while sub + 8 <= pkg_end:
                st, sh, ssz = struct.unpack_from("<HHI", arsc_bytes, sub)
                if ssz < 8:
                    break
                if st == RES_TABLE_TYPE_TYPE and sh >= 20:
                    type_id = arsc_bytes[sub + 8]
                    entry_count, entries_start = struct.unpack_from("<II", arsc_bytes, sub + 12)
                    # Config starts at sub+20: first 4 bytes size, bytes 8..12 language+country
                    cfg_len = struct.unpack_from("<I", arsc_bytes, sub + 20)[0] if sh >= 24 else 0
                    lang = arsc_bytes[sub + 28 : sub + 30] if cfg_len >= 12 and sh >= 32 else b"\x00\x00"
                    country = arsc_bytes[sub + 30 : sub + 32] if cfg_len >= 12 and sh >= 32 else b"\x00\x00"
                    if lang == b"\x00\x00" and country == b"\x00\x00":
                        score = 3
                    elif lang == b"en":
                        score = 2
                    else:
                        score = 1
                    idx_base = sub + sh
                    ent_base = sub + entries_start
                    for idx in range(entry_count):
                        eoff = struct.unpack_from("<I", arsc_bytes, idx_base + idx * 4)[0]
                        if eoff == 0xFFFFFFFF:
                            continue
                        ep = ent_base + eoff
                        if ep + 16 > sub + ssz:
                            continue
                        esize, eflags = struct.unpack_from("<HH", arsc_bytes, ep)
                        if eflags & 0x0001:  # complex/bag entry
                            continue
                        val_type = arsc_bytes[ep + esize + 3]
                        val_data = struct.unpack_from("<I", arsc_bytes, ep + esize + 4)[0]
                        if val_type == TYPE_STRING and val_data < len(global_pool):
                            res_id = (pkg_id << 24) | (type_id << 16) | idx
                            sval = global_pool[val_data]
                            lst = all_vals.setdefault(res_id, [])
                            if sval not in lst:
                                lst.append(sval)
                            prev = best.get(res_id)
                            if prev is None or score > prev[0]:
                                best[res_id] = (score, sval)
                sub += ssz
        pos += sz
    return {k: v for k, (_, v) in best.items()}, all_vals


def parse_manifest(manifest_bytes, arsc_strings, arsc_all):
    ctype, hdr_size, total_size = struct.unpack_from("<HHI", manifest_bytes, 0)
    if ctype != RES_XML_TYPE:
        raise ValueError("Invalid binary AndroidManifest.xml")

    pos = hdr_size
    pool = []
    pkg = ""
    app_label = ""
    icon_paths = []
    permissions = []
    activities = []  # list of dicts: name, label, is_alias, enabled, filters

    cur_comp = None
    cur_filter = None
    stack = []

    def resolve_val(raw_idx, vtype, vdata):
        if raw_idx != 0xFFFFFFFF and raw_idx < len(pool):
            return pool[raw_idx]
        if vtype == TYPE_STRING and vdata < len(pool):
            return pool[vdata]
        if vtype == TYPE_REFERENCE:
            return arsc_strings.get(vdata, "")
        if vtype == TYPE_INT_BOOLEAN:
            return "true" if vdata != 0 else "false"
        if vtype in (TYPE_INT_DEC, TYPE_INT_HEX):
            return str(vdata)
        return ""

    while pos + 8 <= len(manifest_bytes) and pos < total_size:
        t, h, sz = struct.unpack_from("<HHI", manifest_bytes, pos)
        if sz < 8:
            break
        if t == RES_STRING_POOL_TYPE:
            pool = parse_string_pool(manifest_bytes, pos)
        elif t == RES_XML_START_ELEMENT_TYPE:
            _, name_idx, attr_start, attr_size, attr_count = struct.unpack_from(
                "<IIHHH", manifest_bytes, pos + 16
            )
            tag = pool[name_idx] if name_idx < len(pool) else ""
            attrs = {}
            attr_refs = {}
            ab = pos + 16 + attr_start
            for i in range(attr_count):
                ap = ab + i * attr_size
                _, aname_idx, araw_idx, atype_word, adata = struct.unpack_from("<5I", manifest_bytes, ap)
                aname = pool[aname_idx] if aname_idx < len(pool) else ""
                vtype = (atype_word >> 24) & 0xFF
                attrs[aname] = resolve_val(araw_idx, vtype, adata)
                if vtype == TYPE_REFERENCE:
                    attr_refs[aname] = adata
            stack.append(tag)

            if tag == "manifest":
                pkg = attrs.get("package", pkg)
            elif tag == "application":
                if attrs.get("label"):
                    app_label = attrs["label"]
                if "icon" in attr_refs:
                    icon_paths.extend(arsc_all.get(attr_refs["icon"], []))
            elif tag == "uses-permission":
                p = attrs.get("name", "")
                if p:
                    permissions.append(p)
            elif tag in ("activity", "activity-alias"):
                cur_comp = {
                    "name": attrs.get("name", ""),
                    "target": attrs.get("targetActivity", ""),
                    "label": attrs.get("label", ""),
                    "enabled": attrs.get("enabled", "true") != "false",
                    "is_alias": tag == "activity-alias",
                    "filters": [],
                }
            elif tag == "intent-filter" and cur_comp is not None:
                cur_filter = {"actions": set(), "categories": set()}
            elif tag == "action" and cur_filter is not None:
                if attrs.get("name"):
                    cur_filter["actions"].add(attrs["name"])
            elif tag == "category" and cur_filter is not None:
                if attrs.get("name"):
                    cur_filter["categories"].add(attrs["name"])
        elif t == RES_XML_END_ELEMENT_TYPE:
            _, name_idx = struct.unpack_from("<II", manifest_bytes, pos + 16)
            tag = pool[name_idx] if name_idx < len(pool) else ""
            if tag == "intent-filter" and cur_comp is not None and cur_filter is not None:
                cur_comp["filters"].append(cur_filter)
                cur_filter = None
            elif tag in ("activity", "activity-alias") and cur_comp is not None:
                activities.append(cur_comp)
                cur_comp = None
            if stack:
                stack.pop()
        pos += sz

    def qualify(act_name):
        if not act_name:
            return ""
        if act_name.startswith("."):
            return pkg + act_name
        if "." not in act_name:
            return pkg + "." + act_name
        return act_name

    # Prefer enabled MAIN+LAUNCHER activity (non-alias first, then alias)
    launchers = []
    for comp in activities:
        for flt in comp["filters"]:
            if (
                "android.intent.action.MAIN" in flt["actions"]
                and "android.intent.category.LAUNCHER" in flt["categories"]
            ):
                launchers.append(comp)
                break

    launchers.sort(key=lambda c: (not c["enabled"], c["is_alias"]))
    chosen = launchers[0] if launchers else (activities[0] if activities else None)
    main_act = qualify(chosen["name"]) if chosen else ""
    label = app_label or (chosen["label"] if chosen and chosen["label"] else "")
    if not label and pkg:
        label = pkg.rsplit(".", 1)[-1].replace("_", " ").title()

    return pkg, main_act, label, sorted(set(permissions)), icon_paths


def map_bb10_actions(permissions):
    actions = [
        "access_shared",
        "access_internet",
        "play_audio",
        "post_notification",
        "set_audio_volume",
    ]
    perm_map = {
        "android.permission.CAMERA": ["use_camera"],
        "android.permission.RECORD_AUDIO": ["record_audio"],
        "android.permission.ACCESS_FINE_LOCATION": ["read_geolocation", "access_location_services"],
        "android.permission.ACCESS_COARSE_LOCATION": ["read_geolocation", "access_location_services"],
        "android.permission.WAKE_LOCK": ["run_when_backgrounded"],
        "android.permission.READ_PHONE_STATE": ["read_device_identifying_information"],
        "android.permission.READ_CONTACTS": ["access_pimdomain_personalcontacts"],
    }
    for p in permissions:
        for act in perm_map.get(p, []):
            if act not in actions:
                actions.append(act)
    return actions


def sha512_b64url(data):
    return base64.urlsafe_b64encode(hashlib.sha512(data).digest()).decode("ascii").rstrip("=")


def make_id(prefix, seed):
    h = base64.urlsafe_b64encode(hashlib.sha256(seed.encode()).digest()[:16]).decode("ascii").rstrip("=")
    return prefix + h


with zipfile.ZipFile(apk) as z:
    manifest_bytes = z.read("AndroidManifest.xml")
    arsc_bytes = z.read("resources.arsc") if "resources.arsc" in z.namelist() else b""
    arsc_strings, arsc_all = parse_arsc(arsc_bytes)
    auto_pkg, auto_act, auto_name, permissions, manifest_icons = parse_manifest(
        manifest_bytes, arsc_strings, arsc_all
    )

    pkg = ov_pkg or auto_pkg
    act = ov_act or auto_act
    name = ov_name or auto_name

    if not pkg or not act or not name:
        sys.exit(
            f"ERROR: Failed to parse manifest for {apk} (pkg={pkg!r}, act={act!r}, name={name!r}). "
            "Pass explicit <pkg> <activity> <name> arguments."
        )

    bb10_actions = map_bb10_actions(permissions)

    # Prefer exact application@android:icon PNGs resolved from resources.arsc
    # (accepting any square size 32..512, e.g. VLC's 80/120/160/240 icons);
    # only fall back to scanning res/ PNGs (never assets/) if none were resolved.
    znames = set(z.namelist())
    cand = {}
    for n in manifest_icons:
        if n in znames and n.endswith(".png") and not n.endswith(".9.png"):
            d = z.read(n)
            if d[:8] == b"\x89PNG\r\n\x1a\n" and len(d) >= 200:
                w, h = struct.unpack(">II", d[16:24])
                if w == h and 32 <= w <= 512:
                    cand[w] = d
    if not cand:
        for n in z.namelist():
            if not n.startswith("res/") or not n.endswith(".png") or n.endswith(".9.png"):
                continue
            d = z.read(n)
            if d[:8] != b"\x89PNG\r\n\x1a\n" or len(d) < 800:
                continue
            w, h = struct.unpack(">II", d[16:24])
            if w == h and w in (48, 72, 96, 144, 192):
                if w not in cand or len(d) > len(cand[w]):
                    cand[w] = d

if inspect_only:
    print(f"APK:          {os.path.basename(apk)}", file=sys.stderr)
    print(f"  Package:    {pkg}", file=sys.stderr)
    print(f"  Activity:   {act}", file=sys.stderr)
    print(f"  Name:       {name}", file=sys.stderr)
    print(f"  Icons:      {sorted(cand.keys())}", file=sys.stderr)
    print(f"  Actions:    {','.join(bb10_actions)}", file=sys.stderr)
    print(pkg)
    sys.exit(0)

stage = os.path.join(stage_root, pkg)
os.makedirs(os.path.join(stage, "META-INF"), exist_ok=True)
os.makedirs(os.path.join(stage, "android"), exist_ok=True)

dpi_map = {192: "480", 144: "320", 96: "240", 72: "160", 48: "120"}
icon_entries = []
assets = []
for sz in sorted(cand.keys(), reverse=True):
    dpi = dpi_map.get(sz, str(sz))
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
    "Entry-Point-User-Actions: " + ",".join(bb10_actions),
    "",
]
for rel, digest in assets:
    lines.append(f"Archive-Asset-Name: {rel}")
    lines.append(f"Archive-Asset-SHA-512-Digest: {digest}")
    lines.append("")

with open(os.path.join(stage, "META-INF", "MANIFEST.MF"), "wb") as f:
    f.write("\r\n".join(lines).encode("utf-8"))

print(f"Staged {name} ({pkg} / {act}) actions=[{','.join(bb10_actions)}]", file=sys.stderr)
print(pkg)
PYEOF
)

    if [ "$INSPECT" -eq 1 ]; then
        return 0
    fi

    # Check if already installed (skip by default; cleanly uninstall first if --reinstall)
    local existing
    existing=$(timeout 15 ssh "${SSH_OPTS[@]}" "$HOST" "ls -d /apps/${pkg}.* 2>/dev/null | sed -n '1p'" || true)
    if [ -n "$existing" ]; then
        if [ "$REINSTALL" -eq 0 ]; then
            echo "[SKIP] $pkg already installed ($existing); pass --reinstall to replace."
            return 0
        fi
        echo "=== Reinstalling $pkg: uninstalling existing $existing first ==="
        timeout 90 ssh "${SSH_OPTS[@]}" "$HOST" "
set -e
apid=\$(awk -F': ' '/^Package-Id:/ {gsub(/\r/, \"\", \$2); print \$2; exit}' '${existing}/META-INF/MANIFEST.MF')
if [ -n \"\$apid\" ]; then
    on -u upd /bin/sh << EOF
JOB=/pps/system/installer/upd/current/job.uninst_${pkg}
rm -f \"\\\$JOB\"
print \"action::uninstall\npackage_id::\${apid}\n\" > \"\\\$JOB\"
EOF
    _w=0
    while [ \$_w -lt 3 ]; do
        pidin -F '%a %A' 2>/dev/null | awk '/\/sud\.py/ && !/awk/' | grep -q . && break
        sleep 1; _w=\$((_w + 1))
    done
    if ! pidin -F '%a %A' 2>/dev/null | awk '/\/sud\.py/ && !/awk/' | grep -q .; then
        cd / && on -d /base/usr/sbin/sud.sh </dev/null >/dev/null 2>&1
    fi
    on -u upd /bin/sh << EOF
JOB=/pps/system/installer/upd/current/job.uninst_${pkg}
i=0
while [ \"\\\$i\" -lt 45 ]; do
    grep -q \"^result::\" \"\\\$JOB\" 2>/dev/null && break
    sleep 1; i=\\\$((i+1))
done
grep -E \"^result::\" \"\\\$JOB\" 2>/dev/null || true
rm -f \"\\\$JOB\"
EOF
fi
"
    fi

    echo "=== Streaming $pkg wrapper to $HOST:/var/android/$pkg ==="
    tar -C "$stage" -cf - "$pkg" | timeout 180 ssh "${SSH_OPTS[@]}" "$HOST" "
set -e
rm -rf /var/android/$pkg /apps/.new.${pkg}.*
tar -xf - -C /var/android
chown -R android_system:upd /var/android/$pkg
chmod -R a+rX /var/android/$pkg
on -u upd /bin/sh << 'EOF'
JOB=/pps/system/installer/upd/current/job.${pkg}
rm -f \"\$JOB\"
print \"action::install_apk\npackage_location::/var/android/${pkg}\nextras::source::apk\n\" > \"\$JOB\"
EOF
# Wait up to 3s for BB10 ppsnetd to auto-spawn sud.py; only start sud.sh manually if not running
# (prevents spawning a duplicate sud.py on normal boots while still working on first boot after flash)
_w=0
while [ \$_w -lt 3 ]; do
    pidin -F '%a %A' 2>/dev/null | awk '/\/sud\.py/ && !/awk/' | grep -q . && break
    sleep 1; _w=\$((_w + 1))
done
if ! pidin -F '%a %A' 2>/dev/null | awk '/\/sud\.py/ && !/awk/' | grep -q .; then
    cd / && on -d /base/usr/sbin/sud.sh </dev/null >/dev/null 2>&1
fi
on -u upd /bin/sh << 'EOF'
JOB=/pps/system/installer/upd/current/job.${pkg}
i=0
go_at=-1
while [ \"\$i\" -lt 60 ]; do
    if [ ! -e \"\$JOB\" ] || grep -q \"^result::\" \"\$JOB\" 2>/dev/null; then
        break
    fi
    if [ \"\$go_at\" -lt 0 ] && grep -q \"^apk::go\" \"\$JOB\" 2>/dev/null && ls /apps/${pkg}.*/android/*.apk >/dev/null 2>&1; then
        go_at=\$i
    fi
    if [ \"\$go_at\" -ge 0 ] && [ \$((i - go_at)) -ge 10 ]; then
        break
    fi
    sleep 1; i=\$((i+1))
done
[ -e \"\$JOB\" ] && cat \"\$JOB\" || true
rm -f \"\$JOB\"
EOF
rm -rf /var/android/$pkg
ls -ld /apps/${pkg}.*
"
}

for apk in "${APKS[@]}"; do
    install_one "$apk"
done
