#!/usr/bin/env bash
# Build the PlayBook cross-compiled parts (Android 4.3 runtime, OpenSSL 1.0.2u) on an
# Apple Silicon Mac inside a linux/amd64 Podman container. Psyden's GCC 9.3 toolchain
# and the BlackBerry Native SDK 2.1.0 are Linux x86_64/i386 only.
#
# Usage: playbook/scripts/macos/podman-build.sh [android43|openssl|all]   (default: all)
#
# Needs: brew install podman, and a running machine, e.g.
#   podman machine init --cpus 4 --memory 6144 --disk-size 40 && podman machine start
set -euo pipefail

what="${1:-all}"
case "$what" in
    android43|openssl|all) ;;
    *) echo "Usage: $0 [android43|openssl|all]" >&2; exit 1 ;;
esac

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../../.." && pwd)"
dl="$repo/playbook/sdk/downloads"
image=docker.io/library/debian:bookworm-slim
mkdir -p "$dl"

verify() {
    local file="$1" algo="$2" sum="$3" got
    case "$algo" in
        sha256) got="$(shasum -a 256 "$file" | cut -d' ' -f1)" ;;
        md5)    got="$(md5 -q "$file" 2>/dev/null || md5sum "$file" | cut -d' ' -f1)" ;;
    esac
    [ "$got" = "$sum" ] || { echo "ERROR: $(basename "$file") $algo mismatch ($got)" >&2; exit 1; }
}

fetch() {
    local url="$1" out="$2" algo="$3" sum="$4"
    if [ ! -f "$dl/$out" ]; then
        curl -fL --retry 3 -o "$dl/$out.part" "$url"
        mv "$dl/$out.part" "$dl/$out"
    fi
    verify "$dl/$out" "$algo" "$sum"
}

find_bbndk() {
    local f
    for f in \
        "$dl/installer-bbndk-2.1.0-linux.bin" \
        "$dl/installer-bbndk-2.1.0-linux-1032-201209271809-201209280007.bin"; do
        if [ -f "$f" ]; then
            printf '%s\n' "$f"
            return 0
        fi
    done
    return 1
}

run() {
    local script="$1"
    shift
    # label=disable: each container otherwise gets its own SELinux MCS label inside the
    # Podman VM, and files that an earlier container wrote to the volume become
    # unreadable even to root ("Permission denied" on build-tools/23.0.3).
    podman run --rm --platform linux/amd64 --security-opt label=disable \
        ${@+"$@"} \
        -v "$repo":/w -v pbsdk:/w/playbook/sdk -v "$dl":/dl:ro -v "$here":/ctr:ro \
        "$image" bash "/ctr/$script"
}

podman volume exists pbsdk || podman volume create pbsdk >/dev/null

if [ "$what" = android43 ] || [ "$what" = all ]; then
    rel=https://github.com/Psyden57/BB-PlayBook-gcc-9.3.0/releases/download/GCC-9.3.0-R2
    fetch "$rel/playbook-gcc-9.3.0-toolchain.tar.gz" playbook-gcc-9.3.0-toolchain.tar.gz \
        sha256 fe7c6fc820a8af4cf9dc9bbc296ccde767500df529c125b54d943eb1e15fdabf
    fetch "$rel/playbook-gcc-9.3.0-target-libs.tar.gz" playbook-gcc-9.3.0-target-libs.tar.gz \
        sha256 8e6f5c9d74015aeb9be909bd411dc6ec6bca1bea4847c8c72f304af0abf5ecf0
    run container-build-android43.sh
fi

if [ "$what" = openssl ] || [ "$what" = all ]; then
    # Proprietary BlackBerry SDK: do not auto-download; detect a manual copy and verify MD5.
    if ! bbndk_bin="$(find_bbndk)"; then
        echo "ERROR: BlackBerry Native SDK 2.1.0 Linux installer not found in $dl/" >&2
        echo "Download it manually (see playbook/README.md, MD5 933c13c934c6312a6ff45b09b790b870)" >&2
        echo "and place it in $dl/ (keep its original .bin filename or rename to installer-bbndk-2.1.0-linux.bin)." >&2
        exit 1
    fi
    verify "$bbndk_bin" md5 933c13c934c6312a6ff45b09b790b870
    run container-build-openssl.sh -e "BBNDK_INSTALLER=/dl/$(basename "$bbndk_bin")"
fi
