#!/usr/bin/env python3
"""Build a lean, static, Android 4.3 (API <= 18, armeabi-v7a) F-Droid 1.12.1 SQLite DB
directly on the Linux host from official F-Droid index-v1.jar repositories.

Why:
  - F-Droid Archive's index-v1.json is 102.8 MB (92k+ APKs), which OOMs Dalvik on PlayBook,
    and F-Droid's legacy XML fallback yields a 76.4 MB SQLite DB with missing summaries,
    isApk=0 bugs, and UI-thread ANRs on slow eMMC.
  - Android 4.3 (API 18) apps are effectively static. Pre-filtering on Linux discards all
    incompatible apps/APKs, keeps full English metadata/summaries/categories/icons, and
    produces a compact ~6 MB database ready to drop directly onto PlayBook and Leap with
    zero on-device index sync and automatic updates disabled.

Usage:
  build_fdroid_static_db.py --out <fdroid.sqlite> [--max-apks 2] [--cache-dir <dir>]
"""
import argparse
import datetime
import html
import io
import json
import os
import sqlite3
import sys
import time
import urllib.request
import zipfile

TARGET_SDK = 18
COMPAT_ABIS = ("armeabi-v7a", "armeabi")

# Exact F-Droid 1.12.1 repo signing pubkeys & fingerprints (from stock F-Droid DB)
FDROID_PUBKEY = (
    "3082035e30820246a00302010202044c49cd00300d06092a864886f70d01010505003071310b3009"
    "06035504061302554b3110300e06035504081307556e6b6e6f776e3111300f060355040713085765"
    "7468657262793110300e060355040a1307556e6b6e6f776e3110300e060355040b1307556e6b6e6f"
    "776e311930170603550403131043696172616e2047756c746e69656b73301e170d31303037323331"
    "37313032345a170d3337313230383137313032345a3071310b300906035504061302554b3110300e"
    "06035504081307556e6b6e6f776e3111300f0603550407130857657468657262793110300e060355"
    "040a1307556e6b6e6f776e3110300e060355040b1307556e6b6e6f776e3119301706035504031310"
    "43696172616e2047756c746e69656b7330820122300d06092a864886f70d01010105000382010f00"
    "3082010a028201010096d075e47c014e7822c89fd67f795d23203e2a8843f53ba4e6b1bf5f2fd0e2"
    "25938267cfcae7fbf4fe596346afbaf4070fdb91f66fbcdf2348a3d92430502824f80517b156fab0"
    "0809bdc8e631bfa9afd42d9045ab5fd6d28d9e140afc1300917b19b7c6c4df4a494cf1f7cb4a63c8"
    "0d734265d735af9e4f09455f427aa65a53563f87b336ca2c19d244fcbba617ba0b19e56ed34afe0b"
    "253ab91e2fdb1271f1b9e3c3232027ed8862a112f0706e234cf236914b939bcf959821ecb2a6c180"
    "57e070de3428046d94b175e1d89bd795e535499a091f5bc65a79d539a8d43891ec504058acb28c08"
    "393b5718b57600a211e803f4a634e5c57f25b9b8c4422c6fd90203010001300d06092a864886f70d"
    "0101050500038201010008e4ef699e9807677ff56753da73efb2390d5ae2c17e4db691d5df7a7b60"
    "fc071ae509c5414be7d5da74df2811e83d3668c4a0b1abc84b9fa7d96b4cdf30bba68517ad2a93e2"
    "33b042972ac0553a4801c9ebe07bf57ebe9a3b3d6d663965260e50f3b8f46db0531761e60340a2bd"
    "dc3426098397fda54044a17e5244549f9869b460ca5e6e216b6f6a2db0580b480ca2afe6ec6b46ee"
    "dacfa4aa45038809ece0c5978653d6c85f678e7f5a2156d1bedd8117751e64a4b0dcd140f3040b02"
    "1821a8d93aed8d01ba36db6c82372211fed714d9a32607038cdfd565bd529ffc637212aaa2c224ef"
    "22b603eccefb5bf1e085c191d4b24fe742b17ab3f55d4e6f05ef"
)
FDROID_FP = "43238D512C1E5EB2D6569F4A3AFBF5523418B82E0A3ED1552770ABB9A9C9CCAB"

