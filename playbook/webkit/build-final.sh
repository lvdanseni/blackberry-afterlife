#!/bin/bash
# Final AL Browser packaging + TLS 1.2 shim inside the build VM.
set -euo pipefail
cd /work/blackberry-afterlife
export QNX_TARGET=$PWD/playbook/sdk/psyden-gcc9/playbook-gcc9/qnx650
export JOBS=$(nproc)

echo "=== 0/3 pre-seed pb-browser/dist/lib with the freshly built WebKit lib ==="
echo "    (stage_dist.py wipes and re-stages DIST later; al-browser's link"
echo "     line needs -L\$DIST/lib to resolve libWPEWebKit-1.1.so first)"
DISTLIB=/work/blackberry-afterlife/playbook/webkit/pb-browser/dist/lib
WKWPE=/work/blackberry-afterlife/playbook/webkit/build-wpe/lib
mkdir -p "$DISTLIB"
cp -f "$WKWPE/libWPEWebKit-1.1.so.0" "$DISTLIB/"
ln -sf libWPEWebKit-1.1.so.0 "$DISTLIB/libWPEWebKit-1.1.so"

echo "=== 1/3 AL Browser (libWPEBackend-al.so, al-browser, al-launcher, BARs) ==="
common/al-browser/build.sh

echo "=== 2/3 TLS 1.2 clean-room shim libtls12_unlock.so ==="
leap/scripts/build-tls12.py --force

echo "=== 3/3 stage pb-browser/dist ==="
python3 /work/blackberry-afterlife/playbook/webkit/stage_dist.py

echo "=== FINAL OUTPUTS ==="
ls -lh common/al-browser/build/bin common/al-browser/build/lib common/al-browser/build/*.bar leap/out/