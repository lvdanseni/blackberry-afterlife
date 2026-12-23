#!/usr/bin/env python3
"""Static Android 4.3 / BlackBerry 10 & PlayBook APK compatibility inspector.

Inspects downloaded APK files (ZIP + AXML + DEX + ELF32 ARMv7 binaries) using
only Python 3 stdlib to catch compatibility issues before transferring APKs to
a device:
  - Uninitialized MultiDex APKs (classes2.dex+ without MultiDexApplication or
    MultiDex.install() in Application; crashes Android 4.3 Dalvik on launch)
  - Missing ARMv7 native libraries (e.g. arm64-v8a / x86 only)
  - DT_GNU_HASH-only ELF libraries (Android 4.3 linker requires SysV DT_HASH)
  - Android 7.0+ (API 24+) versioned Bionic symbols (LIBC_N / LIBC_O / LIBM_N ...)
  - Strong undefined imports of Android 5.0+ (API 21+) Bionic symbols missing
    from BB10's Android 4.3 runtime and not provided by Afterlife's preload shim
  - Unpatched raw ARM/Thumb __ARM_NR_cacheflush (svc #0) calls (PlayBook note)
  - Very large native libraries (>= 45 MB uncompressed, PlayBook 1 GB RAM note)

Usage:
  python3 common/fdroid-catalog/apk_check.py [--json] <file.apk> [...]
"""
from __future__ import annotations

import argparse
import json
import os
import struct
import sys
import threading
import zipfile

# ELF32 constants
ELF_MAGIC = b"\x7fELF"
ELFCLASS32 = 1
ELFDATA2LSB = 1
EM_ARM = 40
PT_LOAD = 1
PT_DYNAMIC = 2
PF_X = 1

SHT_DYNSYM = 11

DT_NULL = 0
DT_NEEDED = 1
DT_HASH = 4
DT_STRTAB = 5
DT_SYMTAB = 6
DT_STRSZ = 10
DT_SYMENT = 11
DT_GNU_HASH = 0x6FFFFEF5
DT_VERNEED = 0x6FFFFFFE
DT_VERNEEDNUM = 0x6FFFFFFF

STB_GLOBAL = 1
SHN_UNDEF = 0

# Versioned Bionic symbol namespaces introduced in Android 7.0 (API 24)+
POST_API18_VER_PREFIXES = (
    "LIBC_N",
    "LIBC_O",
    "LIBC_P",
    "LIBC_Q",
    "LIBC_R",
    "LIBC_S",
    "LIBC_T",
    "LIBC_U",
    "LIBC_PLATFORM",
    "LIBC_PRIVATE",
    "LIBM_N",
    "LIBM_O",
    "LIBM_P",
    "LIBM_Q",
    "LIBDL_N",
    "LIBDL_O",
)

# 33 ABI-safe API 21+ Bionic symbols provided by Afterlife's libbb10_ndk_extra.so
# preload in both PlayBook (libbb10_compat.so.1) and BB10 Leap (libtls12_unlock.so).
SHIMMED_API21_SYMS = frozenset({
    "sigemptyset",
    "sigfillset",
    "sigaddset",
    "sigdelset",
    "sigismember",
    "atof",
    "strtof",
    "strtold",
    "strtod_l",
    "strtof_l",
    "strtold_l",
    "strtoll_l",
    "strtoull_l",
    "abs",
    "labs",
    "llabs",
    "imaxabs",
    "imaxdiv",
    "isfinite",
    "rand",
    "srand",
    "random",
    "srandom",
    "stpcpy",
    "stpncpy",
    "mempcpy",
    "strchrnul",
    "rawmemchr",
    "explicit_bzero",
    "__FD_ISSET_chk",
    "__FD_SET_chk",
    "__FD_CLR_chk",
})

# Android 5.0+ (API 21-29) Bionic symbols verified MISSING from BB10's Android 4.3
# libc.so + libm.so + libdl.so + libchost.so (host_*) AND not shimmed above.
# Importing any of these as a strong (STB_GLOBAL) undefined symbol will fail dlopen().
MISSING_POST_API18_BIONIC_SYMS = frozenset({
    # API 21 inline-to-export & POSIX additions not safely shim-able across QNX/Bionic
    "signal",
    "tcgetattr",
    "tcsetattr",
    "cfgetispeed",
    "cfgetospeed",
    "cfsetispeed",
    "cfsetospeed",
    "cfmakeraw",
    "statvfs",
    "fstatvfs",
    "mkfifo",
    "dprintf",
    "vdprintf",
    "accept4",
    "dup3",
    "epoll_create1",
    "timerfd_create",
    "pthread_condattr_setclock",
    "dl_iterate_phdr",
    "wcstof",
    "wcstold",
    "wcstoll",
    "wcstoull",
    "quick_exit",
    "at_quick_exit",
    "android_set_abort_message",
    # 64-bit LFS wrappers added in API 21/24 (not in BB10's 4.3 libc/libchost)
    "fstatat64",
    "openat64",
    "mmap64",
    "stat64",
    "lstat64",
    "fstat64",
    "readdir64",
    "readdir64_r",
    "fgetpos64",
    "fsetpos64",
    "ftello64",
    "fseeko64",
    "fopen64",
    "freopen64",
    "tmpfile64",
    "lockf64",
    "posix_fallocate64",
    "posix_fadvise64",
    "sendfile64",
    "preadv64",
    "pwritev64",
    # API 23-29 additions
    "__register_atfork",
    "__cxa_thread_atexit_impl",
    "pthread_barrier_init",
    "pthread_barrier_wait",
    "pthread_getname_np",
    "preadv",
    "pwritev",
    "sendmmsg",
    "recvmmsg",
    "process_vm_readv",
    "getifaddrs",
    "freeifaddrs",
    "getrandom",
    "aligned_alloc",
    "reallocarray",
    "glob",
    "globfree",
    "posix_spawn",
    "posix_spawnp",
    "sigaction64",
    "sigprocmask64",
    "sigemptyset64",
    "sigfillset64",
    "android_fdsan_exchange_owner_tag",
})