GUARDIAN_PUBKEY = (
    "308205d8308203c0020900a397b4da7ecda034300d06092a864886f70d01010505003081ad310b30"
    "090603550406130255533111300f06035504080c084e657720596f726b3111300f06035504070c08"
    "4e657720596f726b31143012060355040b0c0b4644726f6964205265706f31193017060355040a0c"
    "10477561726469616e2050726f6a656374311d301b06035504030c14677561726469616e70726f6a"
    "6563742e696e666f3128302606092a864886f70d0109011619726f6f7440677561726469616e7072"
    "6f6a6563742e696e666f301e170d3134303632363139333931385a170d3431313131303139333931"
    "385a3081ad310b30090603550406130255533111300f06035504080c084e657720596f726b311130"
    "0f06035504070c084e657720596f726b31143012060355040b0c0b4644726f6964205265706f3119"
    "3017060355040a0c10477561726469616e2050726f6a656374311d301b06035504030c1467756172"
    "6469616e70726f6a6563742e696e666f3128302606092a864886f70d0109011619726f6f74406775"
    "61726469616e70726f6a6563742e696e666f30820222300d06092a864886f70d0101010500038202"
    "0f003082020a0282020100b3cd79121b9b883843be3c4482e320809106b0a23755f1dd3c7f46f7d3"
    "15d7bb2e943486d61fc7c811b9294dcc6b5baac4340f8db2b0d5e14749e7f35e1fc211fdbc1071b3"
    "8b4753db201c314811bef885bd8921ad86facd6cc3b8f74d30a0b6e2e6e576f906e9581ef23d9c03"
    "e926e06d1f033f28bd1e21cfa6a0e3ff5c9d8246cf108d82b488b9fdd55d7de7ebb6a7f64b19e0d6"
    "b2ab1380a6f9d42361770d1956701a7f80e2de568acd0bb4527324b1e0973e89595d91c8cc102d92"
    "48525ae092e2c9b69f7414f724195b81427f28b1d3d09a51acfe354387915fd9521e8c890c125fc4"
    "1a12bf34d2a1b304067ab7251e0e9ef41833ce109e76963b0b256395b16b886bca21b831f1408f83"
    "6146019e7908829e716e72b81006610a2af08301de5d067c9e114a1e5759db8a6be6a3cc2806bcfe"
    "6fafd41b5bc9ddddb3dc33d6f605b1ca7d8a9e0ecdd6390d38906649e68a90a717bea80fa220170e"
    "ea0c86fc78a7e10dac7b74b8e62045a3ecca54e035281fdc9fe5920a855fde3c0be522e3aef0c0875"
    "24f13d973dff3768158b01a5800a060c06b451ec98d627dd052eda804d0556f60dbc490d94e6e9de"
    "a62ffcafb5beffbd9fc38fb2f0d7050004fe56b4dda0a27bc47554e1e0a7d764e17622e71f83a475"
    "db286bc7862deee1327e2028955d978272ea76bf0b88e70a18621aba59ff0c5993ef5f0e5d6b6b98"
    "e68b70203010001300d06092a864886f70d0101050500038202010079c79c8ef408a20d243d8bd82"
    "49fb9a48350dc19663b5e0fce67a8dbcb7de296c5ae7bbf72e98a2020fb78f2db29b54b0e24b181a"
    "a1c1d333cc0303685d6120b03216a913f96b96eb838f9bff125306ae3120af838c9fc07ebb510012"
    "5436bd24ec6d994d0bff5d065221871f8410daf536766757239bf594e61c5432c9817281b985263b"
    "ada8381292e543a49814061ae11c92a316e7dc100327b59e3da90302c5ada68c6a50201bda1fcce8"
    "00b53f381059665dbabeeb0b50eb22b2d7d2d9b0aa7488ca70e67ac6c518adb8e78454a466501e89"
    "d81a45bf1ebc350896f2c3ae4b6679ecfbf9d32960d4f5b493125c7876ef36158562371193f600bc"
    "511000a67bdb7c664d018f99d9e589868d103d7e0994f166b2ba18ff7e67d8c4da749e44dfae1d93"
    "0ae5397083a51675c409049dfb626a96246c0015ca696e94ebb767a20147834bf78b07fece3f0872"
    "b057c1c519ff882501995237d8206b0b3832f78753ebd8dcbd1d3d9f5ba733538113af6b407d960e"
    "c4353c50eb38ab29888238da843cd404ed8f4952f59e4bbc0035fc77a54846a9d419179c46af1b4a"
    "3b7fc98e4d312aaa29b9b7d79e739703dc0fa41c7280d5587709277ffa11c3620f5fba985b82c238"
    "ba19b17ebd027af9424be0941719919f620dd3bb3c3f11638363708aa11f858e153cf3a69bce6997"
    "8b90e4a273836100aa1e617ba455cd00426847f"
)
GUARDIAN_FP = "B7C2EEFD8DAC7806AF67DFCD92EB18126BC08312A7F2D6F3862E46013C7A6135"

