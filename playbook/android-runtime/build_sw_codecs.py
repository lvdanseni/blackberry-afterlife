#!/usr/bin/env python3
"""Download and cross-compile static libvpx (VP9 decoder, ARMv7 NEON) and
libopus (fixed-point ARMv7 NEON) for PlayBook QNX ARMv7 (softfp, -fPIC).

Outputs:
  out/sw-codecs/install/lib/libvpx.a
  out/sw-codecs/install/lib/libopus.a
  out/sw-codecs/install/include/vpx/...
  out/sw-codecs/install/include/opus/...
"""
import os
import shutil
import subprocess
import tarfile
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
PLAYBOOK_DIR = os.path.abspath(os.path.join(HERE, ".."))
QNX_TARGET = os.path.join(PLAYBOOK_DIR, "sdk/psyden-gcc9/playbook-gcc9/qnx650")
QNX_HOST = os.path.join(QNX_TARGET, "x86_64-linux")
PREFIX_BIN = os.path.join(QNX_TARGET, "bin")
CROSS = os.path.join(PREFIX_BIN, "arm-blackberry-qnx8eabi-")

WORK = os.path.join(HERE, "out", "sw-codecs")
SRC_DIR = os.path.join(WORK, "src")
BUILD_DIR = os.path.join(WORK, "build")
INSTALL_DIR = os.path.join(WORK, "install")

VPX_VER = "1.13.1"
VPX_URL = f"https://github.com/webmproject/libvpx/archive/refs/tags/v{VPX_VER}.tar.gz"
VPX_TGZ = os.path.join(SRC_DIR, f"libvpx-{VPX_VER}.tar.gz")

OPUS_VER = "1.5.2"
OPUS_URL = f"https://downloads.xiph.org/releases/opus/opus-{OPUS_VER}.tar.gz"
OPUS_TGZ = os.path.join(SRC_DIR, f"opus-{OPUS_VER}.tar.gz")

CPU_FLAGS = "-march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp -O2 -fPIC"


def run(cmd, cwd=None, env=None):
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=cwd, env=env, check=True)


def fetch(url, dest):
    if os.path.isfile(dest) and os.path.getsize(dest) > 100_000:
        return
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    tmp = dest + ".part"
    print(f"Downloading {url} -> {dest}", flush=True)
    req = urllib.request.Request(url, headers={"User-Agent": "blackberry-afterlife/1.0"})
    with urllib.request.urlopen(req, timeout=60) as resp, open(tmp, "wb") as out:
        shutil.copyfileobj(resp, out)
    os.replace(tmp, dest)


def extract(tgz, dest_dir):
    if os.path.isdir(dest_dir):
        return
    os.makedirs(os.path.dirname(dest_dir), exist_ok=True)
    with tarfile.open(tgz, "r:gz") as tf:
        top = tf.getnames()[0].split("/")[0]
        tf.extractall(os.path.dirname(dest_dir))
    extracted = os.path.join(os.path.dirname(dest_dir), top)
    if extracted != dest_dir:
        os.rename(extracted, dest_dir)


def qnx_env():
    env = os.environ.copy()
    env["QNX_TARGET"] = QNX_TARGET
    env["QNX_HOST"] = QNX_HOST
    env["QNX_ABI"] = "arm-blackberry-qnx8eabi"
    env["QNX_INC"] = os.path.join(QNX_TARGET, "include")
    env["QNX_BIN"] = os.path.join(QNX_TARGET, "bin")
    env["QNX_PREBUILT"] = os.path.join(QNX_TARGET, env["QNX_ABI"])
    env["QNX_PREBUILT_BIN"] = os.path.join(QNX_HOST, env["QNX_ABI"], "bin")
    env["QNX_PREBUILT_LIBEXEC"] = os.path.join(QNX_HOST, env["QNX_ABI"], "lib")
    env["QNX_PREBUILT_GCCLIB"] = os.path.join(env["QNX_PREBUILT_LIBEXEC"], "gcc", env["QNX_ABI"], "9.3.0")
    env["PATH"] = f"{PREFIX_BIN}:{env['QNX_PREBUILT_BIN']}:{env.get('PATH', '')}"
    return env


