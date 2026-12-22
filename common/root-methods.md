# Root Methods

How we root each device, why the methods differ, and what that difference suggests for the future. For how to flash and what root gets you, see the [PlayBook](../playbook/README.md) and [Leap](../leap/README.md) READMEs.

On comparing root methods between PlayBook and Leap, it isn't about which OS is more polished. It's about whether the OS will run something from the writable part of the device when it boots. BB10 does; the PlayBook's OS doesn't.

Both devices have two kinds of storage: system partitions, which are signed by BlackBerry and you can't change, and a user partition (apps, settings), which you can. Both root kits only change the user partition. What differs is what the OS does with it at boot.

## Leap (BB10): persistent root (AutoRoot v3 -> v4.5)

BB10 supports persistent user-partition root without modifying signed `/base`:

- **AutoRoot v3 (legacy):** Used `/var/etc/autostart.conf` and a `/var/pps/.../upd/current/getroot.*` queue job to hijack Android's `start-android-core.sh`, call `switchzone`, and run shell `btool`.
- **AutoRoot v4.5 (recommended, mount-based root):** Uses BB10's `app/native/lib` unlisted shared-library loading (`sys.appworld/.../libslog2.so.1`) plus PathTrust symlink inheritance (`libscs.so.1`) to mount an RCFS overlay over `/base/bin/mount`, immediately restoring `/base/bin/mount -> /proc/boot/mount` and running C-based root setup (`libscs.so.1` + `/var/addons/*/init/`). This completely removes the Android Runtime and `/var/pps` installer queue from the root boot path, and requires keeping `sys.appworld` and `sys.smartcard` installed.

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
3. **Keep a `devuser` recovery door working without risking SSH lockout:** `playbook/scripts/setup-playbook.sh` sets `/accounts/devuser/.ssh` (`0700`) and `authorized_keys2` (`0600`) to `devuser:devuser` so `BerryShell-V2.py` can still open a `devuser` recovery shell on port 4455, and mirrors your public key into root-owned `0644` `/accounts/devuser/.ssh/authorized_keys` (which OpenSSH 5.2 reads alongside `authorized_keys2`) so a Dev Mode tool overwriting `authorized_keys2` never locks out root SSH.

### Can we build untethered root into `ROOT_V1.4`? (2026-12-13 read-only audit complete)

Modifying `/base` or `ifs` inside `PlayBook_2.1.0.1917_ROOT_V1.4.0.signed` fails PlayBook's OMAP4430 HS bootrom and `rfs_validator -c` integrity checks, so any image-level untethered root must live in the unsigned **user partition (`/dev/hd3`)**, just like Psyden's V1.4 image.

On 2026-12-13, we completed a 100% read-only audit of all three previously open vectors on live PlayBook 2.1.0.1917 (without modifying `/base`, `/apps`, or `start-android-core.sh`):

1. **Full `/base` root-daemon & boot-script audit (exhausted, negative):**
   - Audited every script under `/base/scripts/` (`startup.sh`, `rootfs.sh`, `net.sh`, `wifi.sh`, `wpa.sh`, `usb_device.sh`, `usbd/*`, `startup-support/*`, `samba/*`, `dtm-up.sh`, `demo-mode.sh`, `enterprise.sh`, `perimeter.sh`, `pim.sh`, `backup_and_restore/*`) and all `uid=0` processes (`pidin -F "%a %U %A"`).
   - Every boot script runs from signed `/base` with `PATH`, `LD_LIBRARY_PATH`, and Python 2.7 `sys.path` pointing exclusively to `/base/*`.
   - `/base/scripts/rootfs.sh` mounts `/dev/hd3` with `nosuid,noatime` and deletes any unexpected top-level file or directory on `/dev/hd3` not present in `/base/seed/rootfs/` (beyond 8 dot-files).
   - `/base/scripts/startup-support/sanitize_rootfs.sh` runs on every boot and reseeds `/var/etc/iked.conf`, `/var/etc/system/config/debug_host.conf`, and `/var/usb/usbd/services/dhcpd/dhcpd_usbdnet.conf` from `/base/seed/rootfs/`, breaks hardlinks and resets permissions on `/var/etc/netsecure/{vpn_pps,vpn_pps_enterprise,wpa_pps,wpa_pps_enterprise}.conf`, and deletes `/var/usb/usbd/system/config/dhcpd_usbdnet.conf`.
   - `net_common` overwrites `/var/etc/dhclient.conf` from `/base/etc/dhclient.conf` on every boot; `net_pps` and `dhcpd` drop to UID `42`, `wpa_pps` drops to UID `43`, `smbd`/`nmbd` drop to UID `22` with `-T /base/scripts/samba`, `ema` drops to UID `203`, and `sys.navigator` runs as UID `89` (so even `demo_on_script`/`cleanup_script` in `/pps/system/navigator/config` execute as unprivileged UID `89`, not `root`).
   - `pps_common` resets seeded PPS permissions via `/base/bin/hyperm` and writes `[n]dev_mode_enabled:b:false` on every boot; `ppsnetd`'s `/pps/system/ppsnetd/control` is RAM-only (`0600 root:nto`, absent from `/var/pps/`).
   - `SERVICE_tools` starts `qconnDoor` (not `sshd` directly), so `/var/etc/ssh/sshd_config` is not loaded during boot.
   - **Conclusion:** No writable config, script, shared library, or Python module on `/dev/hd3` is executed as `uid=0` during a stock PlayBook 2.1.0.1917 boot.