# Higher priority number wins when an app exists in multiple repos.
REPOS = [
    {
        "id": 1,
        "name": "F-Droid Archive",
        "address": "https://f-droid.org/archive",
        "url": "https://f-droid.org/archive/index-v1.jar",
        "description": "Older archived versions from the official F-Droid repository (filtered for Android 4.3).",
        "priority": 2,
        "pubkey": FDROID_PUBKEY,
        "fingerprint": FDROID_FP,
    },
    {
        "id": 2,
        "name": "F-Droid",
        "address": "https://f-droid.org/repo",
        "url": "https://f-droid.org/repo/index-v1.jar",
        "description": "Official F-Droid Free Software repository (filtered for Android 4.3).",
        "priority": 4,
        "pubkey": FDROID_PUBKEY,
        "fingerprint": FDROID_FP,
    },
    {
        "id": 3,
        "name": "Guardian Project Archive",
        "address": "https://guardianproject.info/fdroid/archive",
        "url": "https://guardianproject.info/fdroid/archive/index-v1.jar",
        "description": "Older versions from The Guardian Project (filtered for Android 4.3).",
        "priority": 1,
        "pubkey": GUARDIAN_PUBKEY,
        "fingerprint": GUARDIAN_FP,
    },
    {
        "id": 4,
        "name": "Guardian Project",
        "address": "https://guardianproject.info/fdroid/repo",
        "url": "https://guardianproject.info/fdroid/repo/index-v1.jar",
        "description": "Official repository of The Guardian Project (filtered for Android 4.3).",
        "priority": 3,
        "pubkey": GUARDIAN_PUBKEY,
        "fingerprint": GUARDIAN_FP,
    },
]

