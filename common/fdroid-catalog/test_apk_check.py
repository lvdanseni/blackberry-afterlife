#!/usr/bin/env python3
"""Unit tests for common/fdroid-catalog/apk_check.py (stdlib only)."""
from __future__ import annotations

import os
import struct
import tempfile
import unittest
import zipfile

import apk_check


def build_minimal_arm_elf(
    *,
    sysv_hash: bool = True,
    gnu_hash: bool = False,
    undef_strong: list[str] | None = None,
    undef_weak: list[str] | None = None,
    defined_syms: list[str] | None = None,
    verneeds: list[tuple[str, str]] | None = None,
    code: bytes = b"\x70\x47\x00\x00",
    e_machine: int = 40,
) -> bytes:
    """Construct a minimal ELF32 little-endian shared object with PT_LOAD + PT_DYNAMIC + SHT_DYNSYM."""
    undef_strong = undef_strong or []
    undef_weak = undef_weak or []
    defined_syms = defined_syms or []
    verneeds = verneeds or []

    # Layout:
    # 0x0000: ELF header (52) + 2 program headers (64) -> padded to 0x100
    # 0x0100: .text (code)
    # next:   .dynstr
    # next:   .dynsym
    # next:   .hash (optional)
    # next:   .gnu.hash (optional)
    # next:   .gnu.version_r (optional)
    # next:   .dynamic
    # next:   section headers (null + .dynsym)
    def align4(n: int) -> int:
        return (n + 3) & ~3

    # Build .dynstr
    str_buf = bytearray(b"\x00")
    str_offs: dict[str, int] = {}

    def add_str(s: str) -> int:
        if s not in str_offs:
            str_offs[s] = len(str_buf)
            str_buf.extend(s.encode("utf-8") + b"\x00")
        return str_offs[s]

    for s in undef_strong + undef_weak + defined_syms:
        add_str(s)
    for vf, vn in verneeds:
        add_str(vf)
        add_str(vn)

    # Build .dynsym (entry 0 is STN_UNDEF)
    sym_entries = [struct.pack("<IIIBBH", 0, 0, 0, 0, 0, 0)]
    for s in undef_strong:
        sym_entries.append(struct.pack("<IIIBBH", add_str(s), 0, 0, (1 << 4) | 2, 0, 0))
    for s in undef_weak:
        sym_entries.append(struct.pack("<IIIBBH", add_str(s), 0, 0, (2 << 4) | 2, 0, 0))
    for s in defined_syms:
        sym_entries.append(struct.pack("<IIIBBH", add_str(s), 0x100, 4, (1 << 4) | 2, 0, 1))
    dynsym_bytes = b"".join(sym_entries)
    nsyms = len(sym_entries)

    hash_bytes = struct.pack("<IIII", 1, nsyms, 0, 0) if sysv_hash else b""
    gnu_hash_bytes = struct.pack("<IIII", 1, 1, 1, 0) if gnu_hash else b""

    # Build .gnu.version_r (each entry: Elf32_Verneed (16) + Elf32_Vernaux (16) = 32 bytes)
    verneed_chunks = []
    for idx, (vf, vn) in enumerate(verneeds):
        vn_next = 32 if idx + 1 < len(verneeds) else 0
        verneed_chunks.append(struct.pack("<HHIII", 1, 1, add_str(vf), 16, vn_next))
        verneed_chunks.append(struct.pack("<IHHII", 0, 0, idx + 2, add_str(vn), 0))
    verneed_bytes = b"".join(verneed_chunks)

    text_off = 0x100
    dynstr_off = align4(text_off + len(code))
    dynsym_off = align4(dynstr_off + len(str_buf))
    cur = dynsym_off + len(dynsym_bytes)
    hash_off = align4(cur) if hash_bytes else 0
    if hash_bytes:
        cur = hash_off + len(hash_bytes)
    gnu_hash_off = align4(cur) if gnu_hash_bytes else 0
    if gnu_hash_bytes:
        cur = gnu_hash_off + len(gnu_hash_bytes)
    verneed_off = align4(cur) if verneed_bytes else 0
    if verneed_bytes:
        cur = verneed_off + len(verneed_bytes)
    dyn_off = align4(cur)

    dyn_entries = [
        (apk_check.DT_STRTAB, dynstr_off),
        (apk_check.DT_STRSZ, len(str_buf)),
        (apk_check.DT_SYMTAB, dynsym_off),
        (apk_check.DT_SYMENT, 16),
    ]
    if hash_bytes:
        dyn_entries.append((apk_check.DT_HASH, hash_off))
    if gnu_hash_bytes:
        dyn_entries.append((apk_check.DT_GNU_HASH, gnu_hash_off))
    if verneed_bytes:
        dyn_entries.append((apk_check.DT_VERNEED, verneed_off))
        dyn_entries.append((apk_check.DT_VERNEEDNUM, len(verneeds)))
    dyn_entries.append((apk_check.DT_NULL, 0))
    dyn_bytes = b"".join(struct.pack("<II", t, v) for t, v in dyn_entries)

    sh_off = align4(dyn_off + len(dyn_bytes))
    sh_null = struct.pack("<10I", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    sh_dynsym = struct.pack(
        "<10I", 0, apk_check.SHT_DYNSYM, 2, dynsym_off, dynsym_off, len(dynsym_bytes), 0, 1, 4, 16
    )
    total_size = sh_off + 80

    # ELF32 header (52 bytes)
    e_ident = b"\x7fELF\x01\x01\x01" + b"\x00" * 9
    ehdr = e_ident + struct.pack(
        "<HHIIIIIHHHHHH",
        3,  # ET_DYN
        e_machine,
        1,  # EV_CURRENT
        0,
        52,  # e_phoff
        sh_off,
        0,
        52,  # e_ehsize
        32,  # e_phentsize
        2,  # e_phnum
        40,  # e_shentsize
        2,  # e_shnum
        0,
    )
    ph_load = struct.pack("<8I", apk_check.PT_LOAD, 0, 0, 0, total_size, total_size, 5, 0x1000)
    ph_dyn = struct.pack("<8I", apk_check.PT_DYNAMIC, dyn_off, dyn_off, dyn_off, len(dyn_bytes), len(dyn_bytes), 6, 4)

    out = bytearray(total_size)
    out[0:52] = ehdr
    out[52:84] = ph_load
    out[84:116] = ph_dyn
    out[text_off : text_off + len(code)] = code
    out[dynstr_off : dynstr_off + len(str_buf)] = str_buf
    out[dynsym_off : dynsym_off + len(dynsym_bytes)] = dynsym_bytes
    if hash_bytes:
        out[hash_off : hash_off + len(hash_bytes)] = hash_bytes
    if gnu_hash_bytes:
        out[gnu_hash_off : gnu_hash_off + len(gnu_hash_bytes)] = gnu_hash_bytes
    if verneed_bytes:
        out[verneed_off : verneed_off + len(verneed_bytes)] = verneed_bytes
    out[dyn_off : dyn_off + len(dyn_bytes)] = dyn_bytes
    out[sh_off : sh_off + 40] = sh_null
    out[sh_off + 40 : sh_off + 80] = sh_dynsym
    return bytes(out)


def write_apk(path: str, files: dict[str, bytes]) -> str:
    with zipfile.ZipFile(path, "w") as zf:
        for name, data in files.items():
            zf.writestr(name, data)
    return path


class TestApkCheck(unittest.TestCase):
    def setUp(self) -> None:
        self.td = tempfile.TemporaryDirectory()

    def tearDown(self) -> None:
        self.td.cleanup()

    def _apk(self, name: str, files: dict[str, bytes]) -> str:
        return write_apk(os.path.join(self.td.name, name), files)

    def test_pure_java_ok(self) -> None:
        p = self._apk("pure.apk", {"classes.dex": b"dex\n035\x00"})
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "ok")
        self.assertTrue(rep["pureJava"])

    def test_valid_armv7_sysv_hash_ok(self) -> None:
        elf = build_minimal_arm_elf(sysv_hash=True, gnu_hash=True, undef_strong=["malloc", "free"])
        p = self._apk("ok.apk", {"classes.dex": b"dex", "lib/armeabi-v7a/libfoo.so": elf})
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "ok")
        self.assertEqual(rep["selectedAbi"], "armeabi-v7a")

    def test_arm64_only_fails(self) -> None:
        p = self._apk("arm64.apk", {"classes.dex": b"dex", "lib/arm64-v8a/libfoo.so": b"\x7fELF"})
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "fail")
        self.assertTrue(any(i["code"] == "no_armv7" for i in rep["issues"]))

    def test_gnu_hash_only_fails(self) -> None:
        elf = build_minimal_arm_elf(sysv_hash=False, gnu_hash=True)
        p = self._apk("gnuhash.apk", {"classes.dex": b"dex", "lib/armeabi-v7a/libfoo.so": elf})
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "fail")
        self.assertTrue(any(i["code"] == "gnu_hash_only" for i in rep["issues"]))

    def test_libc_n_verneed_fails_but_libstdcpp_o_ok(self) -> None:
        bad = build_minimal_arm_elf(verneeds=[("libc.so", "LIBC_N")])
        p_bad = self._apk("libcn.apk", {"classes.dex": b"dex", "lib/armeabi-v7a/libbad.so": bad})
        rep_bad = apk_check.inspect_apk(p_bad)
        self.assertEqual(rep_bad["status"], "fail")
        self.assertTrue(any(i["code"] == "bionic_verneed" for i in rep_bad["issues"]))

        ok = build_minimal_arm_elf(verneeds=[("libstdc++.so", "LIBC_O")])
        p_ok = self._apk("stdcpp.apk", {"classes.dex": b"dex", "lib/armeabi-v7a/libok.so": ok})
        rep_ok = apk_check.inspect_apk(p_ok)
        self.assertEqual(rep_ok["status"], "ok")

    def test_missing_api21_symbol_fails_weak_or_sibling_ok(self) -> None:
        bad = build_minimal_arm_elf(undef_strong=["getrandom", "statvfs"])
        p_bad = self._apk("miss.apk", {"classes.dex": b"dex", "lib/armeabi-v7a/liba.so": bad})
        rep_bad = apk_check.inspect_apk(p_bad)
        self.assertEqual(rep_bad["status"], "fail")
        self.assertTrue(any(i["code"] == "missing_bionic_sym" for i in rep_bad["issues"]))

        weak = build_minimal_arm_elf(undef_weak=["getrandom"])
        p_weak = self._apk("weak.apk", {"classes.dex": b"dex", "lib/armeabi-v7a/liba.so": weak})
        self.assertEqual(apk_check.inspect_apk(p_weak)["status"], "ok")

        provider = build_minimal_arm_elf(defined_syms=["getrandom", "statvfs"])
        p_sib = self._apk(
            "sib.apk",
            {
                "classes.dex": b"dex",
                "lib/armeabi-v7a/liba.so": bad,
                "lib/armeabi-v7a/libcompat.so": provider,
            },
        )
        self.assertEqual(apk_check.inspect_apk(p_sib)["status"], "ok")

    def test_shimmed_api21_symbol_ok_and_recorded(self) -> None:
        elf = build_minimal_arm_elf(undef_strong=["sigemptyset", "stpcpy"])
        p = self._apk("shimmed.apk", {"classes.dex": b"dex", "lib/armeabi-v7a/libj2v8.so": elf})
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "ok")
        self.assertEqual(rep["shimmedSyms"], ["sigemptyset", "stpcpy"])

    def test_unpatched_cacheflush_warns_but_patched_patterns_ok(self) -> None:
        # Unpatched custom Thumb svc #0 with literal pool 0x000f0002
        unpatched_code = struct.pack("<HHHH", 0xB480, 0xDF00, 0xBC80, 0x4770) + b"\x02\x00\x0f\x00"
        elf_u = build_minimal_arm_elf(code=unpatched_code)
        p_u = self._apk("cf_u.apk", {"classes.dex": b"dex", "lib/armeabi-v7a/libjit.so": elf_u})
        rep_u = apk_check.inspect_apk(p_u)
        self.assertEqual(rep_u["status"], "warn")
        self.assertTrue(any(i["code"] == "unpatched_cacheflush" for i in rep_u["issues"]))

        # Patched V8 Thumb FlushICache pattern
        elf_p = build_minimal_arm_elf(code=apk_check._PATCHED_THUMB_V8_A)
        p_p = self._apk("cf_p.apk", {"classes.dex": b"dex", "lib/armeabi-v7a/libv8.so": elf_p})
        self.assertEqual(apk_check.inspect_apk(p_p)["status"], "ok")

    def test_corrupt_zip_fails(self) -> None:
        p = os.path.join(self.td.name, "corrupt.apk")
        with open(p, "wb") as f:
            f.write(b"not a zip file")
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "fail")
        self.assertTrue(any(i["code"] == "bad_zip" for i in rep["issues"]))


if __name__ == "__main__":
    unittest.main()
