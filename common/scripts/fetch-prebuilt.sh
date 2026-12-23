#!/usr/bin/env bash
# Download and verify pre-built open-source binaries from this repository's GitHub
# Releases so you can skip installing Linux cross-compilers, the 2012 BlackBerry
# Native SDK, Psyden's GCC 9.3 toolchain, and the WPE WebKit build.
#
# Fetches ONLY our own open-source release archives from GitHub Releases and verifies
# SHA-256 checksums before unpacking. Never downloads proprietary BlackBerry files.
#
# Usage:
#   common/scripts/fetch-prebuilt.sh [options]
# Options:
#   --core-only        Download only core binaries (~1 MB: BB10 TLS 1.2 shim, PlayBook OpenSSL 1.0.2u & Android 4.3 shims/PBLauncher)
#   --al-browser-only  Download only AL Browser / WPE WebKit runtime (~28 MB)
#   --tag TAG          Download a specific release tag (default: latest release)
#   --force            Re-download and overwrite existing pre-built binaries
#   --check            Check whether pre-built binaries are already present and exit
#   -h, --help         Show this help
set -euo pipefail

REPO="${AFTERLIFE_GITHUB_REPO:-veerman/blackberry-afterlife}"
WANT_CORE=1
WANT_BROWSER=1
TAG=""
FORCE=0
CHECK_ONLY=0

usage() {
    sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --core-only)
            WANT_CORE=1
            WANT_BROWSER=0
            shift
            ;;
        --al-browser-only)
            WANT_CORE=0
            WANT_BROWSER=1
            shift
            ;;
        --tag)
            [ $# -ge 2 ] || { echo "ERROR: --tag requires a value" >&2; exit 1; }
            TAG="$2"
            shift 2
            ;;
        --force)
            FORCE=1
            shift
            ;;
        --check)
            CHECK_ONLY=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "ERROR: Unknown option: $1" >&2
            usage >&2
            exit 1
            ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

have_core() {
    [ -f "$REPO_ROOT/leap/out/libtls12_unlock.so" ] &&
    [ -f "$REPO_ROOT/playbook/openssl/out/libcrypto.so.2" ] &&
    [ -f "$REPO_ROOT/playbook/openssl/out/libssl.so.2" ] &&
    [ -f "$REPO_ROOT/playbook/android-runtime/out/shims/libbb10_compat.so.1" ] &&
    [ -f "$REPO_ROOT/playbook/android-runtime/out/bin/android43_ctl" ] &&
    [ -f "$REPO_ROOT/playbook/android-runtime/out/android43-host.bar" ] &&
    [ -f "$REPO_ROOT/playbook/android-runtime/out/PBLauncher.apk" ]
}

have_browser() {
    [ -f "$REPO_ROOT/common/al-browser/build/al-browser-bb10.bar" ] &&
    [ -f "$REPO_ROOT/common/al-browser/build/al-browser-playbook.bar" ] &&
    [ -f "$REPO_ROOT/common/al-browser/build/bin/al-browser" ] &&
    [ -f "$REPO_ROOT/playbook/webkit/pb-browser/dist/bin/WPEWebProcess" ] &&
    [ -f "$REPO_ROOT/playbook/webkit/pb-browser/dist/lib/libWPEWebKit-1.1.so.0" ]
}

if [ "$CHECK_ONLY" -eq 1 ]; then
    if have_core; then
        echo "Core binaries:       present"
    else
        echo "Core binaries:       missing"
    fi
    if have_browser; then
        echo "AL Browser binaries: present"
    else
        echo "AL Browser binaries: missing"
    fi
    exit 0
fi

NEED_CORE=0
NEED_BROWSER=0
if [ "$WANT_CORE" -eq 1 ]; then
    if [ "$FORCE" -eq 1 ] || ! have_core; then
        NEED_CORE=1
    else
        echo "Core binaries already present (pass --force to re-download)."
    fi
