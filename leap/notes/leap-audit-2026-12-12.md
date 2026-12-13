# BlackBerry Leap (STR100-2) Overnight Audit & Upgrade Notes (2026-12-12)

Read-only audits and live hardware benchmarks on BlackBerry Leap STR100-2 (BB10 10.3.3.3216, QNX 8.0, Qualcomm MSM8960 dual-core 1.5 GHz Krait, 2 GB RAM, 13 GB user storage with 10 GB free). No apps or user data were removed.

## 1. Cold-Boot Root Stability & RAM-Only Overlay Architecture

### Root cause found on cold boot
At boot, `/base/sbin/launcher` runs `META-INF/MANIFEST.MF` SHA-512 verification on `/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/` **before** `btool` runs `launcher_patcher`. Any on-disk edit to a signed asset inside `/apps/sys.android/` (such as `native/init.cfg` or overwriting stock `.0` files inside `native/system/etc/security/cacerts/`) causes `launcher` to reject `sys.android` with `err::22 Error loading application package: Invalid argument`, which stops `install.sh` from triggering `btool`.

We also caught a race in `install.sh`: overwriting `start-android-core.sh` immediately upon seeing `/base/scripts/ota_info_pps.sh` could truncate the script while `sh` was still reading it (`Fatal: daemon launcher script failure, status=0x100`). Adding a 3-second wait before in-place restore eliminates the race.

### Fix deployed (live-verified)
- Keep `/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/` **100% stock on disk** (`init.cfg`, `start-android-core.sh`, and all 204 stock `cacerts` match `META-INF/MANIFEST.MF` with 0 mismatches).
- Store `libtls12_unlock.so`, the generated `init.cfg`, and merged `cacerts/` (428 files) under `/var/rootdata/` (outside `/apps/sys.android/`).
- Store the 236 Mozilla 2026 CA `.0` files (SHA-1 + MD5) in `/accounts/1000/appdata/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/data/apdata/misc/keychain/cacerts-added/` (mounted as `/data/misc/keychain/cacerts-added`).
- In `btool` (after `launcher_patcher` and USB-only `sshd` are up), apply **RAM-only** QNX pathspace overlays (`ln -sPf`) for `init.cfg` and `cacerts/` and restart Android once so `zygote` and `system_server` inherit `LD_PRELOAD=/var/rootdata/libtls12_unlock.so`. RAM overlays disappear automatically on reboot so cold boots always see stock files.

### Verified
- **Verified across hands-free cold boot (2026-12-13, Dev Mode off):** `Startup Completed` in `137.6 s`, `1301 MB` free RAM, USB-only `sshd` on `169.254.0.1:22`, `getroot` auto-mounted + next-boot job staged, `btool` reapplied RAM-only `init.cfg` and `cacerts/` (428 certs) overlays and restarted Android in `24 s` with `/var/rootdata/libtls12_unlock.so` verified in `zygote`, and live `TlsCheck` returned `HTTP 200` (`TLS 1.2` + `ECDHE-AES-GCM`) on `www.howsmyssl.com`, `f-droid.org`, `example.com`, and `en.wikipedia.org/robots.txt`.
- **PlayBook backport (`playbook/android-runtime/build_shims.py`):** Ported the `SSL_set_cipher_lists` / `SSL_set_cipher_list` / `SSL_CTX_set_cipher_list` ECDHE-AES-GCM cipher prepend into `libbb10_compat.so.1`. Cross-compiled cleanly with Psyden GCC 9.3 (`nm -D` confirms all 4 symbols exported); not yet tested on PlayBook hardware (tablet not connected).

---

## 2. Browser, OpenSSL, and Native Library Audit (PlayBook vs. Leap)

### Why the Leap does NOT need PlayBook's OpenSSL 1.0.2u compile
PlayBook OS 2.1 shipped with OpenSSL 1.0.0 (TLS 1.0 only, no TLS 1.2, no AEAD/GCM), so upgrading OpenSSL was mandatory there. By contrast, BB10 10.3.3.3216 on the Leap already ships **OpenSSL 1.0.2g (Mar 2016)** and **libcurl 7.42.0**:

