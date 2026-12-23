#!/usr/bin/env python3
"""Cross-compile clean-room libtls12_unlock.so for BB10 Android 4.3 (ARMv7 QNX)."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LEAP_DIR = os.path.abspath(os.path.join(HERE, ".."))
REPO_DIR = os.path.abspath(os.path.join(LEAP_DIR, ".."))

QNX_TARGET = os.environ.get(
    "QNX_TARGET",
    os.path.join(REPO_DIR, "playbook/sdk/psyden-gcc9/playbook-gcc9/qnx650"),
)
QNX_HOST = os.environ.get("QNX_HOST", os.path.join(QNX_TARGET, "x86_64-linux"))
CC = os.path.join(QNX_TARGET, "bin/arm-blackberry-qnx8eabi-gcc")

SRC = os.path.join(LEAP_DIR, "src/tls12_unlock.c")
OUT_DIR = os.path.join(LEAP_DIR, "out")
OUT_SO = os.path.join(OUT_DIR, "libtls12_unlock.so")


def compiler_usable(cc):
    """A Linux x86_64 cross-compiler exists in the repo but cannot run on macOS."""
    if not (os.path.isfile(cc) and os.access(cc, os.X_OK)):
        return False
    try:
        subprocess.run(
            [cc, "--version"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
            timeout=10,
        )
        return True
    except (OSError, subprocess.SubprocessError):
        return False


def main():
    force = "--force" in sys.argv[1:]
    usable = compiler_usable(CC)
    if not force and os.path.isfile(OUT_SO):
        if os.path.getmtime(OUT_SO) >= os.path.getmtime(SRC):
            size = os.path.getsize(OUT_SO)
            print(f"Using up-to-date {OUT_SO} ({size} bytes; pass --force to rebuild)")
            return
        if not usable:
            size = os.path.getsize(OUT_SO)
            print(f"Using pre-built {OUT_SO} ({size} bytes; cross-compiler not runnable on this host)")
            return

    if not usable:
        if os.path.isfile(OUT_SO) and os.path.getsize(OUT_SO) > 0:
            size = os.path.getsize(OUT_SO)
            print(f"Using pre-built {OUT_SO} ({size} bytes; cross-compiler not runnable on this host)")
            return
        print(f"ERROR: cross-compiler not runnable: {CC}", file=sys.stderr)
        print("Tip: run common/scripts/fetch-prebuilt.sh to download pre-built binaries and skip building,", file=sys.stderr)
        print("or set QNX_TARGET to your Psyden GCC 9.3 QNX toolchain root.", file=sys.stderr)
        sys.exit(1)

    os.makedirs(OUT_DIR, exist_ok=True)
    env = os.environ.copy()
    env["QNX_TARGET"] = QNX_TARGET
    env["QNX_HOST"] = QNX_HOST
    env.setdefault("QNX_ABI", "arm-blackberry-qnx8eabi")
    env.setdefault("QNX_INC", os.path.join(QNX_TARGET, "include"))
    env.setdefault("QNX_BIN", os.path.join(QNX_TARGET, "bin"))
    env.setdefault("QNX_PREBUILT", os.path.join(QNX_TARGET, env["QNX_ABI"]))
    env.setdefault("QNX_PREBUILT_BIN", os.path.join(QNX_HOST, env["QNX_ABI"], "bin"))
    env.setdefault("QNX_PREBUILT_LIBEXEC", os.path.join(QNX_HOST, env["QNX_ABI"], "lib"))
    env.setdefault(
        "QNX_PREBUILT_GCCLIB",
        os.path.join(env["QNX_PREBUILT_LIBEXEC"], "gcc", env["QNX_ABI"], "9.3.0"),
    )

    cmd = [
        CC,
        "-march=armv7-a",
        "-mfpu=neon",
        "-mfloat-abi=softfp",
        "-O2",
        "-fPIC",
        "-Wall",
        "-Wextra",
        "-shared",
        "-static-libgcc",
        "-Wl,-soname,libtls12_unlock.so",
        "-o",
        OUT_SO,
        SRC,
    ]
    print("+", " ".join(cmd))
    subprocess.run(cmd, env=env, check=True)
    size = os.path.getsize(OUT_SO)
    print(f"Built {OUT_SO} ({size} bytes)")


if __name__ == "__main__":
    main()
