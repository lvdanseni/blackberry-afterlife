#!/usr/bin/env python3
"""Backwards-compatible wrapper around common/scripts/bb10mt_pw_guard.py."""
import os
import sys

COMMON = os.path.abspath(
    os.path.join(os.path.dirname(__file__), "..", "..", "common", "scripts", "bb10mt_pw_guard.py")
)
os.execv(sys.executable, [sys.executable, COMMON] + sys.argv[1:])
