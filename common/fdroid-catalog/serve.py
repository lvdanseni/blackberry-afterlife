#!/usr/bin/env python3
"""Local web catalog for Android 4.3-compatible F-Droid apps (BlackBerry Afterlife).

Builds (if needed) and serves a fast local web app over the static Android 4.3
F-Droid SQLite database so you can search, filter, sort, inspect metadata, and
download SHA-256 verified APKs directly into common/apks/, leap/apks/, or
playbook/apks/.

Zero external dependencies (Python 3 stdlib only). Binds to 127.0.0.1 by default.

Usage:
  python3 common/fdroid-catalog/serve.py [--port 8765] [--open] [--rebuild]
"""
from __future__ import annotations

import argparse
import csv
import gzip
import hashlib
import html
from html.parser import HTMLParser
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import math
import os
import secrets
import sqlite3
import subprocess
import sys
import threading
import time
import urllib.parse
import urllib.request
import webbrowser

APP_DIR = os.path.dirname(os.path.abspath(__file__))
if APP_DIR not in sys.path:
    sys.path.insert(0, APP_DIR)
import apk_check  # noqa: E402
REPO_ROOT = os.path.abspath(os.path.join(APP_DIR, "..", ".."))
BUILDER_SCRIPT = os.path.join(REPO_ROOT, "common", "scripts", "build_fdroid_static_db.py")
METRICS_SCRIPT = os.path.join(APP_DIR, "fetch_fdroid_metrics.py")
DEFAULT_DB = os.path.join(APP_DIR, "data", "fdroid.sqlite")
DEFAULT_CACHE = os.path.join(APP_DIR, "data", "cache")
DEFAULT_LOCAL_STARS_CSV = os.path.join(APP_DIR, "data", "stars.csv")
SEED_STARS_CSV = os.path.join(APP_DIR, "stars.csv")
DEFAULT_METRICS = os.path.join(APP_DIR, "data", "fdroid_metrics.json")

APK_TARGETS = {
    "common": os.path.join(REPO_ROOT, "common", "apks"),
    "leap": os.path.join(REPO_ROOT, "leap", "apks"),
    "playbook": os.path.join(REPO_ROOT, "playbook", "apks"),
}

ACTIVE_REPO_IDS = {2, 4}  # F-Droid main, Guardian Project main

ANTI_FEATURE_DESCRIPTIONS = {
    "NoSourceSince": "Source code is no longer available for recent releases.",
    "NonFreeNet": "Depends on or promotes a non-free network service.",
    "Tracking": "Tracks and/or reports your activity.",
    "TetheredNet": "Depends on a single centralized server or service.",
    "Ads": "Contains advertising.",
    "NonFreeDep": "Depends on non-free software or libraries.",
    "NonFreeAssets": "Contains non-free assets (media, icons, fonts, or data).",
    "NonFreeAdd": "Promotes non-free add-ons or plugins.",
    "KnownVuln": "Has a known security vulnerability in this version.",
    "NonFreeComp": "Contains non-free components.",
    "DisabledAlgorithm": "Signed with a weaker cryptographic algorithm.",
}

PERM_GROUP_RULES = {
    "network": ("INTERNET", "ACCESS_NETWORK_STATE", "ACCESS_WIFI_STATE", "CHANGE_WIFI_STATE"),
    "storage": ("READ_EXTERNAL_STORAGE", "WRITE_EXTERNAL_STORAGE", "MANAGE_EXTERNAL_STORAGE"),
    "location": ("ACCESS_FINE_LOCATION", "ACCESS_COARSE_LOCATION", "ACCESS_BACKGROUND_LOCATION"),
    "camera": ("CAMERA",),
    "mic": ("RECORD_AUDIO",),
    "contacts": ("READ_CONTACTS", "WRITE_CONTACTS"),
    "phone_sms": (
        "READ_PHONE_STATE",
        "CALL_PHONE",
        "PROCESS_OUTGOING_CALLS",
        "SEND_SMS",
        "RECEIVE_SMS",
        "READ_SMS",
        "RECEIVE_MMS",
        "READ_CALL_LOG",
    ),
    "bluetooth": ("BLUETOOTH", "BLUETOOTH_ADMIN", "BLUETOOTH_CONNECT", "BLUETOOTH_SCAN"),
    "nfc": ("NFC",),
    "boot": ("RECEIVE_BOOT_COMPLETED",),
    "overlay": ("SYSTEM_ALERT_WINDOW",),
    "accounts": ("GET_ACCOUNTS", "AUTHENTICATE_ACCOUNTS", "MANAGE_ACCOUNTS"),
}

TELEPHONY_PERMS = {
    "SEND_SMS",
    "RECEIVE_SMS",
    "READ_SMS",
    "RECEIVE_MMS",
    "CALL_PHONE",
    "PROCESS_OUTGOING_CALLS",
    "READ_CALL_LOG",
}

ALLOWED_HTML_TAGS = {
    "p",
    "br",
    "ul",
    "ol",
    "li",
    "b",
    "strong",
    "i",
    "em",
    "u",
    "code",
    "pre",
    "blockquote",
    "h1",
    "h2",
    "h3",
    "h4",
    "a",
}
VOID_HTML_TAGS = {"br"}


class SafeHTMLSanitizer(HTMLParser):
    """Strip unsafe tags and attributes from upstream F-Droid HTML descriptions."""

    def __init__(self) -> None:
        super().__init__(convert_charrefs=True)
        self._out: list[str] = []
        self._skip_depth = 0

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        t = tag.lower()
        if t in ("script", "style", "iframe", "object", "embed"):
            self._skip_depth += 1
            return
        if self._skip_depth > 0 or t not in ALLOWED_HTML_TAGS:
            return
        if t == "a":
            href = ""
            for k, v in attrs:
                if k.lower() == "href" and v:
                    href = v.strip()
                    break
            if href.startswith(("https://", "http://")):
                safe_href = html.escape(href, quote=True)
                self._out.append(f'<a href="{safe_href}" target="_blank" rel="noopener noreferrer">')
            else:
                self._out.append("<span>")
        else:
            self._out.append(f"<{t}>")

    def handle_endtag(self, tag: str) -> None:
        t = tag.lower()
        if t in ("script", "style", "iframe", "object", "embed"):
            if self._skip_depth > 0:
                self._skip_depth -= 1
            return
        if self._skip_depth > 0 or t not in ALLOWED_HTML_TAGS or t in VOID_HTML_TAGS:
            return
        self._out.append(f"</{t}>")

    def handle_data(self, data: str) -> None:
        if self._skip_depth == 0:
            self._out.append(html.escape(data))

    def result(self) -> str:
        return "".join(self._out)