LARGE_NATIVE_WARN_BYTES = 45 * 1024 * 1024  # 45 MB uncompressed native libs

# Known ARM/Thumb __ARM_NR_cacheflush (0x000f0002) patterns patched by PlayBook libbb10_compat.so.1
_PATCHED_ARM_LUAJIT = struct.pack(
    "<6I",
    0xE92D4080,
    0xE3007002,
    0xE3A02000,
    0xE340700F,
    0xEF000000,
    0xE8BD8080,
)
_PATCHED_THUMB_LIBGCC = struct.pack(
    "<10H",
    0xB480,
    0xF240,
    0x0702,
    0xF2C0,
    0x070F,
    0xF04F,
    0x0200,
    0xDF00,
    0xBC80,
    0x4770,
)
_PATCHED_THUMB_V8_A = struct.pack(
    "<10H",
    0x4401,
    0x2200,
    0xB480,
    0x4F02,
    0xDF00,
    0xBC80,
    0x4770,
    0xBF00,
    0x0002,
    0x000F,
)
_PATCHED_THUMB_V8_B = struct.pack(
    "<9H",
    0x4401,
    0x2200,
    0xB480,
    0x4F02,
    0xDF00,
    0xBC80,
    0x4770,
    0x0002,
    0x000F,
)


def _read_cstr(buf: bytes, off: int) -> str:
    if off < 0 or off >= len(buf):
        return ""
    end = buf.find(b"\x00", off)
    if end < 0:
        end = len(buf)
    return buf[off:end].decode("utf-8", errors="replace")


def _vaddr_to_offset(loads: list[tuple[int, int, int]], vaddr: int) -> int | None:
    for p_vaddr, p_offset, p_filesz in loads:
        if p_vaddr <= vaddr < p_vaddr + p_filesz:
            return p_offset + (vaddr - p_vaddr)
    return None


def _has_unpatched_cacheflush(exec_chunks: list[bytes], is_gecko_xul: bool) -> bool:
    """Detect raw ARM/Thumb __ARM_NR_cacheflush (0x000f0002) svc #0 calls not patched on PlayBook."""
    if is_gecko_xul:
        # PlayBook's libbb10_compat.so.1 patches libxul.so inline Thumb svc #0 via libmozglue hook
        return False

    lit_cf = b"\x02\x00\x0f\x00"  # .word 0x000f0002
    arm_svc = b"\x00\x00\x00\xef"  # ARM svc #0
    thumb_svc = b"\x00\xdf"  # Thumb svc #0
    thumb_movw_r7_2 = b"\x40\xf2\x02\x07"
    thumb_movt_r7_15 = b"\xc0\xf2\x0f\x07"
    arm_movw_r7_2 = b"\x02\x70\x00\xe3"
    arm_movt_r7_15 = b"\x0f\x70\x40\xe3"

    for chunk in exec_chunks:
        n = len(chunk)
        # 1. Literal-pool 0x000f0002 within 48 bytes after svc #0 (V8/custom stubs)
        pos = 0
        while True:
            idx = chunk.find(lit_cf, pos)
            if idx < 0:
                break
            pos = idx + 4
            win_s = max(0, idx - 40)
            win = chunk[win_s : min(n, idx + 8)]
            if _PATCHED_THUMB_V8_A in win or _PATCHED_THUMB_V8_B in win:
                continue
            # Check for Thumb svc #0 (aligned to 2) or ARM svc #0 (aligned to 4) before literal
            pre = chunk[win_s:idx]
            has_thumb = any(pre[i : i + 2] == thumb_svc for i in range(0, len(pre) - 1, 2))
            has_arm = any(pre[i : i + 4] == arm_svc for i in range(0, len(pre) - 3, 4))
            if has_thumb or has_arm:
                return True

        # 2. Thumb movw r7,#2 + movt r7,#15 + svc #0
        pos = 0
        while True:
            idx = chunk.find(thumb_movw_r7_2, pos)
            if idx < 0:
                break
            pos = idx + 2
            win_s = max(0, idx - 8)
            win_e = min(n, idx + 32)
            win = chunk[win_s:win_e]
            if _PATCHED_THUMB_LIBGCC in win:
                continue
            after = chunk[idx : min(n, idx + 24)]
            if thumb_movt_r7_15 in after and any(
                after[i : i + 2] == thumb_svc for i in range(0, len(after) - 1, 2)
            ):
                return True

        # 3. ARM movw r7,#2 + movt r7,#15 + svc #0
        pos = 0
        while True:
            idx = chunk.find(arm_movw_r7_2, pos)
            if idx < 0:
                break
            pos = idx + 4
            win_s = max(0, idx - 8)
            win_e = min(n, idx + 32)
            win = chunk[win_s:win_e]
            if _PATCHED_ARM_LUAJIT in win:
                continue
            after = chunk[idx : min(n, idx + 24)]
            if arm_movt_r7_15 in after and any(
                after[i : i + 4] == arm_svc for i in range(0, len(after) - 3, 4)
            ):
                return True

    return False