SCHEMA_SQL = """
PRAGMA user_version = 85;
CREATE TABLE android_metadata (locale TEXT);
INSERT INTO android_metadata VALUES ('en_US');
CREATE TABLE fdroid_repo (
    _id integer primary key, address text not null, name text, description text,
    inuse integer not null, priority integer not null, pubkey text, fingerprint text,
    maxage integer not null default 0, version integer not null default 0,
    lastetag text, lastUpdated string, isSwap integer boolean default 0,
    username string, password string, timestamp integer not null default 0,
    icon string, mirrors string, userMirrors string, disabledMirrors string,
    pushRequests integer not null default 0
);
CREATE TABLE fdroid_package (packageName text not null, preferredMetadata integer);
CREATE TABLE fdroid_app (
    packageId integer not null, repoId integer not null, name text not null,
    summary text not null, icon text, description text not null, whatsNew text,
    license text not null, author text, email text, webURL text, trackerURL text,
    sourceURL text, translation text, video string, changelogURL text,
    preferredSigner text, suggestedVercode text, upstreamVersion text,
    upstreamVercode integer, antiFeatures string, donateURL string, bitcoinAddr string,
    litecoinAddr string, flattrID string, liberapayID string, openCollective string,
    requirements string, added string, lastUpdated string, compatible int not null,
    iconUrl text, featureGraphic string, promoGraphic string, tvBanner string,
    phoneScreenshots string, sevenInchScreenshots string, tenInchScreenshots string,
    tvScreenshots string, wearScreenshots string, isApk boolean, isLocalized boolean,
    primary key(packageId, repoId)
);
CREATE TABLE fdroid_apk (
    appId integer not null, version text, repo integer not null, hash text not null,
    vercode int not null, apkName text not null, size int not null, sig string,
    srcname string, minSdkVersion integer, targetSdkVersion integer,
    maxSdkVersion integer, obbMainFile string, obbMainFileSha256 string,
    obbPatchFile string, obbPatchFileSha256 string, permissions string,
    features string, nativecode string, hashType string, added string,
    compatible int not null, incompatibleReasons text
);
CREATE TABLE fdroid_category (name TEXT NOT NULL);
CREATE TABLE fdroid_categoryAppMetadataJoin (
    appMetadataId INT NOT NULL, categoryId INT NOT NULL,
    primary key(appMetadataId, categoryId)
);
CREATE TABLE fdroid_antiFeature (name TEXT NOT NULL);
CREATE TABLE fdroid_apkAntiFeatureJoin (
    apkId INT NOT NULL, antiFeatureId INT NOT NULL,
    primary key(apkId, antiFeatureId)
);
CREATE TABLE fdroid_appPrefs (
    packageName TEXT, ignoreThisUpdate INT NOT NULL,
    ignoreAllUpdates INT BOOLEAN NOT NULL, ignoreVulnerabilities INT BOOLEAN NOT NULL
);
CREATE TABLE fdroid_installedApp (
    packageId INT NOT NULL UNIQUE, versionCode INT NOT NULL, versionName TEXT NOT NULL,
    applicationLabel TEXT NOT NULL, sig TEXT NOT NULL,
    lastUpdateTime INTEGER NOT NULL DEFAULT 0, hashType TEXT NOT NULL, hash TEXT NOT NULL
);
CREATE INDEX added on fdroid_app (added);
CREATE INDEX apk_appId on fdroid_apk (appId);
CREATE INDEX apk_vercode on fdroid_apk (vercode);
CREATE INDEX appPrefs_packageName on fdroid_appPrefs (packageName);
CREATE INDEX appPrefs_packageName_ignoreAll_ignoreThis on fdroid_appPrefs (packageName, ignoreAllUpdates, ignoreThisUpdate);
CREATE INDEX installedApp_packageId_vercode on fdroid_installedApp (packageId, versionCode);
CREATE INDEX metadata_packageId ON fdroid_app (packageId);
CREATE INDEX metadata_repoId ON fdroid_app (repoId);
CREATE INDEX name on fdroid_app (name);
CREATE INDEX package_packageName on fdroid_package (packageName);
CREATE INDEX package_preferredMetadata on fdroid_package (preferredMetadata);
CREATE INDEX repoId ON fdroid_apk (repo);
CREATE INDEX repo_id_isSwap on fdroid_repo (_id, isSwap);
"""


def ms_to_ymd(ms) -> str | None:
    if not ms:
        return None
    try:
        ts = int(ms) / 1000.0
        return datetime.datetime.fromtimestamp(ts, tz=datetime.timezone.utc).strftime("%Y-%m-%d")
    except Exception:
        return None


def is_apk_compatible(apk: dict, target_sdk: int) -> bool:
    apk_name = apk.get("apkName") or ""
    if not apk_name.endswith(".apk"):
        return False
    min_sdk = apk.get("minSdkVersion") or 1
    max_sdk = apk.get("maxSdkVersion")
    if min_sdk > target_sdk:
        return False
    if max_sdk is not None and max_sdk < target_sdk:
        return False
    abis = apk.get("nativecode") or []
    if abis and not any(a in COMPAT_ABIS for a in abis):
        return False
    return True


def pick_localized(app: dict) -> tuple[str | None, dict]:
    loc = app.get("localized")
    if not isinstance(loc, dict) or not loc:
        return None, {}
    for code in ("en-US", "en", "en-GB"):
        if code in loc and isinstance(loc[code], dict):
            return code, loc[code]
    first_code = next(iter(loc))
    if isinstance(loc[first_code], dict):
        return first_code, loc[first_code]
    return None, {}


def format_desc(text: str | None) -> str:
    if not text:
        return "No description available"
    s = text.strip()
    if "<p>" in s or "<ul>" in s or "<br" in s or "<a " in s:
        return s
    paras = [p.strip() for p in s.split("\n\n") if p.strip()]
    return "".join("<p>" + html.escape(p).replace("\n", "<br>") + "</p>" for p in paras) or "No description available"


