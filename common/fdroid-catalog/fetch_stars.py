#!/usr/bin/env python3
"""Fetch repository star/fork counts and source-host status for the Android 4.3 F-Droid catalog.

Uses batched GraphQL queries on GitHub (~50 repos/request) and GitLab (~25
repos/request), plus polite REST lookups on Codeberg, and classifies every app's
source status (ok, archived, missing, legacy_host, other_host, no_source).

Output format is a compact, sorted CSV:
  package,forge,repo,stars,forks,status

By default writes to git-ignored common/fdroid-catalog/data/stars.csv so local
refreshes do not dirty git. Pass --update-seed to refresh the committed turnkey
seed file at common/fdroid-catalog/stars.csv.

GitHub GraphQL requires a free public-read token via --token, $GITHUB_TOKEN,
$GH_TOKEN, or `gh auth token` (zero scopes needed). GitLab and Codeberg need
no authentication.

Usage:
  python3 common/fdroid-catalog/fetch_stars.py [--update-seed] [--skip-github]
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import csv
import json
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

APP_DIR = os.path.dirname(os.path.abspath(__file__))
DEFAULT_DB = os.path.join(APP_DIR, "data", "fdroid.sqlite")
DEFAULT_LOCAL_CSV = os.path.join(APP_DIR, "data", "stars.csv")
SEED_CSV = os.path.join(APP_DIR, "stars.csv")
USER_AGENT = "BlackBerry-Afterlife-FDroid-Catalog/1.0"

SLUG_RE = re.compile(r"^[A-Za-z0-9._-]+$")
RESERVED_OWNERS = {
    "apps",
    "explore",
    "features",
    "issues",
    "marketplace",
    "orgs",
    "search",
    "settings",
    "sponsors",
    "topics",
    "users",
}

LEGACY_HOSTS = {
    "code.google.com",
    "gitorious.org",
    "archive.softwareheritage.org",
    "bitbucket-archive.softwareheritage.org",
    "google-code-export.googlecode.com",
    "svn.code.sf.net",
    "bazaar.launchpad.net",
}


def classify_url(url: str | None) -> tuple[str, str, str] | None:
    """Return (kind, forge_or_host, repo_path) for a candidate URL.

    kind is one of: 'forge' (github/gitlab/codeberg), 'legacy', 'other'.
    """
    if not url:
        return None
    s = url.strip()
    if not s.startswith(("http://", "https://")):
        return None
    parsed = urllib.parse.urlsplit(s)
    host = parsed.netloc.lower().removeprefix("www.")
    if not host:
        return None
    parts = [p for p in parsed.path.split("/") if p]

    if host == "github.com" and len(parts) >= 2:
        owner, repo = parts[0], parts[1].removesuffix(".git")
        if owner.lower() not in RESERVED_OWNERS and SLUG_RE.match(owner) and SLUG_RE.match(repo):
            return ("forge", "github", f"{owner}/{repo}")

    if host == "codeberg.org" and len(parts) >= 2:
        owner, repo = parts[0], parts[1].removesuffix(".git")
        if SLUG_RE.match(owner) and SLUG_RE.match(repo):
            return ("forge", "codeberg", f"{owner}/{repo}")

    if host == "gitlab.com" and len(parts) >= 2:
        clean_parts = []
        stop_words = {"-", "tree", "blob", "commits", "issues", "merge_requests", "releases", "wikis", "raw", "src"}
        for p in parts:
            if p in stop_words:
                break
            clean_parts.append(p)
        if len(clean_parts) >= 2:
            clean_parts[-1] = clean_parts[-1].removesuffix(".git")
            if all(SLUG_RE.match(p) for p in clean_parts):
                return ("forge", "gitlab", "/".join(clean_parts))

    if host in LEGACY_HOSTS or host.endswith(".googlecode.com"):
        return ("legacy", host, "")

    return ("other", host, "")


def resolve_github_token(explicit: str | None) -> str | None:
    if explicit and explicit.strip():
        return explicit.strip()
    for env_key in ("GITHUB_TOKEN", "GH_TOKEN"):
        val = os.environ.get(env_key, "").strip()
        if val:
            return val
    if shutil.which("gh"):
        try:
            r = subprocess.run(["gh", "auth", "token"], capture_output=True, text=True, timeout=5)
            if r.returncode == 0 and r.stdout.strip():
                return r.stdout.strip()
        except Exception:
            pass
    return None


def post_graphql(url: str, query: str, headers: dict[str, str], retries: int = 2) -> dict:
    payload = json.dumps({"query": query}).encode("utf-8")
    last_err: Exception | None = None
    for attempt in range(retries + 1):
        try:
            req = urllib.request.Request(url, data=payload, headers=headers, method="POST")
            with urllib.request.urlopen(req, timeout=30) as resp:
                return json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            body = ""
            try:
                body = e.read().decode("utf-8", errors="replace")[:300]
            except Exception:
                pass
            if e.code in (401, 403) and "rate limit" not in body.lower():
                raise RuntimeError(f"HTTP {e.code} from {url}: {body}") from e
            last_err = RuntimeError(f"HTTP {e.code} from {url}: {body}")
            if attempt < retries:
                time.sleep(2.0 * (attempt + 1))
        except Exception as e:
            last_err = e
            if attempt < retries:
                time.sleep(1.5 * (attempt + 1))
    assert last_err is not None
    raise last_err


def fetch_github_stars(repos: list[str], token: str, batch_size: int = 50) -> tuple[dict[str, dict], set[str], int]:
    results: dict[str, dict] = {}
    missing: set[str] = set()
    errors = 0
    headers = {
        "Authorization": f"Bearer {token}",
        "Content-Type": "application/json",
        "User-Agent": USER_AGENT,
    }
    total_batches = (len(repos) + batch_size - 1) // batch_size
    for b_idx in range(total_batches):
        chunk = repos[b_idx * batch_size : (b_idx + 1) * batch_size]
        fields = []
        for i, full in enumerate(chunk):
            owner, name = full.split("/", 1)
            fields.append(
                f"r{i}: repository(owner: {json.dumps(owner)}, name: {json.dumps(name)}) "
                "{ stargazerCount forkCount isArchived }"
            )
        query = "query { " + " ".join(fields) + " }"
        try:
            resp = post_graphql("https://api.github.com/graphql", query, headers)
            data = resp.get("data") or {}
            for i, full in enumerate(chunk):
                node = data.get(f"r{i}")
                if isinstance(node, dict) and node.get("stargazerCount") is not None:
                    results[full] = {
                        "stars": int(node["stargazerCount"]),
                        "forks": int(node.get("forkCount") or 0),
                        "archived": bool(node.get("isArchived")),
                        "forge": "github",
                        "repo": full,
                    }
                else:
                    missing.add(full)
        except Exception as e:
            print(f"  [WARN] GitHub batch {b_idx + 1}/{total_batches} failed: {e}", file=sys.stderr)
            errors += len(chunk)
        if (b_idx + 1) % 10 == 0 or (b_idx + 1) == total_batches:
            print(
                f"  [GitHub] batch {b_idx + 1}/{total_batches}: {len(results)} matched, {len(missing)} missing",
                flush=True,
            )
    return results, missing, errors


def fetch_gitlab_stars(repos: list[str], batch_size: int = 25) -> tuple[dict[str, dict], set[str], int]:
    results: dict[str, dict] = {}
    missing: set[str] = set()
    errors = 0
    headers = {
        "Content-Type": "application/json",
        "User-Agent": USER_AGENT,
    }
    total_batches = (len(repos) + batch_size - 1) // batch_size
    for b_idx in range(total_batches):
        chunk = repos[b_idx * batch_size : (b_idx + 1) * batch_size]
        fields = [
            f"p{i}: project(fullPath: {json.dumps(full)}) {{ starCount forksCount archived }}"
            for i, full in enumerate(chunk)
        ]
        query = "query { " + " ".join(fields) + " }"
        try:
            resp = post_graphql("https://gitlab.com/api/graphql", query, headers)
            data = resp.get("data") or {}
            for i, full in enumerate(chunk):
                node = data.get(f"p{i}")
                if isinstance(node, dict) and node.get("starCount") is not None:
                    results[full] = {
                        "stars": int(node["starCount"]),
                        "forks": int(node.get("forksCount") or 0),
                        "archived": bool(node.get("archived")),
                        "forge": "gitlab",
                        "repo": full,
                    }
                else:
                    missing.add(full)
        except Exception as e:
            print(f"  [WARN] GitLab batch {b_idx + 1}/{total_batches} failed: {e}", file=sys.stderr)
            errors += len(chunk)
    print(f"  [GitLab] {total_batches} batches: {len(results)} matched, {len(missing)} missing", flush=True)
    return results, missing, errors


def fetch_codeberg_stars(repos: list[str]) -> tuple[dict[str, dict], set[str], int]:
    results: dict[str, dict] = {}
    missing: set[str] = set()
    errors = 0

    def fetch_one(full: str) -> tuple[str, dict | None, str | None]:
        url = f"https://codeberg.org/api/v1/repos/{full}"
        for attempt in range(2):
            try:
                req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
                with urllib.request.urlopen(req, timeout=15) as resp:
                    d = json.loads(resp.read().decode("utf-8"))
                    return full, {
                        "stars": int(d.get("stars_count") or 0),
                        "forks": int(d.get("forks_count") or 0),
                        "archived": bool(d.get("archived")),
                        "forge": "codeberg",
                        "repo": full,
                    }, None
            except urllib.error.HTTPError as e:
                if e.code == 404:
                    return full, None, "not_found"
                if e.code == 429 and attempt == 0:
                    time.sleep(2.0)
                    continue
                return full, None, f"http_{e.code}"
            except Exception as e:
                if attempt == 0:
                    time.sleep(1.0)
                    continue
                return full, None, str(e)
        return full, None, "retry_exhausted"

    with ThreadPoolExecutor(max_workers=4) as pool:
        futs = [pool.submit(fetch_one, full) for full in repos]
        for fut in as_completed(futs):
            full, data, err = fut.result()
            if data is not None:
                results[full] = data
            elif err == "not_found":
                missing.add(full)
            else:
                errors += 1

    print(f"  [Codeberg] {len(repos)} repos: {len(results)} matched, {len(missing)} missing, {errors} errors", flush=True)
    return results, missing, errors


def load_prior_json(path: str) -> dict[tuple[str, str], dict]:
    """Load an existing stars.json (e.g. to convert to CSV without re-fetching)."""
    with open(path, "r", encoding="utf-8") as f:
        raw = json.load(f)
    out: dict[tuple[str, str], dict] = {}
    for info in (raw.get("byPkg") or {}).values():
        forge = info.get("forge")
        repo = (info.get("repo") or "").lower()
        if forge and repo:
            out[(forge, repo)] = info
    return out


def write_csv_rows(out_path: str, rows: list[tuple[str, str, str, str, str, str]]) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    tmp = out_path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["package", "forge", "repo", "stars", "forks", "status"])
        w.writerows(rows)
    os.replace(tmp, out_path)


def run_fetch(
    db_path: str,
    out_path: str,
    token: str | None = None,
    skip_github: bool = False,
    from_json: str | None = None,
) -> dict:
    if not os.path.isfile(db_path):
        raise FileNotFoundError(f"Database not found: {db_path}. Run serve.py --build-only first.")

    con = sqlite3.connect(f"file:{db_path}?mode=ro", uri=True)
    con.row_factory = sqlite3.Row
    db_rows = con.execute(
        """SELECT p.packageName, a.sourceURL, a.trackerURL, a.webURL
           FROM fdroid_package p
           JOIN fdroid_app a ON a.rowid = p.preferredMetadata
           ORDER BY p.packageName"""
    ).fetchall()
    con.close()

    pkg_class: dict[str, tuple[str, str, str]] = {}
    by_forge: dict[str, set[str]] = {"github": set(), "gitlab": set(), "codeberg": set()}
    for r in db_rows:
        # Prefer a supported forge match across source/tracker/web, else classify sourceURL host
        candidates = [classify_url(r["sourceURL"]), classify_url(r["trackerURL"]), classify_url(r["webURL"])]
        chosen = next((c for c in candidates if c and c[0] == "forge"), None)
        if chosen is None:
            chosen = next((c for c in candidates if c is not None), ("none", "", ""))
        if chosen[0] == "forge":
            forge, repo_key = chosen[1], chosen[2].lower()
            pkg_class[r["packageName"]] = ("forge", forge, repo_key)
            by_forge[forge].add(repo_key)
        else:
            pkg_class[r["packageName"]] = chosen

    t0 = time.monotonic()
    repo_data: dict[tuple[str, str], dict] = {}
    missing_repos: set[tuple[str, str]] = set()
    stats = {
        "totalApps": len(db_rows),
        "ok": 0,
        "archived": 0,
        "missing": 0,
        "legacy_host": 0,
        "other_host": 0,
        "no_source": 0,
        "errors": 0,
    }

    if from_json:
        repo_data = load_prior_json(from_json)
        for forge, rset in by_forge.items():
            for rk in rset:
                if (forge, rk) not in repo_data:
                    missing_repos.add((forge, rk))
    else:
        gh_list = sorted(by_forge["github"])
        if gh_list and not skip_github:
            gh_tok = resolve_github_token(token)
            if not gh_tok:
                print(
                    "  [WARN] Skipping GitHub stars: no token found. Run `gh auth login` or pass --token / GITHUB_TOKEN.",
                    file=sys.stderr,
                )
            else:
                gh_res, gh_miss, err = fetch_github_stars(gh_list, gh_tok)
                for k, v in gh_res.items():
                    repo_data[("github", k)] = v
                for k in gh_miss:
                    missing_repos.add(("github", k))
                stats["errors"] += err

        gl_list = sorted(by_forge["gitlab"])
        if gl_list:
            gl_res, gl_miss, err = fetch_gitlab_stars(gl_list)
            for k, v in gl_res.items():
                repo_data[("gitlab", k)] = v
            for k in gl_miss:
                missing_repos.add(("gitlab", k))
            stats["errors"] += err

        cb_list = sorted(by_forge["codeberg"])
        if cb_list:
            cb_res, cb_miss, err = fetch_codeberg_stars(cb_list)
            for k, v in cb_res.items():
                repo_data[("codeberg", k)] = v
            for k in cb_miss:
                missing_repos.add(("codeberg", k))
            stats["errors"] += err

    csv_rows: list[tuple[str, str, str, str, str, str]] = []
    for r in db_rows:
        pkg = r["packageName"]
        kind, host_or_forge, repo_key = pkg_class[pkg]
        if kind == "forge":
            info = repo_data.get((host_or_forge, repo_key))
            if info:
                st = "archived" if info.get("archived") else "ok"
                stats[st] += 1
                csv_rows.append((pkg, host_or_forge, repo_key, str(info["stars"]), str(info["forks"]), st))
            elif (host_or_forge, repo_key) in missing_repos:
                stats["missing"] += 1
                csv_rows.append((pkg, host_or_forge, repo_key, "", "", "missing"))
            else:
                # Skipped (e.g. --skip-github or batch error)
                stats["other_host"] += 1
                csv_rows.append((pkg, host_or_forge, repo_key, "", "", "unchecked"))
        elif kind == "legacy":
            stats["legacy_host"] += 1
            csv_rows.append((pkg, host_or_forge, "", "", "", "legacy_host"))
        elif kind == "other":
            stats["other_host"] += 1
            csv_rows.append((pkg, host_or_forge, "", "", "", "other_host"))
        else:
            stats["no_source"] += 1
            csv_rows.append((pkg, "", "", "", "", "no_source"))

    write_csv_rows(out_path, csv_rows)
    stats["elapsedSec"] = round(time.monotonic() - t0, 1)
    stats["bytes"] = os.path.getsize(out_path)
    return stats


def main() -> int:
    ap = argparse.ArgumentParser(description="Fetch GitHub, GitLab, and Codeberg stars and source status into CSV")
    ap.add_argument("--db", default=DEFAULT_DB, help="Path to local F-Droid SQLite database")
    ap.add_argument("--out", help="Output CSV path (default: data/stars.csv, or stars.csv with --update-seed)")
    ap.add_argument("--update-seed", action="store_true", help="Write directly to committed seed common/fdroid-catalog/stars.csv")
    ap.add_argument("--token", help="GitHub personal access token (or use GITHUB_TOKEN / gh auth token)")
    ap.add_argument("--skip-github", action="store_true", help="Fetch GitLab and Codeberg only")
    ap.add_argument("--from-json", help="Convert an existing stars.json cache into CSV without re-querying APIs")
    args = ap.parse_args()

    out_path = args.out or (SEED_CSV if args.update_seed else DEFAULT_LOCAL_CSV)
    stats = run_fetch(args.db, out_path, token=args.token, skip_github=args.skip_github, from_json=args.from_json)
    kb = stats["bytes"] / 1024.0
    print(
        f"Saved {out_path} ({kb:.1f} KB): {stats['totalApps']} apps | "
        f"ok={stats['ok']}, archived={stats['archived']}, missing={stats['missing']}, "
        f"legacy_host={stats['legacy_host']}, other_host={stats['other_host']}, "
        f"no_source={stats['no_source']}, errors={stats['errors']} ({stats['elapsedSec']}s)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