def parse_elf32_arm(data: bytes, lib_name: str = "") -> dict:
    """Parse an ELF32 ARM shared object in pure Python."""
    result = {
        "valid": False,
        "error": None,
        "hasSysvHash": False,
        "hasGnuHash": False,
        "needed": [],
        "verneeds": [],
        "definedSyms": set(),
        "undefStrong": set(),
        "execChunks": [],
    }
    if len(data) < 52 or data[:4] != ELF_MAGIC:
        result["error"] = "Not a valid ELF binary"
        return result

    ei_class = data[4]
    ei_data = data[5]
    if ei_class != ELFCLASS32 or ei_data != ELFDATA2LSB:
        result["error"] = f"Not 32-bit little-endian ELF (class={ei_class}, data={ei_data})"
        return result

    (
        _e_type,
        e_machine,
        _e_version,
        _e_entry,
        e_phoff,
        e_shoff,
        _e_flags,
        _e_ehsize,
        e_phentsize,
        e_phnum,
        e_shentsize,
        e_shnum,
        _e_shstrndx,
    ) = struct.unpack_from("<HHIIIIIHHHHHH", data, 16)

    if e_machine != EM_ARM:
        result["error"] = f"Wrong CPU architecture (e_machine={e_machine}, expected ARM=40)"
        return result

    result["valid"] = True
    loads: list[tuple[int, int, int]] = []
    dyn_off = None
    dyn_size = 0

    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        if off + 32 > len(data):
            break
        p_type, p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz, p_flags, _p_align = struct.unpack_from(
            "<IIIIIIII", data, off
        )
        if p_type == PT_LOAD:
            loads.append((p_vaddr, p_offset, p_filesz))
            if (p_flags & PF_X) and p_filesz > 0 and p_offset < len(data):
                result["execChunks"].append(data[p_offset : min(len(data), p_offset + p_filesz)])
        elif p_type == PT_DYNAMIC:
            dyn_off = p_offset
            dyn_size = p_filesz

    # Parse PT_DYNAMIC entries
    strtab_va = None
    strsz = 0
    symtab_va = None
    syment = 16
    hash_va = None
    gnu_hash_va = None
    verneed_va = None
    verneed_num = 0
    needed_offs: list[int] = []

    if dyn_off is not None and dyn_size >= 8:
        end_dyn = min(len(data), dyn_off + dyn_size)
        pos = dyn_off
        while pos + 8 <= end_dyn:
            d_tag, d_val = struct.unpack_from("<II", data, pos)
            pos += 8
            if d_tag == DT_NULL:
                break
            elif d_tag == DT_NEEDED:
                needed_offs.append(d_val)
            elif d_tag == DT_HASH:
                hash_va = d_val
            elif d_tag == DT_GNU_HASH:
                gnu_hash_va = d_val
            elif d_tag == DT_STRTAB:
                strtab_va = d_val
            elif d_tag == DT_STRSZ:
                strsz = d_val
            elif d_tag == DT_SYMTAB:
                symtab_va = d_val
            elif d_tag == DT_SYMENT:
                syment = d_val or 16
            elif d_tag == DT_VERNEED:
                verneed_va = d_val
            elif d_tag == DT_VERNEEDNUM:
                verneed_num = d_val

    result["hasSysvHash"] = hash_va is not None
    result["hasGnuHash"] = gnu_hash_va is not None

    # Locate dynstr
    dynstr = b""
    if strtab_va is not None:
        str_off = _vaddr_to_offset(loads, strtab_va)
        if str_off is not None:
            dynstr = data[str_off : min(len(data), str_off + (strsz or (len(data) - str_off)))]

    if dynstr:
        for noff in needed_offs:
            nm = _read_cstr(dynstr, noff)
            if nm:
                result["needed"].append(nm)

    # Parse DT_VERNEED for Android 7.0+ LIBC_N / LIBC_O / LIBM_N symbol versions
    if verneed_va is not None and verneed_num > 0 and dynstr:
        vn_off = _vaddr_to_offset(loads, verneed_va)
        if vn_off is not None:
            cur = vn_off
            for _ in range(min(verneed_num, 64)):
                if cur + 16 > len(data):
                    break
                _vn_version, vn_cnt, vn_file, vn_aux, vn_next = struct.unpack_from("<HHIII", data, cur)
                vfile = _read_cstr(dynstr, vn_file)
                aux_cur = cur + vn_aux
                for _ in range(min(vn_cnt, 256)):
                    if aux_cur + 16 > len(data):
                        break
                    _vna_hash, _vna_flags, _vna_other, vna_name, vna_next = struct.unpack_from(
                        "<IHHII", data, aux_cur
                    )
                    vname = _read_cstr(dynstr, vna_name)
                    if vname:
                        result["verneeds"].append((vfile, vname))
                    if vna_next == 0:
                        break
                    aux_cur += vna_next
                if vn_next == 0:
                    break
                cur += vn_next

    # Locate .dynsym table and symbol count
    sym_off = _vaddr_to_offset(loads, symtab_va) if symtab_va is not None else None
    nsyms = 0

    # Prefer SHT_DYNSYM section header size (works even for DT_GNU_HASH-only ELFs)
    if e_shoff and e_shentsize >= 40 and e_shnum > 0:
        for i in range(e_shnum):
            soff = e_shoff + i * e_shentsize
            if soff + 40 > len(data):
                break
            _sh_name, sh_type, _sh_flags, _sh_addr, sh_offset, sh_size, _sh_link, _sh_info, _sh_align, sh_entsize = (
                struct.unpack_from("<IIIIIIIIII", data, soff)
            )
            if sh_type == SHT_DYNSYM and sh_entsize >= 16:
                sym_off = sh_offset
                syment = sh_entsize
                nsyms = sh_size // sh_entsize
                break

    # Fall back to SysV DT_HASH nchain if section headers are stripped
    if nsyms == 0 and hash_va is not None:
        h_off = _vaddr_to_offset(loads, hash_va)
        if h_off is not None and h_off + 8 <= len(data):
            _nbucket, nchain = struct.unpack_from("<II", data, h_off)
            nsyms = nchain

    if sym_off is not None and nsyms > 0 and dynstr:
        max_syms = min(nsyms, (len(data) - sym_off) // syment)
        for idx in range(max_syms):
            ent = sym_off + idx * syment
            st_name, _st_value, _st_size, st_info, _st_other, st_shndx = struct.unpack_from("<IIIBBH", data, ent)
            if st_name == 0:
                continue
            st_bind = st_info >> 4
            if st_bind not in (1, 2):  # STB_GLOBAL=1, STB_WEAK=2
                continue
            name = _read_cstr(dynstr, st_name)
            if not name:
                continue
            if st_shndx == SHN_UNDEF:
                if st_bind == STB_GLOBAL:
                    result["undefStrong"].add(name)
            else:
                result["definedSyms"].add(name)

    return result


# Dalvik bytecode instruction lengths in 16-bit code units (opcodes 0x00..0xFF)
_DALVIK_OP_WIDTHS: tuple[int, ...] = (
    # 0x00..0x0F
    1, 1, 2, 3, 1, 2, 3, 1, 2, 3, 1, 1, 1, 1, 1, 1,
    # 0x10..0x1F
    1, 1, 1, 2, 3, 2, 2, 3, 5, 2, 2, 3, 2, 1, 1, 2,
    # 0x20..0x2F
    2, 1, 2, 2, 3, 3, 3, 1, 1, 2, 3, 3, 3, 2, 2, 2,
    # 0x30..0x3F
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1,
    # 0x40..0x4F
    1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    # 0x50..0x5F
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    # 0x60..0x6F
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3,
    # 0x70..0x7F
    3, 3, 3, 1, 3, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1,
    # 0x80..0x8F
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    # 0x90..0x9F
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    # 0xA0..0xAF
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    # 0xB0..0xBF
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    # 0xC0..0xCF
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    # 0xD0..0xDF
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    # 0xE0..0xEF
    2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    # 0xF0..0xFF
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 4, 4, 3, 3, 2, 2,
)

_DALVIK_INVOKE_OPS = frozenset({
    0x6E, 0x6F, 0x70, 0x71, 0x72,  # invoke-virtual/super/direct/static/interface
    0x74, 0x75, 0x76, 0x77, 0x78,  # invoke-*/range
})

_MULTIDEX_PKG_PREFIXES = (
    "Landroidx/multidex/",
    "Landroid/support/multidex/",
)

_MULTIDEX_LOADER_TYPES = frozenset({
    "Ldalvik/system/DexFile;",
    "Ldalvik/system/DexClassLoader;",
})


def _read_uleb128(buf: bytes, pos: int) -> tuple[int, int]:
    val = 0
    shift = 0
    n = len(buf)
    while pos < n:
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if (b & 0x80) == 0:
            break
        shift += 7
    return val, pos


def _fqcn_to_dex_desc(fqcn: str) -> str:
    return "L" + fqcn.replace(".", "/") + ";"


def _resolve_manifest_class(package: str | None, name: str) -> str:
    if name.startswith("."):
        return (package or "") + name
    if "." not in name and package:
        return f"{package}.{name}"
    return name


def _parse_axml_components(axml: bytes) -> dict | None:
    """Parse package, <application android:name>, and enabled manifest components from binary AXML."""
    if len(axml) < 8:
        return None
    root_type, root_hdr, root_size = struct.unpack_from("<HHI", axml, 0)
    if root_type != 0x0003 or root_hdr < 8:
        return None
    end_limit = min(len(axml), root_size) if root_size >= root_hdr else len(axml)

    strings: list[str] = []
    res_ids: list[int] = []
    package: str | None = None
    application: str | None = None
    components: list[tuple[str, str]] = []

    pos = root_hdr
    while pos + 8 <= end_limit:
        ctype, hdr_size, csize = struct.unpack_from("<HHI", axml, pos)
        if csize < 8 or pos + csize > end_limit:
            break

        if ctype == 0x0001 and csize >= 28:  # RES_STRING_POOL_TYPE
            str_count, _style_count, flags, str_start, _style_start = struct.unpack_from("<5I", axml, pos + 8)
            is_utf8 = bool(flags & 0x100)
            pool_base = pos + str_start
            off_base = pos + hdr_size
            strings = []
            for i in range(str_count):
                o_pos = off_base + i * 4
                if o_pos + 4 > pos + csize:
                    break
                s_off = pool_base + struct.unpack_from("<I", axml, o_pos)[0]
                if s_off >= pos + csize:
                    strings.append("")
                    continue
                if is_utf8:
                    # Skip UTF-16 char length (1 or 2 bytes)
                    b0 = axml[s_off]
                    p = s_off + (2 if (b0 & 0x80) else 1)
                    if p >= pos + csize:
                        strings.append("")
                        continue
                    b1 = axml[p]
                    if b1 & 0x80:
                        if p + 1 >= pos + csize:
                            strings.append("")
                            continue
                        byte_len = ((b1 & 0x7F) << 8) | axml[p + 1]
                        p += 2
                    else:
                        byte_len = b1
                        p += 1
                    strings.append(axml[p : min(pos + csize, p + byte_len)].decode("utf-8", errors="replace"))
                else:
                    if s_off + 2 > pos + csize:
                        strings.append("")
                        continue
                    u0 = struct.unpack_from("<H", axml, s_off)[0]
                    if u0 & 0x8000:
                        if s_off + 4 > pos + csize:
                            strings.append("")
                            continue
                        u1 = struct.unpack_from("<H", axml, s_off + 2)[0]
                        char_len = ((u0 & 0x7FFF) << 16) | u1
                        p = s_off + 4
                    else:
                        char_len = u0
                        p = s_off + 2
                    strings.append(axml[p : min(pos + csize, p + char_len * 2)].decode("utf-16-le", errors="replace"))

        elif ctype == 0x0180:  # RES_XML_RESOURCE_MAP_TYPE
            count = (csize - hdr_size) // 4
            if count > 0 and pos + hdr_size + count * 4 <= pos + csize:
                res_ids = list(struct.unpack_from(f"<{count}I", axml, pos + hdr_size))

        elif ctype == 0x0102 and pos + hdr_size + 20 <= pos + csize:  # RES_XML_START_ELEMENT_TYPE
            _ns_idx, name_idx, attr_start, attr_size, attr_count = struct.unpack_from("<iiHHH", axml, pos + hdr_size)
            tag = strings[name_idx] if 0 <= name_idx < len(strings) else ""
            if tag in ("manifest", "application", "activity", "service", "receiver", "provider"):
                attr_base = pos + hdr_size + attr_start
                elem_name: str | None = None
                elem_enabled = True
                for i in range(attr_count):
                    aoff = attr_base + i * attr_size
                    if attr_size < 20 or aoff + 20 > pos + csize:
                        break
                    _a_ns, a_name_idx, raw_val, _vsz, _res0, vtype, vdata = struct.unpack_from("<iiiHBBI", axml, aoff)
                    aname = strings[a_name_idx] if 0 <= a_name_idx < len(strings) else ""
                    rid = res_ids[a_name_idx] if 0 <= a_name_idx < len(res_ids) else 0

                    def _attr_str() -> str | None:
                        if 0 <= raw_val < len(strings):
                            return strings[raw_val]
                        if vtype == 3 and 0 <= vdata < len(strings):
                            return strings[vdata]
                        return None

                    if tag == "manifest" and aname == "package":
                        pkg_val = _attr_str()
                        if pkg_val:
                            package = pkg_val
                    elif rid == 0x01010003 or aname == "name":
                        elem_name = _attr_str()
                    elif rid == 0x0101000E or aname == "enabled":
                        if vtype == 0x12 and vdata == 0:
                            elem_enabled = False

                if elem_name:
                    fqcn = _resolve_manifest_class(package, elem_name)
                    if tag == "application":
                        application = fqcn
                    elif elem_enabled:
                        components.append((tag, fqcn))

        pos += csize

    if package is None and application is None and not components:
        return None
    return {"package": package, "application": application, "components": components}


class _PrimaryDexIndex:
    """Lazy stdlib-only index of classes, superclasses, and method calls in classes.dex."""

    def __init__(self, data: bytes) -> None:
        self.data = data
        self.valid = False
        self.class_defs: dict[str, tuple[str | None, int]] = {}
        self._str_size = 0
        self._str_off = 0
        self._type_size = 0
        self._type_off = 0
        self._meth_size = 0
        self._meth_off = 0
        self._str_cache: dict[int, str] = {}
        self._type_cache: dict[int, str] = {}

        if len(data) < 112 or data[:4] != b"dex\n" or data[7:8] != b"\x00":
            return

        (
            self._str_size,
            self._str_off,
            self._type_size,
            self._type_off,
            _proto_size,
            _proto_off,
            _field_size,
            _field_off,
            self._meth_size,
            self._meth_off,
            cls_size,
            cls_off,
        ) = struct.unpack_from("<12I", data, 56)

        if cls_off + cls_size * 32 > len(data):
            return

        for i in range(cls_size):
            cidx, _acc, sidx, _ioff, _src, _ann, cdoff, _sv = struct.unpack_from("<8I", data, cls_off + i * 32)
            cname = self.type_name(cidx)
            if not cname:
                continue
            sname = self.type_name(sidx) if sidx != 0xFFFFFFFF else None
            self.class_defs[cname] = (sname, cdoff)

        self.valid = True

    def string(self, idx: int) -> str:
        cached = self._str_cache.get(idx)
        if cached is not None:
            return cached
        if idx < 0 or idx >= self._str_size:
            return ""
        off_pos = self._str_off + idx * 4
        if off_pos + 4 > len(self.data):
            return ""
        s_off = struct.unpack_from("<I", self.data, off_pos)[0]
        if s_off >= len(self.data):
            return ""
        _, p = _read_uleb128(self.data, s_off)
        end = self.data.find(b"\x00", p)
        if end < 0:
            end = len(self.data)
        val = self.data[p:end].decode("utf-8", errors="replace")
        self._str_cache[idx] = val
        return val

    def type_name(self, idx: int) -> str:
        cached = self._type_cache.get(idx)
        if cached is not None:
            return cached
        if idx < 0 or idx >= self._type_size:
            return ""
        off_pos = self._type_off + idx * 4
        if off_pos + 4 > len(self.data):
            return ""
        s_idx = struct.unpack_from("<I", self.data, off_pos)[0]
        val = self.string(s_idx)
        self._type_cache[idx] = val
        return val

    def method_class(self, method_idx: int) -> str:
        if method_idx < 0 or method_idx >= self._meth_size:
            return ""
        off = self._meth_off + method_idx * 8
        if off + 8 > len(self.data):
            return ""
        cidx = struct.unpack_from("<H", self.data, off)[0]
        return self.type_name(cidx)

    def invoked_classes(self, class_desc: str) -> set[str]:
        """Return all defining class descriptors invoked by methods of class_desc."""
        entry = self.class_defs.get(class_desc)
        if not entry:
            return set()
        _sup, cdoff = entry
        if cdoff == 0 or cdoff >= len(self.data):
            return set()

        buf = self.data
        n = len(buf)
        pos = cdoff
        static_fields, pos = _read_uleb128(buf, pos)
        inst_fields, pos = _read_uleb128(buf, pos)
        direct_methods, pos = _read_uleb128(buf, pos)
        virtual_methods, pos = _read_uleb128(buf, pos)

        for _ in range(static_fields + inst_fields):
            _, pos = _read_uleb128(buf, pos)
            _, pos = _read_uleb128(buf, pos)

        called: set[str] = set()
        for count in (direct_methods, virtual_methods):
            for _ in range(count):
                _, pos = _read_uleb128(buf, pos)  # method_idx_diff
                _, pos = _read_uleb128(buf, pos)  # access_flags
                code_off, pos = _read_uleb128(buf, pos)
                if code_off == 0 or code_off + 16 > n:
                    continue
                insns_size = struct.unpack_from("<I", buf, code_off + 12)[0]
                insns_start = code_off + 16
                if insns_size == 0 or insns_start + insns_size * 2 > n:
                    continue
                insns = struct.unpack_from(f"<{insns_size}H", buf, insns_start)
                pc = 0
                while pc < insns_size:
                    unit = insns[pc]
                    if unit == 0x0100 and pc + 1 < insns_size:
                        pc += insns[pc + 1] * 2 + 4
                        continue
                    if unit == 0x0200 and pc + 1 < insns_size:
                        pc += insns[pc + 1] * 4 + 2
                        continue
                    if unit == 0x0300 and pc + 3 < insns_size:
                        ew = insns[pc + 1]
                        sz = insns[pc + 2] | (insns[pc + 3] << 16)
                        pc += (sz * ew + 1) // 2 + 4
                        continue
                    op = unit & 0xFF
                    if op in _DALVIK_INVOKE_OPS and pc + 1 < insns_size:
                        mcls = self.method_class(insns[pc + 1])
                        if mcls:
                            called.add(mcls)
                    pc += _DALVIK_OP_WIDTHS[op]
        return called


def _is_multidex_type(desc: str) -> bool:
    return desc.startswith(_MULTIDEX_PKG_PREFIXES) or desc in _MULTIDEX_LOADER_TYPES


def _check_multidex(zf: zipfile.ZipFile, dex_count: int) -> list[dict]:
    """Detect MultiDex APKs that fail to initialize MultiDex in Application (Android 4.3 Dalvik)."""
    if dex_count <= 1:
        return []
    try:
        axml_raw = zf.read("AndroidManifest.xml")
        dex_raw = zf.read("classes.dex")
    except (KeyError, OSError, zipfile.BadZipFile):
        return []

    manifest = _parse_axml_components(axml_raw)
    if not manifest:
        return []
    dex = _PrimaryDexIndex(dex_raw)
    if not dex.valid:
        return []

    app_fqcn = manifest["application"]
    app_desc = _fqcn_to_dex_desc(app_fqcn) if app_fqcn else None

    multidex_initialized = False
    app_missing = False

    if app_desc:
        if _is_multidex_type(app_desc):
            multidex_initialized = True
        elif app_desc == "Landroid/app/Application;":
            multidex_initialized = False
        elif app_desc not in dex.class_defs:
            app_missing = True
        else:
            # 1. Walk Application superclass chain in classes.dex (handles both MultiDexApplication
            #    and ProGuard/R8-minified subclasses like Landroidx/multidex/b;).
            chain: list[str] = []
            cur: str | None = app_desc
            seen: set[str] = set()
            while cur and cur not in seen:
                seen.add(cur)
                if _is_multidex_type(cur):
                    multidex_initialized = True
                    break
                if cur in ("Landroid/app/Application;", "Ljava/lang/Object;"):
                    break
                if cur not in dex.class_defs:
                    break
                chain.append(cur)
                cur = dex.class_defs[cur][0]

            # 2. Check bytecode of Application + superclasses (+ 1 hop of helper classes in classes.dex)
            #    for direct MultiDex.install() or DexClassLoader/DexFile calls.
            if not multidex_initialized and chain:
                frontier = list(chain)
                visited: set[str] = set(chain)
                for depth in range(2):
                    next_frontier: list[str] = []
                    for cls in frontier:
                        for callee_cls in dex.invoked_classes(cls):
                            if _is_multidex_type(callee_cls):
                                multidex_initialized = True
                                break
                            if (
                                depth == 0
                                and callee_cls not in visited
                                and callee_cls in dex.class_defs
                                and not callee_cls.startswith(("Ljava/", "Ljavax/", "Landroid/", "Lkotlin/"))
                            ):
                                visited.add(callee_cls)
                                next_frontier.append(callee_cls)
                        if multidex_initialized:
                            break
                    if multidex_initialized or not next_frontier:
                        break
                    frontier = next_frontier

    if multidex_initialized:
        return []

    if app_missing and app_fqcn:
        return [{
            "severity": "fail",
            "code": "multidex_uninitialized",
            "message": (
                f"APK has {dex_count} DEX files without MultiDex initialization and "
                f"Application class {app_fqcn} is not in classes.dex (crashes on Android 4.3 Dalvik)."
            ),
            "lib": None,
        }]

    components = manifest["components"]
    missing = [
        (tag, fqcn)
        for tag, fqcn in components
        if _fqcn_to_dex_desc(fqcn) not in dex.class_defs
    ]
    if missing:
        missing_sorted = sorted(missing, key=lambda x: (0 if x[0] == "activity" else 1, x[1]))
        sample_names = [fqcn.rsplit(".", 1)[-1] for _, fqcn in missing_sorted[:3]]
        sample = ", ".join(sample_names)
        return [{
            "severity": "fail",
            "code": "multidex_uninitialized",
            "message": (
                f"APK has {dex_count} DEX files without MultiDex initialization in Application; "
                f"{len(missing)}/{len(components)} manifest component(s) (e.g. {sample}) "
                f"are missing from classes.dex (crashes on Android 4.3 Dalvik)."
            ),
            "lib": None,
        }]

    return [{
        "severity": "warn",
        "code": "multidex_uninitialized",
        "message": (
            f"APK has {dex_count} DEX files without MultiDex initialization in Application; "
            f"Android 4.3 Dalvik only loads classes.dex and may crash when secondary DEX classes are used."
        ),
        "lib": None,
    }]


def inspect_apk(apk_path: str, target_sdk: int | None = None) -> dict:
    """Inspect a local APK file and return a structured compatibility report."""
    issues: list[dict] = []
    if not os.path.isfile(apk_path):
        return {
            "status": "fail",
            "label": "Missing file",
            "pureJava": True,
            "abis": [],
            "selectedAbi": None,
            "soCount": 0,
            "nativeBytes": 0,
            "nativeMb": 0.0,
            "shimmedSyms": [],
            "issues": [{"severity": "fail", "code": "missing_file", "message": "APK file not found.", "lib": None}],
        }

    try:
        zf = zipfile.ZipFile(apk_path, "r")
    except (zipfile.BadZipFile, OSError) as exc:
        return {
            "status": "fail",
            "label": "Corrupt APK",
            "pureJava": True,
            "abis": [],
            "selectedAbi": None,
            "soCount": 0,
            "nativeBytes": 0,
            "nativeMb": 0.0,
            "shimmedSyms": [],
            "issues": [{"severity": "fail", "code": "bad_zip", "message": f"Invalid APK/ZIP archive: {exc}", "lib": None}],
        }

    with zf:
        by_abi: dict[str, list[zipfile.ZipInfo]] = {}
        has_dex = False
        dex_count = 0
        for info in zf.infolist():
            nm = info.filename
            if nm == "classes.dex":
                has_dex = True
                dex_count += 1
            elif "/" not in nm and nm.startswith("classes") and nm.endswith(".dex") and nm[7:-4].isdigit():
                dex_count += 1
            if nm.startswith("lib/") and nm.endswith(".so"):
                parts = nm.split("/")
                if len(parts) == 3 and parts[1]:
                    by_abi.setdefault(parts[1], []).append(info)

        if not has_dex:
            issues.append({
                "severity": "fail",
                "code": "no_dex",
                "message": "Missing classes.dex (not a valid installable Android APK).",
                "lib": None,
            })
        elif dex_count > 1:
            issues.extend(_check_multidex(zf, dex_count))

        abis = sorted(by_abi.keys())
        if not abis:
            if target_sdk and target_sdk >= 31:
                issues.append({
                    "severity": "info",
                    "code": "high_target_sdk",
                    "message": f"Targets Android API {target_sdk} - pure Java binary passed static checks, verify runtime behavior on 4.3.",
                    "lib": None,
                })
            has_fail = any(i["severity"] == "fail" for i in issues)
            has_warn = any(i["severity"] == "warn" for i in issues)
            if has_fail:
                status, label = "fail", "Incompatible"
            elif has_warn:
                status, label = "warn", "Check on device"
            else:
                status, label = "ok", "Compatible"
            return {
                "status": status,
                "label": label,
                "pureJava": True,
                "abis": [],
                "selectedAbi": None,
                "soCount": 0,
                "nativeBytes": 0,
                "nativeMb": 0.0,
                "shimmedSyms": [],
                "issues": issues,
            }

        selected_abi = None
        if "armeabi-v7a" in by_abi:
            selected_abi = "armeabi-v7a"
        elif "armeabi" in by_abi:
            selected_abi = "armeabi"

        if not selected_abi:
            issues.append({
                "severity": "fail",
                "code": "no_armv7",
                "message": f"No armeabi-v7a native library (APK only contains: {', '.join(abis)}).",
                "lib": None,
            })
            return {
                "status": "fail",
                "label": "Incompatible",
                "pureJava": False,
                "abis": abis,
                "selectedAbi": None,
                "soCount": 0,
                "nativeBytes": 0,
                "nativeMb": 0.0,
                "shimmedSyms": [],
                "issues": issues,
            }

        so_infos = by_abi[selected_abi]
        native_bytes = sum(i.file_size for i in so_infos)
        native_mb = round(native_bytes / (1024 * 1024), 1)
        so_names = {os.path.basename(i.filename) for i in so_infos}
        has_mozglue = "libmozglue.so" in so_names

        parsed_libs: list[tuple[str, dict]] = []
        all_defined: set[str] = set()

        for info in so_infos:
            lib_name = os.path.basename(info.filename)
            raw = zf.read(info)
            parsed = parse_elf32_arm(raw, lib_name)
            parsed_libs.append((lib_name, parsed))
            all_defined |= parsed["definedSyms"]

        shimmed_used: set[str] = set()

        for lib_name, parsed in parsed_libs:
            if not parsed["valid"]:
                issues.append({
                    "severity": "fail",
                    "code": "bad_elf",
                    "message": f"{lib_name}: {parsed['error']}.",
                    "lib": lib_name,
                })
                continue

            if parsed["hasGnuHash"] and not parsed["hasSysvHash"]:
                issues.append({
                    "severity": "fail",
                    "code": "gnu_hash_only",
                    "message": f"{lib_name} uses DT_GNU_HASH without SysV DT_HASH (crashes Android 4.3 linker).",
                    "lib": lib_name,
                })

            # Note: NDK r19+ tags Android's minimal libstdc++.so (new/delete/__cxa_pure_virtual)
            # with LIBC_O even when targeting API 16; those 5 symbols exist in Android 4.3
            # libstdc++.so and Bionic 4.3 ignores ELF symbol versions. Only flag LIBC_N+ on
            # libc.so / libm.so / libdl.so (actual Android 7.0+ Bionic APIs).
            bad_vers = sorted({
                f"{vf}:{vn}" if vf else vn
                for vf, vn in parsed["verneeds"]
                if vf != "libstdc++.so" and any(vn.startswith(pref) for pref in POST_API18_VER_PREFIXES)
            })
            if bad_vers:
                issues.append({
                    "severity": "fail",
                    "code": "bionic_verneed",
                    "message": f"{lib_name} requires Android 7.0+ Bionic symbol version(s): {', '.join(bad_vers)}.",
                    "lib": lib_name,
                })

            unresolved = parsed["undefStrong"] - all_defined
            missing_syms = sorted(unresolved & MISSING_POST_API18_BIONIC_SYMS)
            if missing_syms:
                shown = ", ".join(missing_syms[:6])
                extra = f" (+{len(missing_syms) - 6} more)" if len(missing_syms) > 6 else ""
                issues.append({
                    "severity": "fail",
                    "code": "missing_bionic_sym",
                    "message": f"{lib_name} imports Android 5.0+ symbol(s) absent from BB10 4.3: {shown}{extra}.",
                    "lib": lib_name,
                })

            shimmed_used |= (unresolved & SHIMMED_API21_SYMS)

            is_gecko_xul = (lib_name == "libxul.so" and has_mozglue)
            if _has_unpatched_cacheflush(parsed["execChunks"], is_gecko_xul):
                issues.append({
                    "severity": "warn",
                    "code": "unpatched_cacheflush",
                    "message": f"{lib_name} contains an unpatched ARM/Thumb cacheflush syscall (may crash on PlayBook; fine on BB10 Leap).",
                    "lib": lib_name,
                })

        if native_bytes >= LARGE_NATIVE_WARN_BYTES:
            issues.append({
                "severity": "warn",
                "code": "large_native_lib",
                "message": f"Large native libraries ({native_mb:.1f} MB) - heavy on PlayBook 1 GB RAM; better suited for BB10 Leap (2 GB).",
                "lib": None,
            })

        if shimmed_used:
            issues.append({
                "severity": "info",
                "code": "shimmed_api21",
                "message": f"Uses Afterlife API 21 shim symbol(s): {', '.join(sorted(shimmed_used))}.",
                "lib": None,
            })

        if target_sdk and target_sdk >= 31:
            issues.append({
                "severity": "info",
                "code": "high_target_sdk",
                "message": f"Targets Android API {target_sdk} - native binary checks passed, verify UI/runtime behavior on 4.3.",
                "lib": None,
            })

        has_fail = any(i["severity"] == "fail" for i in issues)
        has_warn = any(i["severity"] == "warn" for i in issues)
        if has_fail:
            status, label = "fail", "Incompatible"
        elif has_warn:
            status, label = "warn", "Check on device"
        else:
            status, label = "ok", "Compatible"

        return {
            "status": status,
            "label": label,
            "pureJava": False,
            "abis": abis,
            "selectedAbi": selected_abi,
            "soCount": len(so_infos),
            "nativeBytes": native_bytes,
            "nativeMb": native_mb,
            "shimmedSyms": sorted(shimmed_used),
            "issues": issues,
        }


class ApkCompatCache:
    """Thread-safe (path, mtime_ns, size, target_sdk) cache for APK inspections."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._cache: dict[tuple[str, int, int, int | None], dict] = {}

    def inspect(self, apk_path: str, st: os.stat_result | None = None, target_sdk: int | None = None) -> dict:
        if st is None:
            try:
                st = os.stat(apk_path)
            except OSError:
                return inspect_apk(apk_path, target_sdk=target_sdk)
        key = (apk_path, st.st_mtime_ns, st.st_size, target_sdk)
        with self._lock:
            cached = self._cache.get(key)
        if cached is not None:
            return cached
        report = inspect_apk(apk_path, target_sdk=target_sdk)
        with self._lock:
            self._cache[key] = report
        return report


def main() -> int:
    ap = argparse.ArgumentParser(description="Inspect APK files for BB10 / PlayBook Android 4.3 compatibility")
    ap.add_argument("--json", action="store_true", help="Output JSON report")
    ap.add_argument("apks", nargs="+", help="APK file(s) to inspect")
    args = ap.parse_args()

    results = {}
    any_fail = False
    for path in args.apks:
        rep = inspect_apk(path)
        results[path] = rep
        if rep["status"] == "fail":
            any_fail = True

    if args.json:
        print(json.dumps(results, indent=2))
    else:
        for path, rep in results.items():
            tag = rep["status"].upper().ljust(4)
            kind = "pure-java" if rep["pureJava"] else f"{rep['selectedAbi'] or 'no-armv7'} ({rep['soCount']} .so, {rep['nativeMb']:.1f} MB)"
            print(f"[{tag}] {os.path.basename(path)} | {rep['label']} | {kind}")
            for iss in rep["issues"]:
                print(f"       - ({iss['severity']}) {iss['message']}")
    return 1 if any_fail else 0


if __name__ == "__main__":
    sys.exit(main())
