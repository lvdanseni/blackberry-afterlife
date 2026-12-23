#!/usr/bin/env python3
"""Fetch recent official F-Droid server download and package view counts.

Reads anonymized weekly JSON reports published by F-Droid under:
  gitlab.com/fdroid/metrics-data/originserver.f-droid.org

Aggregates the last N weekly reports (default: 4 weeks) strictly for Android 4.3
packages in the local catalog database, and saves the result to git-ignored
common/fdroid-catalog/data/fdroid_metrics.json.

Zero authentication and zero external dependencies (Python 3 stdlib only).

Usage:
  python3 common/fdroid-catalog/fetch_fdroid_metrics.py [--weeks 4]
"""
from __future__ import annotations

import argparse
import json
import os
import re
import sqlite3
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

APP_DIR = os.path.dirname(os.path.abspath(__file__))
DEFAULT_DB = os.path.join(APP_DIR, "data", "fdroid.sqlite")
DEFAULT_OUT = os.path.join(APP_DIR, "data", "fdroid_metrics.json")
USER_AGENT = "BlackBerry-Afterlife-FDroid-Catalog/1.0"
METRICS_PROJECT = "fdroid/metrics-data/originserver.f-droid.org"
DATE_JSON_RE = re.compile(r"\b(\d{4}-\d{2}-\d{2}\.json)\b")


def fetch_json(url: str, timeout: int = 25, retries: int = 2) -> dict | list:
    last_err: Exception | None = None
    for attempt in range(retries + 1):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                return json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            last_err = e
            if e.code in (429, 502, 503, 504) and attempt < retries:
                time.sleep(2.0 * (attempt + 1))
                continue
            raise
        except Exception as e:
            last_err = e
            if attempt < retries:
                time.sleep(1.5 * (attempt + 1))
                continue
            raise
    assert last_err is not None
    raise last_err


def discover_recent_weeks(weeks: int) -> list[str]:
    enc = urllib.parse.quote(METRICS_PROJECT, safe="")
    url = f"https://gitlab.com/api/v4/projects/{enc}/repository/commits?per_page=25"
    commits = fetch_json(url)
    seen: list[str] = []
    # Prefer completed weeks ("update YYYY-MM-DD.json"), fall back to any YYYY-MM-DD.json
    completed: list[str] = []
    all_files: list[str] = []
    for c in commits:
        title = str(c.get("title") or "")
        m = DATE_JSON_RE.search(title)
        if not m:
            continue
        fn = m.group(1)
        if fn not in all_files:
            all_files.append(fn)
        if title.lower().startswith("update ") and fn not in completed:
            completed.append(fn)
    chosen = completed[:weeks] if len(completed) >= weeks else all_files[:weeks]
    seen = sorted(set(chosen), reverse=True)[:weeks]
    if not seen:
        raise RuntimeError(f"Could not discover weekly JSON files in {METRICS_PROJECT}")
    return seen


def run_fetch(db_path: str, out_path: str, weeks: int = 4) -> dict:
    if not os.path.isfile(db_path):
        raise FileNotFoundError(f"Database not found: {db_path}. Run serve.py --build-only first.")

    con = sqlite3.connect(f"file:{db_path}?mode=ro", uri=True)
    our_pkgs = {r[0] for r in con.execute("SELECT packageName FROM fdroid_package")}
    con.close()

    t0 = time.monotonic()
    week_files = discover_recent_weeks(weeks)
    enc = urllib.parse.quote(METRICS_PROJECT, safe="")

    apk_hits: dict[str, int] = {}
    page_hits: dict[str, int] = {}
    loaded_weeks: list[str] = []

    for fn in week_files:
        raw_url = f"https://gitlab.com/api/v4/projects/{enc}/repository/files/{urllib.parse.quote(fn, safe='')}/raw?ref=master"
        try:
            data = fetch_json(raw_url, timeout=30)
        except Exception as exc:
            print(f"  [WARN] Failed to fetch {fn}: {exc}", file=sys.stderr)
            continue
        paths = data.get("paths") or {}
        if not isinstance(paths, dict):
            continue
        loaded_weeks.append(fn.removesuffix(".json"))
        for path, info in paths.items():
            hits = info.get("hits", 0) if isinstance(info, dict) else (info if isinstance(info, int) else 0)
            if hits <= 0:
                continue
            if path.startswith(("/repo/", "/archive/")) and path.endswith(".apk"):
                base = path.rsplit("/", 1)[-1]
                if "_" in base:
                    pkg = base.rsplit("_", 1)[0]
                    if pkg in our_pkgs:
                        apk_hits[pkg] = apk_hits.get(pkg, 0) + int(hits)
            elif "/packages/" in path:
                seg = path.split("/packages/", 1)[1].strip("/").split("/")[0]
                if seg in our_pkgs:
                    page_hits[seg] = page_hits.get(seg, 0) + int(hits)
        print(f"  [F-Droid Metrics] parsed {fn}", flush=True)

    if not loaded_weeks:
        raise RuntimeError("Failed to fetch any F-Droid weekly metrics files")

    by_pkg: dict[str, dict] = {}
    for pkg in sorted(set(apk_hits) | set(page_hits)):
        by_pkg[pkg] = {
            "apkHits": apk_hits.get(pkg, 0),
            "pageHits": page_hits.get(pkg, 0),
        }

    stats = {
        "source": METRICS_PROJECT,
        "weeks": loaded_weeks,
        "matchedApps": len(by_pkg),
        "matchedDownloads": len(apk_hits),
        "matchedViews": len(page_hits),
        "totalApkHits": sum(apk_hits.values()),
        "totalPageHits": sum(page_hits.values()),
        "elapsedSec": round(time.monotonic() - t0, 1),
    }

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    tmp = out_path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump({"updatedAt": int(time.time()), "stats": stats, "byPkg": by_pkg}, f, separators=(",", ":"))
    os.replace(tmp, out_path)
    return stats


def main() -> int:
    ap = argparse.ArgumentParser(description="Fetch official F-Droid server download metrics for local catalog")
    ap.add_argument("--db", default=DEFAULT_DB, help="Path to local F-Droid SQLite database")
    ap.add_argument("--out", default=DEFAULT_OUT, help="Output JSON path (git-ignored)")
    ap.add_argument("--weeks", type=int, default=4, help="Number of recent weekly reports to sum (default: 4)")
    args = ap.parse_args()

    stats = run_fetch(args.db, args.out, weeks=max(1, min(args.weeks, 12)))
    print(
        f"Saved F-Droid metrics ({args.out}): {stats['matchedApps']} apps "
        f"({stats['matchedDownloads']} with APK downloads, {stats['totalApkHits']:,} hits across "
        f"{len(stats['weeks'])} weeks: {', '.join(stats['weeks'])}) in {stats['elapsedSec']}s"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
