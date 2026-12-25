# Application Store Publish Record

Portal: <https://dev.cardputer.cc/#/upload>

## Package

- Debian package path: `out/mmxzero_1.3.1_arm64.deb`
- Package: `mmxzero`
- Version: `1.3.1`
- Architecture: `arm64`
- Maintainer: Michael He <sipjjeo@users.noreply.github.com>
- APPLaunch desktop path: `/usr/share/APPLaunch/applications/mmxzero.desktop`
- Executable path: `/usr/share/APPLaunch/bin/run-mmxzero` → `/usr/share/APPLaunch/bin/mmxzero`
- Icon: `/usr/share/APPLaunch/share/images/mmxzero.png`

## Source and Ownership

- Public source repository: https://github.com/sipjjeo/mmx-zero
- Build: `make arm` (ziglang aarch64-linux-gnu.2.28, static libc++, needs only libc/libm/libpthread/libdl)
- Packaging: `sh tools/build_deb.sh`

## Listing

- Application name: MMX-Zero / MMX 额度站
- Store share code: `MMXZ`
- Categories: `AI`, `System Tools`
- Summary (≤80 chars): AI 额度监控 · 自选股 · 9 轴指南针 / AR HUD · ECO-Zero 节能
- Description: see `app-builder.json` → `store.description`
- Categories: Utility;System

## Assets

- 256 x 256 icon: `assets/mmxzero.png` (packaged as `share/images/mmxzero.png`)
- Screenshot 1 (320×170): `store/screenshots/01-home.png` — 真机抓帧
- Screenshot 2 (320×170): `store/screenshots/02-stocks.png` — 真机抓帧
- Screenshot 3 (320×170): `store/screenshots/03-compass.png` — 真机抓帧
- Screenshot 4 (320×170): `store/screenshots/04-hud.png` — 真机抓帧（AR 琥珀影调）
- Demo video: `MMX-ZERO.mp4` → Release v1.3.1 附件，镜头注释见 `docs/VIDEO.md`

## Preflight

- [x] `.deb` exists and can be parsed by `dpkg-deb -I/-c`.
- [x] Control fields contain Package, Version, Architecture, Maintainer.
- [x] Architecture arm64; ELF aarch64, max GLIBC 2.27, no libstdc++/libcurl link dependency (dlopen libcurl).
- [x] APPLaunch `.desktop` (Name/Exec/Icon, Terminal=false), executable wrapper, PNG icon inside package.
- [x] Real-device install + launch + four screens captured on 192.168.3.51 (v1.3.1).
- [x] `prepublish_check.py` strict preflight passed.
- [x] Listing copy and categories reviewed (AI / System Tools, share_code MMXZ).
- [x] Four 320×170 real-device screenshots.
- [x] No credentials embedded (config.json created on device via Web portal).
- [ ] User explicit approval to submit to Store (NOT requested; not submitted).

## Submission Result

- Status: `not submitted`
- Submitted at: TODO
- Portal message: TODO