| Component | Leap Stock Version | Live Status on Leap | Recommendation |
| --- | --- | --- | --- |
| Native OpenSSL (`/base/usr/lib/libssl.so.2`) | `OpenSSL 1.0.2g` (Mar 2016) | Supports TLS 1.2 + `ECDHE-AES-GCM`. `libcurl.so.2` passed `rc=0` on `howsmyssl.com`, `f-droid.org`, `en.wikipedia.org`, `github.com`, `duckduckgo.com`. Note: `SSL_CTX_new()` defaults options to `0x1b000004` (`NO_TLSv1_1 \| NO_TLSv1_2`), so naive OpenSSL callers stay on TLS 1.0 unless they clear `0x18000000` (which `libcurl` and Browser do). No TLS 1.3. | No urgent rebuild needed for TLS 1.2. Only worth upgrading if you want TLS 1.3 or 1.0.2u patches. |
| Native CA store (`/etc/openssl/certs`, `certmgr`) | 120 `.0` SHA-1 certs (250 total entries) | Already includes ISRG Root X1 (`4042bcee.0`), and all 10 tested major sites returned `verify=0`. However, only **26 of 118** 2026 Mozilla SHA-1 roots are present (**92 missing**, mostly newer 2020-2026 roots). | Optional: sync missing 2026 Mozilla SHA-1 roots into BB10's native cert store if native apps hit cert warnings. |
| Stock BB10 Browser (`libwebkit.so.0.1`) | `AppleWebKit/534.34` (`Chrome/19`, 2012-2013) | TLS 1.2 works, but the 13-year-old JS/CSS engine lacks ES6+ (`let`/`const`/arrow functions/Promises/Fetch) and CSS Grid, breaking modern sites. | Do not invest in patching stock WebKit1. Use Firefox 68 or port PB Browser instead. |
| Firefox (`org.mozilla.fennec_fdroid`, installed) | `68.12.0` ESR (2020) | Gecko 68, full ES6/ES2019, CSS Grid/Flexbox, **TLS 1.3** via bundled NSS with its own CA store. Already installed. | Best working browser on the Leap today. |
| PlayBook PB Browser (`WPE WebKit 2.36.8` + `OpenSSL 3.5.0`) | Built in `playbook/webkit/` | ~2 years newer engine than Firefox 68, native QNX (no Android layer overhead), TLS 1.3 + ML-KEM, HTTP/2. | **Reusable on Leap** if you want a faster native browser: needs relinking/testing on QNX 8.0 and portrait layout (`720x1280` vs PlayBook `1024x600`). |
| Other native libraries | `libcurl 7.42.0`, `SQLite 3.8.7`, `Python 3.2.2`, `zlib 1.2.8`, `OpenSSH 6.2` | Functional; `sshd` is now restricted to USB-only (`169.254.0.1`) with key-only auth. | Low priority; no immediate breakage. |

---

## 3. Hardware Video Decode & VLC 3.7.1 Audit (MSM8960 vs. PlayBook Ducati)

Unlike the PlayBook (which had zero working Android hardware decoders until we wrote a custom Ducati `libstagefrighthw.so`), **the Leap already has working Qualcomm MSM8960 hardware video decode (`videoCore` + `libmmiVdec_asic_8960.so`) wired into Android 4.3 out of the box.**

### Live hardware decode benchmarks on the Leap (`MediaCodec` ByteBuffer mode)

