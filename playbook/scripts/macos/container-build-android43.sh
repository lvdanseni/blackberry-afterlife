#!/bin/bash
# Runs INSIDE a linux/amd64 Debian bookworm container (see podman-build.sh):
#   /w   = this repository (bind mount from the Mac)
#   /w/playbook/sdk = the "pbsdk" named volume (case-sensitive ext4; the Mac's APFS is not)
#   /dl  = downloaded Psyden toolchain tarballs (read-only)
# Builds everything playbook/android-runtime/deploy.sh would build, so deploy.sh on
# the Mac only has to copy files over SSH.
set -euxo pipefail
export DEBIAN_FRONTEND=noninteractive
# aapt/zipalign in build-tools 23.0.3 are 32-bit i386 binaries.
dpkg --add-architecture i386
apt-get update -qq
apt-get install -y -qq python3 openjdk-17-jdk-headless openssl unzip curl ca-certificates file \
    make perl binutils libc6:i386 libstdc++6:i386 zlib1g:i386 >/dev/null

SDK=/w/playbook/sdk
export QNX_TARGET=$SDK/psyden-gcc9/playbook-gcc9/qnx650
export QNX_HOST=$QNX_TARGET/x86_64-linux

if [ ! -x "$QNX_TARGET/bin/arm-blackberry-qnx8eabi-gcc" ]; then
    mkdir -p $SDK/psyden-gcc9
    tar xzf /dl/playbook-gcc-9.3.0-toolchain.tar.gz -C $SDK/psyden-gcc9
    tar xzf /dl/playbook-gcc-9.3.0-target-libs.tar.gz -C $SDK/psyden-gcc9
fi

BT=$SDK/android-sdk/build-tools/23.0.3
if [ ! -x $BT/aapt ]; then
    mkdir -p $SDK/android-sdk/build-tools
    curl -sSL -o /tmp/bt.zip https://dl.google.com/android/repository/build-tools_r23.0.3-linux.zip
    echo "368f2600feac7e9b511b82f53d1f2240ae4a91a3  /tmp/bt.zip" | sha1sum -c -
    unzip -q /tmp/bt.zip -d /tmp/bt
    # The zip stores its directories as 0770.
    chmod -R u+rwX,go+rX /tmp/bt
    cp -a /tmp/bt/android-6.0 $BT
fi

[ -d /w/playbook/analysis/bb10rt/bb10-apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/lib ] || {
    echo "ERROR: extract BB10 10.3.3 sys.android first (see playbook/notes/rooting-playbook-from-macos.md)" >&2
    exit 1
}

cd /w/playbook/android-runtime
# Same skip conditions as deploy.sh, so finished steps are not redone under slow qemu.
[ -f out/shims/libbb10_compat.so.1 ] && [ -f out/bin/android43_ctl ] || python3 build_shims.py
[ -f out/patched_syslib/libdvm.so ] || python3 patch_rel32.py
[ -f out/android43-host.bar ] || python3 package_bar.py
[ -f out/PBLauncher.apk ] || python3 build_launcher.py
[ -f out/keymaps/BlackBerry.kl ] || python3 gen_keymaps.py
[ -d out/cacerts ] || python3 sync_cacerts.py /etc/ssl/certs/ca-certificates.crt
ls -la out
