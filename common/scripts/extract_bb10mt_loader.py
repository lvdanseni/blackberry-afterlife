#!/usr/bin/env python3
"""Extract a RAM loader from bb10mt's loaders.dat into leap/v4root/loaders/.

bb10mt looks for loaders/loader_<MODELID>*.bin next to its binary before it opens
loaders.dat. The native Apple Silicon build's LZMA decoder fails on every entry
("LZMA decompression failed" / "No valid loader found for 06001A06"), so the loader
is decoded here with Python's reference LZMA instead. LZMA is only used for loaders,
never for the flash image.

loaders.dat layout (little-endian): b"BB10MT", u32 count, then per entry
u32 name_len, name, u64 orig_size, u64 comp_size, u64 data_offset, u32 crc32
(of the compressed bytes). Each entry is an LZMA "alone" stream (5 property bytes +
u64 size + data).

Usage: extract_bb10mt_loader.py [--model 06001A06] [--resource LDR_01] [v4root-dir]
"""
import argparse
import configparser
import lzma
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_V4ROOT = os.path.normpath(os.path.join(HERE, "..", "..", "leap", "v4root"))


def read_entries(blob):
    if blob[:6] != b"BB10MT":
        sys.exit("loaders.dat: bad magic")
    (count,) = struct.unpack_from("<I", blob, 6)
    pos = 10
    entries = {}
    for _ in range(count):
        (name_len,) = struct.unpack_from("<I", blob, pos)
        pos += 4
        name = blob[pos:pos + name_len].decode()
        pos += name_len
        entries[name] = struct.unpack_from("<QQQI", blob, pos)
        pos += 28
    return entries


def resource_for_model(v4root, model):
    ini = configparser.ConfigParser()
    ini.optionxform = str
    if not ini.read(os.path.join(v4root, "bb10mt.ini")):
        return None
    for key, value in ini.items("Loaders") if ini.has_section("Loaders") else []:
        if key.lower() == model.lower():
            return value
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("v4root", nargs="?", default=DEFAULT_V4ROOT)
    ap.add_argument("--model", default="06001A06", help="hardware ID (default: PlayBook Wi-Fi)")
    ap.add_argument("--resource", help="loaders.dat entry; default: looked up in bb10mt.ini")
    args = ap.parse_args()

    resource = args.resource or resource_for_model(args.v4root, args.model)
    if not resource:
        sys.exit(f"No loader mapping for {args.model} in {args.v4root}/bb10mt.ini; pass --resource")

    blob = open(os.path.join(args.v4root, "loaders.dat"), "rb").read()
    entries = read_entries(blob)
    if resource not in entries:
        sys.exit(f"{resource} not in loaders.dat ({len(entries)} entries)")
    orig, comp, offset, crc = entries[resource]
    packed = blob[offset:offset + comp]
    if zlib.crc32(packed) & 0xFFFFFFFF != crc:
        sys.exit(f"{resource}: CRC32 mismatch, loaders.dat is damaged")
    data = lzma.decompress(packed, format=lzma.FORMAT_ALONE)
    if len(data) != orig:
        sys.exit(f"{resource}: decoded {len(data)} bytes, expected {orig}")

    out_dir = os.path.join(args.v4root, "loaders")
    os.makedirs(out_dir, exist_ok=True)
    out = os.path.join(out_dir, f"loader_{args.model.upper()}.bin")
    with open(out, "wb") as f:
        f.write(data)
    print(f"{resource} -> {out} ({len(data)} bytes)")


if __name__ == "__main__":
    main()