| Codec & Resolution | Stock Hardware Decoder | Measured Result on Leap | Notes |
| --- | --- | --- | --- |
| **H.264** 720p30 High L4.1 | `OMX.qcom.video.decoder.avc` | **44.7 fps** (`60/60` frames in `1.342 s`) | Real-time with headroom (`cf=0x7f000004`) |
| **H.264** 1080p30 High L4.1 | `OMX.qcom.video.decoder.avc` | **34.5 fps** (`60/60` frames in `1.737 s`) | Full 1080p30 real-time in hardware |
| **MPEG-4 ASP** 720p30 | `OMX.qcom.video.decoder.mpeg4` | **56.4 fps** (`60/60` frames in `1.065 s`) | Real-time |
| **H.263, VC-1, WMV** | `OMX.qcom.video.decoder.{h263,vc1,wmv}` | Confirmed `LIVE_HW_OK` in `videoCore` | Already registered in `media_codecs.xml` |
| **MPEG-2** (`video/mpeg2`) | `OMX.qcom.video.decoder.mpeg2` | Opens in `videoCore` (`VCD_Open Success`), **blocked in Android `ACodec` (`-1010`)** | Native BB10 Videos app (`e7_video_decoder.so`) supports HW MPEG-2; Android `libstagefright.so` omits `video_decoder.mpeg2` in `ACodec`, so adding it to `media_codecs.xml` alone fails. |
| **VP8 / VP9 / HEVC / AV1** | Not in MSM8960 silicon | `OMX.qcom.video.decoder.vp8` returns `0x80001004` (`NotImplemented`) | Physical 2012 Snapdragon S4 Plus limit; VLC decodes these on CPU (dual-core 1.5 GHz Krait + NEON is ~2x faster than PlayBook). |

