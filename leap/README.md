# BlackBerry Leap (STR100-2) from Linux

**Result:** stock BB10 10.3.3.3216 flashed from Linux, rooted with a debloated, setup-skipping AutoRoot v3 image, hardened for reliable boots and USB-only SSH, and upgraded Android 4.3 with 2026 Mozilla CAs plus a clean-room TLS 1.2 + ECDHE-GCM unlock shim.

The original flashing write-up is [notes/flashing-bb10-from-linux.md](notes/flashing-bb10-from-linux.md). This page covers both flashing and our post-root stability/hardening fixes.

## Key findings

- **bb10mt can flash a Leap from Linux.** It needed one config line for the Leap's hardware ID (`06002e0a=LDR_29`). Upstream `bb10mt` merged that mapping in commit `d45b66b` (Oct 2026; commit `6d130b9` also added OS-to-bootrom reboot). Older prebuilt binaries (including `v3root.zip`) still need that line added; our original patch and PR write-up are in [../common/bb10mt-leap-support.patch](../common/bb10mt-leap-support.patch) and [../common/bb10mt-PR_BODY.md](../common/bb10mt-PR_BODY.md).
- **Signed stock firmware flashes fine.** Earlier public reports of "red-blink" bricks involved modified OS images, not stock.
- **Catch the bootloader listener-first.** Start `bb10mt`, unplug the phone, power it off fully, then plug it back in. In OS mode (USB `0fca:8014`) bb10mt can't reboot the phone itself.
- **AutoRoot v3 breaks every Android app.** Its `chmod -R 777 /apps` makes Android `init` skip its config files, so zygote never starts. Our fix adds four `chmod 644` lines: [autoroot-v3-patch.txt.diff](autoroot-v3-patch.txt.diff). The diff also turns on SSH with your own key.
- **SSH quirks:** the flag file is `use.sshd` (the guide's `use.ssh` is a typo). QNX's OpenSSH 6.2 needs `Ciphers aes128-ctr`, and `scp` needs `-O`.

## Root stability & hardening (`scripts/`)

Auditing a live AutoRoot v3 Leap turned up several stability and security bugs in the stock `install.sh`, `btool`, and `sshd_config`:

1. **`btool` gets killed mid-run by `sud`'s 30 s `execcmd` timeout.** Stock `btool` runs `mod_nvram -b` synchronously (>30 s), so `deckard/installer/transaction.pyc` kills `ota_info_pps.sh` before `btool` finishes. Everything after `mod_nvram` never runs: the NVRAM directory stays `root:nto 0700` without a `latest` symlink, and all 9 dead BlackBerry cloud daemons (`sanitymonitor`, `bbidd`, `racd`, `analyticd`, `bbauthengine`, `ebm`, `ema`, `quip`, `mplog`) stay running.
2. **Runaway migration logging on every boot.** Triggering `action::switchzone` (`os: true`) starts `/base/scripts/migration_logging.sh preboot`, mounting a 48 MB loopback image (`/var/migration_log.q6fs`) and leaving `devb-loopback` and `slog2info -w` running indefinitely until the 48 MB image fills to 100%.
3. **Fragile `install.sh` boot script.** Stock `install.sh` has unbounded loops in `wait_android_start`/`wait_android_terminate`, uses a blind `sleep 10` instead of polling for `/base/scripts/ota_info_pps.sh`, starts Android only to kill it when already stopped, and creates a new 2.35 MB `/var/android/getroot.<timestamp>` folder every reboot.
4. **Off-by-one NVRAM pruning & Hub spam.** QNX `ksh` arrays are 0-indexed (`set -A backups`), but stock `btool`'s pruning loop starts at `i=1`, never pruning `backups[0]`. Stock `btool` also posts a fresh "successfully rooted" Hub notification and wakes the screen on every reboot.
5. **World-writable root files & Wi-Fi SSH.** Stock `install.sh`, `btool`, `r`, `launcher_patcher`, `autostart.conf`, and `sud.cfg` are `777`/`666`, and `sshd` binds to `* : 22` (including Wi-Fi) with `ChallengeResponseAuthentication yes`.
6. **Next-boot `getroot` mount contract, `MANIFEST.MF` checks, & PathTrust inodes.** BB10 does not auto-mount unsigned `andrB` `sys.data.getroot` packages on normal boots; Runlevel 0 `sud_start` mounts `fs1.rcfs`/`fs2.rcfs` by processing a staged `/var/pps/.../upd/current/getroot.<ts>@88.88.777` job (and deletes `package_location` afterward). Also, `/base/sbin/launcher` verifies `META-INF/MANIFEST.MF` SHA-512 hashes inside `/apps/sys.android/` at boot before `launcher_patcher` runs, so editing `init.cfg` or stock `cacerts` on disk breaks Android startup on cold boot. Keeping `/apps/sys.android/` 100% stock on disk and applying `init.cfg` and merged `cacerts/` as RAM-only pathspace overlays (`ln -sPf`) inside `btool` avoids cold-boot verification failures. Updating `start-android-core.sh` and `btool` in-place (`cat new > file`) and registering them via `/proc/boot/pathtrust` keeps both trusted live.

### Measured before vs. after on Leap (reboot-verified)

| Metric | Stock AutoRoot v3 | Hardened (`leap/scripts/`) |
| --- | --- | --- |
| `ota_info_pps.sh` (`btool`) return time | Killed at 30 s timeout | **0 s** (self-detaches via `on -d`, logged to `/tmp/btool.log`) |
| Dead BlackBerry cloud daemons after boot | 7+ still running | **0 running** (after `debloat-dead-apps.sh` removes `sys.bbm`) |
| Runaway `migration_logging` (`slog2info -w` / 48 MB loopback) | Running continuously (8m+ CPU, 100% full) | **Stopped and deleted** |
| Boot completion time (`Startup Completed`) | 165.2 s | **137.6 s** (-27.6 s) |
| Free RAM after boot (`pidin info`) | 1118 MB | **1301 MB** (+183 MB) |
| `sshd` bind address | `0.0.0.0:22` + `[::]:22` (Wi-Fi + USB) | **`169.254.0.1:22` only** (event-driven via `ifwatchd`) |
| Android 4.3 CA store | 204 certs from Feb 2018 (missing ISRG Root X1) | **236 Mozilla 2026 CAs** in `cacerts-added/` + 428 in system `cacerts/` |
| Android 4.3 Java/WebView HTTPS (`TlsCheck`) | `TLS 1.0` (`f-droid.org`, `en.wikipedia.org` fail handshake) | **`TLS 1.2` + ECDHE-GCM** (`howsmyssl`, `f-droid.org`, `example.com`, `en.wikipedia.org` all HTTP 200) |

### Apply to an already-rooted Leap (no reflash needed)

```sh
# 1. Deploy hardened install.sh, btool, USB-only sshd (ifwatchd), and tighter permissions
#    (backs up originals to /var/rootdata/orig-backup/ first)
leap/scripts/deploy-hardening.sh bb10

# 2. Sync modern Mozilla CA certs to Android 4.3 (reuses playbook/android-runtime/sync_cacerts.py)
leap/scripts/sync-cacerts.sh bb10

# 3. Build and deploy the clean-room Android 4.3 TLS 1.2 + ECDHE-GCM shim (requires Psyden GCC 9.3)
leap/scripts/deploy-tls12.sh bb10

# 4. (Optional) Remove the 12 officially dead cloud apps and permanently block Amazon /base/usr/apk reinstall
leap/scripts/debloat-dead-apps.sh bb10

# 5. (Optional) Deploy AL Browser (shared WPE WebKit 2.36.8 + OpenSSL 3.5.0 browser for BB10 & PlayBook)
common/al-browser/build.sh
common/al-browser/deploy.sh bb10

# 6. (Optional) Sync clock and timezone from your Linux laptop and apply saved Home Screen layout
leap/scripts/sync-time.sh bb10
leap/scripts/apply-layout.sh bb10

# 7. Verify live state (also useful after any reboot)
leap/scripts/check-health.sh bb10
```

| Script | Purpose |
| --- | --- |
| [scripts/deploy-hardening.sh](scripts/deploy-hardening.sh) | Backs up originals, syntax-checks on device, updates `install.sh` and `btool` in-place (PathTrust-safe), deploys USB-only `sshd`, and runs `check-health.sh` |
| [scripts/install.sh](scripts/install.sh) | Bounded, race-free `/var/rootdata/install.sh` (polls for `/base/scripts/ota_info_pps.sh`, restores `start-android-core.sh` via `trap`, skips redundant preinstall/kill) |
| [scripts/btool](scripts/btool) | Self-detaching `/apps/.../xbin/btool` with `/tmp/btool.log`, launcher wait loop, `ifwatchd` USB-only SSH, daemon cleanup, migration-log cleanup, first-boot-only Hub alert, fixed 0-indexed NVRAM rotation, and next-boot `getroot` staging |
| [scripts/sshd-usb.sh](scripts/sshd-usb.sh), [scripts/sshd-usb-down.sh](scripts/sshd-usb-down.sh), [scripts/sshd_config](scripts/sshd_config) | Event-driven USB-only `sshd` (`ListenAddress 169.254.0.1`, key-only auth) managed by `ifwatchd` across unplugged boots and USB replugs |
| [scripts/sync-cacerts.sh](scripts/sync-cacerts.sh) | Generates SHA-1 + MD5 Android 4.3 `.0` CA files via [../playbook/android-runtime/sync_cacerts.py](../playbook/android-runtime/sync_cacerts.py), installs them to `cacerts-added/`, and stages a merged `/var/rootdata/cacerts/` RAM overlay (leaving signed `/apps/sys.android/` untouched on disk) |
| [src/tls12_unlock.c](src/tls12_unlock.c), [scripts/build-tls12.py](scripts/build-tls12.py), [scripts/deploy-tls12.sh](scripts/deploy-tls12.sh) | Clean-room `LD_PRELOAD` shim (`/var/rootdata/libtls12_unlock.so`) loaded into `zygote` via a RAM-only `init.cfg` overlay (`ln -sPf`, reapplied by `btool` on boot); clears `SSL_OP_NO_TLSv1_1 \| SSL_OP_NO_TLSv1_2` in `SSL_ctrl`/`SSL_CTX_ctrl` and prepends TLS 1.2 ECDHE-AES-GCM ciphers in `SSL_set_cipher_lists` |
| [scripts/debloat-dead-apps.sh](scripts/debloat-dead-apps.sh) | Cleanly uninstalls 12 officially dead cloud apps via BB10 `upd` (clearing `permanent` flag first; supports `--dry-run`; keeps Assistant, Story Maker, Hub, and local apps) and plants 0-byte read-only blocker files at `/var/android/com.amazon.*` so Runlevel 0 `barops.sh` cannot reinstall Amazon Appstore or Shopping |
| [scripts/sync-time.sh](scripts/sync-time.sh) | Syncs Leap UTC clock and IANA timezone (`_CS_TIMEZONE`, `tzDatabaseId`, `/pps/services/clock/status`, Android `persist.sys.timezone`) from the host laptop |
| [../common/al-browser/](../common/al-browser/) | Shared **AL Browser** (WPE WebKit 2.36.8 + OpenSSL 3.5.0 TLS 1.3) for all BB10 phones and PlayBook: dynamic screen sizing, Mobile/Desktop UA+zoom toggle, instant halt/jettison on navigation, one `build.sh` + `deploy.sh` |
| [scripts/install-apk.sh](scripts/install-apk.sh) | Headlessly installs any Android `.apk` over SSH via BB10's native `upd` `action::install_apk` wrapper (the same mechanism `/base/scripts/barops.sh` uses) |
| [scripts/apply-layout.sh](scripts/apply-layout.sh), [layout/core.personal](layout/core.personal) | Applies the saved 20+8 Home Screen icon layout (`core.personal`, backing up original first) and triggers a clean reboot so `launcher` and `sys.navigator` reload it cleanly |
| [scripts/check-health.sh](scripts/check-health.sh) | Read-only health check: mounts, next-boot `getroot` staging, `sshd` listeners, dead daemons, migration logging, CA count, RAM-only `init.cfg` overlay + TLS 1.2 shim status in `zygote`, and recent boot logs |
| [notes/leap-audit-2026-12-12.md](notes/leap-audit-2026-12-12.md) | Hardware audit of native OpenSSL/Browser/libraries, MSM8960 hardware video decode benchmarks (H.264 720p/1080p, MPEG-4, MPEG-2), and read-only dead-app debloat inventory |

## Apps

The Android runtime is 4.3 (API 18, `armeabi-v7a`). Install APKs headlessly over SSH with [scripts/install-apk.sh](scripts/install-apk.sh) (or tap them in File Manager).

| App | Version | Download |
| --- | --- | --- |
| AL Browser (native QNX) | WPE WebKit 2.36.8 + OpenSSL 3.5.0 (TLS 1.3) | Built from [../common/al-browser/](../common/al-browser/) |
| Firefox (Fennec F-Droid) | 68.12.0, the last for Android 4.x | [F-Droid archive](https://f-droid.org/archive/org.mozilla.fennec_fdroid_689400.apk) |
| VLC | 3.7.1 | [F-Droid](https://f-droid.org/en/packages/org.videolan.vlc/) |
| Open Camera | 1.53.1 | [F-Droid archive](https://f-droid.org/archive/net.sourceforge.opencamera_90.apk) |
| Chroma Doze (white noise) | 4.4 | [F-Droid](https://f-droid.org/en/packages/net.pmarks.chromadoze/) |
| KOReader | v2026.07.1 (`minSdk = 18`, ARMv7) | [GitHub Releases](https://github.com/koreader/koreader/releases/tag/v2026.07.1) |

Signal can't work: it needs Android 6+.

## Reproduce it from scratch

Download these into this folder (they are git-ignored):

| What | Put it in | From | Check |
| --- | --- | --- | --- |
| Stock autoloader `Z30_10.3.3.3216_STA100.exe` (3.07 GB, shared by Z30, Classic and Leap) | `firmware/` | [Internet Archive](https://archive.org/details/z30-10333216-sta100) | MD5 `497e5a918a214c09f944fb921d3c8c19` |
| `v3root.zip` (bb10mt binary, loaders, AutoRoot v3 scripts) | unzip to `v3root/` | [bb10.root.sx](https://bb10.root.sx/blog/pre-rooted-autoloaders-v3) | see the write-up |

Then:

1. **Host setup:** `sudo pacman -S fuse2 libusb` (Debian/Ubuntu: `libfuse2`), and copy [../common/51-blackberry.rules](../common/51-blackberry.rules) to `/etc/udev/rules.d/`.
2. **Add the Leap** to `v3root/bb10mt.ini`: `06002e0a=LDR_29` (not needed if building `bb10mt` from upstream `main` after commit `d45b66b`).
3. **Split the autoloader:** `python3 common/al_inspect.py leap/firmware/Z30_10.3.3.3216_STA100.exe leap/firmware/stock`.
4. **Stock flash:** from `leap/v3root`, run `./bb10mt flash -i ../firmware/stock/Z30_10.3.3.3216_STA100.0.signed,../firmware/stock/Z30_10.3.3.3216_STA100.1.signed`, catching the phone listener-first.
5. **Rooted image:** in `leap/v3root`, apply our fix with `patch patch.txt < ../autoroot-v3-patch.txt.diff`. To use SSH, put your own keys in `patchdata/var/etc/ssh/`; otherwise drop the SSH lines. Then build with `./root_v3.sh ../firmware/Z30_10.3.3.3216_STA100.exe work` and flash `work/*.0.unsigned` together with the stock radio `.1.signed`.
6. **Harden & update CAs:** once booted with SSH, run `leap/scripts/deploy-hardening.sh bb10` and `leap/scripts/sync-cacerts.sh bb10`.

**Already built:** `firmware/rooted-ssh/Z30_10.3.3.3216_STA100.0.unsigned` is the rooted image with SSH that's on our phone. Flash it with the stock radio to restore that state without rebuilding.

Step-by-step details, expected hashes and troubleshooting are in the [full write-up](notes/flashing-bb10-from-linux.md). `notes/work2-build.log` is a log of a successful image build, for comparison.