def build_libvpx():
    vpx_a = os.path.join(INSTALL_DIR, "lib", "libvpx.a")
    if os.path.isfile(vpx_a):
        print(f"libvpx already built: {vpx_a}")
        return
    fetch(VPX_URL, VPX_TGZ)
    vpx_src = os.path.join(SRC_DIR, f"libvpx-{VPX_VER}")
    extract(VPX_TGZ, vpx_src)

    bdir = os.path.join(BUILD_DIR, "libvpx")
    if os.path.isdir(bdir):
        shutil.rmtree(bdir)
    os.makedirs(bdir, exist_ok=True)

    env = qnx_env()
    env["CROSS"] = CROSS
    env["CC"] = CROSS + "gcc"
    env["CXX"] = CROSS + "g++"
    env["AR"] = CROSS + "ar"
    env["LD"] = CROSS + "gcc"
    env["AS"] = CROSS + "as"
    env["STRIP"] = CROSS + "strip"
    env["CFLAGS"] = CPU_FLAGS
    env["CXXFLAGS"] = CPU_FLAGS

    run([
        os.path.join(vpx_src, "configure"),
        f"--prefix={INSTALL_DIR}",
        "--target=armv7-linux-gcc",
        "--enable-pic",
        "--enable-static",
        "--disable-shared",
        "--disable-examples",
        "--disable-docs",
        "--disable-tools",
        "--disable-unit-tests",
        "--disable-install-bins",
        "--disable-install-srcs",
        "--disable-vp8",
        "--disable-vp9-encoder",
        "--enable-vp9-decoder",
        "--enable-neon",
        "--disable-runtime-cpu-detect",
        "--enable-multithread",
        f"--extra-cflags={CPU_FLAGS}",
    ], cwd=bdir, env=env)

    # Patch out Linux-only -lpthread if libvpx links anything (QNX puts pthread in libc)
    jobs = str(max(1, os.cpu_count() or 4))
    run(["make", f"-j{jobs}", "libvpx.a"], cwd=bdir, env=env)
    run(["make", "install"], cwd=bdir, env=env)
    print(f"Built {vpx_a} ({os.path.getsize(vpx_a)} bytes)")


def build_libopus():
    opus_a = os.path.join(INSTALL_DIR, "lib", "libopus.a")
    if os.path.isfile(opus_a):
        print(f"libopus already built: {opus_a}")
        return
    fetch(OPUS_URL, OPUS_TGZ)
    opus_src = os.path.join(SRC_DIR, f"opus-{OPUS_VER}")
    extract(OPUS_TGZ, opus_src)

    bdir = os.path.join(BUILD_DIR, "libopus")
    if os.path.isdir(bdir):
        shutil.rmtree(bdir)
    os.makedirs(bdir, exist_ok=True)

    env = qnx_env()
    env["CC"] = CROSS + "gcc"
    env["AR"] = CROSS + "ar"
    env["RANLIB"] = CROSS + "ranlib"
    env["STRIP"] = CROSS + "strip"
    env["CFLAGS"] = CPU_FLAGS

    run([
        os.path.join(opus_src, "configure"),
        f"--prefix={INSTALL_DIR}",
        "--host=arm-linux-gnueabi",
        "--enable-static",
        "--disable-shared",
        "--with-pic",
        "--enable-fixed-point",
        "--disable-doc",
        "--disable-extra-programs",
        "--disable-rtcd",
    ], cwd=bdir, env=env)

    jobs = str(max(1, os.cpu_count() or 4))
    run(["make", f"-j{jobs}"], cwd=bdir, env=env)
    run(["make", "install"], cwd=bdir, env=env)
    print(f"Built {opus_a} ({os.path.getsize(opus_a)} bytes)")


def main():
    os.makedirs(INSTALL_DIR, exist_ok=True)
    build_libvpx()
    build_libopus()


if __name__ == "__main__":
    main()