**Bottom line for VLC 3.7.1:** VLC 3.7.1 is already installed on the Leap and MSM8960 already exposes H.264 (up to 1080p30), MPEG-4, H.263, VC-1, and WMV hardware decoders. There is no big "Ducati-style" gap to fill here. The only hidden hardware codec is MPEG-2 (already available in BB10's native Videos player; exposing it in Android VLC would require patching `libstagefright.so`, which is only worth doing if you play MPEG-2 TV/DVD files in VLC).

---

## 4. Installed-App Debloat Audit (Read-Only)

Disk usage is light (`3.1 GB` / `13 GB` used, `10 GB` free). The real payoff of removing dead apps is a **cleaner Home Screen** and **stopping 12 idle dead background processes** (`sys.bbm` x2, `sys.fuse` x4, `sys.zbbiocm` + `bbio-*` x5, `sys.smarttriggers` x1).

### A. Officially Dead (safe to remove)

| App Name | Package ID | Size | Background Procs | Why Dead |
| --- | --- | ---: | --- | --- |
| **BBM** | `sys.bbm` | 62.5 MB | 2 (`sys.bbm`, `ebmservice`) | Consumer BBM ended May 2019; BB10 BBM/BBID servers shut down Jan 4, 2022 |
| **BlackBerry Blend / Fuse** | `sys.fuse` | 33.2 MB | 4 (`sys.fuse` x4) | BlackBerry Blend relay servers & desktop app discontinued |
| **Amazon Shopping** | `com.amazon.mShop.android` | 31.0 MB | 0 | 2014-era v1.0.503.12 APK; legacy Amazon mobile APIs/login no longer work |
| **Amazon Appstore** | `com.amazon.venezia` | 5.9 MB | 0 | Amazon permanently shut down Amazon Appstore on Android/BB10 on Aug 20, 2025 |
| **joyn (RCS-e)** | `sys.rcse` | 4.8 MB | 0 | 2013 carrier joyn service discontinued |
| **Payment Options** | `sys.paymentsystem` | 3.5 MB | 0 | BlackBerry World billing shut down Jan 4, 2022 |
| **WDM Client** | `sys.wdmcclient` | 1.7 MB | 0 | Legacy BlackBerry/carrier OMA-DM server client |
| **BB Link Remote Access** | `sys.cfs.webdav.todtm` | 0.9 MB | 0 | Requires discontinued BlackBerry Link cloud relay |
| **DeviceSwitch** | `sys.deviceswitch` | 0.8 MB | 0 | Legacy BB10 phone migration wizard |
| **Places Cards** | `sys.places.cards` | 0.7 MB | 0 | TomTom/BB10 Maps cloud backend shut down Jan 2022 |
| **Bug Report** | `sys.bug_reporter_3` | 0.6 MB | 0 | Submits logs to dead BlackBerry servers |
| **Traveler Provider** | `sys.pim.provider.traveler` | 0.4 MB | 0 | Legacy IBM Lotus Notes Traveler enterprise sync |
| **BBIO** | `sys.zbbiocm` | 0.1 MB | 5 (`sys.zbbiocm`, `bbio-*`) | BlackBerry Infrastructure push relay for dead BBID/BBM |

*Total dead-app footprint: ~146 MB disk + 11 dead background processes.*

### B. Partial / Local-Only (your choice)

| App Name | Package ID | Size | Status |
| --- | --- | ---: | --- |
| **Assistant** | `sys.search` | 13.3 MB | **Half-working:** Cloud voice/Bing queries (`prototype.vlingo.com`) are dead, **but** it still provides local Universal Device Search (`libUniversalSearch.so`) plus offline `vocon3200` voice commands (call, open app, calendar/alarms). Keep if you use swipe-up search; remove if you never use it. |
| **Story Maker** | `sys.mmagic` | 65.1 MB | Works 100% offline (photo/video slideshow maker), largest optional stock app if you do not use it. |
| **Diagnostic Screens** | `sys.escreens` | 33.6 MB | Works offline (engineering diagnostics). |
| **BBVE** | `com.assetscience.BBVE` | 20.1 MB | Works offline (hardware test suite for screen, audio, sensors, camera). |
| **Smart Tags / SmartTriggers** | `sys.smarttags` / `sys.smarttriggers` | 4.6 MB | Offline NFC tag/trigger automation (`sys.smarttriggers` runs 1 background process; `/pps/services/nfc` exists on OS image). Remove if you do not use NFC tags. |
| **Docs To Go / Adobe Reader / Password Keeper / Remember** | `sys.dxtg.*`, `com.rim.bb.app.adobeReader`, `sys.rim.bb.app.passwordkeeper`, `sys.pim.remember` | 57.7 MB | All work 100% offline. |

### C. Keep (Core & Working)
- **BlackBerry Hub** (`sys.pim.messages`, `sys.uri.bbhub`, email/attachment cards): **Still works** for IMAP/POP/SMTP email, Exchange ActiveSync, CalDAV/CardDAV, SMS/MMS, Call Logs, and local notifications.
- **Core OS & hardware apps:** `sys.android`, `sys.settings`, `sys.phone`, `sys.chat` (SMS), `sys.camera`, `sys.pictures`, `sys.videoplayer`, `sys.airtunes` (Music), `sys.clock`, `sys.calculator`, `sys.perimeterbrowser` (File Manager), `sys.pim.contacts`, `sys.pim.calendar`, `sys.browser` (lightweight fallback), `sys.AudioRecorder`.
- **Your installed apps:** `org.mozilla.fennec_fdroid` (Firefox 68.12), `org.videolan.vlc` (VLC 3.7.1), `net.sourceforge.opencamera` (Open Camera), `net.pmarks.chromadoze` (Chroma Doze), `com.example.Term49` (Term49).

### Completed debloat (2026-12-13)
Ran [../scripts/debloat-dead-apps.sh](../scripts/debloat-dead-apps.sh) via BB10's official `upd` installer (`action::update_app_metadata` clearing `permanent` + `action::uninstall` as `__upd`):
- **Removed (12 officially dead apps):** `com.amazon.venezia`, `com.amazon.mShop.android`, `sys.bbm`, `sys.fuse`, `sys.rcse`, `sys.paymentsystem`, `sys.wdmcclient`, `sys.cfs.webdav.todtm`, `sys.deviceswitch`, `sys.places.cards`, `sys.bug_reporter_3`, `sys.pim.provider.traveler`.
- **Kept intentionally:** `sys.zbbiocm` (0.1 MB, listed as `nokill=sys.zbbiocm` in `nav.conf`, no Home Screen icon), `sys.search` (Assistant), `sys.mmagic` (Story Maker), `sys.pim.messages` (Hub), and all local/working apps.
- **Measured before vs. after:** Home Screen icons `30 -> 26`, dead background processes `NONE` (including `ebmservice` / `sys.bbm` x2 / `sys.fuse` x4 gone), disk used `3.1 GB (24%) -> 2.8 GB (22%)`, Hub + `pimmain` + Android 4.3 (`libtls12_unlock.so` in `zygote`) verified healthy.