fi
if [ "$WANT_BROWSER" -eq 1 ]; then
    if [ "$FORCE" -eq 1 ] || ! have_browser; then
        NEED_BROWSER=1
    else
        echo "AL Browser binaries already present (pass --force to re-download)."
    fi
fi

if [ "$NEED_CORE" -eq 0 ] && [ "$NEED_BROWSER" -eq 0 ]; then
    echo "Nothing to download. All requested pre-built binaries are ready."
    exit 0
fi

for cmd in curl tar; do
    command -v "$cmd" >/dev/null 2>&1 || { echo "ERROR: $cmd not found" >&2; exit 1; }
done

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}'
    else
        echo "ERROR: neither sha256sum nor shasum found" >&2
        exit 1
    fi
}

if [ -z "$TAG" ]; then
    echo "Checking latest GitHub Release for $REPO..."
    TAG="$(curl -fsSL --max-time 20 "https://api.github.com/repos/$REPO/releases/latest" \
        | sed -n 's/^[[:space:]]*"tag_name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' | head -n 1)"
    if [ -z "$TAG" ]; then
        echo "ERROR: Could not determine latest release tag from GitHub Releases." >&2
        echo "Check https://github.com/$REPO/releases or pass --tag <version>." >&2
        exit 1
    fi
fi

BASE_URL="https://github.com/$REPO/releases/download/$TAG"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

echo "Downloading SHA256SUMS ($TAG)..."
curl -fL --retry 3 --max-time 30 -o "$TMP/SHA256SUMS" "$BASE_URL/SHA256SUMS"

download_and_extract() {
    local asset="$1" expected got bad
    expected="$(awk -v f="$asset" '$2 == f || $2 == ("*" f) {print $1; exit}' "$TMP/SHA256SUMS")"
    if [ -z "$expected" ]; then
        echo "ERROR: $asset not listed in SHA256SUMS for $TAG" >&2
        exit 1
    fi
    echo "Downloading $asset..."
    curl -fL --retry 3 --progress-bar -o "$TMP/$asset" "$BASE_URL/$asset"
    got="$(sha256_file "$TMP/$asset")"
    if [ "$got" != "$expected" ]; then
        echo "ERROR: SHA-256 mismatch for $asset" >&2
        echo "  expected: $expected" >&2
        echo "  got:      $got" >&2
        exit 1
    fi
    echo "Verified SHA-256 for $asset."

    # Guard against unexpected or traversal paths before extracting into the repository
    bad="$(tar -tJf "$TMP/$asset" | grep -E '(^|/)\.\.(/|$)' || true)"
    if [ -z "$bad" ]; then
        bad="$(tar -tJf "$TMP/$asset" | grep -Ev '^\.?/?(leap/out|playbook/openssl/out|playbook/android-runtime/out|common/al-browser/build|playbook/webkit/pb-browser/dist)(/|$)' || true)"
    fi
    if [ -n "$bad" ]; then
        echo "ERROR: unexpected path(s) in $asset:" >&2
        printf '%s\n' "$bad" | head -n 10 >&2
        exit 1
    fi

    echo "Unpacking $asset into $REPO_ROOT..."
    tar -C "$REPO_ROOT" -xJmf "$TMP/$asset"
}

if [ "$NEED_CORE" -eq 1 ]; then
    download_and_extract "blackberry-afterlife-core-$TAG.tar.xz"
    # Ensure libtls12_unlock.so is newer than leap/src/tls12_unlock.c so build-tls12.py skips compiling
    touch "$REPO_ROOT/leap/out/libtls12_unlock.so"
fi

if [ "$NEED_BROWSER" -eq 1 ]; then
    download_and_extract "blackberry-afterlife-al-browser-$TAG.tar.xz"
fi

echo ""
echo "Pre-built open-source binaries ($TAG) installed and verified."
echo "Next: bring your own BlackBerry firmware (see playbook/README.md or leap/README.md), then run setup."