def fetch_index(url: str, cache_dir: str | None, repo_id: int, refresh: bool = False) -> dict:
    cache_path = os.path.join(cache_dir, f"index-v1-{repo_id}.jar") if cache_dir else None
    if not refresh and cache_path and os.path.isfile(cache_path) and os.path.getsize(cache_path) > 1000:
        with open(cache_path, "rb") as f:
            data = f.read()
    else:
        req = urllib.request.Request(url, headers={"User-Agent": "F-Droid"})
        data = urllib.request.urlopen(req, timeout=45).read()
        if cache_path:
            os.makedirs(cache_dir, exist_ok=True)
            tmp_cache = cache_path + ".tmp"
            with open(tmp_cache, "wb") as f:
                f.write(data)
            os.replace(tmp_cache, cache_path)
    with zipfile.ZipFile(io.BytesIO(data)) as zf:
        return json.loads(zf.read("index-v1.json"))


def build_db(out_path: str, max_apks: int, target_sdk: int, cache_dir: str | None, refresh: bool = False) -> dict:
    tmp_path = out_path + ".tmp"
    if os.path.exists(tmp_path):
        os.remove(tmp_path)
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)

    con = sqlite3.connect(tmp_path)
    con.executescript(SCHEMA_SQL)
    cur = con.cursor()

    now_str = datetime.datetime.now(tz=datetime.timezone.utc).strftime("%Y-%m-%d_%H:%M:%S")
    pkg_ids: dict[str, int] = {}
    pkg_best_prio: dict[str, tuple[int, int]] = {}  # pkg -> (priority, app_rowid)
    cat_ids: dict[str, int] = {}
    af_ids: dict[str, int] = {}

    stats = {"repos": 0, "apps": 0, "unique_apps": 0, "apks": 0, "discarded_apps": 0, "discarded_apks": 0}

    for rspec in REPOS:
        try:
            idx = fetch_index(rspec["url"], cache_dir, rspec["id"], refresh=refresh)
        except Exception as e:
            print(f"  [WARN] Failed to fetch {rspec['name']} ({rspec['url']}): {e}", file=sys.stderr)
            continue

        rmeta = idx.get("repo") or {}
        mirrors = rmeta.get("mirrors") or []
        if isinstance(mirrors, list):
            mirrors_str = ",".join(str(m) for m in mirrors if m) or rspec["address"]
        else:
            mirrors_str = str(mirrors) or rspec["address"]

        cur.execute(
            """INSERT INTO fdroid_repo (
                _id, address, name, description, inuse, priority, pubkey, fingerprint,
                maxage, version, lastetag, lastUpdated, isSwap, username, password,
                timestamp, icon, mirrors, userMirrors, disabledMirrors, pushRequests
            ) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
            (
                rspec["id"],
                rspec["address"],
                rspec["name"],
                rspec["description"],
                1,
                rspec["priority"],
                rspec["pubkey"],
                rspec["fingerprint"],
                int(rmeta.get("maxage") or 0),
                int(rmeta.get("version") or 20001),
                None,
                now_str,
                0,
                None,
                None,
                int(rmeta.get("timestamp") or int(time.time() * 1000)) // 1000
                if int(rmeta.get("timestamp") or 0) > 10**11
                else int(rmeta.get("timestamp") or int(time.time())),
                rmeta.get("icon") or "icon.png",
                mirrors_str,
                None,
                None,
                0,
            ),
        )
        stats["repos"] += 1

        pkgs_map = idx.get("packages") or {}
        repo_apps = 0
        repo_apks = 0

        for app in idx.get("apps") or []:
            pkg_name = app.get("packageName")
            if not pkg_name:
                continue
            raw_apks = pkgs_map.get(pkg_name) or []
            compat_apks = [a for a in raw_apks if is_apk_compatible(a, target_sdk)]
            stats["discarded_apks"] += len(raw_apks) - len(compat_apks)
            if not compat_apks:
                stats["discarded_apps"] += 1
                continue

            compat_apks.sort(key=lambda x: int(x.get("versionCode") or 0), reverse=True)
            if max_apks > 0:
                stats["discarded_apks"] += max(0, len(compat_apks) - max_apks)
                compat_apks = compat_apks[:max_apks]

            # Ensure package row
            pkg_id = pkg_ids.get(pkg_name)
            if pkg_id is None:
                cur.execute("INSERT INTO fdroid_package (packageName, preferredMetadata) VALUES (?, NULL)", (pkg_name,))
                pkg_id = cur.lastrowid
                pkg_ids[pkg_name] = pkg_id

            loc_code, loc = pick_localized(app)
            name = loc.get("name") or app.get("name") or pkg_name
            summary = loc.get("summary") or app.get("summary") or name
            desc = format_desc(loc.get("description") or app.get("description"))
            whats_new = loc.get("whatsNew") or app.get("whatsNew")
            icon = app.get("icon")
            # F-Droid prepends "<repo.address>/<packageName>/" to iconUrl; leave NULL
            # when no localized icon exists so F-Droid uses "<repo.address>/icons-<dpi>/<icon>".
            icon_url = f"{loc_code}/{loc['icon']}" if (loc_code and loc.get("icon")) else None

            def loc_media(key: str) -> str | None:
                if not loc_code:
                    return None
                val = loc.get(key)
                if isinstance(val, list) and val:
                    return ",".join(f"{loc_code}/{key}/{x}" for x in val)
                if isinstance(val, str) and val:
                    return f"{loc_code}/{val}"
                return None

            best_vercode = int(compat_apks[0].get("versionCode") or 0)
            # F-Droid 1.12.1 matches fdroid_app.preferredSigner against fdroid_apk.sig (32-char MD5)
            best_signer = compat_apks[0].get("sig") or compat_apks[0].get("signer")
            anti_features = app.get("antiFeatures")
            af_str = ",".join(anti_features) if isinstance(anti_features, list) and anti_features else None
            reqs = app.get("requirements")
            req_str = ",".join(reqs) if isinstance(reqs, list) and reqs else None

            cur.execute(
                """INSERT INTO fdroid_app (
                    packageId, repoId, name, summary, icon, description, whatsNew,
                    license, author, email, webURL, trackerURL, sourceURL, translation,
                    video, changelogURL, preferredSigner, suggestedVercode,
                    upstreamVersion, upstreamVercode, antiFeatures, donateURL,
                    bitcoinAddr, litecoinAddr, flattrID, liberapayID, openCollective,
                    requirements, added, lastUpdated, compatible, iconUrl,
                    featureGraphic, promoGraphic, tvBanner, phoneScreenshots,
                    sevenInchScreenshots, tenInchScreenshots, tvScreenshots,
                    wearScreenshots, isApk, isLocalized
                ) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
                (
                    pkg_id,
                    rspec["id"],
                    name,
                    summary,
                    icon,
                    desc,
                    whats_new,
                    app.get("license") or "Unknown",
                    app.get("authorName"),
                    app.get("authorEmail"),
                    app.get("webSite"),
                    app.get("issueTracker"),
                    app.get("sourceCode"),
                    app.get("translation"),
                    loc.get("video") if loc_code else None,
                    app.get("changelog"),
                    best_signer,
                    str(best_vercode),
                    compat_apks[0].get("versionName"),
                    best_vercode,
                    af_str,
                    app.get("donate"),
                    app.get("bitcoin"),
                    app.get("litecoin"),
                    app.get("flattrID"),
                    app.get("liberapayID"),
                    app.get("openCollective"),
                    req_str,
                    ms_to_ymd(app.get("added")),
                    ms_to_ymd(compat_apks[0].get("added") or app.get("lastUpdated")),
                    1,
                    icon_url,
                    loc_media("featureGraphic"),
                    loc_media("promoGraphic"),
                    loc_media("tvBanner"),
                    loc_media("phoneScreenshots"),
                    loc_media("sevenInchScreenshots"),
                    loc_media("tenInchScreenshots"),
                    loc_media("tvScreenshots"),
                    loc_media("wearScreenshots"),
                    1,
                    1 if loc_code else 0,
                ),
            )
            app_rowid = cur.lastrowid
            repo_apps += 1

            prev = pkg_best_prio.get(pkg_name)
            if prev is None or rspec["priority"] > prev[0]:
                pkg_best_prio[pkg_name] = (rspec["priority"], app_rowid)

            for cat in app.get("categories") or []:
                if not cat:
                    continue
                cid = cat_ids.get(cat)
                if cid is None:
                    cur.execute("INSERT INTO fdroid_category (name) VALUES (?)", (cat,))
                    cid = cur.lastrowid
                    cat_ids[cat] = cid
                cur.execute(
                    "INSERT OR IGNORE INTO fdroid_categoryAppMetadataJoin (appMetadataId, categoryId) VALUES (?, ?)",
                    (app_rowid, cid),
                )

            for apk in compat_apks:
                perms = apk.get("uses-permission") or []
                perm_names = []
                for p in perms:
                    if isinstance(p, list) and p:
                        perm_names.append(str(p[0]))
                    elif isinstance(p, str):
                        perm_names.append(p)
                feats = apk.get("features") or []
                abis = apk.get("nativecode") or []
                cur.execute(
                    """INSERT INTO fdroid_apk (
                        appId, version, repo, hash, vercode, apkName, size, sig, srcname,
                        minSdkVersion, targetSdkVersion, maxSdkVersion,
                        obbMainFile, obbMainFileSha256, obbPatchFile, obbPatchFileSha256,
                        permissions, features, nativecode, hashType, added, compatible,
                        incompatibleReasons
                    ) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
                    (
                        app_rowid,
                        apk.get("versionName") or str(apk.get("versionCode") or ""),
                        rspec["id"],
                        apk.get("hash") or "",
                        int(apk.get("versionCode") or 0),
                        apk.get("apkName") or "",
                        int(apk.get("size") or 0),
                        apk.get("sig"),
                        apk.get("srcname"),
                        int(apk.get("minSdkVersion") or 1),
                        int(apk.get("targetSdkVersion") or 0),
                        int(apk["maxSdkVersion"]) if apk.get("maxSdkVersion") is not None else 127,
                        apk.get("obbMainFile"),
                        apk.get("obbMainFileSha256"),
                        apk.get("obbPatchFile"),
                        apk.get("obbPatchFileSha256"),
                        ",".join(perm_names) if perm_names else None,
                        ",".join(str(x) for x in feats) if feats else None,
                        ",".join(str(x) for x in abis) if abis else None,
                        apk.get("hashType") or "sha256",
                        ms_to_ymd(apk.get("added")),
                        1,
                        None,
                    ),
                )
                apk_rowid = cur.lastrowid
                repo_apks += 1
                for af in apk.get("antiFeatures") or []:
                    aid = af_ids.get(af)
                    if aid is None:
                        cur.execute("INSERT INTO fdroid_antiFeature (name) VALUES (?)", (af,))
                        aid = cur.lastrowid
                        af_ids[af] = aid
                    cur.execute(
                        "INSERT OR IGNORE INTO fdroid_apkAntiFeatureJoin (apkId, antiFeatureId) VALUES (?, ?)",
                        (apk_rowid, aid),
                    )

        stats["apps"] += repo_apps
        stats["apks"] += repo_apks
        print(f"  [{rspec['name']}] {repo_apps} apps, {repo_apks} APKs (API <= {target_sdk})")

    # Point every package's preferredMetadata to its highest-priority repo app row
    cur.executemany(
        "UPDATE fdroid_package SET preferredMetadata = ? WHERE rowid = ?",
        [(app_rowid, pkg_ids[pkg]) for pkg, (_, app_rowid) in pkg_best_prio.items()],
    )
    stats["unique_apps"] = len(pkg_ids)

    con.commit()
    con.execute("ANALYZE")
    con.execute("VACUUM")
    con.close()
    os.replace(tmp_path, out_path)
    stats["size_bytes"] = os.path.getsize(out_path)
    return stats


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True, help="Output path for F-Droid SQLite database")
    ap.add_argument("--max-apks", type=int, default=2, help="Max compatible APKs to keep per app per repo (default: 2)")
    ap.add_argument("--target-sdk", type=int, default=TARGET_SDK, help="Target Android API level (default: 18)")
    ap.add_argument("--cache-dir", help="Optional directory to cache downloaded index-v1.jar files")
    ap.add_argument("--refresh", action="store_true", help="Ignore cached index-v1.jar files and fetch fresh copies")
    args = ap.parse_args()

    stats = build_db(args.out, args.max_apks, args.target_sdk, args.cache_dir, refresh=args.refresh)
    mb = stats["size_bytes"] / (1024 * 1024)
    print(
        f"Built static F-Droid DB ({args.out}): {mb:.2f} MB | "
        f"{stats['unique_apps']} unique apps ({stats['apps']} rows), {stats['apks']} APKs | "
        f"discarded {stats['discarded_apps']} incompatible apps, {stats['discarded_apks']} APKs"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
