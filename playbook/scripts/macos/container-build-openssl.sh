#!/bin/bash
# Runs INSIDE a linux/amd64 Debian bookworm container (see podman-build.sh).
# Installs the BlackBerry Native SDK 2.1.0 into the pbsdk volume and cross-builds
# OpenSSL 1.0.2u into /w/playbook/openssl/out. setup-playbook.sh runs under set -e
# and aborts at step 5 (before the Android 4.3 deploy) if these libraries are missing.
set -euxo pipefail
export DEBIAN_FRONTEND=noninteractive
dpkg --add-architecture i386
apt-get update -qq
apt-get install -y -qq curl ca-certificates make perl binutils patchelf file procps python3 \
    libc6:i386 libstdc++6:i386 zlib1g:i386 libx11-6:i386 libxext6:i386 libxrender1:i386 \
    libxtst6:i386 libxi6:i386 >/dev/null

SDK=/w/playbook/sdk
NDK=$SDK/bbndk-2.1.0
if [ ! -f $NDK/bbndk-env.sh ]; then
    cp "${BBNDK_INSTALLER:-/dl/installer-bbndk-2.1.0-linux.bin}" /tmp/i.bin
    chmod +x /tmp/i.bin
    # InstallAnywhere returns non-zero even on success; the env-script check below decides.
    /tmp/i.bin -i silent -DUSER_INSTALL_DIR=$NDK || true
fi
ENV=$(find $NDK -maxdepth 2 -name 'bbndk-env*.sh' | head -1)
[ -n "$ENV" ]
# openssl/build.sh sources ../sdk/bbndk-env.sh; the installer puts it inside bbndk-2.1.0.
printf 'source "%s"\n' "$ENV" > $SDK/bbndk-env.sh

# bbndk-env.sh appends to LD_LIBRARY_PATH, which build.sh's set -u rejects when unset.
export LD_LIBRARY_PATH=
/w/playbook/openssl/build.sh
# Debian's patchelf 0.14 adds a third PT_LOAD segment that the PlayBook's loader ignores,
# which breaks the AIR runtime. Redo the renames in place from the unpatched libraries.
python3 /w/playbook/scripts/macos/rename_openssl_soname.py /w/playbook/openssl/openssl-1.0.2u /w/playbook/openssl/out
ls -la /w/playbook/openssl/out