def sanitize_html(raw: str | None) -> str:
    if not raw:
        return "<p>No description available.</p>"
    parser = SafeHTMLSanitizer()
    parser.feed(raw)
    parser.close()
    cleaned = parser.result().strip()
    return cleaned or "<p>No description available.</p>"


def classify_license(lic: str) -> str:
    s = (lic or "").upper()
    if not s or s == "UNKNOWN":
        return "Other"
    if "AGPL" in s:
        return "AGPL"
    if "LGPL" in s:
        return "LGPL"
    if "GPL" in s:
        return "GPL"
    if "APACHE" in s:
        return "Apache-2.0"
    if "MIT" in s:
        return "MIT"
    if "BSD" in s:
        return "BSD"
    if "MPL" in s:
        return "MPL"
    if "UNLICENSE" in s or "PUBLIC" in s or "WTFPL" in s or "CC0" in s:
        return "Public Domain"
    if "ISC" in s:
        return "ISC"
    if "CC-BY" in s:
        return "Creative Commons"
    return "Other"


def short_perm(perm: str) -> str:
    p = perm.strip()
    if p.startswith("android.permission."):
        return p[len("android.permission.") :]
    return p


def extract_perm_groups(short_perms: list[str]) -> list[str]:
    pset = set(short_perms)
    groups = []
    for group, names in PERM_GROUP_RULES.items():
        if any(n in pset for n in names):
            groups.append(group)
    return groups


def resolve_icon_urls(repo_address: str, pkg_name: str, icon: str | None, icon_url: str | None) -> tuple[str | None, str | None]:
    base = repo_address.rstrip("/")
    primary = None
    fallback = None
    if icon_url:
        primary = f"{base}/{pkg_name}/{icon_url.lstrip('/')}"
        if icon:
            fallback = f"{base}/icons-320/{icon.lstrip('/')}"
    elif icon:
        primary = f"{base}/icons-320/{icon.lstrip('/')}"
        fallback = f"{base}/icons/{icon.lstrip('/')}"
    return primary, fallback


def resolve_media_list(repo_address: str, pkg_name: str, raw: str | None) -> list[str]:
    if not raw:
        return []
    base = repo_address.rstrip("/")
    out = []
    for item in raw.split(","):
        s = item.strip()
        if s:
            out.append(f"{base}/{pkg_name}/{s.lstrip('/')}")
    return out


def parse_year(ymd: str | None) -> int:
    if not ymd or len(ymd) < 4:
        return 0
    try:
        return int(ymd[:4])
    except ValueError:
        return 0


def ensure_database(db_path: str, cache_dir: str, force: bool = False, fresh_index: bool = False) -> dict:
    if not force and os.path.isfile(db_path) and os.path.getsize(db_path) > 100_000:
        return {"rebuilt": False, "db_path": db_path, "size_bytes": os.path.getsize(db_path)}
    os.makedirs(os.path.dirname(os.path.abspath(db_path)), exist_ok=True)
    os.makedirs(cache_dir, exist_ok=True)
    cmd = [
        sys.executable,
        BUILDER_SCRIPT,
        "--out",
        db_path,
        "--max-apks",
        "0",
        "--cache-dir",
        cache_dir,
    ]
    if fresh_index:
        cmd.append("--refresh")
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
    if res.returncode != 0:
        raise RuntimeError(f"Catalog build failed (exit {res.returncode}):\n{res.stderr or res.stdout}")
    return {
        "rebuilt": True,
        "db_path": db_path,
        "size_bytes": os.path.getsize(db_path),
        "output": res.stdout.strip(),
    }


