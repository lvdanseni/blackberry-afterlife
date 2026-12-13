#!/bin/sh
# Sync modern system Mozilla CA certificates to a rooted BlackBerry Leap's Android 4.3 runtime.
# Reuses playbook/android-runtime/sync_cacerts.py to write both SHA-1 (-subject_hash) and
# legacy MD5 (-subject_hash_old) .0 files, then deploys them to:
#   - /data/misc/keychain/cacerts-added/   (read by BB10 Android TrustedCertificateStore)
#   - /apps/sys.android.../native/system/etc/security/cacerts/ (fallback for NDK/OpenSSL apps)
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
SYS_CA=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/native/system/etc/security/cacerts
USER_CA=/data/misc/keychain/cacerts-added

if [ ! -f /var/rootdata/orig-backup/android-cacerts.tar ]; then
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

mkdir -p "$USER_CA"
cp -f /tmp/new_cacerts/*.0 "$USER_CA/"
chown -R 810:810 "$USER_CA"
chmod 755 "$USER_CA"
chmod 644 "$USER_CA"/*.0

cp -f /tmp/new_cacerts/*.0 "$SYS_CA/"
chmod 755 "$SYS_CA"
chmod 644 "$SYS_CA"/*.0

rm -rf /tmp/new_cacerts
echo "Deployed $COUNT CA files (cacerts-added=$(ls "$USER_CA" | wc -l), system=$(ls "$SYS_CA" | wc -l))"
'
