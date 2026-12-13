#!/usr/bin/env python3
"""Compatibility wrapper around common/scripts/sync_cacerts.py."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
COMMON_SYNC = os.path.normpath(os.path.join(HERE, "..", "..", "common", "scripts", "sync_cacerts.py"))
BUNDLE = sys.argv[1] if len(sys.argv) > 1 else "/etc/ssl/certs/ca-certificates.crt"
OUT_DIR = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, "out", "cacerts")
sys.exit(subprocess.call([sys.executable, COMMON_SYNC, BUNDLE, OUT_DIR]))