class CatalogState:
    """Thread-safe in-memory catalog index, local APK scanner, and download manager."""

    def __init__(
        self,
        db_path: str,
        cache_dir: str,
        stars_path: str | None = None,
        metrics_path: str = DEFAULT_METRICS,
    ) -> None:
        self.db_path = db_path
        self.cache_dir = cache_dir
        self.stars_path = stars_path
        self.metrics_path = metrics_path
        self._stars_sig: tuple[str, int] = ("", 0)
        self._metrics_mtime: int = 0
        self.token = secrets.token_urlsafe(24)
        self._lock = threading.RLock()
        self._rebuild_lock = threading.Lock()
        self._metrics_lock = threading.Lock()
        self._hash_cache: dict[tuple[str, int, int], str] = {}
        self._compat_cache = apk_check.ApkCompatCache()
        self._jobs: dict[str, dict] = {}
        self._jobs_order: list[str] = []
        self._apps: list[dict] = []
        self._apps_by_pkg: dict[str, dict] = {}
        self._apk_lookup: dict[tuple[int, str], dict] = {}
        self._hash_to_pkg: dict[str, dict] = {}
        self._apkname_to_pkg: dict[str, dict] = {}
        self._repos: list[dict] = []
        self._meta: dict = {}
        self._catalog_json_bytes: bytes = b"{}"
        self._catalog_gzip_bytes: bytes = b""
        self.reload()

    def _resolve_stars_file(self) -> tuple[str | None, str]:
        if self.stars_path and os.path.isfile(self.stars_path):
            return self.stars_path, "custom"
        if os.path.isfile(DEFAULT_LOCAL_STARS_CSV):
            return DEFAULT_LOCAL_STARS_CSV, "local"
        if os.path.isfile(SEED_STARS_CSV):
            return SEED_STARS_CSV, "seed"
        return None, "none"

    def _load_stars_table(self) -> tuple[dict[str, dict], dict, tuple[str, int]]:
        path, source = self._resolve_stars_file()
        meta = {"available": False, "source": source, "matched": 0, "updatedAt": 0}
        if not path:
            return {}, meta, ("", 0)
        mtime = int(os.path.getmtime(path))
        by_pkg: dict[str, dict] = {}
        try:
            if path.endswith(".csv"):
                with open(path, "r", encoding="utf-8", newline="") as cf:
                    for row in csv.DictReader(cf):
                        pkg = (row.get("package") or "").strip()
                        if not pkg:
                            continue
                        s_raw = (row.get("stars") or "").strip()
                        f_raw = (row.get("forks") or "").strip()
                        status = (row.get("status") or "").strip() or "unknown"
                        by_pkg[pkg] = {
                            "forge": (row.get("forge") or "").strip() or None,
                            "repo": (row.get("repo") or "").strip() or None,
                            "stars": int(s_raw) if s_raw.isdigit() else None,
                            "forks": int(f_raw) if f_raw.isdigit() else None,
                            "status": status,
                            "archived": status == "archived",
                        }
            else:
                with open(path, "r", encoding="utf-8") as sf:
                    sdata = json.load(sf)
                for pkg, info in (sdata.get("byPkg") or {}).items():
                    if isinstance(info, dict):
                        arch = bool(info.get("archived"))
                        by_pkg[pkg] = {
                            "forge": info.get("forge"),
                            "repo": info.get("repo"),
                            "stars": int(info["stars"]) if info.get("stars") is not None else None,
                            "forks": int(info["forks"]) if info.get("forks") is not None else None,
                            "status": "archived" if arch else "ok",
                            "archived": arch,
                        }
            matched = sum(1 for v in by_pkg.values() if v.get("stars") is not None)
            meta = {"available": True, "source": source, "matched": matched, "updatedAt": mtime}
        except Exception as exc:
            print(f"  [WARN] Could not read stars file ({path}): {exc}", file=sys.stderr)
            return {}, meta, (path, mtime)
        return by_pkg, meta, (path, mtime)

    def _load_fdroid_metrics(self) -> tuple[dict[str, dict], dict, int]:
        meta = {"available": False, "weeks": [], "matchedDownloads": 0, "totalApkHits": 0, "updatedAt": 0}
        if not self.metrics_path or not os.path.isfile(self.metrics_path):
            return {}, meta, 0
        mtime = int(os.path.getmtime(self.metrics_path))
        try:
            with open(self.metrics_path, "r", encoding="utf-8") as mf:
                mdata = json.load(mf)
            by_pkg = mdata.get("byPkg") if isinstance(mdata, dict) else {}
            if not isinstance(by_pkg, dict):
                by_pkg = {}
            st = mdata.get("stats") if isinstance(mdata, dict) else {}
            meta = {
                "available": True,
                "weeks": st.get("weeks") or [],
                "matchedDownloads": int(st.get("matchedDownloads") or 0),
                "totalApkHits": int(st.get("totalApkHits") or 0),
                "updatedAt": int(mdata.get("updatedAt") or mtime),
            }
            return by_pkg, meta, mtime
        except Exception as exc:
            print(f"  [WARN] Could not read F-Droid metrics ({self.metrics_path}): {exc}", file=sys.stderr)
            return {}, meta, mtime

    def reload(self) -> None:
        con = sqlite3.connect(f"file:{self.db_path}?mode=ro", uri=True)
        con.row_factory = sqlite3.Row
        cur = con.cursor()

        stars_by_pkg, stars_meta, stars_sig = self._load_stars_table()
        metrics_by_pkg, metrics_meta, metrics_mtime = self._load_fdroid_metrics()

        repos = {}
        repo_list = []
        for r in cur.execute("SELECT _id, name, address, priority, lastUpdated FROM fdroid_repo ORDER BY priority DESC"):
            rd = {
                "id": r["_id"],
                "name": r["name"],
                "address": r["address"].rstrip("/"),
                "priority": r["priority"],
                "active": r["_id"] in ACTIVE_REPO_IDS,
                "lastUpdated": r["lastUpdated"],
            }
            repos[r["_id"]] = rd
            repo_list.append(rd)

        # Load category mapping by appMetadataId
        cats_by_app: dict[int, list[str]] = {}
        for r in cur.execute(
            """SELECT j.appMetadataId, c.name
               FROM fdroid_categoryAppMetadataJoin j
               JOIN fdroid_category c ON c.rowid = j.categoryId
               ORDER BY c.name"""
        ):
            cats_by_app.setdefault(r["appMetadataId"], []).append(r["name"])

        # Load APK-level anti-features
        af_by_apk: dict[int, list[str]] = {}
        for r in cur.execute(
            """SELECT j.apkId, af.name
               FROM fdroid_apkAntiFeatureJoin j
               JOIN fdroid_antiFeature af ON af.rowid = j.antiFeatureId"""
        ):
            af_by_apk.setdefault(r["apkId"], []).append(r["name"])

        # Load all APKs grouped by packageId
        apks_by_pkgid: dict[int, list[dict]] = {}
        for r in cur.execute(
            """SELECT k.rowid as apk_rowid, a.packageId, k.repo, k.version, k.vercode,
                      k.apkName, k.size, k.hash, k.hashType, k.minSdkVersion,
                      k.targetSdkVersion, k.maxSdkVersion, k.permissions,
                      k.features, k.nativecode, k.added
               FROM fdroid_apk k
               JOIN fdroid_app a ON a.rowid = k.appId"""
        ):
            repo_info = repos.get(r["repo"])
            if not repo_info:
                continue
            raw_perms = [short_perm(x) for x in (r["permissions"] or "").split(",") if x.strip()]
            raw_feats = [x.strip() for x in (r["features"] or "").split(",") if x.strip()]
            raw_abis = [x.strip() for x in (r["nativecode"] or "").split(",") if x.strip()]
            apk_afs = sorted(set(af_by_apk.get(r["apk_rowid"], [])))
            apks_by_pkgid.setdefault(r["packageId"], []).append(
                {
                    "repoId": r["repo"],
                    "repoName": repo_info["name"],
                    "repoPriority": repo_info["priority"],
                    "repoActive": repo_info["active"],
                    "version": r["version"] or str(r["vercode"]),
                    "vercode": int(r["vercode"] or 0),
                    "apkName": r["apkName"],
                    "size": int(r["size"] or 0),
                    "hash": (r["hash"] or "").lower(),
                    "hashType": (r["hashType"] or "sha256").lower(),
                    "minSdk": int(r["minSdkVersion"] or 1),
                    "targetSdk": int(r["targetSdkVersion"] or 0),
                    "maxSdk": int(r["maxSdkVersion"]) if r["maxSdkVersion"] is not None else 127,
                    "permissions": raw_perms,
                    "features": raw_feats,
                    "abis": raw_abis,
                    "added": r["added"] or "",
                    "antiFeatures": apk_afs,
                    "downloadUrl": f"{repo_info['address']}/{urllib.parse.quote(r['apkName'])}",
                }
            )

        # Load preferred metadata for every unique package
        apps_summary: list[dict] = []
        apps_by_pkg: dict[str, dict] = {}
        apk_lookup: dict[tuple[int, str], dict] = {}
        hash_to_pkg: dict[str, dict] = {}
        apkname_to_pkg: dict[str, dict] = {}

        rows = cur.execute(
            """SELECT p.rowid as pkg_id, p.packageName, a.rowid as app_rowid, a.repoId,
                      a.name, a.summary, a.icon, a.iconUrl, a.license, a.author,
                      a.webURL, a.trackerURL, a.sourceURL, a.translation, a.changelogURL,
                      a.donateURL, a.whatsNew, a.antiFeatures, a.added, a.lastUpdated,
                      a.featureGraphic, a.phoneScreenshots, a.sevenInchScreenshots,
                      a.tenInchScreenshots
               FROM fdroid_package p
               JOIN fdroid_app a ON a.rowid = p.preferredMetadata"""
        ).fetchall()

        total_apks = 0
        for r in rows:
            pkg_id = r["pkg_id"]
            pkg_name = r["packageName"]
            all_apks = apks_by_pkgid.get(pkg_id, [])
            if not all_apks:
                continue

            # Sort newest vercode first, then highest-priority repo, then deduplicate identical (vercode, hash)
            all_apks.sort(key=lambda x: (x["vercode"], x["repoPriority"]), reverse=True)
            deduped_apks: list[dict] = []
            seen_vh: set[tuple[int, str]] = set()
            for k in all_apks:
                key = (k["vercode"], k["hash"])
                if key in seen_vh:
                    continue
                seen_vh.add(key)
                deduped_apks.append(k)
                apk_lookup[(k["repoId"], k["apkName"])] = {
                    **k,
                    "packageName": pkg_name,
                    "appName": r["name"],
                }
                if k["hash"]:
                    hash_to_pkg.setdefault(
                        k["hash"],
                        {
                            "pkg": pkg_name,
                            "apkName": k["apkName"],
                            "version": k["version"],
                            "vercode": k["vercode"],
                        },
                    )
                apkname_to_pkg.setdefault(
                    k["apkName"],
                    {
                        "pkg": pkg_name,
                        "apkName": k["apkName"],
                        "version": k["version"],
                        "vercode": k["vercode"],
                    },
                )

            total_apks += len(deduped_apks)
            latest = deduped_apks[0]
            pref_repo = repos[r["repoId"]]
            all_repo_ids = sorted({k["repoId"] for k in deduped_apks})
            in_active_repo = any(rid in ACTIVE_REPO_IDS for rid in all_repo_ids)

            # Union app-level anti-features + latest APK anti-features
            app_afs = [x.strip() for x in (r["antiFeatures"] or "").split(",") if x.strip()]
            combined_afs = sorted(set(app_afs) | set(latest["antiFeatures"]))

            cats = cats_by_app.get(r["app_rowid"], [])
            perms = latest["permissions"]
            perm_groups = extract_perm_groups(perms)
            feats = latest["features"]
            is_offline = "INTERNET" not in perms
            is_pure_java = len(latest["abis"]) == 0
            has_screenshots = bool(
                r["phoneScreenshots"] or r["sevenInchScreenshots"] or r["tenInchScreenshots"]
            )
            playbook_friendly = (
                "Phone & SMS" not in cats
                and not any(p in TELEPHONY_PERMS for p in perms)
                and "NFC" not in perms
                and "android.hardware.nfc" not in feats
                and "android.software.live_wallpaper" not in feats
            )

            last_updated = max(
                [d for d in (r["lastUpdated"] or "", latest["added"] or "") if d],
                default="",
            )
            added = r["added"] or latest["added"] or ""

            icon_url, fallback_icon_url = resolve_icon_urls(
                pref_repo["address"], pkg_name, r["icon"], r["iconUrl"]
            )
            sinfo = stars_by_pkg.get(pkg_name)
            minfo = metrics_by_pkg.get(pkg_name)
            stars_val = sinfo["stars"] if (isinstance(sinfo, dict) and sinfo.get("stars") is not None) else None
            forks_val = sinfo["forks"] if (isinstance(sinfo, dict) and sinfo.get("forks") is not None) else None
            src_status = sinfo.get("status") if isinstance(sinfo, dict) else ("no_source" if not r["sourceURL"] else "other_host")
            fd_hits = int(minfo["apkHits"]) if (isinstance(minfo, dict) and int(minfo.get("apkHits") or 0) > 0) else None
            fd_views = int(minfo["pageHits"]) if (isinstance(minfo, dict) and int(minfo.get("pageHits") or 0) > 0) else None
            has_trans = bool(r["translation"])
            has_donate = bool(r["donateURL"])

            # Transparent popularity + maturity blend (stars + F-Droid hits + release history + metadata polish)
            stars_pts = min(45.0, math.log10(stars_val + 1) * 10.5) if stars_val is not None else 0.0
            fd_pts = min(40.0, math.log10(fd_hits + 1) * 9.0) if fd_hits is not None else (
                min(18.0, math.log10(fd_views + 1) * 4.0) if fd_views is not None else 0.0
            )
            rel_pts = min(15.0, math.log10(len(deduped_apks) + 1) * 9.5)
            polish_pts = (3.0 if has_screenshots else 0.0) + (2.0 if has_trans else 0.0) + (2.0 if has_donate else 0.0) + (3.0 if in_active_repo else 0.0)
            pop_score = int(round(stars_pts + fd_pts + rel_pts + polish_pts))

            item = {
                "pkg": pkg_name,
                "name": r["name"] or pkg_name,
                "summary": r["summary"] or "",
                "author": r["author"] or "",
                "license": r["license"] or "Unknown",
                "licFam": classify_license(r["license"] or ""),
                "repoId": pref_repo["id"],
                "repoName": pref_repo["name"],
                "repoIds": all_repo_ids,
                "active": in_active_repo,
                "cats": cats,
                "afs": combined_afs,
                "clean": len(combined_afs) == 0,
                "added": added,
                "updated": last_updated,
                "addedYr": parse_year(added),
                "updatedYr": parse_year(last_updated),
                "ver": latest["version"],
                "vc": latest["vercode"],
                "apkName": latest["apkName"],
                "apkRepoId": latest["repoId"],
                "size": latest["size"],
                "apkCount": len(deduped_apks),
                "minSdk": latest["minSdk"],
                "targetSdk": latest["targetSdk"],
                "pureJava": is_pure_java,
                "abis": latest["abis"],
                "permCount": len(perms),
                "permGroups": perm_groups,
                "offline": is_offline,
                "zeroPerms": len(perms) == 0,
                "feats": feats,
                "pbFriendly": playbook_friendly,
                "hasShots": has_screenshots,
                "hasWhatsNew": bool(r["whatsNew"]),
                "hasTrans": has_trans,
                "hasDonate": has_donate,
                "icon": icon_url,
                "iconFb": fallback_icon_url,
                "stars": stars_val,
                "forks": forks_val,
                "repoArch": src_status == "archived",
                "srcStatus": src_status,
                "forge": sinfo.get("forge") if isinstance(sinfo, dict) else None,
                "fdHits": fd_hits,
                "fdViews": fd_views,
                "popScore": pop_score,
            }
            apps_summary.append(item)
            apps_by_pkg[pkg_name] = {
                "summary": item,
                "appRowId": r["app_rowid"],
                "repoAddress": pref_repo["address"],
                "apks": deduped_apks,
            }

        con.close()
        apps_summary.sort(key=lambda x: (x["updated"], x["name"].lower()), reverse=True)

        db_stat = os.stat(self.db_path)
        meta = {
            "totalApps": len(apps_summary),
            "totalApks": total_apks,
            "dbSizeBytes": db_stat.st_size,
            "dbMtime": int(db_stat.st_mtime),
            "repos": repo_list,
            "antiFeatureDescriptions": ANTI_FEATURE_DESCRIPTIONS,
            "targetSdk": 18,
            "stars": stars_meta,
            "fdroidMetrics": metrics_meta,
        }

        payload = {
            "meta": meta,
            "apps": apps_summary,
        }
        raw_bytes = json.dumps(payload, separators=(",", ":")).encode("utf-8")
        gz_bytes = gzip.compress(raw_bytes, compresslevel=6)

        with self._lock:
            self._stars_sig = stars_sig
            self._metrics_mtime = metrics_mtime
            self._repos = repo_list
            self._meta = meta
            self._apps = apps_summary
            self._apps_by_pkg = apps_by_pkg
            self._apk_lookup = apk_lookup
            self._hash_to_pkg = hash_to_pkg
            self._apkname_to_pkg = apkname_to_pkg
            self._catalog_json_bytes = raw_bytes
            self._catalog_gzip_bytes = gz_bytes

    def get_catalog_bytes(self, accept_gzip: bool) -> tuple[bytes, bool]:
        # Auto-reload if stars CSV or F-Droid metrics JSON changed on disk
        need_reload = False
        spath, _ = self._resolve_stars_file()
        cur_sig = (spath or "", int(os.path.getmtime(spath)) if spath else 0)
        if cur_sig != self._stars_sig:
            need_reload = True
        cur_mm = int(os.path.getmtime(self.metrics_path)) if (self.metrics_path and os.path.isfile(self.metrics_path)) else 0
        if cur_mm != self._metrics_mtime:
            need_reload = True
        if need_reload:
            self.reload()
        with self._lock:
            if accept_gzip:
                return self._catalog_gzip_bytes, True
            return self._catalog_json_bytes, False

    def fetch_fdroid_metrics(self, weeks: int = 4) -> dict:
        if not self._metrics_lock.acquire(blocking=False):
            raise RuntimeError("F-Droid metrics fetch is already running")
        try:
            cmd = [
                sys.executable,
                METRICS_SCRIPT,
                "--db",
                self.db_path,
                "--out",
                self.metrics_path,
                "--weeks",
                str(max(1, min(int(weeks), 12))),
            ]
            res = subprocess.run(cmd, capture_output=True, text=True, timeout=90)
            if res.returncode != 0:
                raise RuntimeError(f"Metrics fetch failed (exit {res.returncode}): {res.stderr or res.stdout}")
            self.reload()
            with self._lock:
                meta = dict(self._meta)
            return {"ok": True, "output": res.stdout.strip(), "meta": meta}
        finally:
            self._metrics_lock.release()

    def _file_sha256(self, path: str, st: os.stat_result) -> str:
        key = (path, st.st_mtime_ns, st.st_size)
        with self._lock:
            cached = self._hash_cache.get(key)
        if cached:
            return cached
        h = hashlib.sha256()
        with open(path, "rb") as f:
            while True:
                chunk = f.read(1 << 18)
                if not chunk:
                    break
                h.update(chunk)
        digest = h.hexdigest().lower()
        with self._lock:
            self._hash_cache[key] = digest
        return digest

    def scan_local_apks(self) -> dict:
        by_pkg: dict[str, list[dict]] = {}
        folders: dict[str, list[dict]] = {k: [] for k in APK_TARGETS}
        compat_counts = {"ok": 0, "warn": 0, "fail": 0}
        with self._lock:
            hash_to_pkg = self._hash_to_pkg
            apkname_to_pkg = self._apkname_to_pkg
            apps_by_pkg = self._apps_by_pkg

        for target_name, folder_path in APK_TARGETS.items():
            if not os.path.isdir(folder_path):
                continue
            for fn in sorted(os.listdir(folder_path)):
                if fn.startswith(".") or not (fn.endswith(".apk") or fn.endswith(".bar")):
                    continue
                full = os.path.join(folder_path, fn)
                if not os.path.isfile(full):
                    continue
                st = os.stat(full)
                digest = self._file_sha256(full, st) if fn.endswith(".apk") else ""
                match = None
                match_kind = None
                if digest and digest in hash_to_pkg:
                    match = hash_to_pkg[digest]
                    match_kind = "sha256"
                elif fn in apkname_to_pkg:
                    match = apkname_to_pkg[fn]
                    match_kind = "filename"
                elif fn.endswith(".apk") and "_" in fn:
                    prefix = fn.rsplit("_", 1)[0]
                    if prefix in apps_by_pkg:
                        match = {"pkg": prefix, "apkName": fn, "version": "", "vercode": 0}
                        match_kind = "package"

                app_summary = apps_by_pkg[match["pkg"]]["summary"] if (match and match["pkg"] in apps_by_pkg) else None
                compat = None
                if fn.endswith(".apk"):
                    target_sdk = app_summary.get("targetSdk") if app_summary else None
                    compat = self._compat_cache.inspect(full, st=st, target_sdk=target_sdk)
                    cstatus = compat.get("status")
                    if cstatus in compat_counts:
                        compat_counts[cstatus] += 1

                entry = {
                    "target": target_name,
                    "filename": fn,
                    "size": st.st_size,
                    "mtime": int(st.st_mtime),
                    "sha256": digest,
                    "pkg": match["pkg"] if match else None,
                    "appName": app_summary["name"] if app_summary else None,
                    "version": match["version"] if match else None,
                    "vercode": match["vercode"] if match else None,
                    "matchKind": match_kind,
                    "compat": compat,
                }
                folders[target_name].append(entry)
                if match:
                    by_pkg.setdefault(match["pkg"], []).append(entry)

        return {
            "folders": folders,
            "byPkg": by_pkg,
            "counts": {k: len(v) for k, v in folders.items()},
            "compatCounts": compat_counts,
            "totalFiles": sum(len(v) for v in folders.values()),
            "matchedPackages": len(by_pkg),
        }

    def get_app_detail(self, pkg_name: str) -> dict | None:
        with self._lock:
            entry = self._apps_by_pkg.get(pkg_name)
            if not entry:
                return None
            summary = entry["summary"]
            app_rowid = entry["appRowId"]
            repo_addr = entry["repoAddress"]
            apks = entry["apks"]

        con = sqlite3.connect(f"file:{self.db_path}?mode=ro", uri=True)
        con.row_factory = sqlite3.Row
        r = con.execute(
            """SELECT description, whatsNew, email, webURL, trackerURL, sourceURL,
                      translation, changelogURL, donateURL, featureGraphic,
                      phoneScreenshots, sevenInchScreenshots, tenInchScreenshots
               FROM fdroid_app WHERE rowid = ?""",
            (app_rowid,),
        ).fetchone()
        con.close()

        if not r:
            return None

        screenshots = (
            resolve_media_list(repo_addr, pkg_name, r["phoneScreenshots"])
            + resolve_media_list(repo_addr, pkg_name, r["sevenInchScreenshots"])
            + resolve_media_list(repo_addr, pkg_name, r["tenInchScreenshots"])
        )
        feature_graphic = None
        if r["featureGraphic"]:
            feature_graphic = f"{repo_addr}/{pkg_name}/{r['featureGraphic'].lstrip('/')}"

        local = self.scan_local_apks()
        local_matches = local["byPkg"].get(pkg_name, [])

        fdroid_url = f"https://f-droid.org/packages/{urllib.parse.quote(pkg_name)}/"

        def safe_ext_url(u: str | None) -> str | None:
            if u and u.strip().startswith(("https://", "http://")):
                return u.strip()
            return None

        return {
            "app": summary,
            "descriptionHtml": sanitize_html(r["description"]),
            "whatsNew": r["whatsNew"] or "",
            "links": {
                "fdroid": fdroid_url,
                "website": safe_ext_url(r["webURL"]),
                "source": safe_ext_url(r["sourceURL"]),
                "tracker": safe_ext_url(r["trackerURL"]),
                "changelog": safe_ext_url(r["changelogURL"]),
                "donate": safe_ext_url(r["donateURL"]),
            },
            "featureGraphic": feature_graphic,
            "screenshots": screenshots,
            "apks": apks,
            "localMatches": local_matches,
        }

    def start_download(self, repo_id: int, apk_name: str, target: str) -> dict:
        if target not in APK_TARGETS:
            raise ValueError(f"Invalid target folder: {target}")
        if not apk_name or os.path.basename(apk_name) != apk_name or not apk_name.endswith(".apk"):
            raise ValueError("Invalid APK filename")

        with self._lock:
            apk = self._apk_lookup.get((repo_id, apk_name))
        if not apk:
            raise KeyError("APK not found in catalog database")

        dest_dir = os.path.abspath(APK_TARGETS[target])
        dest_path = os.path.abspath(os.path.join(dest_dir, apk_name))
        if os.path.dirname(dest_path) != dest_dir:
            raise ValueError("Path traversal blocked")

        # Check if an identical verified file already exists
        if os.path.isfile(dest_path):
            st = os.stat(dest_path)
            existing_hash = self._file_sha256(dest_path, st)
            if apk["hash"] and apk["hashType"] == "sha256" and existing_hash == apk["hash"]:
                compat = self._compat_cache.inspect(dest_path, st=st, target_sdk=apk.get("targetSdk"))
                job_id = secrets.token_hex(6)
                job = {
                    "id": job_id,
                    "status": "done",
                    "alreadyExists": True,
                    "packageName": apk["packageName"],
                    "appName": apk["appName"],
                    "version": apk["version"],
                    "apkName": apk_name,
                    "target": target,
                    "downloadedBytes": st.st_size,
                    "totalBytes": st.st_size,
                    "sha256": existing_hash,
                    "verified": True,
                    "compat": compat,
                    "error": None,
                    "startedAt": time.time(),
                    "finishedAt": time.time(),
                }
                with self._lock:
                    self._jobs[job_id] = job
                    self._jobs_order.insert(0, job_id)
                    self._prune_jobs_locked()
                return job

        job_id = secrets.token_hex(6)
        job = {
            "id": job_id,
            "status": "downloading",
            "alreadyExists": False,
            "packageName": apk["packageName"],
            "appName": apk["appName"],
            "version": apk["version"],
            "apkName": apk_name,
            "target": target,
            "downloadedBytes": 0,
            "totalBytes": apk["size"],
            "sha256": None,
            "verified": False,
            "error": None,
            "startedAt": time.time(),
            "finishedAt": None,
        }
        with self._lock:
            self._jobs[job_id] = job
            self._jobs_order.insert(0, job_id)
            self._prune_jobs_locked()

        t = threading.Thread(
            target=self._run_download,
            args=(job_id, apk, dest_dir, dest_path),
            daemon=True,
        )
        t.start()
        return dict(job)

    def _prune_jobs_locked(self) -> None:
        while len(self._jobs_order) > 40:
            old_id = self._jobs_order.pop()
            self._jobs.pop(old_id, None)

    def _run_download(self, job_id: str, apk: dict, dest_dir: str, dest_path: str) -> None:
        os.makedirs(dest_dir, exist_ok=True)
        part_path = os.path.join(dest_dir, f".{apk['apkName']}.{job_id}.part")
        try:
            req = urllib.request.Request(apk["downloadUrl"], headers={"User-Agent": "F-Droid"})
            hasher = hashlib.sha256()
            downloaded = 0
            with urllib.request.urlopen(req, timeout=60) as resp:
                cl = resp.headers.get("Content-Length")
                if cl and cl.isdigit():
                    with self._lock:
                        self._jobs[job_id]["totalBytes"] = int(cl)
                with open(part_path, "wb") as out:
                    while True:
                        chunk = resp.read(1 << 16)
                        if not chunk:
                            break
                        out.write(chunk)
                        hasher.update(chunk)
                        downloaded += len(chunk)
                        with self._lock:
                            self._jobs[job_id]["downloadedBytes"] = downloaded

            digest = hasher.hexdigest().lower()
            expected = apk.get("hash") or ""
            htype = apk.get("hashType") or "sha256"
            if htype == "sha256" and expected:
                if digest != expected:
                    raise ValueError(
                        f"SHA-256 mismatch: expected {expected[:16]}..., got {digest[:16]}..."
                    )
                verified = True
            else:
                verified = False

            os.replace(part_path, dest_path)
            st = os.stat(dest_path)
            compat = self._compat_cache.inspect(dest_path, st=st, target_sdk=apk.get("targetSdk"))
            with self._lock:
                self._hash_cache[(dest_path, st.st_mtime_ns, st.st_size)] = digest
                self._jobs[job_id].update(
                    {
                        "status": "done",
                        "downloadedBytes": downloaded,
                        "totalBytes": downloaded,
                        "sha256": digest,
                        "verified": verified,
                        "compat": compat,
                        "finishedAt": time.time(),
                    }
                )
        except Exception as exc:
            try:
                if os.path.exists(part_path):
                    os.remove(part_path)
            except OSError:
                pass
            with self._lock:
                self._jobs[job_id].update(
                    {
                        "status": "error",
                        "error": str(exc),
                        "finishedAt": time.time(),
                    }
                )

    def list_jobs(self) -> list[dict]:
        with self._lock:
            return [dict(self._jobs[jid]) for jid in self._jobs_order if jid in self._jobs]

    def rebuild(self, fresh_index: bool = False) -> dict:
        if not self._rebuild_lock.acquire(blocking=False):
            raise RuntimeError("Catalog rebuild is already running")
        try:
            info = ensure_database(self.db_path, self.cache_dir, force=True, fresh_index=fresh_index)
            self.reload()
            with self._lock:
                meta = dict(self._meta)
            return {**info, "meta": meta}
        finally:
            self._rebuild_lock.release()


