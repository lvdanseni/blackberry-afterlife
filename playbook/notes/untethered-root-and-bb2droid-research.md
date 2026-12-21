# Research Note: PlayBook OS 2.0.0.4869 Untethered Root, RPMB Factory Path, and `bb2droid`

**Date:** 2026-12-21  
**Scope:** Read-only architectural analysis of Psyden57's Reddit comment (OS `2.0.0.4869` untethered root, RPMB factory path, and `Psyden57/playbook-linux`) and `meowingwhitey/bb2droid`. No third-party code was executed on the host, and no firmware downgrade is planned.

---

## 1. PlayBook Untethered Root: OS `2.0.0.4869` vs. OS `2.1.0.1917`

### Why we stay on OS `2.1.0.1917`
Downgrading to early Tablet OS `2.0.0.4869` gives an older QNX kernel, older graphics/media libraries, and forces symlinking OS 2.1 libraries back into 2.0 just to keep modern binaries and Android 4.3 running. Our goal is to understand *why* `2.0.0.4869` allowed early untethered root and whether any part of that methodology translates to `2.1.0.1917`.

### What OS `2.0.0.4869` had (historical context + educated hypothesis)
We do not have a `2.0.0.4869` firmware image on disk, so the exact early-boot mechanism Psyden57 uses on `4869` is an **hypothesis based on public PlayBook root history** until Psyden shares the exact steps:

1. **DingleBerry-era unsigned backup & symlink injection (publicly documented):** OS `2.0.0.4869` (an early Tablet OS 2.0 developer beta) was the last PlayBook build before RIM tightened backup validation (`2.0.0.6149`+) and hardened OS `2.1.0.1917`. On `2.0.0.4869`, BlackBerry Desktop backup/restore archives were not cryptographically validated and followed symlinks, letting a crafted restore write into restricted paths and alter startup/service execution.
2. **Weaker early-boot integrity checks than OS `2.1.0.1917` (hypothesis):** Psyden noted that on `2.0.0.4869`, root execution triggers *"right before the spotlights animation appears, so boot times can be pretty low."* On QNX PlayBook, that places execution right around runlevel 1 / early SLM (`sysinit` / early daemon launch before `navigator` / `screen` splash completes). Historically, early OS 2.0 builds lacked one or more of the hard locks we directly verified on `2.1.0.1917` (documented in [engineering-notes.md](engineering-notes.md)):
   - On `2.1.0.1917`, `/base` is verified by `rfs_validator -c` at boot.
   - `/dev/hd3` (`/accounts`) is mounted `nosuid`.
   - Stock `launcher-secure` rejects unsigned `.bar` apps and validates `MANIFEST.MF` on signed packages (`sys.android`) on first launch after cold boot.
   - Because `2.1.0.1917` closed those persistent write/suid/early-SLM vectors, `2.1.0.1917` currently requires tethered USB Dev Mode (`appInstaller.cgi` path traversal into `start-android-core.sh` after launching clean `sys.android`).

