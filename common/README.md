# Shared by both devices

| File | What |
| --- | --- |
| `51-blackberry.rules` | udev rule so a normal user can reach BlackBerry USB devices (vendor `0fca`). Copy to `/etc/udev/rules.d/`, then `sudo udevadm control --reload`. |
| `al_inspect.py` | Read-only splitter for BlackBerry autoloader `.exe` files: finds the end of the Windows `cap.exe` stub and writes out each `.signed` payload. `python3 al_inspect.py <autoloader.exe> <out-dir>` |
| `bb10mt-leap-support.patch` | Our change to [bb10mt](https://github.com/bb10root/bb10mt): maps the Leap's hardware ID `06002e0a` to `LDR_29` (now upstream in `bb10mt` commit `d45b66b`), and adds `docs/LINUX.md`. Apply with `git am` on a clone of bb10mt. |
| `bb10mt-PR_BODY.md` | Write-up of that change for an upstream pull request. |
| `root-methods.md` | Comparison of PlayBook vs. Leap rooting and persistence mechanics (including tested PlayBook persistence results). |

## Catching the bootloader (both devices)

bb10mt has to be listening before the device's bootrom appears, because the bootrom only waits a few seconds:

1. Start the bb10mt command (`info` or `flash`).
2. Unplug the device and power it off fully.
3. Plug it back in while it is off. It shows up as USB `0fca:0001`, and bb10mt connects.

The PlayBook's ID (`06001a06`) is already in bb10mt's loader table. The Leap's (`06002e0a`) was added upstream in `bb10mt` commit `d45b66b` (Oct 2026); older binaries such as `v3root.zip` still need `06002e0a=LDR_29` added to `bb10mt.ini`. Upstream `bb10mt` commit `6d130b9` also added OS-to-bootrom reboot support.