def make_handler(state: CatalogState):
    static_files = {
        "/": ("index.html", "text/html; charset=utf-8"),
        "/index.html": ("index.html", "text/html; charset=utf-8"),
        "/styles.css": ("styles.css", "text/css; charset=utf-8"),
        "/app.js": ("app.js", "application/javascript; charset=utf-8"),
    }

    class CatalogHandler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt: str, *args) -> None:
            # Keep terminal output quiet unless debugging
            pass

        def _send_bytes(
            self,
            data: bytes,
            content_type: str,
            status: int = HTTPStatus.OK,
            extra_headers: dict[str, str] | None = None,
        ) -> None:
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            if extra_headers:
                for k, v in extra_headers.items():
                    self.send_header(k, v)
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(data)

        def _send_json(self, obj: dict | list, status: int = HTTPStatus.OK) -> None:
            data = json.dumps(obj, separators=(",", ":")).encode("utf-8")
            self._send_bytes(data, "application/json; charset=utf-8", status=status)

        def _check_csrf(self) -> bool:
            tok = self.headers.get("X-Catalog-Token") or ""
            return secrets.compare_digest(tok, state.token)

        def _read_json_body(self) -> dict:
            length = int(self.headers.get("Content-Length") or "0")
            if length <= 0 or length > 65536:
                raise ValueError("Invalid request body size")
            raw = self.rfile.read(length)
            data = json.loads(raw.decode("utf-8"))
            if not isinstance(data, dict):
                raise ValueError("JSON body must be an object")
            return data

        def do_HEAD(self) -> None:
            self.do_GET()

        def do_GET(self) -> None:
            parsed = urllib.parse.urlsplit(self.path)
            path = parsed.path

            if path in static_files:
                fn, ctype = static_files[path]
                full = os.path.join(APP_DIR, fn)
                if not os.path.isfile(full):
                    self._send_json({"error": "File not found"}, HTTPStatus.NOT_FOUND)
                    return
                with open(full, "rb") as f:
                    data = f.read()
                if fn == "index.html":
                    # Inject per-run CSRF token cleanly into HTML meta tag
                    text = data.decode("utf-8").replace("__CATALOG_TOKEN__", state.token)
                    data = text.encode("utf-8")
                self._send_bytes(data, ctype)
                return

            if path == "/api/catalog":
                accept_gz = "gzip" in (self.headers.get("Accept-Encoding") or "").lower()
                data, is_gz = state.get_catalog_bytes(accept_gz)
                headers = {"Content-Encoding": "gzip"} if is_gz else None
                self._send_bytes(data, "application/json; charset=utf-8", extra_headers=headers)
                return

            if path == "/api/local":
                self._send_json(state.scan_local_apks())
                return

            if path == "/api/jobs":
                self._send_json({"jobs": state.list_jobs()})
                return

            if path.startswith("/api/app/"):
                pkg = urllib.parse.unquote(path[len("/api/app/") :])
                detail = state.get_app_detail(pkg)
                if not detail:
                    self._send_json({"error": "App not found"}, HTTPStatus.NOT_FOUND)
                    return
                self._send_json(detail)
                return

            self._send_json({"error": "Not found"}, HTTPStatus.NOT_FOUND)

        def do_POST(self) -> None:
            if not self._check_csrf():
                self._send_json({"error": "Invalid or missing session token"}, HTTPStatus.FORBIDDEN)
                return

            parsed = urllib.parse.urlsplit(self.path)
            path = parsed.path

            if path == "/api/download":
                try:
                    body = self._read_json_body()
                    repo_id = int(body.get("repoId"))
                    apk_name = str(body.get("apkName") or "")
                    target = str(body.get("target") or "common")
                    job = state.start_download(repo_id, apk_name, target)
                    self._send_json({"job": job}, HTTPStatus.ACCEPTED)
                except KeyError as e:
                    self._send_json({"error": str(e)}, HTTPStatus.NOT_FOUND)
                except (ValueError, TypeError) as e:
                    self._send_json({"error": str(e)}, HTTPStatus.BAD_REQUEST)
                except Exception as e:
                    self._send_json({"error": str(e)}, HTTPStatus.INTERNAL_SERVER_ERROR)
                return

            if path == "/api/rebuild":
                try:
                    body = self._read_json_body() if int(self.headers.get("Content-Length") or "0") > 0 else {}
                    fresh = bool(body.get("fresh", False))
                    result = state.rebuild(fresh_index=fresh)
                    self._send_json(result)
                except Exception as e:
                    self._send_json({"error": str(e)}, HTTPStatus.INTERNAL_SERVER_ERROR)
                return

            if path == "/api/fetch-metrics":
                try:
                    body = self._read_json_body() if int(self.headers.get("Content-Length") or "0") > 0 else {}
                    weeks = int(body.get("weeks", 4))
                    result = state.fetch_fdroid_metrics(weeks=weeks)
                    self._send_json(result)
                except Exception as e:
                    self._send_json({"error": str(e)}, HTTPStatus.INTERNAL_SERVER_ERROR)
                return

            self._send_json({"error": "Not found"}, HTTPStatus.NOT_FOUND)

    return CatalogHandler