### Can the `2.0.0.4869` methodology apply to `2.1.0.1917`?
- **Direct reuse is unlikely** if it relies on a backup/symlink or early-SLM persistence bug that RIM patched between `2.0.0.4869` and `2.1.0.1917`.
- **Worth asking Psyden for the exact `4869` mechanism anyway:** knowing *which* early-boot service or parser on `4869` ran as root before the spotlights animation lets us audit that exact same service/parser in our local `2.1.0.1917` firmware image (`playbook/firmware/`) to confirm whether it was actually patched or only obscured (for example, via a library search path / `LD_LIBRARY_PATH` / writable config read by an early root service, similar to `bb2droid`'s `autostart-hook` pattern below).

---

## 2. Psyden57's `playbook-linux` & the RPMB Factory Path

Inspected directly from `https://github.com/Psyden57/playbook-linux` (`README.md`, `docs/project/FACTORY-PATH.md`, `docs/project/STATE.md`):

- **Current state:** Psyden has mainline **Linux `7.3.3`** running natively on PlayBook (OMAP4430 ES2.2 "winchester", SMP, display panel + backlight, touch, hardware buttons, PowerVR SGX 307.2 MHz `pvrsrvkm`, Wi-Fi `wlan0`, battery/charging, eMMC ~30 MB/s, PL310 L2 prefetch fixed via PPA `0x23` to match QNX's 0.35 GB/s memory bandwidth, and a GPU-accelerated shell).
- **How it boots today (RPMB Factory Path):**
  - RIM's signed second-stage bootloader (`hd0`, `FUN_8000911A`) reads a 4-byte eMMC RPMB record called `BOOTCTR_FCTRY`.
  - **Absent (stock retail unit):** enforces SHA-512 + ECDSA signature verification on region 0.
  - **Value `1..0x32` (factory path):** switches region 0 verification to plain CRC-32 (`os_type = 6`), letting a self-built chainloader + Linux 7.3.3 kernel boot directly from eMMC.
  - **Major risk (why it is a budget, not a flag):** The bootloader **decrements** `BOOTCTR_FCTRY` on every factory boot; Linux `/init` must top it back up before it hits `0`. Value `0` or `> 0x32` (or wrong length) **hard-locks the PlayBook (`b .`)**, and the documented recovery is physically desoldering the eMMC.
- **Takeaway:** That brick risk is exactly why Psyden mentioned revisiting a **kexec-style QNX-to-Linux handoff** (inspired by `bb2droid`) instead of asking regular users to arm `BOOTCTR_FCTRY`.

---

## 3. Review of `meowingwhitey/bb2droid`

Inspected read-only from `https://github.com/meowingwhitey/bb2droid` (`README.md`, `docs/architecture.md`, `docs/porting.md`, `bb10/loader/README.md`, `bb10/autostart-hook/README.md`).

### What `bb2droid` does
- Boots **Android 12L (LineageOS 19.1, 32-bit ARM)** natively on a rooted **BlackBerry Classic (Q20, Qualcomm MSM8960, BB10 `10.3.3.3216`)** off a microSD card, **without flashing internal storage or unlocking the bootloader**.
- Stock BB10 boots normally from eMMC. When the user taps "Start Android" in an unprivileged BB10 chooser app (or runs a root command), a root loader halts QNX on both CPU cores and jumps directly to a Linux 3.4 kernel. Rebooting resets the SoC and returns cleanly to stock BB10.
- Working on Q20 today: dual-core handoff, all 3 watchdogs (AP, PMIC, TrustZone), display/backlight, Adreno 225 GPU (with user-supplied proprietary driver), touch/keyboard/trackpad, Wi-Fi (firmware copied from the phone itself), Bluetooth (partial), sensors (partial), SELinux enforcing + encrypted `/data`. Cellular voice/IMS is still experimental.

### How the QNX-to-Linux handoff works (`bb10/loader` + `bb10/payload`)
1. **Preserved memory:** Uses BB10's 14 MiB warm-reset-surviving RAM region to reserve two named objects: `bb2droid_trace` (512 KiB for loader/payload logs + Linux RAM console, readable back in BB10 after a crash/reset) and `bb2droid_park` (4 KiB for CPU1's wait stub + TrustZone watchdog state).
2. **Three-watchdog takeover (the hardest part on BB10):**
   - **AP watchdog (SoC timer):** petted by loader before masking IRQs and by payload during copy; reprogrammed by Linux.
   - **PMIC watchdog (PM8922):** paused via stock BB10 command just before handoff; re-armed and petted every 20 s by Linux.
   - **TrustZone watchdog:** cannot be disabled; sends an authenticated token every 480 s derived from a counter + memory hash of a stock daemon. `tzwdt-state` inspects the stock daemon read-only (verifying exact binary size + SHA-256) and hands the counter/hash state across to Linux, which continues petting TrustZone every 240 s.
3. **CPU parking and MMU teardown (`loader-crit.S`):**
   - Parks CPU1 inside the 4 KiB preserved-memory stub with MMU and data cache off, spinning on a release word.
   - On CPU0, masks interrupts, flushes caches, disables MMU/caches, and jumps to bare-metal `payload`, which copies `zImage` + ATAGs + ramdisk into safe RAM ranges (avoiding modem/TZ/BB10 reserved regions) and enters Linux.
   - Linux board code inherits the live display, clocks, and power rails BB10 left behind (no panel reset, wakelock held to avoid unimplemented suspend).
4. **Verification engineering:** Every masked assembly section is tested off-device under the **Unicorn CPU emulator** (`bb10/loader/hosttest/emu.py`) and gated by disassembly static checks (`static-checks.py`) that forbid stray privileged writes, `smc`, floating-point instructions, or unallowed physical mappings.

### Bonus discovery: `bb10/autostart-hook` (hands-free BB10 AutoRoot)
On stock BB10 AutoRoot phones (including our BlackBerry Leap), the root boot chain normally does not start until the user manually taps BlackBerry World after each reboot. `bb2droid`'s `bb10/autostart-hook` eliminates that manual tap:
- Places a small wrapper shared library in the lib directory of a stock app whose headless process BB10 launches automatically on every boot, shadowing the system logging library.
- Forwards every logging call to the real library and, once per boot (after a 15 s wait), sends the invocation that triggers BlackBerry World's service (which starts AutoRoot).
- Includes a strong boot-loop failsafe:
  - Increments a root-owned counter file before firing; if 3 consecutive boots fail to reach a healthy state (10 minutes uptime or clean handoff), the 4th boot automatically skips the hook so plain BB10 boots safely.
  - Holding **Volume Down** (`/pps/system/buttons/status`, `bid_minus`) during the 15 s boot window skips the hook for that boot without needing a PC.

---

## 4. How These Ideas Can Apply to BlackBerry Afterlife

| Opportunity | Target Device | Effort / Risk | Why It Matters |
|---|---|---|---|
| **1. Hands-free AutoRoot on boot** (adapt `bb10/autostart-hook` concept with failsafe) | **BB10 phones (Leap, Classic, Z10, Z30, Q10, Passport)** | Low effort, low risk (built-in 3-boot + Volume Down failsafe) | Eliminates having to manually tap BlackBerry World after every reboot to start `afterlife-v4-init.sh` (`pathtrust`, SSH, AL Browser). |
| **2. Port `bb2droid` QNX-to-Linux handoff to Leap** | **BlackBerry Leap (MSM8960)** | Medium-high effort, zero brick risk (no flash writes) | Leap uses the same Qualcomm **MSM8960** SoC family as Classic Q20 (`bb2droid`'s `docs/porting.md` checklist applies directly). Would allow dual-booting **native Android 12L** from microSD alongside BB10. |
| **3. Safe QNX-to-Linux handoff on PlayBook `2.1.0.1917`** | **PlayBook (OMAP4430)** | Medium-high effort, **zero RPMB brick risk** | Combines `bb2droid`'s non-destructive QNX handoff loader with Psyden57's already-working **mainline Linux 7.3.3** PlayBook kernel (`Psyden57/playbook-linux`), avoiding both OS `2.0.0.4869` downgrades and dangerous `BOOTCTR_FCTRY` RPMB writes. PlayBook differences: OMAP4430 WDT2 (7.8 s window, already solved in Psyden's patch `0009`), no microSD slot (rootfs from an image on `/accounts/devuser` or `/dev/hd3`), and no TrustZone token watchdog like BB10. |
| **4. Audit `2.0.0.4869` early-root vector against `2.1.0.1917`** | **PlayBook `2.1.0.1917`** | Low effort (read-only firmware check once Psyden shares details) | Worth checking whether the same service/library-load pattern exists on `2.1.0.1917` (or if an unprivileged-to-root or `LD_LIBRARY_PATH` preload like `bb10/autostart-hook` can automate anything), without downgrading firmware. |

## References
- `https://github.com/Psyden57/playbook-linux` (`README.md`, `docs/project/FACTORY-PATH.md`, `docs/project/STATE.md`)
- `https://github.com/meowingwhitey/bb2droid` (`README.md`, `docs/architecture.md`, `docs/porting.md`, `bb10/loader/README.md`, `bb10/autostart-hook/README.md`)
- [engineering-notes.md](engineering-notes.md) (our hardware-verified OS `2.1.0.1917` constraints)
