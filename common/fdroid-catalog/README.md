# F-Droid Android 4.3 Local Catalog

A zero-dependency local web app for browsing, filtering, and downloading Android 4.3-compatible (`API <= 18`, `armeabi-v7a` / pure Java) apps from F-Droid, F-Droid Archive, and Guardian Project directly into your local `apks/` folders (`common/apks/`, `leap/apks/`, or `playbook/apks/`).

This keeps your chosen APKs saved on your computer so reflashing or setting up a BlackBerry 10 phone or PlayBook installs them automatically without relying on on-device downloads. No third-party catalog data or APK links are committed to git; everything is generated locally from official F-Droid index files.

## Quick start

```bash
python3 common/fdroid-catalog/serve.py --open
```

On first run, `serve.py` calls [../scripts/build_fdroid_static_db.py](../scripts/build_fdroid_static_db.py) (`--max-apks 0`) to build a local SQLite database inside git-ignored `common/fdroid-catalog/data/fdroid.sqlite`, then opens `http://127.0.0.1:8765`.

### CLI options

- `--port <port>` : port to listen on (default: `8765`, use `0` for any free port)
- `--host <addr>` : bind address (default: `127.0.0.1`)
- `--open` : automatically open the web app in your default browser
- `--rebuild` : rebuild the local SQLite database from cached `index-v1.jar` files before serving
- `--fresh` : re-download fresh `index-v1.jar` files from F-Droid and Guardian Project before rebuilding
- `--build-only` : build the local SQLite database and exit without starting the web server

### Popularity signals (stars, F-Droid downloads, and source status)

- **Turnkey repository stars & source-host status ([stars.csv](stars.csv)):** A compact, sorted CSV (`package,forge,repo,stars,forks,status`, ~195 KB) is committed in the repo so users get GitHub/GitLab/Codeberg star counts plus `ok` / `archived` / `missing` (404) / `legacy_host` status immediately with zero API calls or tokens.
  - Refresh locally (writes git-ignored `data/stars.csv` override): `python3 common/fdroid-catalog/fetch_stars.py`
  - Refresh the committed seed: `python3 common/fdroid-catalog/fetch_stars.py --update-seed`
  - GitHub GraphQL (~46 batched requests) uses `gh auth token`, `$GITHUB_TOKEN`, or `--token` (zero special scopes); GitLab GraphQL (~9 batched requests) and Codeberg need no token (`--skip-github` runs those only).
- **Live F-Droid server download hits ([fetch_fdroid_metrics.py](fetch_fdroid_metrics.py)):** Fetches the last 4 completed weeks of anonymized `originserver.f-droid.org` logs from `gitlab.com/fdroid/metrics-data` (~4 seconds, zero auth, saved to git-ignored `data/fdroid_metrics.json`). Run from the sidebar's **Fetch F-Droid server hits** button or via:
  ```bash
  python3 common/fdroid-catalog/fetch_fdroid_metrics.py --weeks 4
  ```
- **Built-in maturity signals:** Release depth (`10+` / `25+` compatible APKs), screenshots, community translations, and donation links come straight from the local F-Droid database and work even for apps on retired hosts.

## What it supports

- **Search & Sort:** Instant search across app name, package ID, summary, author, license, and categories (`/` focuses search). Sort by newest/oldest updated, newest/oldest added, name, APK size, fewest permissions, or version count.
- **Granular Filtering:** Filter by local folder status (`common/apks`, `leap/apks`, `playbook/apks`, saved vs not saved), repository (active F-Droid vs archive), 118 categories, last-updated and first-added year ranges, APK size buckets, excluded permission groups (offline-only / no location / no camera / no SMS, etc.), anti-features (clean-only or exclude/include specific flags), code runtime (pure Java vs native ARM), `minSdk` / `targetSdk`, excluded hardware features, and license family.
- **Quick Presets:** One-click toggles for `Saved Locally`, `Active Repo`, `Updated 2024+`, `Offline Only`, `Zero Perms`, `No Anti-Features`, `Pure Java`, `PlayBook-Friendly`, and `Has Screenshots`.
- **SHA-256 Verified Direct Saves:** Pick `common/apks`, `leap/apks`, or `playbook/apks` in the top bar and save any compatible version with live progress and automatic SHA-256 verification against the F-Droid index before moving the file into place.
- **Local Inventory & Automatic Binary Compatibility Check ([apk_check.py](apk_check.py)):** Automatically scans `common/apks/`, `leap/apks/`, and `playbook/apks/` (matching by SHA-256, filename, or package name) and inspects every APK's DEX/manifest MultiDex setup and ARMv7 ELF libraries before you move them to a device. Catches uninitialized MultiDex APKs (`classes2.dex`+ without `MultiDexApplication` or `MultiDex.install()`, which crash Android 4.3 Dalvik on launch), missing `armeabi-v7a` binaries, `DT_GNU_HASH`-only ELFs (which crash Android 4.3's linker), Android 7.0+ (`LIBC_N`+) versioned Bionic imports, unshimmed Android 5.0+ missing symbols, unpatched raw `svc #0` cacheflush calls on PlayBook, and large (`>= 45 MB`) native libraries for PlayBook's 1 GB RAM. Cards also flag high `targetSdk >= 31` apps ahead of download. You can also run the inspector directly from the CLI:
  ```bash
  python3 common/fdroid-catalog/apk_check.py common/apks/*.apk
  ```

## Syncing updates to a device

To refresh the on-device F-Droid catalog later without enabling heavy on-device repo sync, plug in your BlackBerry 10 phone or PlayBook over USB and run:

```bash
common/scripts/sync-fdroid-db.sh bb10      # BlackBerry 10 phone
common/scripts/sync-fdroid-db.sh playbook  # BlackBerry PlayBook
```
