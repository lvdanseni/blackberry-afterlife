#!/usr/bin/env python3
"""Pre-resolve intra-DSO R_ARM_REL32 relocations, compact .rel.dyn, and strip DT_TEXTREL.

PlayBook's QNX ldqnx rejects R_ARM_REL32 relocations (24 entries across 6 BB10 Android 4.3
libraries). Because all 24 entries target symbols defined inside the same shared library,
(S + A - P) is load-base invariant and can be pre-computed statically.
"""
import argparse
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_SYSLIB = os.path.abspath(
    os.path.join(
        HERE,
        "../analysis/bb10rt/bb10-apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/lib",
    )
)
DEFAULT_OUT = os.path.join(HERE, "out", "patched_syslib")

TARGETS = [
    "libdvm.so",
    "libcrypto.so",
    "libvorbisidec.so",
    "libstagefright_soft_mp3dec.so",
    "libstagefright_soft_h264dec.so",
    "libstagefright_soft_amrwbenc.so",
]

R_ARM_REL32 = 3
PT_LOAD = 1
PT_DYNAMIC = 2
SHT_DYNSYM = 11
SHT_REL = 9
DT_NULL = 0
DT_RELSZ = 18
DT_TEXTREL = 22
DT_FLAGS = 30
DF_TEXTREL = 0x4


def vaddr_to_off(phdrs, vaddr):
    for p_offset, p_vaddr, p_filesz in phdrs:
        if p_vaddr <= vaddr < p_vaddr + p_filesz:
            return p_offset + (vaddr - p_vaddr)
    raise ValueError(f"vaddr 0x{vaddr:x} not in any PT_LOAD")


def patch_so(src, dst):
    data = bytearray(open(src, "rb").read())
    assert data[:4] == b"\x7fELF" and data[4] == 1 and data[5] == 1, "expected ELF32 LE"
    e_phoff, e_shoff = struct.unpack_from("<II", data, 28)
    e_phentsize, e_phnum, e_shentsize, e_shnum = struct.unpack_from("<HHHH", data, 42)

    phdrs = []
    dyn_off = dyn_size = 0
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_offset, p_vaddr, _, p_filesz = struct.unpack_from("<IIIII", data, off)
        if p_type == PT_LOAD:
            phdrs.append((p_offset, p_vaddr, p_filesz))
        elif p_type == PT_DYNAMIC:
            dyn_off, dyn_size = p_offset, p_filesz

    shdrs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh = list(struct.unpack_from("<IIIIIIIIII", data, off))
        shdrs.append((off, sh))

    dynsym_sh = next(sh for _, sh in shdrs if sh[1] == SHT_DYNSYM)
    dynsym_off, dynsym_entsize = dynsym_sh[4], dynsym_sh[9]
    strtab_off = shdrs[dynsym_sh[6]][1][4]

    patched = 0
    for sh_file_off, sh in shdrs:
        if sh[1] != SHT_REL:
            continue
        rel_off, rel_size, rel_entsize = sh[4], sh[5], sh[9]
        kept = bytearray()
        removed_here = 0
        for pos in range(rel_off, rel_off + rel_size, rel_entsize):
            r_offset, r_info = struct.unpack_from("<II", data, pos)
            r_type = r_info & 0xFF
            r_sym = r_info >> 8
            if r_type != R_ARM_REL32:
                kept += data[pos : pos + rel_entsize]
                continue
            sym_off = dynsym_off + r_sym * dynsym_entsize
            st_name, st_value, st_size, st_info, st_other, st_shndx = struct.unpack_from(
                "<IIIBBH", data, sym_off
            )
            assert st_shndx != 0 and st_value != 0, f"external R_ARM_REL32 sym {r_sym}"
            end = data.index(0, strtab_off + st_name)
            sym_name = data[strtab_off + st_name : end].decode("ascii", "replace")

            file_off = vaddr_to_off(phdrs, r_offset)
            (addend,) = struct.unpack_from("<I", data, file_off)
            new_val = (st_value + addend - r_offset) & 0xFFFFFFFF
            struct.pack_into("<I", data, file_off, new_val)
            print(
                f"  {os.path.basename(src)}: P=0x{r_offset:06x} S=0x{st_value:06x}({sym_name}) "
                f"A=0x{addend:08x} -> 0x{new_val:08x}"
            )
            removed_here += 1
            patched += 1

        if removed_here:
            new_size = len(kept)
            data[rel_off : rel_off + new_size] = kept
            data[rel_off + new_size : rel_off + rel_size] = b"\x00" * (rel_size - new_size)
            struct.pack_into("<I", data, sh_file_off + 20, new_size)

    dyn_entries = []
    for pos in range(dyn_off, dyn_off + dyn_size, 8):
        d_tag, d_val = struct.unpack_from("<II", data, pos)
        if d_tag == DT_NULL:
            break
        if d_tag == DT_TEXTREL:
            continue
        if d_tag == DT_RELSZ:
            d_val -= patched * 8
        elif d_tag == DT_FLAGS:
            d_val &= ~DF_TEXTREL
        dyn_entries.append((d_tag, d_val))

    max_entries = dyn_size // 8
    for i in range(max_entries):
        pos = dyn_off + i * 8
        if i < len(dyn_entries):
            struct.pack_into("<II", data, pos, dyn_entries[i][0], dyn_entries[i][1])
        else:
            struct.pack_into("<II", data, pos, 0, 0)

    with open(dst, "wb") as f:
        f.write(data)
    os.chmod(dst, 0o755)
    return patched


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--syslib", default=DEFAULT_SYSLIB, help="Path to BB10 runtime native/system/lib")
    ap.add_argument("--out", default=DEFAULT_OUT, help="Output directory for patched libraries")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    total = 0
    for name in TARGETS:
        total += patch_so(os.path.join(args.syslib, name), os.path.join(args.out, name))
    print(f"Patched & compacted {total} R_ARM_REL32 entries across {len(TARGETS)} libraries into {args.out}")


if __name__ == "__main__":
    main()
