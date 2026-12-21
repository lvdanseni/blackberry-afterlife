# Project Rules for AI Agents (`blackberry-afterlife`)

These standing rules apply to all work in this repository.

## 1. Audit our existing solution before borrowing from external projects
When reviewing or drawing inspiration from another repository or community tool:
- **Check what our repo already solves first** (read our existing `README.md`, `scripts/`, and `notes/` for both `leap/` and `playbook/`).
- Never blindly adopt, recommend, or bolt on an external mechanism where we already have a working approach without first comparing the two side by side for conflicts, regressions, maintenance burden, and real-world reliability.
- Prefer the most turnkey, flexible, stable, and performant solution overall, and clearly state where our existing solution is already better.
- Never run unverified third-party code on the developer's host machine.

## 2. Proprietary firmware & SDK compliance
- **Never auto-download proprietary BlackBerry firmware, autoloaders, OS images, or proprietary SDK installers** in repo scripts, and never hardcode direct download links to proprietary binaries.
- Only auto-download open-source components we have a proper license to fetch (e.g., our own prebuilt open-source releases, upstream open-source tarballs, or Psyden57's open-source GCC toolchain).
- For proprietary files, document where the user can obtain them manually (e.g., an Internet Archive collection page) and have scripts detect whether the user has already placed the file in the expected untracked folder, verifying its checksum before proceeding.

## 3. Device testing discipline
- **One browser instance at a time on PlayBook:** Always close any running `al-browser`, `WPEWebProcess`, and `WPENetworkProcess` before running automated browser tests so two browser instances never compete for the PlayBook's 1 GB RAM.
- Clean up `/var/tmp` test directories and stray processes when finished.
- Verify rendered UI and video output visually (not just exit codes or DOM flags), and check logs (`[ducati]`, GStreamer warnings, JS console errors) for anomalies.

## 4. Repo hygiene
- No personal details (emails, home paths, private IPs, credentials) in tracked files; use the GitHub noreply email for commits.
- No em dashes anywhere (docs, comments, UI strings, commit messages).
- Keep commits local until the user asks to push or publish a release.
