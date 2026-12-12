#!/usr/bin/env python3
"""
Convert a system PEM CA bundle (e.g. /etc/ssl/certs/ca-certificates.crt) into
Android 4.3 / BB10 hashed CA files (`<subject_hash>.0` AND `<subject_hash_old>.0`)
for deployment to:
  - /var/bb10rt/data/misc/keychain/cacerts-added/  (read by BB10's TrustedCertificateStore,
    because BB10 patched the system CA dir to /etc/openssl/certs which is PlayBook's empty
    2013 0644 directory)
  - /var/bb10rt/native/system/etc/security/cacerts/ (fallback for tools checking ANDROID_ROOT)

Note: Unlike stock AOSP 4.3 (which uses legacy MD5 `-subject_hash_old`), BB10's
TrustedCertificateStore uses OpenSSL 1.0+ SHA-1 `-subject_hash` (`X509_NAME_hash`),
as confirmed by BB10's stock `006016b6.0` (Starfield Services Root CA). Writing both
hashes ensures every Java/OpenSSL caller finds the root CA cleanly.
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_BUNDLE = "/etc/ssl/certs/ca-certificates.crt"
OUT_DIR = os.path.join(HERE, "out", "cacerts")


def main():
    bundle = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_BUNDLE
    out_dir = sys.argv[2] if len(sys.argv) > 2 else OUT_DIR
    if not os.path.isfile(bundle):
        print(f"CA bundle not found: {bundle}", file=sys.stderr)
        sys.exit(1)

    os.makedirs(out_dir, exist_ok=True)
    for fn in os.listdir(out_dir):
        if re.match(r"^[0-9a-f]{8}\.\d+$", fn):
            os.remove(os.path.join(out_dir, fn))

    raw = open(bundle, "r", errors="replace").read()
    certs = re.findall(
        r"-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----",
        raw,
        flags=re.S,
    )
    if not certs:
        print("No PEM certificates found in bundle", file=sys.stderr)
        sys.exit(1)

    seen_hashes = {}
    written = 0
    failed = 0
    for pem in certs:
        p = subprocess.run(
            ["openssl", "x509", "-inform", "PEM", "-subject_hash", "-subject_hash_old", "-noout"],
            input=pem,
            text=True,
            capture_output=True,
        )
        if p.returncode != 0:
            failed += 1
            continue
        hashes = [line.strip() for line in p.stdout.strip().splitlines() if line.strip()]
        if not hashes:
            failed += 1
            continue

        p2 = subprocess.run(
            ["openssl", "x509", "-inform", "PEM", "-outform", "PEM"],
            input=pem,
            text=True,
            capture_output=True,
        )
        if p2.returncode != 0:
            failed += 1
            continue

        for h in dict.fromkeys(hashes):
            idx = seen_hashes.get(h, 0)
            seen_hashes[h] = idx + 1
            dst = os.path.join(out_dir, f"{h}.{idx}")
            with open(dst, "w") as f:
                f.write(p2.stdout)
            os.chmod(dst, 0o644)
            written += 1

    print(f"Generated {written} Android 4.3 CA files in {out_dir} (skipped/failed: {failed})")


if __name__ == "__main__":
    main()
