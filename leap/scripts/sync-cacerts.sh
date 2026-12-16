#!/bin/sh
# Sync modern system Mozilla CA certificates to a rooted BB10 device's Android 4.3
# runtime AND native BB10 OpenSSL store (/etc/openssl/certs).
# Uses common/scripts/sync_cacerts.py to write both SHA-1 (-subject_hash) and
# legacy MD5 (-subject_hash_old) .0 files, then deploys them WITHOUT modifying signed /apps/sys.android
# on disk (editing files inside /apps/sys.android breaks META-INF/MANIFEST.MF verification at boot):
#   - /accounts/1000/appdata/sys.android.../data/apdata/misc/keychain/cacerts-added/
#     (mounted at /data/misc/keychain/cacerts-added; read by Android TrustedCertificateStore)
#   - /var/rootdata/cacerts/ (stock 204 + Mozilla certs, RAM-overlaid by afterlife-v4-init for NDK/OpenSSL apps)
#   - /var/rootdata/native-cacerts/ (stock /etc/openssl/certs + Mozilla certs, RAM-overlaid by afterlife-v4-init
#     for native BB10 OpenSSL 1.0.2g apps such as Hub IMAP/SMTP/CalDAV and curl)
set -eu

HOST="${1:-bb10}"
BUNDLE="${2:-/etc/ssl/certs/ca-certificates.crt}"
HERE="$(cd "$(dirname "$0")" && pwd)"
SYNC_PY="${HERE}/../../common/scripts/sync_cacerts.py"
SSH_OPTS="-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2"
[ -n "${BB10_SSH_CONTROL_PATH:-}" ] && SSH_OPTS="$SSH_OPTS -o ControlPath=${BB10_SSH_CONTROL_PATH}"

if [ ! -f "$SYNC_PY" ]; then
    echo "ERROR: sync_cacerts.py not found at $SYNC_PY" >&2
    exit 1
fi

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

python3 "$SYNC_PY" "$BUNDLE" "$TMPDIR"

tar -cf - -C "$TMPDIR" . | timeout 60 ssh $SSH_OPTS "$HOST" '
set -e
APP=/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns
SYS_CA="$APP/native/system/etc/security/cacerts"
USER_CA=/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/misc/keychain/cacerts-added
OVERLAY_CA=/var/rootdata/cacerts
NATIVE_SYS_CA=/etc/openssl/certs
NATIVE_OVERLAY_CA=/var/rootdata/native-cacerts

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

# 2. Merged Android cert dir outside /apps/sys.android for RAM-only overlay (NDK/OpenSSL apps)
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

# 3. Merged native BB10 OpenSSL cert dir for RAM-only overlay (/etc/openssl/certs)
if [ -d "$NATIVE_SYS_CA" ]; then
    if [ ! -d /var/rootdata/orig-backup/native-cacerts ]; then
        CUR_TGT=$(ls -ld "$NATIVE_SYS_CA" 2>/dev/null | awk "{print \$NF}")
        if [ "$CUR_TGT" != "$NATIVE_OVERLAY_CA" ]; then
            mkdir -p /var/rootdata/orig-backup/native-cacerts
            for f in "$NATIVE_SYS_CA"/*; do
                [ -f "$f" ] && cp -f "$f" /var/rootdata/orig-backup/native-cacerts/ 2>/dev/null || true
            done
        fi
    fi
    rm -rf "$NATIVE_OVERLAY_CA"
    mkdir -p "$NATIVE_OVERLAY_CA"
    if [ -d /var/rootdata/orig-backup/native-cacerts ]; then
        cp -f /var/rootdata/orig-backup/native-cacerts/* "$NATIVE_OVERLAY_CA/" 2>/dev/null || true
    else
        for f in "$NATIVE_SYS_CA"/*; do
            [ -f "$f" ] && cp -f "$f" "$NATIVE_OVERLAY_CA/" 2>/dev/null || true
        done
    fi
    cp -f /tmp/new_cacerts/*.0 "$NATIVE_OVERLAY_CA/"
    chown -R 0:0 "$NATIVE_OVERLAY_CA"
    chmod 755 "$NATIVE_OVERLAY_CA"
    chmod 644 "$NATIVE_OVERLAY_CA"/* 2>/dev/null || true
    ln -sPf "$NATIVE_OVERLAY_CA" "$NATIVE_SYS_CA"
fi

rm -rf /tmp/new_cacerts
NATIVE_CNT=$(ls "$NATIVE_OVERLAY_CA"/*.0 2>/dev/null | wc -l)
echo "Deployed $COUNT CA files (cacerts-added=$(ls "$USER_CA" | wc -l), android-overlay=$(ls "$OVERLAY_CA" | wc -l), native-overlay=$NATIVE_CNT)"
'
