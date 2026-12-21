# Rooting a BlackBerry PlayBook from macOS (Apple Silicon)

Dec 19, 2026

> **Status.** On an Apple Silicon Mac we prepared everything, built every cross-compiled part, and flashed Psyden's `ROOT V1.4` image. bb10mt printed `Flash completed successfully!`. The tablet booted again and unlocked with its **existing** device password (see [after the flash](#after-the-flash-the-old-password-still-works)). `setup-playbook.sh` then rooted it, installed SSH and deployed Android 4.3, after the fixes in [Setup](#8-setup). The health check passes with 0 warnings. Everything below that is marked *observed* happened once on one tablet.

## Summary

This is the macOS companion to [rooting-playbook-from-linux.md](rooting-playbook-from-linux.md). The procedure is the same, but the Mac route needs some extra pieces:

- **A native `bb10mt` for Apple Silicon.** We built it from source (it is not in the AutoRoot downloads we could reach), and we document two bugs in that build with workarounds.
- **`qnx6pull`.** This is a small FUSE-free tool for copying `sys.android` out of the BB10 10.3.3 user partition, because bb10mt's `qnx6` mount needs Linux `libfuse`.
- **Podman scripts** that build the Android 4.3 runtime and OpenSSL 1.0.2u in a `linux/amd64` container.
- **Getting into BootROM.** The automatic USB reboot never worked from the Mac. A hub-less cable plus a manual restart did.

Tested host: MacBook with Apple M3, macOS 15, USB-C ports only, Homebrew. Tablet: PlayBook Wi-Fi `P100-16WF` (hardware ID `0x06001A06`, bootrom built Mar 24 2011) on Tablet OS 2.1.0.1917.

## What you need (in addition to the Linux list)

