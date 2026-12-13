#!/usr/bin/env python3
"""Generate crisp anti-aliased PNG icons for AL Browser (86, 110, 144 px).
Pure Python stdlib (no Pillow required); uses 4x supersampling.
"""
import math
import os
import struct
import sys
import zlib


def write_png(path, w, h, rgba_bytes):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    raw = bytearray()
    stride = w * 4
    for y in range(h):
        raw.append(0)
        raw.extend(rgba_bytes[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def render_icon(size):
    ss = 4
    out = bytearray(size * size * 4)
    # Rounded square params in normalized [-1, 1] space
    corner_r = 0.36
    half = 0.92
    inner_half = half - corner_r

    for py in range(size):
        for px in range(size):
            ar = ag = ab = aa = 0.0
            for sy in range(ss):
                ny = ((py + (sy + 0.5) / ss) / size) * 2.0 - 1.0
                for sx in range(ss):
                    nx = ((px + (sx + 0.5) / ss) / size) * 2.0 - 1.0
                    # Signed distance to rounded square
                    qx = abs(nx) - inner_half
                    qy = abs(ny) - inner_half
                    sdf = math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) - corner_r
                    if sdf > 0.0:
                        continue
                    # Background gradient: deep navy-slate top to darker slate bottom
                    t = (ny + 1.0) * 0.5
                    r = 22.0 * (1.0 - t) + 12.0 * t
                    g = 34.0 * (1.0 - t) + 18.0 * t
                    b = 58.0 * (1.0 - t) + 32.0 * t
                    # Subtle border glow
                    if sdf > -0.055:
                        r, g, b = 59.0, 130.0, 246.0

                    # Outer globe ring (bright blue)
                    rad = math.hypot(nx, ny)
                    if abs(rad - 0.56) < 0.068:
                        r, g, b = 96.0, 165.0, 250.0
                    elif rad < 0.56:
                        # Subtle latitude/longitude grid lines inside globe
                        if abs(ny) < 0.032 or abs(nx) < 0.032:
                            r, g, b = 45.0, 82.0, 138.0
                        else:
                            # Meridian ellipse
                            em = math.hypot(nx / 0.30, ny / 0.56)
                            if abs(em - 1.0) < 0.075:
                                r, g, b = 45.0, 82.0, 138.0

                    # Diagonal compass diamond needle (rotated 45 deg: NE orange, SW ice-blue)
                    u = (nx - ny) * 0.70710678  # along NE-SW axis
                    v = (nx + ny) * 0.70710678  # perpendicular
                    if abs(u) < 0.44 and abs(v) < (1.0 - abs(u) / 0.44) * 0.145:
                        if u >= 0.0:
                            r, g, b = 249.0, 155.0, 38.0  # bright orange NE tip
                        else:
                            r, g, b = 219.0, 234.0, 254.0  # crisp pale blue SW tip
                    if rad < 0.068:
                        r, g, b = 17.0, 24.0, 39.0

                    ar += r
                    ag += g
                    ab += b
                    aa += 255.0

            n = ss * ss
            idx = (py * size + px) * 4
            if aa > 0.0:
                out[idx] = int(round(ar / (aa / 255.0)))
                out[idx + 1] = int(round(ag / (aa / 255.0)))
                out[idx + 2] = int(round(ab / (aa / 255.0)))
                out[idx + 3] = int(round(aa / n))
    return bytes(out)


def main():
    outdir = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(outdir, exist_ok=True)
    for sz in (86, 110, 144):
        path = os.path.join(outdir, f"icon_{sz}.png")
        write_png(path, sz, sz, render_icon(sz))
        print(f"Wrote {path}")


if __name__ == "__main__":
    main()
