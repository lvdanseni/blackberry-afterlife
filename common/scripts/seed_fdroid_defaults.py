#!/usr/bin/env python3
"""Configure F-Droid 1.12.1 defaults for Android 4.3 (BlackBerry Leap & PlayBook):
  - Dark mode enabled by default (<string name="theme">dark</string>)
  - Android 4.3 / API <= 18 compatible apps only (<boolean name="incompatibleVersions" value="false" />)
  - All automatic background repository/app updates disabled (manual on-demand installs & icons only)

Usage:
  seed_fdroid_defaults.py --prefs <org.fdroid.fdroid_preferences.xml> [--db <fdroid.sqlite>]
"""
import argparse
import os
import sqlite3
import sys
import time
import xml.etree.ElementTree as ET


def update_prefs(prefs_path: str) -> None:
    if os.path.isfile(prefs_path) and os.path.getsize(prefs_path) > 0:
        tree = ET.parse(prefs_path)
        root = tree.getroot()
    else:
        root = ET.Element("map")
        tree = ET.ElementTree(root)

    def set_str(name: str, val: str) -> None:
        for el in root.findall("string"):
            if el.get("name") == name:
                el.text = val
                return
        el = ET.SubElement(root, "string", {"name": name})
        el.text = val

    def set_bool(name: str, val: bool) -> None:
        sval = "true" if val else "false"
        for el in root.findall("boolean"):
            if el.get("name") == name:
                el.set("value", sval)
                return
        ET.SubElement(root, "boolean", {"name": name, "value": sval})

    def set_int(name: str, val: int) -> None:
        sval = str(val)
        for el in root.findall("int"):
            if el.get("name") == name:
                el.set("value", sval)
                return
        ET.SubElement(root, "int", {"name": name, "value": sval})

    def set_long(name: str, val: int) -> None:
        sval = str(val)
        for el in root.findall("long"):
            if el.get("name") == name:
                el.set("value", sval)
                return
        ET.SubElement(root, "long", {"name": name, "value": sval})

    set_str("theme", "dark")
    set_bool("incompatibleVersions", False)
    # Disable all automatic repo/app updates (UpdateService is also disabled via pm disable).
    # Keep overWifi=2 so app icons and screenshots load over Wi-Fi; overData=1 avoids cellular prefetch.
    set_int("updateIntervalSeekBarPosition", 0)
    set_int("overWifi", 2)
    set_int("overData", 1)
    set_bool("updateAutoDownload", False)
    set_bool("updateNotify", False)
    set_bool("forceOldIndex", False)
    set_long("lastUpdateCheck", int(time.time() * 1000))

    os.makedirs(os.path.dirname(os.path.abspath(prefs_path)), exist_ok=True)
    lines = ["<?xml version='1.0' encoding='utf-8' standalone='yes' ?>", "<map>"]
    for child in root:
        lines.append("    " + ET.tostring(child, encoding="unicode"))
    lines.append("</map>\n")
    with open(prefs_path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))


def update_db(db_path: str) -> tuple[int, int]:
    con = sqlite3.connect(db_path)
    cur = con.cursor()
    tables = {r[0] for r in cur.execute("SELECT name FROM sqlite_master WHERE type='table'")}
    if "fdroid_repo" not in tables:
        con.close()
        return 0, 0
    enabled = cur.execute("SELECT count(*) FROM fdroid_repo WHERE inuse = 1").fetchone()[0]
    disabled = cur.execute("SELECT count(*) FROM fdroid_repo WHERE inuse = 0").fetchone()[0]
    con.close()
    return enabled, disabled


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--prefs", required=True, help="Path to org.fdroid.fdroid_preferences.xml")
    ap.add_argument("--db", help="Optional path to F-Droid SQLite database (databases/fdroid)")
    args = ap.parse_args()

    update_prefs(args.prefs)
    msg = (
        f"Updated F-Droid prefs ({args.prefs}): "
        "theme=dark, incompatibleVersions=false, auto-updates=off (on-demand only)"
    )
    if args.db and os.path.isfile(args.db):
        en, dis = update_db(args.db)
        msg += f"; repos enabled={en}, disabled={dis}"
    print(msg)
    return 0


if __name__ == "__main__":
    sys.exit(main())
