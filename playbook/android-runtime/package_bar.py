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
    "Package-Version: 1.0.0.1\r\n"
    "Package-Version-Id: testEAndroid43HostVer100001\r\n"
    "Package-Type: application\r\n"
    "Package-Architecture: armle-v7\r\n"
    "\r\n"
    "Application-Name: Android 4.3\r\n"
    "Application-Id: testEAndroid43HostApp000001\r\n"
    "Application-Version: 1.0.0.1\r\n"
    "Application-Version-Id: testEAndroid43HostVer100001\r\n"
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
    """Generate a crisp 86x86 blue-and-orange badge PNG (no external deps)."""
    w = h = 86
    rows = []
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            # Rounded dark-blue tile with orange center accent
            dx = abs(x - 42.5)
            dy = abs(y - 42.5)
            in_tile = (dx < 36 and dy < 36) or ((dx - 28) ** 2 + (dy - 28) ** 2 < 64)
            in_ring = 14 ** 2 <= (x - 43) ** 2 + (y - 43) ** 2 <= 22 ** 2
            in_core = (x - 43) ** 2 + (y - 43) ** 2 <= 9 ** 2
            if not in_tile:
                row.extend((0, 0, 0, 0))
            elif in_core:
                row.extend((0xF0, 0x8A, 0x24, 0xFF))  # orange
            elif in_ring:
                row.extend((0xFF, 0xFF, 0xFF, 0xFF))  # white ring
            else:
                row.extend((0x1B, 0x4F, 0x8A, 0xFF))  # blue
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
        zi.external_attr = 0o100755 << 16
        zf.writestr(zi, open(BIN, "rb").read())
    print(f"Packaged {OUT_BAR} ({os.path.getsize(OUT_BAR)} bytes)")


if __name__ == "__main__":
    main()
