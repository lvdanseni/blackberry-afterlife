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


def _encode_uleb128(val: int) -> bytes:
    out = bytearray()
    while True:
        b = val & 0x7F
        val >>= 7
        if val:
            out.append(b | 0x80)
        else:
            out.append(b)
            break
    return bytes(out)


def build_minimal_axml(
    *,
    package: str,
    app_name: str | None = None,
    activities: list[str] | None = None,
    services: list[str] | None = None,
) -> bytes:
    """Construct a minimal valid binary AndroidManifest.xml (AXML) with UTF-8 string pool."""
    android_ns = "http://schemas.android.com/apk/res/android"
    strings: list[str] = []
    str_map: dict[str, int] = {}

    def sid(s: str) -> int:
        if s not in str_map:
            str_map[s] = len(strings)
            strings.append(s)
        return str_map[s]

    # Put "name" at index 0 so RES_XML_RESOURCE_MAP maps index 0 -> 0x01010003 (android:name)
    sid("name")
    sid("package")
    sid(android_ns)
    sid("manifest")
    sid(package)
    sid("application")
    if app_name is not None:
        sid(app_name)
    if activities:
        sid("activity")
        for a in activities:
            sid(a)
    if services:
        sid("service")
        for s in services:
            sid(s)

    # Build UTF-8 string pool chunk (0x0001)
    offsets: list[int] = []
    str_blob = bytearray()
    for s in strings:
        offsets.append(len(str_blob))
        raw = s.encode("utf-8")
        # UTF-16 char len (same as len(s) for ASCII test strings), UTF-8 byte len, bytes, NUL
        str_blob.append(len(s))
        str_blob.append(len(raw))
        str_blob.extend(raw)
        str_blob.append(0)
    while len(str_blob) % 4:
        str_blob.append(0)

    sp_header_size = 28
    strings_start = sp_header_size + 4 * len(strings)
    sp_chunk_size = strings_start + len(str_blob)
    sp_chunk = (
        struct.pack(
            "<HHIIIII",
            0x0001,  # RES_STRING_POOL_TYPE
            sp_header_size,
            sp_chunk_size,
            len(strings),
            0,  # styleCount
            0x100,  # UTF8_FLAG
            strings_start,
        )
        + struct.pack("<I", 0)  # stylesStart
        + b"".join(struct.pack("<I", o) for o in offsets)
        + bytes(str_blob)
    )

    # Resource map chunk (0x0180): index 0 ("name") -> android.R.attr.name (0x01010003)
    res_map = struct.pack("<HHII", 0x0180, 8, 12, 0x01010003)

    def start_elem(tag: str, attrs: list[tuple[int, str, str]]) -> bytes:
        # attrs: list of (ns_idx, attr_name, value_str)
        attr_bytes = bytearray()
        for ns_i, aname, aval in attrs:
            v_idx = sid(aval)
            attr_bytes.extend(
                struct.pack("<iiiHBBi", ns_i, sid(aname), v_idx, 8, 0, 3, v_idx)
            )
        hdr_size = 16
        body = struct.pack("<iiHHHHHH", -1, sid(tag), 20, 20, len(attrs), 0, 0, 0) + bytes(attr_bytes)
        return struct.pack("<HHIII", 0x0102, hdr_size, hdr_size + len(body), 1, 0xFFFFFFFF) + body

    def end_elem(tag: str) -> bytes:
        return struct.pack("<HHIIIii", 0x0103, 16, 24, 1, 0xFFFFFFFF, -1, sid(tag))

    ns_idx = sid(android_ns)
    elems = bytearray()
    elems.extend(start_elem("manifest", [(-1, "package", package)]))
    app_attrs = [(ns_idx, "name", app_name)] if app_name is not None else []
    elems.extend(start_elem("application", app_attrs))
    for a in activities or []:
        elems.extend(start_elem("activity", [(ns_idx, "name", a)]))
        elems.extend(end_elem("activity"))
    for s in services or []:
        elems.extend(start_elem("service", [(ns_idx, "name", s)]))
        elems.extend(end_elem("service"))
    elems.extend(end_elem("application"))
    elems.extend(end_elem("manifest"))

    body = sp_chunk + res_map + bytes(elems)
    return struct.pack("<HHI", 0x0003, 8, 8 + len(body)) + body


