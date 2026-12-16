# BlackBerry 10 Engineering Notes and Pitfalls (Tested on Leap STR100-2)

This document consolidates the low-level QNX 8.0, AutoRoot v4.5 (and legacy v3), Android 4.3, hardware video, debloat, AL Browser (WPE WebKit 2.36.8), and headless APK install findings uncovered on **BlackBerry Leap STR100-2** (BB10 `10.3.3.3216`, QNX 8.0, Qualcomm MSM8960 dual-core 1.5 GHz Krait, Adreno 225, 2 GB RAM, 720x1280). Most of these findings apply directly to all BB10 10.3.3 phones (Z30, Z10, Q10, Q5, Classic, Passport).

It exists as a permanent reference for developers and AI coding agents so nobody repeats debugging work that has already been solved. For the user-facing revival guide, see [../README.md](../README.md).

---

## 1. Flashing, AutoRoot v3, and Cold-Boot Root Stability

| Area / Pitfall | Root Cause | Verified Fix |
| --- | --- | --- |
| **Linux flashing ("red-blink" myth)** | Earlier research saw `bb10mt` bricks when flashing modified OS images. Signed stock images and user-partition-only AutoRoot images flash cleanly from Linux once the bootloader is caught listener-first (start `bb10mt`, then plug in powered-off phone). | Use upstream `bb10mt` (Leap ID `06002e0a=LDR_29` merged in commit `d45b66b`, OS-to-bootrom reboot in `6d130b9`). Older `v3root.zip` binaries just need `06002e0a=LDR_29` added to `bb10mt.ini`. See [flashing-bb10-from-linux.md](flashing-bb10-from-linux.md). |
| **AutoRoot v3 breaks every Android app** | Stock AutoRoot runs `chmod -R 777 /apps`. Android `init` refuses world-writable `.cfg` files, so `zygote` never starts. | Four `chmod 644` lines on `*.cfg` in [../autoroot-v3-patch.txt.diff](../autoroot-v3-patch.txt.diff). |
| **`btool` killed mid-run at 30 s** | `sud` (`deckard/installer/transaction.pyc`) kills `ota_info_pps.sh` after 30 s (`execcmd` timeout). Synchronous `mod_nvram -b` exceeds 30 s, so dead-daemon cleanup and NVRAM symlink creation never finish. | Self-detach immediately via `on -d /bin/ksh "$BTOOL_SELF" --worker` in [../scripts/btool](../scripts/btool), logging to `/tmp/btool.log` and writing `/tmp/btool.done`. |
| **Runaway `migration_logging.sh` loop** | `action::switchzone` (`os: true`) triggers `migration_logging.sh preboot`, mounting a 48 MB `/var/migration_log.q6fs` loopback image and leaving `slog2info -w` running until the image hits 100%. | `btool` stops `migration_logging` (`devb-loopback`, `sloginfo -w`, `slog2info -w`) and deletes `/var/migration_log.q6fs`. |
| **On-disk edits to `/apps/sys.android/` break cold boot** | At boot, `/base/sbin/launcher` verifies `META-INF/MANIFEST.MF` SHA-512 hashes inside `/apps/sys.android/` **before** `btool` runs `launcher_patcher`. Editing `init.cfg` or stock `cacerts` on disk causes `err::22 Error loading application package: Invalid argument`, preventing `install.sh` from triggering `btool`. | Keep `/apps/sys.android/` 100% stock on disk (0 `MANIFEST.MF` mismatches). Stage modified `init.cfg` and merged `cacerts/` under `/var/rootdata/` and apply them as **RAM-only** pathspace symlinks (`ln -sPf`) inside `btool`, then restart Android once. |
| **`install.sh` restore race** | Restoring `start-android-core.sh` immediately upon seeing `/base/scripts/ota_info_pps.sh` truncated the script while `sh` was still reading it (`status=0x100`). | Wait 3 seconds before restoring in-place (`cat new > file`), using a `trap` in [../scripts/install.sh](../scripts/install.sh). |
| **Next-boot `getroot` mount contract** | BB10 does not auto-mount unsigned `andrB` `sys.data.getroot` packages on normal boots; Runlevel 0 `sud_start` mounts `fs1.rcfs`/`fs2.rcfs` by consuming a staged job in `/var/pps/system@.../upd@.../current@.../getroot.<ts>@88.88.777` and deleting `/var/android/getroot` afterward. Deferring re-staging solely to `btool` (~90-120 s into boot) risks permanently losing root if a boot is interrupted early or races `sud_cleanup_job_queue` at Runlevel `final`. | Both `install.sh` (immediately on startup using fixed `/var/android/getroot` for 0 disk growth) and `btool` (re-verifying after `runlevel == final` + 8 s settle margin) unpack `getroot.bar` and stage the next-boot `getroot.<ts>@88.88.777` job. |
| **PathTrust inode invalidation** | Replacing a binary via `mv` changes its inode, invalidating `/proc/boot/pathtrust`. | Update `btool` and `start-android-core.sh` in-place (`cat new > file`) and register new binaries/libs with `/proc/boot/pathtrust !/path`. `btool` re-trusts `/var/albrowser/` and `al-launcher` on every boot. |
| **Off-by-one NVRAM pruning & Hub spam** | QNX `ksh` arrays are 0-indexed (`set -A`), so stock `btool`'s `i=1` loop never pruned `backups[0]`. Stock `btool` also posted a Hub notification on every reboot. | Fixed 0-indexed loop, run NVRAM backup on first boot or when `/var/rootdata/do.nvram.backup` exists, and alert Hub on first boot only. |
| **Wi-Fi SSH & world-writable root scripts** | Stock AutoRoot binds `sshd` to `*:22` (including Wi-Fi) with `ChallengeResponseAuthentication yes` and `0777` permissions. | Key-only `sshd` bound to `169.254.0.1:22`, managed across USB replugs by `ifwatchd` ([../scripts/sshd-usb.sh](../scripts/sshd-usb.sh)), with tightened permissions. Note: flag file is `use.sshd` (`use.ssh` in older guides is a typo), and QNX OpenSSH 6.2 needs `Ciphers aes128-ctr` and `scp -O`. |