2. **`rfs_validator -c` and `/base` QNX6FS verification (confirmed active, negative):**
   - Inspection of the signed 11 MB IFS ramdisk (`/proc/boot/`) confirms it ships Certicom's FIPS cryptographic stack (`libsbgse56.so.0`, 671 KB; `libhuapi.so.5`, 234 KB) alongside OMAP4 TrustZone (`libsecure_dispatcher-omap4.so.1`, 17 KB) specifically for `rfs_validator -c`, `vfs-hooks-rim.so`, and `rpmb-omap4`.
   - BlackBerry's own `/base/scripts/wifi.sh` (lines 149-150) confirms the constraint explicitly: *"using FINAL_FIRMDIR here because we cannot modify /base or FS verification will fail."*
   - Note: we did not disassemble the `rfs_validator` binary itself, so only the boot architecture and cryptographic dependencies were checked.
3. **Device-local CGI / loopback browser trigger (blocked by `pf.conf`, negative):**
   - `/base/etc/pf.conf` (loaded on every boot by `/base/scripts/net.sh` via `pfctl -f /etc/pf.conf -e`, verified live with `pfctl -sr`) explicitly drops all local loopback (`lo0`) TCP connections to the CGI and `qconnDoor` ports:
     - `block drop out on lo0 proto tcp from any to any port = https` (`443`)
     - `block drop out on lo0 proto tcp from any to any port = http` (`80`)
     - `block drop out on lo0 proto tcp from any to any port = 4455`
   - In addition, `/base/scripts/dtm-up.sh` only starts `bozohttpd` serving `/base/opt/www/scgi` (`appInstaller.cgi`) and `/base/opt/www/cgi` (`RLogging.cgi`) when USB networking (`rndis0` or `ecm0`) comes up (`-i 169.254.0.1`). Over Wi-Fi (`*.443`), `inetd` only serves `/base/opt/www/scgi-dev/login.cgi` (not `appInstaller.cgi`), and any self-connection from the PlayBook to its own IP traverses `lo0` and hits the `pf` drop rule.
   - **Practical alternative (laptop-free, still USB-tethered):** Because `pf.conf` only blocks `lo0` and `dtm-up.sh` serves `appInstaller.cgi` on `ecm0` (`169.254.0.1`), the PlayBook cannot re-root itself from its own browser, but a pocket USB host (such as an Android phone with USB OTG + Termux, or a Raspberry Pi Zero) can run `PlayBook-root-setup-V3.py` over `ecm0` without needing a laptop.
4. **RIM second-stage loader `BOOTCTR_FCTRY` RPMB factory/CRC path (PARKED due to permanent-brick risk):**
   - Research in [`bb10root/playbook-linux`](https://github.com/bb10root/playbook-linux) (`docs/project/SAFETY.md`, `docs/project/FACTORY-PATH.md`, `docs/parked/IFS-REBUILD.md`) proved that arming a 4-byte eMMC **RPMB** record (`BOOTCTR_FCTRY`, values `1..0x32`) switches RIM's second-stage loader from ECDSA verification to CRC-32 verification for `os_type=6` region-0 images, enabling both an untethered modified PlayBook 2.1.0.1917 IFS (`rfs_validator` shim + `/accounts/devuser/startup.sh`) and native Linux 7.3.3.
   - **Why Afterlife intentionally parks this path:** Every factory boot decrements `BOOTCTR_FCTRY`. If the counter ever hits `0` (for example from a broken top-up script or low-battery brownout loop) or receives a malformed/truncated write, the PlayBook halts permanently (`BootModeCount expended`) and **pre-OS reflash cannot recover it** (the only known recovery is desoldering the eMMC chip to rewrite RPMB externally). While armed, stock `os_type=4` images also refuse to boot until RPMB is cleaned from a booted OS and region 0 is un-resealed. Because Afterlife will not introduce unrecoverable brick hazards on working hardware, we keep Psyden's tethered `ROOT V1.4` path (zero RPMB/NVRAM writes, 100% recoverable via stock autoloader).
   - **Re-evaluation policy:** Upstream PlayBook development (including Psyden57's tooling and `bb10root/playbook-linux`) is active and worth re-evaluating periodically. Only adopt a new untethered or OS-level PlayBook root method if it introduces **zero permanent-brick hazard** and preserves a verified pre-OS recovery path (stock autoloader / BootROM reflash) for every failure mode. See [../playbook/notes/untethered-root-and-bb2droid-research.md](../playbook/notes/untethered-root-and-bb2droid-research.md) for our read-only architectural review of `playbook-linux`, `bb2droid`, and non-destructive QNX-to-Linux handoff possibilities.