| Item | Source / command | Notes |
| --- | --- | --- |
| Free Pascal, libusb, LZO | `brew install fpc libusb lzo` | fpc 3.2.4. bb10mt loads `liblzo2` at run time |
| Podman | `brew install podman` | Only needed for the cross-compiled parts |
| `loaders.dat` | `bb10mt-0.5.1.1.zip` from [playbook-root-downgrade-1.0](https://archive.org/details/playbook-root-downgrade-1.0) | MD5 of the `loaders.dat` we used: `93761a9582a5698aec84da4152b7402e` (82 entries) |
| Z30 10.3.3.3216 autoloader | [`z30-10333216-sta100`](https://archive.org/details/z30-10333216-sta100) | MD5 `497e5a918a214c09f944fb921d3c8c19`, only for `sys.android` |
| A hub-less USB-C → micro-USB cable | | See [Getting into BootROM](#5-getting-into-bootrom-from-a-mac) |

The root image, Psyden's scripts and their checksums are the same as in the Linux note.

## 1. Build bb10mt (and qnx6pull) for Apple Silicon

```sh
common/scripts/macos/build-bb10mt-macos.sh      # work dir defaults to ~/.cache/bb10mt-build
```

The script fetches [bb10root/bb10mt](https://github.com/bb10root/bb10mt) and its Pascal dependencies at the commits we built with. The dependencies are mORMot2, LGenerics, pas-libusb on branch **`libusb-1.0`** (the default branch lacks the `LibUsbOop` unit), cli-fp, Synapse, the `LZMA` folder of Lazarus_Unpacker and a sparse `components/lazutils` checkout of Lazarus. Then the script:

- turns off `{$DEFINE FPC_X64MM}` in `bb10mt.lpr`, because mORMot's x64 memory manager is x86_64 assembly;
- links against Homebrew's `libusb`;
- builds `bb10mt_aarch64_darwin` (it reports `0.6.0.0(beta 8)`) and [`qnx6pull`](../../common/tools/qnx6pull/qnx6pull.lpr);
- copies both into `leap/v4root/` together with bb10mt's `bb10mt.ini`, which already maps `06001a06=LDR_01`. `flash-playbook.sh` picks `bb10mt_aarch64_darwin` up automatically.

Keep the work directory on a short path. FPC stores unit paths in 255-character ShortStrings, so a checkout under `~/Library/Application Support/...` fails with truncated names such as `Cannot open file "cli.internal.parametervalu"`.

### Known bugs of this build and their workarounds

1. **The image path is split on spaces.** With the repository under a path containing a space, `flash` printed `Warning: File not found - .../Support/Claude/...` and `Error: no valid files found` (exit 10) before touching the device. Hand it a path without spaces:
   ```sh
   mkdir -p ~/pbflash
   ln -sf "$PWD/playbook/firmware/split/PlayBook_2.1.0.1917_ROOT_V1.4.0.signed" ~/pbflash/PB.signed
   playbook/scripts/flash-playbook.sh ~/pbflash/PB.signed
   ```
2. **The LZMA decoder fails on aarch64.** After BootROM accepted the password, bb10mt stopped with `Error loading resource LDR_01: LZMA decompression failed` / `No valid loader found for 06001A06`. `loaders.dat` itself is fine: its CRC matches, and Python's `lzma` decodes it. bb10mt first looks for `loaders/loader_<ID>*.bin` next to its binary, so extract the loader once:
   ```sh
   common/scripts/extract_bb10mt_loader.py          # -> leap/v4root/loaders/loader_06001A06.bin (238,128 B)
   ```
   The loader's load address field reads `0x80100000`, which is what bb10mt expects for `0x1A06`. bb10mt uses LZMA only for loaders and never for the flash image.

## 2. Split the images

```sh
B=leap/v4root/bb10mt_aarch64_darwin
$B split -i playbook/firmware/PlayBook_2.1.0.1917_ROOT_V1.4.EXE -o playbook/firmware/split/
#   -> PlayBook_2.1.0.1917_ROOT_V1.4.0.signed (1,152,385,064 B)
$B split -i leap/firmware/Z30_10.3.3.3216_STA100.exe -o leap/firmware/split/
#   -> Z30_10.3.3.3216_STA100.0.signed (OS) and .1.signed (radio)
```

## 3. Extract BB10's `sys.android` without FUSE

bb10mt's `qnx6` command mounts through Linux `libfuse.so.2`, which macOS does not have. Unpack the OS container instead, then copy the package out of the QNX6 user partition with `qnx6pull`, which only reads:

```sh
$B unpack -c leap/firmware/split/Z30_10.3.3.3216_STA100.0.signed -o /tmp/z30os
#   -> .0.0.ifs .0.1.rcfs .0.2.sig2 .0.3.mbr .0.4.ufs (QNX6, ~2.4 GB)
leap/v4root/qnx6pull ls   /tmp/z30os/Z30_10.3.3.3216_STA100.0.4.ufs /apps
leap/v4root/qnx6pull pull /tmp/z30os/Z30_10.3.3.3216_STA100.0.4.ufs \
    /apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns \
    playbook/analysis/bb10rt/bb10-apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns
```

Then make the copy writable and world-readable:

```sh
chmod -R u+w,a+r playbook/analysis/bb10rt/bb10-apps/sys.android.gYABgKAOw1czN6neiAT72SGO.ns
```

`qnx6pull` keeps BB10's permission bits: 288 files are read-only and 791 (including the framework `.jar`/`.odex` files) are `0640`. Without the `chmod`, `deploy.sh` step 2 fails with `cp: .../native/system/lib/libdvm.so: Permission denied`, because it copies the patched libraries over them. Once it is deployed, zygote cannot open the boot class path (`No valid entries found in bootclasspath` in `/var/bb10rt/logs/p2-logcat.txt`), and the boot hangs at `35|BOOTING FRAMEWORK...`.

`qnx6pull` copies files, keeps the permission bits and recreates symlinks. The result was 1,092 files (163 MB). Against the SHA-512 digests in the package's `META-INF/MANIFEST.MF`, 1,077 entries matched and 7 did not. The 7 are short ringtones and notification sounds (`.ogg`, with valid `OggS` headers): Andromeda, Perseus, UrsaMinor, CanisMajor, hydra, vega and arcturus. The Android runtime does not use them. We did not find out why they differ.

## 4. Build the cross-compiled parts in Podman

> **Shortcut (recommended):** You can skip Podman and this entire section by running `common/scripts/fetch-prebuilt.sh` to download pre-built open-source binaries (including OpenSSL 1.0.2u, Android 4.3 shims/PBLauncher, and AL Browser) from [GitHub Releases](https://github.com/veerman/blackberry-afterlife/releases). Only follow the Podman steps below if you want to cross-compile from source on your Mac.

Psyden's GCC 9.3 toolchain is Linux x86_64 only, and the BlackBerry Native SDK 2.1.0 installer is Linux i386. Both run inside a `linux/amd64` Debian container:

```sh
podman machine init --cpus 4 --memory 6144 --disk-size 40 && podman machine start
playbook/scripts/macos/podman-build.sh            # android43 | openssl | all (default)
```

[`podman-build.sh`](../scripts/macos/podman-build.sh) downloads Psyden's open-source GCC 9.3 toolchain into `playbook/sdk/downloads/` and checks its SHA-256 hashes against [../README.md](../README.md). For the OpenSSL build, download the proprietary BlackBerry Native SDK 2.1.0 Linux installer manually (see [../README.md](../README.md)) into `playbook/sdk/downloads/`; `podman-build.sh` detects it there (under either its original filename or `installer-bbndk-2.1.0-linux.bin`) and verifies its MD5 before running the container. It then runs:

- [`container-build-android43.sh`](../scripts/macos/container-build-android43.sh), which builds everything `android-runtime/deploy.sh` would build: 19 shims and helper binaries, the 24 patched `R_ARM_REL32` relocations, `android43-host.bar`, `PBLauncher.apk`, the keymaps and 148 CA files. `deploy.sh` then skips the build and only copies over SSH.
- [`container-build-openssl.sh`](../scripts/macos/container-build-openssl.sh), which builds `playbook/openssl/out/lib{ssl,crypto}.so.2`. `setup-playbook.sh` runs under `set -e` and tries to build these in step 5, before it deploys Android, so they must exist beforehand.

Problems we hit, all handled in these scripts:

| Symptom | Cause / fix |
| --- | --- |
| amd64 container is slow | The default Podman machine ran x86_64 code through `qemu-user` (binfmt `qemu-x86_64`), not Rosetta. It still finished in minutes. Rosetta was not tried |
| `Permission denied` even as root on files an earlier container wrote | Each container gets its own SELinux MCS label inside the Podman VM. Fix: `--security-opt label=disable` |
| Toolchain on the Mac filesystem | APFS is case-insensitive. The SDK lives in a named volume (`pbsdk`, ext4) mounted over `playbook/sdk` |
| `arm-blackberry-qnx8eabi-gcc: $QNX_HOST not set` / `$QNX_PREBUILT_GCCLIB not set` | The gcc is a wrapper. Export `QNX_TARGET`/`QNX_HOST`. `build_shims.py` sets the remaining `QNX_PREBUILT_*` itself, so do not call gcc by hand |
| `make: not found` (libvpx/opus in `build_sw_codecs.py`), `readelf: not found` (final shim check) | Install `make perl binutils` |
| `qemu-i386-static: Could not open '/lib/ld-linux.so.2'` from `aapt` | Build-tools 23.0.3 `aapt`/`zipalign` are 32-bit. Install `libc6:i386 libstdc++6:i386 zlib1g:i386` |
| build-tools directory unreadable | `build-tools_r23.0.3-linux.zip` (SHA-1 `368f2600feac7e9b511b82f53d1f2240ae4a91a3`) stores directories as `0770`. Run `chmod -R u+rwX,go+rX` |
| OpenSSL: `bbndk-env.sh not found` | Install the Native SDK with `installer-bbndk-2.1.0-linux-...bin -i silent -DUSER_INSTALL_DIR=...`, then point `playbook/sdk/bbndk-env.sh` at the installed `bbndk-env.sh` |
| OpenSSL: `LD_LIBRARY_PATH: unbound variable` | `bbndk-env.sh` appends to it under `build.sh`'s `set -u`. Run `export LD_LIBRARY_PATH=` first |
| OpenSSL builds, but on the tablet the Browser and every AIR app stop starting after setup step 5: `/dev/airfork` is missing and `/var/log/airfork/current` shows `unknown symbol: MD5_Update` | Debian bookworm's patchelf 0.14 moves `.dynstr`/`.hash` into a **third `PT_LOAD`** segment, and the PlayBook's QNX 6.5 loader maps only two. [`rename_openssl_soname.py`](../scripts/macos/rename_openssl_soname.py) redoes the renames in place: the new names are shorter, so they are written over the old ones and padded with NULs. The container script runs it after `build.sh`. Check the result with `readelf -l`, which should show 2 `LOAD` lines |

AL Browser (WPE WebKit) is a separate multi-hour build that we did not try. Leave out `--with-al-browser`.

## 5. Getting into BootROM from a Mac

This was the hard part. *Observed*, in order:

1. **The automatic reboot does nothing.** With Development Mode on and **Connect to Mac**, the tablet appears as `0fca:8013`: CDC-ECM network on interfaces 0/1, which macOS's `AppleUserECM` claims, and a vendor interface `0xFF` on interface 2, which libusb can claim without `sudo`. bb10mt connects there and sends channel-0 command 3 (reboot). It then waits up to 60 s for the device to disappear and 10 s for BootROM, and fails with `Unexpected error: Device not opened`. Tablet OS 2.1 ignored the command every time, and the device never left the bus. `flash-playbook.sh` just restarts bb10mt.
2. **Power off and then plug in does nothing.** A switched-off PlayBook plugged into the Mac only charged. Nothing appeared on USB.
3. **Hubs.** Through the Apple USB-C Digital AV Multiport Adapter (an internal USB 2.0 + 3.1 hub) and through a monitor's USB2806 hub, `0fca:0001` was never seen, polling every 50 ms with libusb.
4. **What worked.** We plugged the tablet in directly with a hub-less cable (it showed up at a root-port location), left the flash listener running, and restarted the tablet by hand. About 30 s later **`0fca:0001` "BlackBerry" (BootROM) appeared and stayed for about 60 s**. bb10mt found it (`BlackBerry Playbook P100-16WF (06001A06)`), and the BootROM asked `Enter password (10/10)`. `common/scripts/bb10mt_pw_guard.py` typed the current device password, and bb10mt went on to load the loader. With the loader workaround above in place, the next restart went straight into flashing.

Other observations:

- **LED.** While the tablet booted connected to the Mac, the LED blinked red in a repeating *3 longer, 1 short* pattern. It kept doing so after we unplugged the cable. We could not find an official meaning: CrackBerry's code table was not reachable. On one run BootROM was on USB at the same time; on others it was not.
- **Power.** The Mac offers the tablet 500 mA (`Current Available (mA): 500` in `system_profiler SPUSBDataType`), and the PlayBook shows no charging. Our tablet's battery is worn: it booted reliably from a 2 A wall charger but not always on the Mac. Start with a full charge.
- **Android File Transfer Agent.** If Google's Android File Transfer is installed, its agent attaches to both `8013` and `0001`, as seen in `ioreg`. The flash succeeded with it running, so we have no evidence that it interferes.

## 6. Flash

```sh
playbook/scripts/flash-playbook.sh ~/pbflash/PB.signed   # asks for the current device password
```

Over the Mac's port the progress moved at about **2–3 % per minute**, not the ~15 %/min in the Linux note, so plan for roughly 30–40 minutes on battery plus 500 mA. It ended with:

```
Send signature
Signature send error
Complete returned unexpected response 0x4015
Done
Rebooting phone...
Flash completed successfully!
```

`Signature send error` is the known, harmless result of the seal-less ROOT image. `0x4015` comes right after it and most likely has the same cause.

### After the flash: the old password still works

*Observed:* the tablet booted again, and its lock screen accepted the **device password it had before the flash**, not the `password` that the Linux note and the README describe for the ROOT V1.4 image. The cause is unverified. A likely explanation is that the device password lives outside the user partition: the BootROM already asked for it before flashing. The user partition *was* replaced: the UI language had gone back to English and the user's music was gone. So use your existing password as the lock-screen and Development Mode password and as `PB_PASSWORD` below. If it is rejected, try `password`.

## 7. SSH key and `~/.ssh/config` on macOS

The README's `openssl genrsa -3 4096` works with both macOS LibreSSL (gives a PKCS#1 key) and Homebrew OpenSSL 4.1 (gives PKCS#8). We produced a classic PKCS#1 key explicitly:

```sh
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:4096 -pkeyopt rsa_keygen_pubexp:3 \
  | openssl rsa -traditional -out ~/.ssh/playbook
chmod 600 ~/.ssh/playbook && ssh-keygen -y -f ~/.ssh/playbook > ~/.ssh/playbook.pub
```

```
Host playbook
  HostName 169.254.0.1
  User root
  IdentityFile ~/.ssh/playbook
  IdentitiesOnly yes
  HostKeyAlgorithms +ssh-rsa
  PubkeyAcceptedAlgorithms +ssh-rsa
  KexAlgorithms +diffie-hellman-group14-sha1
  Ciphers +aes128-ctr
  MACs +hmac-sha1
```

macOS's OpenSSH 9.9 (LibreSSL 3.3.6) still accepts all of these (checked with `ssh -G playbook`), and `ssh playbook` logs in as root once setup has installed the key.

## 8. Setup

With the tablet unlocked on the home screen, Development Mode on and **Connect to Mac** selected:

```sh
PB_PASSWORD=<your-device-password> playbook/scripts/setup-playbook.sh \
  --wait --reset-known-host --with-android43 --apply-layout playbook
```

This is the README command without `--with-al-browser`. Leave `PB_PASSWORD` out and the script will prompt instead, which keeps the password out of your shell history. The README's macOS pointers still apply, such as GNU `timeout` from `brew install coreutils`.

*Observed:* it took several runs. The final state passes `playbook/scripts/check-health.sh playbook` with `ALL CHECKS PASSED (0 warnings)`. Android 4.3 (`ro.build.id = 10.3.3.213`) boots over SSH in about 52 s, and deploy step 5 now finishes inside its 160 s limit. PBLauncher installs with `Success`. *Not verified:* opening Android with the home-screen icon.

Problems we hit during setup:

| Symptom | Cause / fix |
| --- | --- |
| Step 3 stops with `/accounts/devuser/.ssh/authorized_keys2: No such file or directory` on a re-run after a reboot | After a reboot and Dev Mode re-enable the file was gone, but the root-owned `authorized_keys` mirror survived. SSH still worked, so step 2 skipped the upload. **Fixed in this branch:** step 3 recreates the file from the mirror |
| The Browser and system apps are dead again after every reboot and re-root | The hardened `RLogging.cgi` and `root.sh` that step 3 installs run `tls-switch.sh` on every re-root, so broken OpenSSL libraries break AIR every time. Rebuild them (section 4), copy them into `/var/tls102/` (`libcrypto.so.2` is busy, so rename the old file first), and reboot |
| Android deploy step 2: `cp: ... Permission denied` | The `chmod` in section 3 |
| Android deploy step 5 prints `Boot ready in 140s (stage: 35\|BOOTING FRAMEWORK...)`, and setup ends without `PlayBook setup complete` | Same cause: the framework files are not world-readable, zygote aborts, and the 160 s `timeout` kills the step. On a tablet that is already deployed, `chmod -R a+r /var/bb10rt/native` fixes it |
| Re-run of deploy step 4: `result::failure 550 ApplicationModeMismatchError` | The cause is unknown. Uninstall the host app first, then re-run: `PB_PASSWORD=... python3 playbook/scripts/pb_cgi.py Uninstall com.local.android43.testEAndroid43HostArmV7a001`. Data in `/var/bb10rt/data` survives |
| `pm install` gives `INSTALL_FAILED_INTERNAL_ERROR` or `Could not access the Package Manager`, and logcat repeats `Exit zygote because system server (...) has terminated` and `FATAL EXCEPTION IN SYSTEM PROCESS: PIMSyncWorker` | **Two Android instances** were running: one from an interrupted deploy and one started by hand. Run `/var/bb10rt/stop-android43.sh` (without `--keep-ctl`), check that `pidin \| grep app_process` shows nothing, and start it once. `retainJavaProcessSystemCapabilities() returned 22` appears on every app start and is harmless |
| Deploy step 6: `EXTRA_APKS[@]: unbound variable` | macOS `/bin/bash` 3.2 treats an empty array as unbound under `set -u`. **Fixed in this branch** |
| `check-health.sh`: `[WARN] sshd-watchdog.sh not running` | The watchdog that `RLogging.cgi` starts with `&` was not running afterwards. `cd / && on -d /bin/sh /accounts/devuser/sshd-watchdog.sh` starts it detached |

Root is tethered. After every reboot, turn Development Mode on and run `playbook/scripts/reroot-playbook.sh`.