def main() -> int:
    ap = argparse.ArgumentParser(description="Local F-Droid Android 4.3 catalog web app")
    ap.add_argument("--host", default="127.0.0.1", help="Bind address (default: 127.0.0.1)")
    ap.add_argument("--port", type=int, default=8765, help="Port to listen on (default: 8765)")
    ap.add_argument("--db", default=DEFAULT_DB, help="Path to local F-Droid SQLite database")
    ap.add_argument("--cache-dir", default=DEFAULT_CACHE, help="Directory for cached index-v1.jar files")
    ap.add_argument("--stars", default=None, help="Optional custom stars CSV/JSON path (default: data/stars.csv or committed stars.csv)")
    ap.add_argument("--metrics", default=DEFAULT_METRICS, help="Optional path to F-Droid server metrics JSON")
    ap.add_argument("--rebuild", action="store_true", help="Rebuild SQLite catalog before starting")
    ap.add_argument("--fresh", action="store_true", help="Re-download fresh index-v1.jar files when rebuilding")
    ap.add_argument("--build-only", action="store_true", help="Build the SQLite catalog and exit")
    ap.add_argument("--open", action="store_true", help="Open the catalog in your default web browser")
    args = ap.parse_args()

    t0 = time.monotonic()
    info = ensure_database(args.db, args.cache_dir, force=args.rebuild or args.fresh, fresh_index=args.fresh)
    if info["rebuilt"]:
        print(info.get("output", f"Built {args.db}"))
    if args.build_only:
        return 0

    state = CatalogState(args.db, args.cache_dir, stars_path=args.stars, metrics_path=args.metrics)
    elapsed_ms = int((time.monotonic() - t0) * 1000)

    server = ThreadingHTTPServer((args.host, args.port), make_handler(state))
    actual_port = server.server_address[1]
    url = f"http://{args.host}:{actual_port}"
    print(
        f"F-Droid Android 4.3 Catalog ready at {url} "
        f"({state._meta['totalApps']} apps, {state._meta['totalApks']} APKs, loaded in {elapsed_ms} ms)",
        flush=True,
    )
    print(
        "Save folders: common/apks, leap/apks, playbook/apks | Press Ctrl+C to stop",
        flush=True,
    )
    if args.open:
        threading.Timer(0.4, lambda: webbrowser.open(url)).start()

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nStopped.")
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