**Cold-boot verification metrics (hands-free, Dev Mode off, AutoRoot v3):**
- `Startup Completed`: `165.2 s -> 137.6 s` (`-27.6 s`)
- Free RAM after boot: `1118 MB -> 1301 MB` (`+183 MB`)
- Dead BlackBerry daemons & migration logging: `7+` -> `0` (`NONE`)

### AutoRoot v4.5 (`autoroot_v4.zip` + `v4.5.zip`, mount-based root)

AutoRoot v4.5 (`bb10.root.sx/blog/autoroot-back-to-the-roots`) replaces v3's fragile Android hijack and shell `btool`:

- **Mechanism:** `sys.appworld/.../native/lib/libslog2.so.1` (loaded via BB10's unlisted `app/native/lib` `LD_LIBRARY_PATH` behavior) stages `/var/android/recovery` (mounting an RCFS overlay over `/base/bin/mount` symlinked to PathTrust-trusted `/apps/sys.smartcard.../public/lib/libscs.so.1`) and triggers `/var/android/rt`. `libscs.so.1` immediately restores `/base/bin/mount -> /proc/boot/mount`, executes C-based root initialization (`/tmp/root.done`, `/tmp/root_install_x.log`), stops services listed in `/var/rootdata/stop.services`, and runs all addons under `/var/addons/*/init/`.
- **Critical constraints:** Never remove `sys.appworld` or `sys.smartcard` (our `debloat-dead-apps.sh` already keeps both). Never run `qcnv -e -i` on Qualcomm modem EFS/NV (erasing `cal_backup` causes an unrecoverable 34% boot-loop).
- **Hardening still required on v4.5:** Stock `v4.5.zip` still ships the same public `authorized_keys2` (`d0fe783c...`) and public `ssh_host_rsa_key` (`17f6efd1...`), binds `sshd` to `*:22`, and sets `777` on `/var/rootdata` and `sud.cfg`. Our `flash-bb10.sh --v4` (via `bb10mt batch`) and `deploy-hardening.sh` replace both keys, switch `use.sshd` -> `use.usb-sshd` (preventing `libscs.so.1` from spawning wildcard `/bin/restart /usr/sbin/sshd`), and install `/var/addons/afterlife/init/{start.sh,trusted}` (`leap/scripts/afterlife-v4-init.sh`) to run `ifwatchd` USB-only SSH, Amazon block, AL Browser `pathtrust`, and RAM-only CA/TLS 1.2 overlays cleanly on every boot.
- **Optional v4+ ecosystem:** Modular addons install via `/var/rootdata/installer <addon.zip>`, including experimental 4G VoLTE ([`bb10root/bb10-volte`](https://github.com/bb10root/bb10-volte)) and modern Go/Ghostty terminal [`term51`](https://github.com/bb10root/term51).

---

## 2. Android 4.3 HTTPS Upgrade (2026 CAs + TLS 1.2 + ECDHE-GCM)

- **CA store:** BB10's patched `TrustedCertificateStore` looks up OpenSSL 1.0+ SHA-1 `-subject_hash` filenames (unlike stock AOSP 4.3's MD5 `-subject_hash_old`). [../../common/scripts/sync_cacerts.py](../../common/scripts/sync_cacerts.py) writes both hashes (`236` Mozilla 2026 `.0` files), deployed persistently to `cacerts-added/`, merged with the 204 stock Android certs into `/var/rootdata/cacerts/` (`428` total, RAM-overlaid on every boot by `afterlife-v4-init.sh` on v4.5 or `btool` on legacy v3), and merged with BB10's stock `/etc/openssl/certs/` into `/var/rootdata/native-cacerts/` (RAM-overlaid onto `/etc/openssl/certs` for native OpenSSL 1.0.2g apps such as Hub IMAP/SMTP/CalDAV and `curl`).
- **TLS 1.2 + ECDHE-AES-GCM shim ([../src/tls12_unlock.c](../src/tls12_unlock.c)):** Stock Android 4.3 disables TLS 1.1/1.2 (`SSL_OP_NO_TLSv1_1 | SSL_OP_NO_TLSv1_2`, `0x18000000`) and omits ECDHE-GCM from its default cipher string. Our clean-room `LD_PRELOAD` shim (`/var/rootdata/libtls12_unlock.so`, loaded into `zygote` via the RAM-only `init.cfg` overlay) clears `0x18000000` in `SSL_ctrl`/`SSL_CTX_ctrl` and prepends `ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384` in `SSL_set_cipher_lists`/`SSL_set_cipher_list`/`SSL_CTX_set_cipher_list`.
- **Verified live (`TlsCheck`):** `HTTP 200` with TLS 1.2 + ECDHE-GCM on `www.howsmyssl.com`, `f-droid.org`, `example.com`, and `en.wikipedia.org/robots.txt`.

---

## 3. Native Libraries, Browser, and MSM8960 Video Decode Audit

- **Android 4.3 PKCS#7 `JarUtils` bug & static F-Droid DB:** OpenJDK 16+ `jarsigner` (`JDK-8242068`) emits PKCS#7 `authenticatedAttributes` (`contentType`, `signingTime`, `messageDigest`, `id-aa-CMSAlgorithmProtection`) with wire tag `0xA0` (`[0] IMPLICIT Attributes`). RFC 2315 s9.3 / RFC 5652 s5.4 require replacing `0xA0` with `0x31` (`EXPLICIT SET OF`) when computing the signature digest, but Android 4.3's `org.apache.harmony.security.pkcs7.AuthenticatedAttributes.getEncoded()` passes the raw `0xA0` bytes verbatim to `Signature.update()`, causing `JarUtils.verifySignature()` to throw `SecurityException: Incorrect signature` on F-Droid's signed index JARs. Because Dalvik's `bootstrap=1` `dexopt` rejects any JAR prepended before `core.jar`, [../src/tls12_unlock.c](../src/tls12_unlock.c) interposes `EVP_DigestUpdate()` and flips byte 0 (`0xA0 -> 0x31`) strictly for complete DER `[0]` blobs containing both PKCS#9 `id-contentType` and `id-messageDigest` OIDs. To avoid slow on-device index parsing and wasted background refreshes for static Android 4.3 apps, [../../common/scripts/build_fdroid_static_db.py](../../common/scripts/build_fdroid_static_db.py) pre-builds a ~7 MB static Android 4.3-only SQLite DB on Linux (`3,087` compatible apps / `6,090` APKs across F-Droid + Archive + Guardian Project, incompatible apps discarded) and [../../common/scripts/seed_fdroid_defaults.py](../../common/scripts/seed_fdroid_defaults.py) sets dark mode (`theme=dark`), `incompatibleVersions=false`, and disables all automatic updates while keeping on-demand downloads active.
- **Native OpenSSL (`/base/usr/lib/libssl.so.2`):** BB10 10.3.3 already ships **OpenSSL 1.0.2g** (TLS 1.2 + ECDHE-GCM) and **libcurl 7.42.0**, unlike PlayBook's OpenSSL 1.0.0. No OpenSSL 1.0.2u rebuild is needed on BB10.
- **Stock BB10 Browser (`libwebkit.so.0.1`):** `AppleWebKit/534.34` (`Chrome/19`, 2012-2013) lacks ES6+ and CSS Grid. Not worth patching; use **AL Browser** (WPE WebKit 2.36.8 + OpenSSL 3.5.0) or **Fennec F-Droid 68.12.0** instead.
- **Hardware video decode (MSM8960):** Unlike PlayBook (which needed a custom Ducati OMX plugin), BB10 on MSM8960 already exposes Qualcomm `videoCore` (`libmmiVdec_asic_8960.so`) to Android 4.3 and VLC 3.7.1 out of the box:

| Codec & Resolution | Stock OMX Decoder | Measured Live on Leap | Notes |
| --- | --- | --- | --- |
| **H.264** 720p30 High L4.1 | `OMX.qcom.video.decoder.avc` | **44.7 fps** (`60/60` in `1.342 s`) | Real-time with headroom |
| **H.264** 1080p30 High L4.1 | `OMX.qcom.video.decoder.avc` | **34.5 fps** (`60/60` in `1.737 s`) | Full 1080p30 hardware decode |
| **MPEG-4 ASP** 720p30 | `OMX.qcom.video.decoder.mpeg4` | **56.4 fps** (`60/60` in `1.065 s`) | Real-time |
| **H.263 / VC-1 / WMV** | `OMX.qcom.video.decoder.{h263,vc1,wmv}` | Confirmed live in `videoCore` | Registered in `media_codecs.xml` |
| **MPEG-2** | `OMX.qcom.video.decoder.mpeg2` | Opens in `videoCore`, blocked in Android `ACodec` (`-1010`) | Works in native BB10 Videos app (`e7_video_decoder.so`) |
| **VP8 / VP9 / HEVC / AV1** | Not in 2012 silicon | CPU software decode in VLC | Dual-core 1.5 GHz Krait + NEON |

---

## 4. Debloating Dead Cloud Apps & Blocking Amazon Reinstall

- **16 dead apps removed** via [../scripts/debloat-dead-apps.sh](../scripts/debloat-dead-apps.sh) using `on -u upd /bin/sh` (`action::update_app_metadata` clearing `permanent` + `action::uninstall`), and the 14 non-Amazon apps are also stripped at image-build time in [../scripts/flash-bb10.sh](../scripts/flash-bb10.sh) (`--v4`): `com.amazon.venezia`, `com.amazon.mShop.android`, `sys.bbm`, `sys.fuse`, `sys.rcse`, `sys.paymentsystem`, `sys.wdmcclient`, `sys.cfs.webdav.todtm`, `sys.deviceswitch`, `sys.places.cards`, `sys.bug_reporter_3`, `sys.pim.provider.traveler`, `sys.weather`, `sys.help`, `sys.howto`, `sys.setupbuffet`. (`sys.appworld` and `sys.smartcard` are never removed under AutoRoot v4.5 because `libslog2.so.1` and `libscs.so.1` live inside them.)
- **Blocking Amazon auto-reinstall:** Runlevel 0 `/base/scripts/barops.sh` checks `sud_is_permanent com.amazon.*.andr`, runs `cp -r /base/usr/apk/com.amazon.* /var/android/`, and feeds `action::install_apk` to `upd`. Planting 0-byte read-only (`0444`) regular files at `/var/android/com.amazon.venezia` and `/var/android/com.amazon.mShop.android` (re-asserted on every boot by `afterlife-v4-init.sh` / legacy `btool`) makes `cp -r` fail cleanly so neither Amazon app ever returns.
- **Keep `sys.zbbiocm`:** Only 0.1 MB, no Home Screen icon, and listed as `nokill=sys.zbbiocm` in `nav.conf`.
- **Keep `sys.search` (Assistant) if you use local search:** Cloud voice/Bing is dead, but offline Universal Device Search (`libUniversalSearch.so`) and offline `vocon3200` commands still work. **BlackBerry Hub** still works for IMAP/POP/SMTP, Exchange, CalDAV/CardDAV, and SMS.

---

## 5. Porting AL Browser (WPE WebKit 2.36.8 + OpenSSL 3.5.0) to BB10

PlayBook's QNX 6.5 WPE WebKit 2.36.8 binary bundle is **100% ABI-compatible** with BB10's QNX 8.0 system libraries (`/proc/boot/{libc.so.3,libm.so.2,libsocket.so.3,libz.so.2}`, `/base/usr/lib/{libscreen.so.1,libEGL.so.1,libGLESv2.so.1,libbps.so.3,libfontconfig.so.1,libfreetype.so.1,libpng16.so.0}`, `/base/lib/libjpeg.so.4`). No WebKit recompile was required. Four BB10-specific bugs were found and solved in [../../common/al-browser/](../../common/al-browser/):

1. **QNX 8.0 `ldqnx.so.2` stripped-ELF bug:** Stripped copies of `libwebp.so.8`, `libgpg-error.so.38`, `libcairo.so.11602`, and `libgcc_s.so.1` from PlayBook's `dist/lib/` produced corrupted `real soname` errors or missing `__aeabi_l2d` on QNX 8.0. **Fix:** [../../common/al-browser/deploy.sh](../../common/al-browser/deploy.sh) stages unstripped libs from `playbook/webkit/sysroot/lib/` + Psyden GCC 9's `libgcc_s.so.1` on BB10 while keeping PlayBook's rebuilt ICU-71 `libsqlite3.so.1` (avoiding BB10's `libcpp-ne.so.4` C++ ABI clash) and GCC 9 `libstdc++.so.6`.
2. **`LD_PRELOAD=libEGL.so.1` segfault (`_egl_tls`, `ref=0x0c`):** On PlayBook, preloading `libEGL.so.1:libGLESv2.so.1` exposed `_egl_tls`/`_gles2_fntbl` to `libepoxy`. On BB10 QNX 8.0, preloading `libEGL.so.1` crashed `WPEWebProcess` inside `libEGL.so.1` offset `0x453c` (`str r5, [r3, r4]` with `_egl_tls.array == NULL`). **Fix:** Removed `libEGL.so.1` from `LD_PRELOAD` and called `dlopen("libEGL.so.1", RTLD_NOW | RTLD_GLOBAL)` + `dlopen("libGLESv2.so.1", RTLD_NOW | RTLD_GLOBAL)` inside `egl_create()` in [../../common/al-browser/wpe_backend_qnx.c](../../common/al-browser/wpe_backend_qnx.c). Works on both QNX 6.5 and QNX 8.0.
3. **BB10 `launcher` `LANG=C` GLib abort:** BB10's `launcher` exports `LANG=C`, causing GLib to attempt `iconv("UTF-8" -> "C")`, fail (`NULL` error message), and abort inside `g_dbus_address_get_stream_sync`. **Fix:** `unsetenv("LANG")`, `unsetenv("LC_ALL")`, `unsetenv("LC_CTYPE")`, plus `G_FILENAME_ENCODING=UTF-8`, `NO_AT_BRIDGE=1`, `GSETTINGS_BACKEND=memory` in [../../common/al-browser/al_launcher.c](../../common/al-browser/al_launcher.c).
4. **Cross-device display, GPU, and RAM scaling:** `al_launcher.c` preserves `GRAPHICS_ROOT`/`ADRENO`/`ASIC_PATH` from BB10 `launcher` (so one binary works across Adreno 225/320/330 and SGX544 devices), and `al_browser.c` queries `SCREEN_PROPERTY_SIZE` and `PHY_RAM_SIZE_KB` dynamically.

---

## 6. Headless APK Installation on BB10 (Dead Ends + Working Method)

- **Dead ends:**
  - Running Android `pm install` as `root` or `uid 800` fails with `SecurityException` (lacks `INSTALL_PACKAGES`).
  - Passing a raw `.apk` path directly to `upd` `action::install_apk` fails because `upd` expects an extracted `Embedded Apk2Bar` directory.
  - Submitting a hand-built `Embedded Apk2Bar` wrapper directory to `upd` `action::install_apk` stops at `progress::50` (`apk::go`), takes 60+ seconds per APK, and leaves a ghost Home Screen wrapper with **no `/data/data/<pkg>`** registered in Android `PackageManager` (breaking `pm list packages -3`, `pm disable`, and F-Droid DB seeding).
- **Working method ([../scripts/install-apk.sh](../scripts/install-apk.sh)):** Stage the `.apk` at `/var/tmp/install_<pkg>.apk` (`0644`, readable by `uid 810` on the 10 GB `/var/tmp` flash partition), clean any stale orphan `/apps/<pkg>.*` wrapper if present, and run `/system/bin/app_process /system/bin com.android.commands.pm.Pm install -r /var/tmp/install_<pkg>.apk` as **`on -u 810:10011`** (`android_system`). This invokes BB10's official **`QNXInstallerService` (`Embedded Apk2Bar version 1.0`) collaborative install**: Android `PackageManager` atomically installs the APK, creates `/data/data/<pkg>`, runs `dexopt`, and registers the package for `pm disable`, while `QNXInstallerService` asynchronously (~1-2 s after `Success`) generates the official `/apps/<pkg>.andrB*` Home Screen BAR wrapper and registers it in `/pps/system/navigator/applications/applications`. Wait up to 20 s for `/apps/<pkg>.*` to appear.
- **QNX 8.0 shell quirks hit during scripting:**
  - `cmp` is not installed on BB10 QNX 8.0; use `cksum` to compare binaries before restarting Android.
  - `date +%s` fails with `unexpected '%'`; avoid `%s` in on-device shell scripts.
  - `/pps/system/navigator/applications/applications` exceeds 16 KB; reading it directly with `sed`/`awk` fails (`Message too long`), so always pipe through `cat` first.
  - `/apps/<pkg>.*/android` is `0750 apps:<gid>` (unreadable by `uid upd`).

---

## 7. Clock, Timezone, and Home Screen Layout

- **Clock/TZ ([../../common/scripts/sync-time.sh](../../common/scripts/sync-time.sh)):** Unlike PlayBook (which wants a raw POSIX TZ string like `EST5EDT,...`), BB10 10.3.3 requires canonical IANA zone IDs backed by `/base/usr/share/zoneinfo` (e.g., `America/New_York`) written to `_CS_TIMEZONE`, `tzDatabaseId`, `/pps/services/clock/status`, and Android `persist.sys.timezone`, followed by `cat /pps/.flush`.
- **Home Screen layout ([../scripts/apply-layout.sh](../scripts/apply-layout.sh)):** Never leave `sys.navigator` killed after editing `core.personal` without rebooting (its `screen` session stays blank until reboot). `apply-layout.sh` resolves each entry by exact ID first and then by `/apps/<pkg>.{andrB,gYABg,testE}*` prefix (so File Manager vs `install-apk.sh` `andrB` hash differences never drop apps from the grid), writes `core.personal` cleanly, and triggers a normal reboot (`shutdown -S reboot`).
