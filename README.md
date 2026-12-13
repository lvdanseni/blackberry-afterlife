# BlackBerry Afterlife: PlayBook and Leap on Linux, in 2026

BlackBerry shut down its servers on 4 January 2022. Anything with a cloud dependency stopped working: app stores, setup wizards, BlackBerry ID, news and weather apps. The hardware is still good. This repo is a research and tinkering log for two of these devices: getting them flashed, rooted and useful again **from Linux only**, removing the dead apps, and modernizing what can be modernized.

| Device | OS | What we did | Details |
| --- | --- | --- | --- |
| **BlackBerry PlayBook** (2011 tablet, Wi-Fi 32 GB) | Tablet OS 2.1.0.1917 (QNX) | Flashed and rooted from Linux, hardened the root image, removed 20 dead apps, upgraded stock Browser TLS 1.2 + CAs, ported **PB Browser** (WPE WebKit 2.36.8, TLS 1.3 + ML-KEM), and ported **BB10's Android 4.3 runtime** with ARMv7 NDK apps and 5-codec Ducati hardware video decode | [playbook/](playbook/README.md) |
| **BlackBerry Leap** STR100-2 (2015 phone) | BB10 10.3.3.3216 (QNX) | Flashed stock firmware from Linux (earlier public research said this bricks the phone), rooted with a debloated setup-skipping image, fixed an AutoRoot bug that broke all Android apps, hardened AutoRoot v3 (self-detaching `btool`, USB-only `sshd` via `ifwatchd`, dead-daemon & migration-log cleanup), and upgraded Android 4.3 with 2026 Mozilla CAs + TLS 1.2/ECDHE-GCM | [leap/](leap/README.md) |

## What works on each device

| | PlayBook | Leap |
| --- | --- | --- |
| Flash from Linux with `bb10mt` | Yes | Yes |
| Root | Yes, tethered: re-run after every reboot | Yes, persistent |
| Dead cloud apps removed | 20 apps (App World, Bridge, PressReader, Weather…) | Done by the AutoRoot image |
| Web browsing on modern HTTPS sites | **3 working browsers:** PB Browser (WPE WebKit 2.36.8, TLS 1.3 + ML-KEM), upgraded stock Browser (OpenSSL 1.0.2u TLS 1.2 + 201 CAs), and Android 4.3 Browser (TLS 1.2 + 236 CAs) | Not needed: Firefox runs |
| Android runtime | **4.3** (API 18) ported from BB10 (replaces stock 2.3.3), native ARMv7 NDK code + 5-codec Ducati HW video decode | **4.3** (API 18), native ARMv7 code + TLS 1.2/ECDHE-GCM + 236 Mozilla 2026 CAs |
| Android apps confirmed working | VLC 3.7.1 (720p/1080p HW decode), Chroma Doze 4.4, Android Browser/Camera/Sound Recorder, PBLauncher | Firefox 68, VLC 3.7.1, Open Camera 1.53.1, Chroma Doze 4.4 |

## No Windows at any step

BlackBerry's only official flasher is `cap.exe`, a Windows program. Every firmware download ("autoloader") is a `.exe`: that program with the firmware images appended. **We never run it.** Our `common/al_inspect.py` (or `bb10mt split`) cuts the images out of the `.exe` on Linux, and the open-source [bb10mt](https://github.com/bb10root/bb10mt) flashes them over USB.

- **PlayBook:** Psyden's guides already included Linux bb10mt instructions. We confirmed they work and documented the missing pieces: the key format the tablet accepts, Development Mode switching off at each reboot, and why the "Signature send error" is harmless.
- **Leap:** here the outcome was genuinely uncertain. The most detailed public research ([stanw47](https://github.com/stanw47/Blackberry-Research)) saw bb10mt flashes end in a "red-blink" brick and concluded the Windows tool was indispensable. bb10mt also didn't know the Leap's hardware ID. We added the ID (since merged upstream in bb10mt commit `d45b66b`, Oct 2026) and worked out the plug-in order. We also found the red-blink cases came from modified OS images. Signed stock firmware, and an AutoRoot image that changes only the user partition, both flashed and booted from Linux. As far as we could find, this hadn't been documented before.

## Where the two devices overlap

Both run QNX and share BlackBerry's flashing protocol, so these parts are common:

- **The flasher.** Both are flashed with [bb10mt](https://github.com/bb10root/bb10mt), using the same Linux setup (udev rule, libfuse2) and the same "start the listener first, then plug in" trick to catch the bootloader. See [common/](common/).
- **Firmware formats.** Both use the same autoloader and `.signed` image layout (`common/al_inspect.py` reads them).
- **Rooting mechanics.** Both devices hijack the Android runtime's `start-android-core.sh`, but BB10 has a user-partition boot hook while PlayBook Tablet OS 2.1 does not. See [common/root-methods.md](common/root-methods.md).
- **Android runtimes.** We ported the Leap's BB10 10.3.3 Android 4.3 runtime onto the PlayBook using clean-room QNX shims, relocation patches, a 5-codec OMAP4430 IVA-HD Ducati hardware video decoder plugin, Camera/GPS/Bluetooth/Audio HAL bridges, a PlayBook-styled home launcher (**PBLauncher**), and one-tap launch from the Home Screen. See [playbook/android-runtime/README.md](playbook/android-runtime/README.md) and [playbook/notes/engineering-notes.md](playbook/notes/engineering-notes.md).

Everything else is device-specific, which is why each device has its own folder.

## Layout

```
common/      shared: bb10mt Leap patch + upstream PR text, udev rule, autoloader splitter,
             root-methods comparison
leap/        README, AutoRoot v3 fix (patch), hardening/CA/TLS 1.2/health scripts (scripts/, src/),
             full flashing write-up in notes/
playbook/    README, Android 4.3 port (android-runtime/), PB Browser (webkit/), OpenSSL 1.0.2u,
             root-kit hardening patch, helper scripts, engineering notes and session logs (notes/)
```

The repo holds only our own work. Firmware, toolkits, SDKs and anything else large or third-party is listed in `.gitignore`, and each device README says where to download it and how to rebuild everything we built.

## Ground rules we followed

- **Linux only.** No Windows, VM or Wine at any step.
- **Check hashes** of every download against the values in the READMEs.
- **Flashing wipes the device.** Both devices stayed recoverable throughout: the bootloader sits below the OS and can always be reflashed.

## License and disclaimer

Our own scripts and write-ups are under the [MIT License](LICENSE). Patches to other projects carry those projects' licenses: `common/bb10mt-leap-support.patch` is GPL-3.0 like bb10mt, and `playbook/webkit/patches/` follow WebKit's LGPL-2.1/BSD licenses.

This repo contains no BlackBerry firmware or software. It is an independent hobby project, not affiliated with or endorsed by BlackBerry Limited. "BlackBerry", "PlayBook" and "Leap" are its trademarks, used here only to name the devices. Flashing and rooting erase your device and can leave it unusable. You do this at your own risk.

## Credits

- [bb10mt](https://github.com/bb10root/bb10mt) and AutoRoot v3 by the [bb10.root.sx](https://bb10.root.sx) team.
- PlayBook root image, root scripts and GCC 9.3 toolchain by [Psyden](https://archive.org/details/PlayBook-ROOT-patch) ([toolchain](https://github.com/Psyden57/BB-PlayBook-gcc-9.3.0)).
- [stanw47/Blackberry-Research](https://github.com/stanw47/Blackberry-Research) for earlier BB10 flashing research.
- Firmware archived by the Internet Archive community.
