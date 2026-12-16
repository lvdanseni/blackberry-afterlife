# Rooting a BlackBerry PlayBook from Linux

Oct 2, 2026 · @Steve

> **Historical bring-up note (Oct 2026).** For the current automated one-command flash and restore scripts (`flash-playbook.sh`, `setup-playbook.sh`), AL Browser, OpenSSL 1.0.2u TLS 1.2 fix, and the ported BB10 Android 4.3 runtime, see [../README.md](../README.md) and [engineering-notes.md](engineering-notes.md).

## Summary

On 2 October 2026 we flashed and rooted a Wi-Fi BlackBerry PlayBook (32 GB, hardware ID `0x06001A06`) entirely from Linux, with no Windows at any step. We flashed official Tablet OS 2.1.0.1917 first to prove the path, then [Psyden's](https://archive.org/details/PlayBook-ROOT-patch) root image V1.4, then got a root SSH shell over USB using our own keys.

What is new here is mostly the detail Psyden's guide leaves out:

- why the Linux key upload fails, and the exact key the tablet accepts;
- that Development Mode switches itself off on every reboot;
- that the root image ships with serious security holes;
- that it breaks the Android runtime;
- that dotted app IDs silently fail to uninstall;
- how the home-screen layout is stored.

*(Note: the Browser/Clock/OpenSSL/Android issues originally encountered during this initial Oct 2 bring-up were all later solved; see [Resolution of initial bring-up issues](#resolution-of-initial-bring-up-issues) below.)*

## What you need

| Item | Source | Check |
| --- | --- | --- |
| Official 2.1.0.1917 image `PlayBook_2.1.0.1917_R1315.signed` (1,099,891,248 B) | [playbook-root-downgrade-1.0](https://archive.org/details/playbook-root-downgrade-1.0), folder `2.1.0.1917/Official` | MD5 `794ec09697a45379711cd82e01682a0c`; ends in a genuine `QNXH-OS-1` seal |
| Root image `PlayBook_2.1.0.1917_ROOT_V1.4.EXE` (1,161,637,548 B) | [PlayBook-ROOT-patch](https://archive.org/details/PlayBook-ROOT-patch) | MD5 `1897c3fa211bcef627c5afe65b72303a`; no seal (zeros) |
| `PlayBook-root-setup-V3.py`, `BerryShell-V2.py`, `QCL.py` | same item | MD5 `bfd938db…`, `dc9f905b…`, `bb721511…` |
| `bb10mt` (Linux build) + `loaders.dat` | `autoroot_v4.zip` (`bb10mt` v0.6, or legacy `v3root.zip`) from [bb10.root.sx](https://bb10.root.sx/blog/autoroot-back-to-the-roots) | `LDR_01` already maps `06001a06` |
| libusb, libfuse 2, Python 3 with `cryptography` | distro packages; `cryptography` in a venv |  |
| A udev rule for vendor `0fca` | see the Leap write-up |  |

Psyden's root image keeps the official system partitions byte for byte (MBR, rcfs, ifs and signature all match the official image); only the user partition differs.

## Procedure

Both flashes erase the tablet. The "listener first" routine applies to every flash and `info` call: start bb10mt, unplug, power fully off, plug back in while off.

1. **Read-only check:** `./bb10mt info`. Ours reported bootrom 5.27.0.20, OS 2.1.0.1917 and an OS blocklist below 2.1.0.1281 (no downgrade without the December guide's NVRAM step).
2. **Flash official first** to prove the path: `./bb10mt flash -i PlayBook_2.1.0.1917_R1315.signed`. About 7 minutes (≈15%/min); it booted to the language screen.
3. **Flash the root image:** `./bb10mt split -i PlayBook_2.1.0.1917_ROOT_V1.4.EXE -o split/` then `./bb10mt flash -i split/PlayBook_2.1.0.1917_ROOT_V1.4.0.signed`. bb10mt reports **"Signature send error"** because the image has no seal; the PlayBook boots anyway, straight to the home screen (pre-activated with default device/Dev Mode password **`password`**).
4. **On the tablet:** Unlock with **`password`**, open Settings → Security → Development Mode on (uses the existing device password `password`), and set Settings → Storage & Sharing → USB Connections → *Connect to Mac*. The tablet appears as `0fca:8013` with a USB network link.
5. **Run the root script:** `python3 PlayBook-root-setup-V3.py --ip 169.254.0.1 --password <pw>`. It needs only Development Mode, not a devuser shell.
6. **Get in and install your key.** The image's `.ssh` folder is root-owned, so a developer-mode key upload always fails ("Unable to open authorized\_keys2"). After step 5, `qconn` runs as root on port 9090, so `python3 QCL.py --host 169.254.0.1 put mykey.pub /accounts/devuser/.ssh/authorized_keys2` installs your key, then `ssh root@169.254.0.1` works. Then apply the [security fixes](#security-problems-in-the-root-image) immediately.
7. **SSH client settings** for the tablet's old sshd: `HostKeyAlgorithms +ssh-rsa`, `PubkeyAcceptedAlgorithms +ssh-rsa`, `KexAlgorithms +diffie-hellman-group14-sha1`, `Ciphers +aes128-ctr`, `MACs +hmac-sha1`. Use `scp -O`.

**After every reboot** root is gone (tethered), and so is Development Mode. Turn Development Mode back on, then re-run step 5. If you replugged the cable, the tablet's address may have changed; check it with `ip -br addr` (the laptop gets `.2` or another address in a /30, the tablet the other one). Development Mode re-pins `169.254.0.1` once enabled.

**Developer-mode key upload (if you need it):** the tablet only accepts RSA keys of **4096 bits or more**, and BerryShell truncates the uploaded key to **720 bytes**. Only a 4096-bit key with **public exponent 3 and no comment** fits both limits. `bb10mt connect` sends the key but then drops the connection, and devuser SSH only runs while that connection stays open; BerryShell's 4-second heartbeat keeps it alive.

## Security problems in the root image

The root image works, but as shipped it leaves the tablet open to anyone on the same network. We fixed everything below within minutes of the first root run, editing the files in `/accounts/devuser` that the root step re-reads on every run, so the fixes persist.

| Problem in V1.4 | Risk | Our fix |
| --- | --- | --- |
| `RLogging.cgi` and `root.sh` start `qconn port=9090` as root | qconn has no authentication: anyone on the Wi-Fi gets a root shell | Removed both lines. Only `QCL.py` uses it; BerryShell uses the password-protected port 4455 |
| `sshd_config`: `PermitRootLogin yes`, `PasswordAuthentication yes`, `PermitEmptyPasswords yes` | Password and empty-password root logins over every interface | `PermitRootLogin without-password`, `PasswordAuthentication no`, `PermitEmptyPasswords no` |
| `.ssh/authorized_keys2` holds a third party's key (`from="169.254.0.2"`) | Someone else's key on your tablet | Replaced with your own key |
| Every root-kit script is mode 777 | Any app can edit what later runs as root | `chmod -R go-w` on the kit |
| `sshd-watchdog.sh` polls every 1 s (its comment says 10) | Battery drain | `sleep 10`; start it with `on -d` (no `nohup` on the PlayBook) |
| OTA, push, DCS and EULA URLs and the ad server point at `service.waitberry.com` | The tablet contacts a third-party server | Reset through PPS: `sls::https://cs.sl.blackberry.com/cse`, deleted `push`, `push_appid`, `dcs_url`, `eula_url`, official `ad_serving_url` |

After the fixes: port 9090 closed, a password login is answered "Permission denied (publickey)", and only our key gets root.

## Removing apps and setting the home screen

**Uninstalling** works through the Development Mode installer at `https://<tablet>/cgi-bin/appInstaller.cgi`, using the same login as the root script and the command `Uninstall` with `package_name` and `package_id`. Two traps:

- The `package_id` must use `-` where the folder name has `.` (`gYABgPG-Su8Azx…`, not `gYABgPG.Su8Azx…`). With a dot, the reply sometimes reads `result::success` while **nothing is removed**. Check `/apps` afterwards.
- Each login triggers a password prompt on the tablet. Do all actions in one session to get one prompt.

We removed App World, Music Store, PressReader, Weather, Print To Go, Accessories Store, Help and all 14 BlackBerry Bridge items. Adobe Reader, Docs To Go and AirTunes (the Music app) stay.

**Layout** is rebuilt from two plain-text defaults whenever the launcher's cache is missing:

- `/var/etc/default_order`: the grid, one `app-id,0` per line.
- `/var/etc/default_dock`: the top row, one `app-id` per line.

To change them: `slay -9` the launcher (a normal stop saves its old layout over yours), write both files, delete `catstate` and `core.all` in `/accounts/1000/appdata/sys.navigator/data/`, then relaunch with `on -d launcher-secure -U 89:0 -m 970 -t 4 -p / -v -b sys.navigator`. Settings is the status-bar gear, not an app, so it cannot go in the dock.

## Android apps (stock 2.3.3 layer)

The stock PlayBook runtime is Android 2.3.3 (API 10) and runs **Java code only**. Any APK with native libraries (`lib/*.so`) fails under stock 2.3.3. *(Later solved: we ported BB10's full Android 4.3 runtime with ARMv7 native NDK support and Ducati hardware video decode to the PlayBook; see [../android-runtime/README.md](../android-runtime/README.md).)*

**Converting on Linux** with BlackBerry's [Command Line Tools 1.6.1](https://archive.org/details/android-apps-for-blackberry-tablet) (`apk2bar`):

1. Java 8, e.g. `mise x java@temurin-8 -- …`.
2. An Android SDK folder holding `build-tools/23.0.3/{aapt,dexdump}` (Google's `build-tools_r23.0.3-linux.zip`, SHA-1 `368f2600…`). Those binaries are 32-bit, so they need lib32 glibc, zlib and gcc-libs.
3. `ANDROID_HOME=<sdk> apk2bar app.apk -t bars -os 2.1`. The `-os 2.1` matters: without it, apps targeting newer Android get marked as BB10-only.

**Installing** the unsigned `.bar` works through the same `appInstaller.cgi` with command `Install` and the file as a multipart upload. Psyden's patched installer accepts unsigned packages. BlackBerry's Java `blackberry-deploy` fails with "peer not authenticated" against the tablet's old TLS.

**Runtime bug in the root image:** V1.4 sets every file in `sys.android*` to 777 (504 files, normally 640/555/750), so the Android runtime crashes in a loop. Restoring the official modes (`playbook/scripts/android-perms-fix.sh`) fixes it while keeping `native/scripts/` and `start-android-core.sh` at `0777` so tethered re-root keeps working.

## What we learned

| Finding | Why it matters |
| --- | --- |
| The PlayBook bootrom (5.27, 2011) boots images whose signature trailer is rejected | bb10mt's "Signature send error" on seal-less images is harmless here, unlike on BB10 phones |
| Psyden's image changes only the user partition; system partitions match official | Official 2.1.0.1917 is a full recovery path |
| Development Mode turns off on every reboot | The root script then fails with "Path traversal failed"; the real reply is "Device is not in the Development Mode" |
| Developer key upload needs RSA ≥ 4096 bits; BerryShell sends at most 720 bytes | Only a 4096-bit key with exponent 3 and no comment works |
| Devuser SSH only lives while the qconn "door" on 4455 is held open | `bb10mt connect` drops it; use a heartbeat |
| `.ssh` in the root image is root-owned | A devuser shell is impossible before root; get in via the root step |
| Uninstall IDs need `-` instead of `.` | Otherwise `result::success` can be a no-op |
| Layout lives in `/var/etc/default_order` and `default_dock` | Editable, but only with the launcher hard-killed |
| Root image makes the Android runtime 777 | Breaks Android; restore official modes |
| System TLS is OpenSSL 1.0.0e (`libssl.so.2`/`libcrypto.so.2`), used by libcurl 7.21.3 and WebKit | No TLS 1.2 (reason modern HTTPS fails on stock Browser) |
| The 2.1.0 Native SDK (gcc 4.4.2) runs on 64-bit Linux with lib32 libraries and patchelf `--no-sort` | Building for the PlayBook from Linux is possible |
| QNX `ln -sP` links live in memory | Overlays vanish on reboot (built-in undo) |

## Resolution of initial bring-up issues

Every blocker from the Oct 2 bring-up was subsequently resolved and automated in `playbook/scripts/setup-playbook.sh`:

- **Browser / Clock / Setup crashes:** Caused by removing `sys.bbbridge` (required by Browser), missing `umask 002` / `PPSDIR=/pps` in `restart-launcher.sh`, and `/dev/airfork` ownership (`chown 89:0`) after restarting AIR. All fixed in [../root-kit-hardening.diff](../root-kit-hardening.diff) and [../scripts/tls-switch.sh](../scripts/tls-switch.sh).
- **Stock Browser OpenSSL 1.0.2u TLS 1.2 upgrade:** Works cleanly as a RAM-only `ln -sPf` overlay (`/var/tls102/`) applied before restarting `adl -airfork` (`playbook/openssl/build.sh` + `playbook/scripts/tls-switch.sh`), unlocking TLS 1.2 + 236 CAs.
- **Modern web & native Android apps:** Solved via native **AL Browser** ([../../common/al-browser/](../../common/al-browser/), WPE WebKit 2.36.8 + OpenSSL 3.5.0 TLS 1.3) and our full **Android 4.3 runtime port** ([../android-runtime/](../android-runtime/README.md)) running VLC 3.7.1, KOReader v2026.07.1, Open Camera 1.53.1, and Chroma Doze 4.4.

Full root-cause details for every fix live in [engineering-notes.md](engineering-notes.md).

## References and credits

- [Psyden: PlayBook latest root (V1.4)](https://archive.org/details/PlayBook-ROOT-patch) and [Downgrade and root (Dec 2025)](https://archive.org/details/playbook-root-downgrade-1.0), including the official images.
- [bb10mt](https://github.com/bb10root/bb10mt) and the research at [bb10.root.sx](https://bb10.root.sx) by Oleksandr.
- [BlackBerry Native SDK for Tablet OS](https://archive.org/details/native-sdk-for-blackberry-tablet) (2.1.0 Linux installer, MD5 `933c13c9…`) and [Psyden's GCC 9.3 PlayBook toolchain](https://github.com/Psyden57/BB-PlayBook-gcc-9.3.0).
- [BlackBerry Android tools for the PlayBook](https://archive.org/details/android-apps-for-blackberry-tablet) (Command Line Tools 1.6.1).
- [OpenSSL 1.0.2u](https://www.openssl.org/source/old/1.0.2/) (SHA-256 `ecd0c6ff…`).
- Companion write-up for BB10 phones: [Flashing Stock BB10 Firmware from Linux](../../leap/notes/flashing-bb10-from-linux.md).
