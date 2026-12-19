#!/usr/bin/env bash
# Build bb10mt (BB10 MultiTool) and the read-only qnx6pull extractor natively on an
# Apple Silicon Mac, and install them into leap/v4root/ where flash-bb10.sh and
# flash-playbook.sh look for bb10mt_aarch64_darwin.
#
# Needs Homebrew: brew install fpc libusb lzo
# loaders.dat is not built here: download it separately (see
# playbook/notes/rooting-playbook-from-macos.md).
#
# Usage: common/scripts/macos/build-bb10mt-macos.sh [work-dir]
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../../.." && pwd)"
dest="$repo/leap/v4root"
# FPC keeps unit paths in 255-character ShortStrings, so a deep checkout (for example
# under ~/Library/Application Support) fails with truncated "Cannot open file" errors.
work="${1:-${XDG_CACHE_HOME:-$HOME/.cache}/bb10mt-build}"
brew_prefix="$(brew --prefix 2>/dev/null || echo /opt/homebrew)"

for tool in fpc git; do
    command -v "$tool" >/dev/null || { echo "ERROR: $tool not found (brew install fpc)" >&2; exit 1; }
done
[ -f "$brew_prefix/lib/libusb-1.0.dylib" ] || { echo "ERROR: libusb missing (brew install libusb)" >&2; exit 1; }
[ -f "$brew_prefix/lib/liblzo2.dylib" ] || echo "WARNING: liblzo2 missing; bb10mt loads it at run time (brew install lzo)" >&2

# Commits this was built and tested with (Dec 2026). pas-libusb's default branch lacks
# the LibUsbOop unit bb10mt uses, so the libusb-1.0 branch is pinned instead.
fetch_at() {
    local dir="$1" url="$2" sha="$3" sparse="${4:-}"
    [ -d "$dir/.git" ] && return 0
    git init -q "$dir"
    git -C "$dir" remote add origin "$url"
    if [ -n "$sparse" ]; then
        git -C "$dir" sparse-checkout set "$sparse"
    fi
    git -C "$dir" fetch -q --depth 1 --filter=blob:none origin "$sha"
    git -C "$dir" checkout -q FETCH_HEAD
}

mkdir -p "$work/libs"
L="$work/libs"
fetch_at "$work/bb10mt"     https://github.com/bb10root/bb10mt.git              24c3edfe87310b38ed5c4abf348c2f2666f90fbc
fetch_at "$L/mORMot2"       https://github.com/synopse/mORMot2.git              ca0b55c22d1ce8874351be9e91e7336460ffd8b7
fetch_at "$L/LGenerics"     https://github.com/avk959/LGenerics.git             4be169510854041943b9348ea1de1ea59d3edee9
fetch_at "$L/pas-libusb"    https://github.com/hansiglaser/pas-libusb.git       8e6015a3a9ac13da58be4d7cdeae747d027c69fa
fetch_at "$L/cli-fp"        https://github.com/ikelaiah/cli-fp.git              018b504fcc39bf469b1cdaad1fc6d418bb606c8b
fetch_at "$L/synapse"       https://github.com/geby/synapse.git                 e10ab5beafb8d7e5f0e2b829d16e67e9468bfd88
fetch_at "$L/unpacker"      https://github.com/PascalVault/Lazarus_Unpacker.git 8687af6d692af46a0a73317a2046b22e4094259a
fetch_at "$L/lazarus"       https://gitlab.com/freepascal.org/lazarus/lazarus.git c443f08a927173c26a7ca3b60f9cac63951c3c2a components/lazutils

src="$work/bb10mt"
# mORMot's x64 memory manager is x86_64 assembly; on aarch64 fall back to libc malloc.
sed -i '' 's/^{\$DEFINE FPC_X64MM}/{.$DEFINE FPC_X64MM}/' "$src/bb10mt.lpr"
cp "$repo/common/tools/qnx6pull/qnx6pull.lpr" "$src/qnx6pull.lpr"

FU=()
for d in "$L/LGenerics/lgenerics" "$L/pas-libusb/src" "$L/unpacker/LZMA" "$L/synapse" \
         "$L/cli-fp/src" "$L/lazarus/components/lazutils"; do
    FU+=("-Fu$d")
done
while IFS= read -r d; do FU+=("-Fu$d"); done < <(find "$L/mORMot2/src" -type d)

build() {
    local opt="$1" out="$2" prog="$3"
    (cd "$src" && fpc -Mobjfpc -Sh "$opt" -XX -CX -Xs -dFPCUSEVERSIONINFO -dUSEGENERICS \
        "-Fi$L/mORMot2/src" "-Fi$L/mORMot2/src/core" "-Fl$brew_prefix/lib" "${FU[@]}" \
        -FUlib/aarch64-darwin "-o$out" "$prog" | grep -E 'Error|Fatal|Linking|lines compiled' || true)
    [ -x "$src/$out" ] || { echo "ERROR: $out was not built" >&2; exit 1; }
}
mkdir -p "$src/lib/aarch64-darwin"
build -O3 bb10mt_aarch64_darwin bb10mt.lpr
build -O2 qnx6pull qnx6pull.lpr

mkdir -p "$dest"
cp "$src/bb10mt_aarch64_darwin" "$src/qnx6pull" "$dest/"
[ -f "$dest/bb10mt.ini" ] || cp "$src/bb10mt.ini" "$dest/"
"$dest/bb10mt_aarch64_darwin" --version
echo "Installed bb10mt_aarch64_darwin, qnx6pull and bb10mt.ini into $dest"
[ -f "$dest/loaders.dat" ] || echo "Next: put loaders.dat into $dest and run common/scripts/extract_bb10mt_loader.py"
