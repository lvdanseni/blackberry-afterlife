#!/bin/sh
# Sync modern system Mozilla CA certificates to a rooted BlackBerry Leap's Android 4.3 runtime.
# Reuses playbook/android-runtime/sync_cacerts.py to write both SHA-1 (-subject_hash) and
# legacy MD5 (-subject_hash_old) .0 files, then deploys them WITHOUT modifying signed /apps/sys.android
# on disk (editing files inside /apps/sys.android breaks META-INF/MANIFEST.MF verification at boot):
#   - /accounts/1000/appdata/sys.android.../data/apdata/misc/keychain/cacerts-added/
#     (mounted at /data/misc/keychain/cacerts-added; read by Android TrustedCertificateStore)
#   - /var/rootdata/cacerts/ (stock 204 + Mozilla certs, RAM-overlaid by btool for NDK/OpenSSL apps)
set -eu

HOST="${1:-bb10}"
BUNDLE="${2:-/etc/ssl/certs/ca-certificates.crt}"
HERE="$(cd "$(dirname "$0")" && pwd)"
SYNC_PY="${HERE}/../../playbook/android-runtime/sync_cacerts.py"

if [ ! -f "$SYNC_PY" ]; then
    echo "ERROR: sync_cacerts.py not found at $SYNC_PY" >&2
    exit 1
fi

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

python3 "$SYNC_PY" "$BUNDLE" "$TMPDIR"

tar -cf - -C "$TMPDIR" . | ssh -o BatchMode=yes -o ConnectTimeout=5 "$HOST" '
set -e
APP=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns
SYS_CA="$APP/native/system/etc/security/cacerts"
USER_CA=/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/misc/keychain/cacerts-added
OVERLAY_CA=/var/rootdata/cacerts

if [ ! -f /var/rootdata/orig-backup/android-cacerts.tar ] && [ ! -L "$SYS_CA" ]; then
    mkdir -p /var/rootdata/orig-backup
    tar -cf /var/rootdata/orig-backup/android-cacerts.tar -C "$SYS_CA" .
fi

rm -rf /tmp/new_cacerts
mkdir -p /tmp/new_cacerts
tar -xf - -C /tmp/new_cacerts
chmod 644 /tmp/new_cacerts/*.0
COUNT=$(ls /tmp/new_cacerts/*.0 | wc -l)
if [ "$COUNT" -lt 100 ]; then
    echo "ERROR: too few CA files staged ($COUNT)" >&2
    exit 1
fi

# 1. Persistent Android user-trusted CA dir (outside /apps/sys.android)
mkdir -p "$USER_CA"
cp -f /tmp/new_cacerts/*.0 "$USER_CA/"
chown -R 810:810 "$USER_CA"
chmod 755 "$USER_CA"
chmod 644 "$USER_CA"/*.0

# 2. Merged cert dir outside /apps/sys.android for RAM-only overlay (NDK/OpenSSL apps)
rm -rf "$OVERLAY_CA"
mkdir -p "$OVERLAY_CA"
if [ -f /var/rootdata/orig-backup/android-cacerts.tar ]; then
    tar -xf /var/rootdata/orig-backup/android-cacerts.tar -C "$OVERLAY_CA"
else
    cp -f "$SYS_CA"/*.0 "$OVERLAY_CA/"
fi
cp -f /tmp/new_cacerts/*.0 "$OVERLAY_CA/"
chown -R 89:10011 "$OVERLAY_CA"
chmod 755 "$OVERLAY_CA"
chmod 644 "$OVERLAY_CA"/*.0
ln -sPf "$OVERLAY_CA" "$SYS_CA"

rm -rf /tmp/new_cacerts
echo "Deployed $COUNT CA files (cacerts-added=$(ls "$USER_CA" | wc -l), ram-overlay=$(ls "$OVERLAY_CA" | wc -l))"
'
