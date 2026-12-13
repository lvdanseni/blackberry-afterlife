# Root Methods

How we root each device, why the methods differ, and what that difference suggests for the future. For how to flash and what root gets you, see the [PlayBook](../playbook/README.md) and [Leap](../leap/README.md) READMEs.

On comparing root methods between PlayBook and Leap, it isn't about which OS is more polished. It's about whether the OS will run something from the writable part of the device when it boots. BB10 does; the PlayBook's OS doesn't.

Both devices have two kinds of storage: system partitions, which are signed by BlackBerry and you can't change, and a user partition (apps, settings), which you can. Both root kits only change the user partition. What differs is what the OS does with it at boot.

## Leap (BB10): a boot hook

BB10 added a boot-time startup list, `/var/etc/autostart.conf`, and it lives on the user partition. AutoRoot writes one line there pointing at its root installer, so the root helper starts on every boot with nothing plugged in. `autostart.conf` is a legitimate feature of the newer OS; AutoRoot just turns it into a permanent way back in.

## PlayBook (Tablet OS 2.1): no boot hook, so break in live

On the PlayBook, everything that runs at boot lives on the signed partitions, so there's no boot hook to plant root in. [Psyden57's](https://github.com/Psyden57) script ([PlayBook-ROOT-patch](https://archive.org/details/PlayBook-ROOT-patch)) has to break in live every time:

1. It uses a path-traversal bug in the Development Mode web service to overwrite the Android runtime's startup script.
2. It starts the Android runtime, which runs that script as root.
3. It links the root kit into place with a link that lives only in memory.
4. It puts the original script back.
5. A reboot wipes the link, and Development Mode switches itself off, so you start again.

## The two roots are close relatives

Both hijack the same file, the Android runtime's `start-android-core.sh`, and [Psyden57](https://github.com/Psyden57) credits the [AutoRoot / bb10.root.sx](https://bb10.root.sx/blog/pre-rooted-autoloaders-v3) team for the trick. The difference is that on the Leap, BB10's boot list runs the hijacked file automatically.

## PlayBook untethered root investigation log (tested vs. open vectors)

We have investigated untethered and 1-tap PC-free root on PlayBook 2.1.0.1917 across multiple sessions. This log records everything tested so future work does not repeat dead ends or risk lockout.

### What we tried and what failed (hardware-verified)

1. **BB10-style boot hooks and installer bypasses (2026-12-11, negative):**
   - Audited PlayBook 2.1.0.1917 `/base` offline: `/scripts/startup.sh` and `rootfs.sh` have no `/var/etc/autostart.conf`, no `ota_info_pps.sh`, and no `/apps/*` package auto-starts at boot.
   - PlayBook 2.1 uses an older Python 2.7 `deckard` installer (54 `.pyc` modules) and QNX6FS `/base` (not BB10's RCFS); BB10's `install_apk`, `andrB`, `is_RCFS`, `device-configuration` mount packages, and `SWCFG_ALLOW_UNSIGNED_APPS` are absent.
   - `/dev/hd3` (the writable user partition) is mounted `nosuid`, and `/base` is verified at boot by `rfs_validator -c` inside the signed IFS.
2. **Standalone "Root" `.bar` app after cold boot (2026-12-13, negative):**
   - Tested launching unsigned `source::developer` apps (`com.local.android43`, `net.pmarks.chromadoze`) after a cold boot before tethered re-root.
   - Stock `launcher-secure` blocks every unsigned developer `.bar` (`Error loading application package: Permission denied`) until patched `launcher-secure` is loaded by root, and BlackBerry's debug-token signing servers shut down in 2022.
3. **Persistent hook in `/apps/sys.android.../native/scripts/start-android-core.sh` (2026-12-13, negative and caused lockout):**
   - Verified in `sys.android.gYABgKAOw1czN6neiAT72SGO.ns/META-INF/{MANIFEST.MF,AUTHOR.SF,RDK.SF}` that `native/scripts/start-android-core.sh` is hashed and signed.
   - Left a detached `on-boot-root.sh` hook in `start-android-core.sh` (plus a `start-android-core.sh.orig` backup in `native/scripts/`) and cold-rebooted.
   - On cold boot, stock `launcher-secure` validated `sys.android`'s `MANIFEST.MF` on first launch and rejected the modified package (`Error loading application package: Invalid argument`). Both Chroma Doze (unsigned) and `sys.android.shell` (BlackBerry-signed) exited without running `start-android-core.sh`.
   - This explains why Psyden's tethered script must: (a) launch clean `sys.android` first so `MANIFEST.MF` passes, (b) terminate it, (c) swap `start-android-core.sh`, (d) launch again, and (e) immediately restore the exact original `start-android-core.sh` before reboot.
4. **Navigator `autorun::1` config flag (2026-12-13, negative):**
   - Checked `/accounts/1000/appdata/sys.navigator/` config: setting `autorun::1` triggers `reset_navigator_icon_order` rather than running an arbitrary root command.

### Lockout postmortem and permanent guardrails (NEVER repeat)

On 2026-12-13, editing `start-android-core.sh` + adding `start-android-core.sh.orig` + running `chmod 755` on `start-android-core.sh` locked out tethered re-root after reboot:
- `PlayBook-root-setup-V3.py` failed with `Cannot write to file ... start-android-core.sh: Permission denied` (because `appInstaller.cgi` runs as `devuser`, while `start-android-core.sh` is owned by `apps:10044`).
- `BarDeploy.jar` / `appInstaller.cgi` has no `Delete File` command (only `Get File`, `Put File`, `Install`, `Install Debug Token`, `Install and Launch`, `Launch`, `List`, `List Device Info`, `Terminate`, `Uninstall`, `Is Running`).
- `BerryShell-V2.py` / `QCONNDoor` (`devuser` SSH on port 4455) failed with `Unable to open authorized_keys2 in .ssh directory for SSH` because Psyden's V1.4 image leaves `/accounts/devuser/.ssh` owned by `root`, and skipping key upload (`code 7`) returns `Unexpected command`.

**Permanent rules for every future PlayBook session:**
1. **Never** persistently edit `start-android-core.sh`, **never** create backup files inside `/apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns/`, and **never** change `start-android-core.sh` or `native/scripts/` away from mode `0777`.
2. **Always** verify `ls -la /apps/sys.android.*/native/scripts/start-android-core.sh` is `-rwxrwxrwx`, `1016` bytes, and matches the stock file before any reboot.
3. **Keep a `devuser` recovery door working:** after rooting a fresh `ROOT_V1.4` flash, check whether making `/accounts/devuser/.ssh` and `authorized_keys2` writable by `devuser` (while keeping `sshd_config` key-only) allows `BerryShell-V2.py` to open a `devuser` recovery shell before root without breaking root SSH.

### Can we build untethered root into `ROOT_V1.4`? (Open vectors for future research)

Modifying `/base` or `ifs` inside `PlayBook_2.1.0.1917_ROOT_V1.4.0.signed` will fail PlayBook's OMAP4430 HS bootrom / `rfs_validator -c` signature checks, so any image-level untethered root must live in the unsigned **user partition (`/dev/hd3`)**, just like Psyden's V1.4 image.

Vectors **not yet exhausted** (safe to audit read-only once rooted again, without touching `start-android-core.sh`):
1. **Full `/base` root-daemon boot audit:** Read every script in `/base/scripts/` and every `RUN_LEVEL_1` / `RUN_LEVEL_2` daemon (`dhcpd`, `wpa_supplicant`, `pps`, `pim`, `ema`, `printd`, `rlogging`, `quip`, `mmsynclite`, `updater`, `bmetrics`, `syslogd`) to see if ANY process running as `uid=0` loads a config, hook script, library, or Python module from writable `/var` or `/accounts` on `/dev/hd3` at boot. If one exists, it can be planted directly into `/dev/hd3` (or baked into a custom `ROOT_V1.4` user partition via [`bb10mt`](https://github.com/bb10root/bb10mt) `qnx6`).
2. **Untested `rfs_validator -c` behavior on PlayBook 2.1:** Confirm in `/base/scripts/` and `ifs` (read-only disassembly) whether `rfs_validator -c` actually enforces a cryptographic signature on `/base` QNX6FS on PlayBook 2.1.0.1917 or only checks integrity/flags, before ruling out a modified `/base` image forever.
3. **Device-local CGI/loopback trigger:** Check whether a signed stock PlayBook app (such as Browser or a local HTML page) can talk to `appInstaller.cgi` or `RLogging.cgi` on `127.0.0.1` once Development Mode is turned on, turning tethered root into a PC-free browser bookmark (no cable needed, though still requiring Development Mode toggle).