def build_minimal_dex(
    classes: list[tuple[str, str | None]],
    *,
    method_calls: dict[str, list[tuple[str, str]]] | None = None,
) -> bytes:
    """Construct a minimal valid DEX 035 file with class_defs and optional invoke-static calls.

    classes: list of (class_descriptor, superclass_descriptor_or_None)
    method_calls: {caller_class_descriptor: [(callee_class_descriptor, callee_method_name), ...]}
    """
    method_calls = method_calls or {}
    str_set: set[str] = {"V"}
    type_set: set[str] = {"V"}
    meth_set: set[tuple[str, str]] = set()

    for cls, sup in classes:
        str_set.add(cls)
        type_set.add(cls)
        if sup:
            str_set.add(sup)
            type_set.add(sup)
    for caller, callees in method_calls.items():
        str_set.add(caller)
        type_set.add(caller)
        str_set.add("attachBaseContext")
        meth_set.add((caller, "attachBaseContext"))
        for c_cls, c_name in callees:
            str_set.add(c_cls)
            type_set.add(c_cls)
            str_set.add(c_name)
            meth_set.add((c_cls, c_name))

    strings = sorted(str_set)
    str_idx = {s: i for i, s in enumerate(strings)}
    types = sorted(type_set)
    type_idx = {t: i for i, t in enumerate(types)}
    methods = sorted(meth_set)
    meth_idx = {m: i for i, m in enumerate(methods)}

    # Header is 112 bytes; sections follow sequentially.
    cur = 112
    str_ids_off = cur
    cur += 4 * len(strings)
    type_ids_off = cur
    cur += 4 * len(types)
    proto_ids_off = cur
    # Single dummy proto: ()V
    cur += 12
    meth_ids_off = cur
    cur += 8 * len(methods)
    cls_defs_off = cur
    cur += 32 * len(classes)

    # Data section starts at `cur`
    data_buf = bytearray()

    def data_pos() -> int:
        return cur + len(data_buf)

    def align4_data() -> None:
        while (cur + len(data_buf)) % 4:
            data_buf.append(0)

    # String data items
    str_data_offs: list[int] = []
    for s in strings:
        str_data_offs.append(data_pos())
        raw = s.encode("utf-8")
        data_buf.extend(_encode_uleb128(len(s)))
        data_buf.extend(raw)
        data_buf.append(0)

    # Code items and class_data_items for classes with method_calls
    cls_data_offs: dict[str, int] = {}
    for cls, _sup in classes:
        callees = method_calls.get(cls)
        if not callees:
            cls_data_offs[cls] = 0
            continue
        align4_data()
        code_off = data_pos()
        # Build insns: invoke-static {} (0x71 0x00, method_idx, 0x0000) for each callee + return-void (0x000e)
        insns = bytearray()
        for callee in callees:
            insns.extend(struct.pack("<HHH", 0x0071, meth_idx[callee], 0x0000))
        insns.extend(struct.pack("<H", 0x000E))
        insns_units = len(insns) // 2
        # code_item header: regs=1, ins=1, outs=0, tries=0, debug_off=0, insns_size
        data_buf.extend(struct.pack("<HHHHII", 1, 1, 0, 0, 0, insns_units))
        data_buf.extend(insns)

        cls_data_offs[cls] = data_pos()
        # class_data_item: static_fields=0, instance_fields=0, direct_methods=0, virtual_methods=1
        data_buf.extend(_encode_uleb128(0))
        data_buf.extend(_encode_uleb128(0))
        data_buf.extend(_encode_uleb128(0))
        data_buf.extend(_encode_uleb128(1))
        # encoded_method: method_idx_diff, access_flags=1 (public), code_off
        data_buf.extend(_encode_uleb128(meth_idx[(cls, "attachBaseContext")]))
        data_buf.extend(_encode_uleb128(1))
        data_buf.extend(_encode_uleb128(code_off))

    align4_data()
    file_size = cur + len(data_buf)
    data_size = len(data_buf)

    hdr = bytearray(112)
    hdr[0:8] = b"dex\n035\x00"
    struct.pack_into("<I", hdr, 32, file_size)
    struct.pack_into("<I", hdr, 36, 112)  # header_size
    struct.pack_into("<I", hdr, 40, 0x12345678)  # endian_tag
    struct.pack_into(
        "<14I",
        hdr,
        56,
        len(strings),
        str_ids_off,
        len(types),
        type_ids_off,
        1,
        proto_ids_off,
        0,
        0,
        len(methods),
        meth_ids_off if methods else 0,
        len(classes),
        cls_defs_off if classes else 0,
        data_size,
        cur,
    )

    out = bytearray(hdr)
    for o in str_data_offs:
        out.extend(struct.pack("<I", o))
    for t in types:
        out.extend(struct.pack("<I", str_idx[t]))
    # proto_id: shorty_idx, return_type_idx, parameters_off
    out.extend(struct.pack("<III", str_idx["V"], type_idx["V"], 0))
    for m_cls, m_name in methods:
        out.extend(struct.pack("<HHI", type_idx[m_cls], 0, str_idx[m_name]))
    for cls, sup in classes:
        sup_i = type_idx[sup] if sup else 0xFFFFFFFF
        out.extend(struct.pack("<8I", type_idx[cls], 1, sup_i, 0, 0xFFFFFFFF, 0, cls_data_offs[cls], 0))
    out.extend(data_buf)
    return bytes(out)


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

    def test_multidex_uninitialized_missing_activity_fails(self) -> None:
        axml = build_minimal_axml(
            package="com.example.weather",
            app_name=".WeatherApp",
            activities=[".MainActivity"],
        )
        # Unused androidx.multidex.MultiDex in classes.dex must NOT mask the bug!
        dex1 = build_minimal_dex([
            ("Lcom/example/weather/WeatherApp;", "Landroid/app/Application;"),
            ("Landroidx/multidex/MultiDex;", "Ljava/lang/Object;"),
            ("Landroidx/multidex/MultiDexApplication;", "Landroid/app/Application;"),
        ])
        dex2 = build_minimal_dex([("Lcom/example/weather/MainActivity;", "Landroid/app/Activity;")])
        p = self._apk(
            "md_broken.apk",
            {"AndroidManifest.xml": axml, "classes.dex": dex1, "classes2.dex": dex2},
        )
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "fail")
        self.assertTrue(any(i["code"] == "multidex_uninitialized" for i in rep["issues"]))

    def test_multidex_no_custom_application_missing_activity_fails(self) -> None:
        axml = build_minimal_axml(
            package="com.example.plain",
            app_name=None,
            activities=[".MainActivity"],
        )
        dex1 = build_minimal_dex([("Lcom/example/plain/Helper;", "Ljava/lang/Object;")])
        dex2 = build_minimal_dex([("Lcom/example/plain/MainActivity;", "Landroid/app/Activity;")])
        p = self._apk(
            "md_noapp.apk",
            {"AndroidManifest.xml": axml, "classes.dex": dex1, "classes2.dex": dex2},
        )
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "fail")
        self.assertTrue(any(i["code"] == "multidex_uninitialized" for i in rep["issues"]))

    def test_multidex_application_subclass_ok(self) -> None:
        axml = build_minimal_axml(
            package="com.example.ok",
            app_name=".MyApp",
            activities=[".MainActivity"],
        )
        dex1 = build_minimal_dex([
            ("Lcom/example/ok/MyApp;", "Landroidx/multidex/MultiDexApplication;"),
            ("Landroidx/multidex/MultiDexApplication;", "Landroid/app/Application;"),
        ])
        dex2 = build_minimal_dex([("Lcom/example/ok/MainActivity;", "Landroid/app/Activity;")])
        p = self._apk(
            "md_ok.apk",
            {"AndroidManifest.xml": axml, "classes.dex": dex1, "classes2.dex": dex2},
        )
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "ok")

    def test_multidex_minified_subclass_ok(self) -> None:
        axml = build_minimal_axml(
            package="com.example.notes",
            app_name=".NoteApp",
            activities=[".MainActivity"],
        )
        dex1 = build_minimal_dex([
            ("Lcom/example/notes/NoteApp;", "Landroidx/multidex/b;"),
            ("Landroidx/multidex/b;", "Landroid/app/Application;"),
        ])
        dex2 = build_minimal_dex([("Lcom/example/notes/MainActivity;", "Landroid/app/Activity;")])
        p = self._apk(
            "md_min.apk",
            {"AndroidManifest.xml": axml, "classes.dex": dex1, "classes2.dex": dex2},
        )
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "ok")

    def test_multidex_attach_base_context_install_ok(self) -> None:
        axml = build_minimal_axml(
            package="com.example.manual",
            app_name=".ManualApp",
            activities=[".MainActivity"],
        )
        dex1 = build_minimal_dex(
            [("Lcom/example/manual/ManualApp;", "Landroid/app/Application;")],
            method_calls={
                "Lcom/example/manual/ManualApp;": [("Landroidx/multidex/MultiDex;", "install")]
            },
        )
        dex2 = build_minimal_dex([("Lcom/example/manual/MainActivity;", "Landroid/app/Activity;")])
        p = self._apk(
            "md_manual.apk",
            {"AndroidManifest.xml": axml, "classes.dex": dex1, "classes2.dex": dex2},
        )
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "ok")

    def test_multidex_uninitialized_all_components_in_primary_warns(self) -> None:
        axml = build_minimal_axml(
            package="com.example.warn",
            app_name=".WarnApp",
            activities=[".MainActivity"],
        )
        dex1 = build_minimal_dex([
            ("Lcom/example/warn/WarnApp;", "Landroid/app/Application;"),
            ("Lcom/example/warn/MainActivity;", "Landroid/app/Activity;"),
        ])
        dex2 = build_minimal_dex([("Lcom/example/warn/LazyFeature;", "Ljava/lang/Object;")])
        p = self._apk(
            "md_warn.apk",
            {"AndroidManifest.xml": axml, "classes.dex": dex1, "classes2.dex": dex2},
        )
        rep = apk_check.inspect_apk(p)
        self.assertEqual(rep["status"], "warn")
        self.assertEqual(rep["label"], "Check on device")
        self.assertTrue(any(i["code"] == "multidex_uninitialized" for i in rep["issues"]))


if __name__ == "__main__":
    unittest.main()
