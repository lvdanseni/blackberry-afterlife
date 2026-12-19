#!/usr/bin/env python3
"""Turn OpenSSL's libcrypto/libssl.so.1.0.0 into the PlayBook's .so.2 names without patchelf.

patchelf 0.14 (Debian bookworm) moves .dynstr/.hash into a new, third PT_LOAD segment.
The PlayBook's QNX 6.5 ldqnx maps only the first two, so every symbol lookup in the
patched libcrypto fails ("unknown symbol: MD5_Update") and the AIR runtime, which the
stock Browser and the system apps need, stops starting after tls-switch.sh.

The new names are shorter than the old ones, so they are written over the old strings
in .dynstr and padded with NULs: no offsets move and the file keeps its two segments.

Usage: rename_openssl_soname.py <openssl-1.0.2u build dir> <out dir>
"""
import os
import struct
import sys

PT_LOAD, PT_DYNAMIC = 1, 2
DT_NULL, DT_NEEDED, DT_HASH, DT_STRTAB, DT_SYMTAB, DT_SONAME = 0, 1, 4, 5, 6, 14
DT_VERDEF, DT_VERNEED, DT_VERNEEDNUM = 0x6FFFFFFC, 0x6FFFFFFE, 0x6FFFFFFF
STRING_TAGS = {DT_NEEDED, DT_SONAME, 15, 29}  # 15 = DT_RPATH, 29 = DT_RUNPATH


def rename(data, renames):
    data = bytearray(data)
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        sys.exit("expected a 32-bit little-endian ELF")
    phoff, = struct.unpack_from("<I", data, 0x1C)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x2A)
    phdrs = [struct.unpack_from("<8I", data, phoff + i * phentsize) for i in range(phnum)]
    loads = [p for p in phdrs if p[0] == PT_LOAD]
    if len(loads) != 2:
        sys.exit(f"expected 2 PT_LOAD segments, found {len(loads)}")

    def off(vaddr):
        for _, p_off, p_vaddr, _, p_filesz, *_ in loads:
            if p_vaddr <= vaddr < p_vaddr + p_filesz:
                return vaddr - p_vaddr + p_off
        sys.exit(f"address {vaddr:#x} is not in a PT_LOAD segment")

    dyn_off = next(p[1] for p in phdrs if p[0] == PT_DYNAMIC)
    dyn = []
    while True:
        tag, val = struct.unpack_from("<iI", data, dyn_off + 8 * len(dyn))
        if tag == DT_NULL:
            break
        dyn.append((tag, val))
    tags = dict(dyn)
    if DT_VERDEF in tags:
        sys.exit("DT_VERDEF present; its names are not checked")
    strtab = off(tags[DT_STRTAB])

    def cstr(i):
        return bytes(data[strtab + i:data.index(0, strtab + i)]).decode()

    # Every .dynstr reference, so an overwrite cannot clobber a string that shares a suffix.
    refs = {val for tag, val in dyn if tag in STRING_TAGS}
    nchain, = struct.unpack_from("<I", data, off(tags[DT_HASH]) + 4)
    symtab = off(tags[DT_SYMTAB])
    refs |= {struct.unpack_from("<I", data, symtab + 16 * i)[0] for i in range(nchain)}
    if DT_VERNEED in tags:
        vn = off(tags[DT_VERNEED])
        for _ in range(tags[DT_VERNEEDNUM]):
            _, cnt, file_name, aux, nxt = struct.unpack_from("<HHIII", data, vn)
            refs.add(file_name)
            vna = vn + aux
            for _ in range(cnt):
                _, _, _, name, vna_next = struct.unpack_from("<IHHII", data, vna)
                refs.add(name)
                vna += vna_next
            vn += nxt

    for tag, val in dyn:
        if tag not in (DT_NEEDED, DT_SONAME):
            continue
        old = cstr(val)
        new = renames.get((tag, old))
        if new is None:
            continue
        if len(new) > len(old):
            sys.exit(f"{new} is longer than {old}")
        if any(val < r <= val + len(old) for r in refs):
            sys.exit(f"another .dynstr reference points inside {old}")
        data[strtab + val:strtab + val + len(old)] = new.encode().ljust(len(old), b"\0")
        print(f"  {'SONAME' if tag == DT_SONAME else 'NEEDED'} {old} -> {new}")
    return bytes(data)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__.strip().splitlines()[-1])
    src, out = sys.argv[1:]
    os.makedirs(out, exist_ok=True)
    jobs = {
        "libcrypto": {(DT_SONAME, "libcrypto.so.1.0.0"): "libcrypto.so.2"},
        "libssl": {(DT_SONAME, "libssl.so.1.0.0"): "libssl.so.2",
                   (DT_NEEDED, "libcrypto.so.1.0.0"): "libcrypto.so.2"},
    }
    for lib, renames in jobs.items():
        print(f"{lib}.so.2:")
        with open(os.path.join(src, f"{lib}.so.1.0.0"), "rb") as f:
            patched = rename(f.read(), renames)
        with open(os.path.join(out, f"{lib}.so.2"), "wb") as f:
            f.write(patched)


if __name__ == "__main__":
    main()
