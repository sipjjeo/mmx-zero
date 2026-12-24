# Application Store Publish Record

Portal: <https://dev.cardputer.cc/#/upload>

## Package

- Debian package path: `out/mmxzero_1.2.0_arm64.deb`
- Package: `mmxzero`
- Version: `1.2.0`
- Architecture: `arm64`
- Maintainer: Michael He <sipjjeo@users.noreply.github.com>
- APPLaunch desktop path: `/usr/share/APPLaunch/applications/mmxzero.desktop`
- Executable path: `/usr/share/APPLaunch/bin/run-mmxzero` → `/usr/share/APPLaunch/bin/mmxzero`
- Icon: `/usr/share/APPLaunch/share/images/mmxzero.png`

## Source and Ownership

- Public source repository: TODO (not created/uploaded by this task)
- Build: `make arm` (ziglang aarch64-linux-gnu.2.28, static libc++, needs only libc/libm/libpthread/libdl)
- Packaging: `sh tools/build_deb.sh`

## Listing

- Application name: MMX-Zero / MMX 额度站
- Summary (≤80 chars): AI 额度监控 · 自选股 · 9 轴指南针 / AR HUD · ECO-Zero 节能
- Description: see `app-builder.json` → `store.description`
- Categories: Utility;System

## Assets

- 256 x 256 icon: `assets/mmxzero.png` (packaged as `share/images/mmxzero.png`)
- Screenshot 1 (320×170): `store/screenshots/01-home.png`
- Screenshot 2 (320×170): `store/screenshots/02-imu-live.png`
- Screenshot 3 (320×170): `store/screenshots/03-compass.png`
- Screenshot 4 (320×170): `store/screenshots/04-hud.png`
- NOTE: screenshots are from the x86 host build with `--demo`/SIM data (marked SIM/DEMO in UI); real-device screenshots TODO.

## Preflight

- [x] `.deb` exists and can be parsed by `dpkg-deb -I/-c`.
- [x] Control fields contain Package, Version, Architecture, Maintainer.
- [x] Architecture arm64; ELF aarch64, max GLIBC 2.27, no libstdc++/libcurl link dependency (dlopen libcurl).
- [x] APPLaunch `.desktop` (Name/Exec/Icon, Terminal=false), executable wrapper, PNG icon inside package.
- [ ] Real-device launch / icon / keyboard / Esc / force-exit verification (no CardputerZero connected in build env).
- [ ] Listing copy and categories reviewed.
- [x] Four 320×170 screenshots exist (host demo data, not final store shots).
- [x] No credentials embedded (config.json created on device via Web portal).
- [ ] User explicit approval to submit to Store (NOT requested; not submitted).

## Submission Result

- Status: `not submitted`
- Submitted at: TODO
- Portal message: TODO
