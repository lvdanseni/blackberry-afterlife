#!/usr/bin/env python3
"""Package android43_host into an unsigned PlayBook developer BAR archive."""
import os
import struct
import zipfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
BIN = os.path.join(HERE, "out", "bin", "android43_host")
OUT_BAR = os.path.join(HERE, "out", "android43-host.bar")

MANIFEST = (
    "Archive-Manifest-Version: 1.1\r\n"
    "Archive-Created-By: PlayBook Native Packager 1.0\r\n"
    "\r\n"
    "Package-Author: Local\r\n"
    "Package-Author-Id: testELocalAndroid43Author01\r\n"
    "Package-Name: com.local.android43\r\n"
    "Package-Id: testEAndroid43HostArmV7a001\r\n"
    "Package-Version: 1.0.0.9\r\n"
    "Package-Version-Id: testEAndroid43HostVer100009\r\n"
    "Package-Type: application\r\n"
    "Package-Architecture: armle-v7\r\n"
    "\r\n"
    "Application-Name: Android 4.3\r\n"
    "Application-Id: testEAndroid43HostApp000001\r\n"
    "Application-Version: 1.0.0.9\r\n"
    "Application-Version-Id: testEAndroid43HostVer100009\r\n"
    "Application-Category: core.utils\r\n"
    "Application-Requires-System: Tablet OS/2.1.0.0\r\n"
    "Application-Development-Mode: true\r\n"
    "\r\n"
    "Entry-Point-Name: Android 4.3\r\n"
    "Entry-Point-Icon: native/icon.png\r\n"
    "Entry-Point-Type: Qnx/Elf\r\n"
    "Entry-Point: app/native/android43_host\r\n"
    "Entry-Point-Orientation: landscape\r\n"
    "Entry-Point-User-Actions: access_internet,run_native\r\n"
    "Entry-Point-System-Actions: run_native\r\n"
)


def make_icon_png():
    """Generate a supersampled 86x86 Android 4.3 robot Home Screen icon (no external deps)."""
    w = h = 86

    def dist_seg(px, py, ax, ay, bx, by):
        vx, vy = bx - ax, by - ay
        wx, wy = px - ax, py - ay
        c1 = vx * wx + vy * wy
        if c1 <= 0.0:
            return ((px - ax) ** 2 + (py - ay) ** 2) ** 0.5
        c2 = vx * vx + vy * vy
        if c2 <= c1:
            return ((px - bx) ** 2 + (py - by) ** 2) ** 0.5
        t = c1 / c2
        dx = px - (ax + t * vx)
        dy = py - (ay + t * vy)
        return (dx * dx + dy * dy) ** 0.5

    def in_round_rect(px, py, x0, y0, x1, y1, r):
        cx = max(x0 + r, min(px, x1 - r))
        cy = max(y0 + r, min(py, y1 - r))
        return (px - cx) ** 2 + (py - cy) ** 2 <= r * r

    def sample(px, py):
        # Rounded dark tile (4..82, corner radius 14)
        if not in_round_rect(px, py, 4.0, 4.0, 82.0, 82.0, 14.0):
            return (0, 0, 0, 0)

        # Subtle tile border + soft vertical dark gradient
        in_inner = in_round_rect(px, py, 5.5, 5.5, 80.5, 80.5, 12.5)
        t = max(0.0, min(1.0, (py - 4.0) / 78.0))
        if not in_inner:
            bg = (0x36, 0x4A, 0x62, 0xFF)
        else:
            bg = (int(0x16 - 6 * t), int(0x22 - 8 * t), int(0x32 - 10 * t), 0xFF)

        cx = 43.0
        # Head dome (semi-circle above y=34.5, radius 17.5)
        in_head = (py <= 34.5) and ((px - cx) ** 2 + (py - 34.5) ** 2 <= 17.5 * 17.5)
        # Antennae (symmetric rounded capsules angled outward from head)
        in_ant_l = dist_seg(px, py, cx - 8.0, 21.0, cx - 13.5, 12.0) <= 1.65
        in_ant_r = dist_seg(px, py, cx + 8.0, 21.0, cx + 13.5, 12.0) <= 1.65
        # Eyes (cut out in crisp white)
        in_eye = (
            (px - (cx - 7.0)) ** 2 + (py - 26.5) ** 2 <= 2.15 * 2.15
            or (px - (cx + 7.0)) ** 2 + (py - 26.5) ** 2 <= 2.15 * 2.15
        )
        # Torso (flat top at y=37.0, rounded bottom corners at y=63.0)
        in_torso = (
            (cx - 17.5 <= px <= cx + 17.5 and 37.0 <= py <= 58.0)
            or in_round_rect(px, py, cx - 17.5, 48.0, cx + 17.5, 63.0, 5.0)
        )
        # Arms (rounded capsules on left and right)
        in_arm_l = dist_seg(px, py, cx - 23.0, 41.0, cx - 23.0, 55.5) <= 3.6
        in_arm_r = dist_seg(px, py, cx + 23.0, 41.0, cx + 23.0, 55.5) <= 3.6
        # Legs (rounded capsules below torso)
        in_leg_l = dist_seg(px, py, cx - 7.5, 61.0, cx - 7.5, 72.0) <= 3.8
        in_leg_r = dist_seg(px, py, cx + 7.5, 61.0, cx + 7.5, 72.0) <= 3.8

        if in_eye and in_head:
            return (0xFF, 0xFF, 0xFF, 0xFF)
        if in_head or in_ant_l or in_ant_r or in_torso or in_arm_l or in_arm_r or in_leg_l or in_leg_r:
            # Classic Android 4.3 green (#A4C639) with subtle top-to-bottom shading
            rt = max(0.0, min(1.0, (py - 12.0) / 64.0))
            return (int(0xA8 - 18 * rt), int(0xCC - 18 * rt), int(0x3E - 10 * rt), 0xFF)
        return bg

    # 3x3 supersampling for clean anti-aliased edges
    offs = (1.0 / 6.0, 0.5, 5.0 / 6.0)
    rows = []
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            sr = sg = sb = sa = 0
            for oy in offs:
                for ox in offs:
                    r, g, b, a = sample(x + ox, y + oy)
                    sr += r * a
                    sg += g * a
                    sb += b * a
                    sa += a
            if sa == 0:
                row.extend((0, 0, 0, 0))
            else:
                row.extend((sr // sa, sg // sa, sb // sa, sa // 9))
        rows.append(bytes(row))

    def chunk(tag, data):
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        )

    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(b"".join(rows), 6))
        + chunk(b"IEND", b"")
    )


def main():
    assert os.path.isfile(BIN), f"Build {BIN} first with build_shims.py"
    with zipfile.ZipFile(OUT_BAR, "w", zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("META-INF/MANIFEST.MF", MANIFEST)
        zf.writestr("native/icon.png", make_icon_png())
        zi = zipfile.ZipInfo("native/android43_host")
        zi.create_system = 3
        zi.external_attr = 0o100755 << 16
        zf.writestr(zi, open(BIN, "rb").read())
    print(f"Packaged {OUT_BAR} ({os.path.getsize(OUT_BAR)} bytes)")


if __name__ == "__main__":
    main()
