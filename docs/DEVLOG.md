# MMX-Zero for CardputerZero

Native fbdev/evdev (C++17, 320×170 RGB565) port of the StickS3 AI quota monitor firmware v0.5.1,
extended with ECO-Zero power management, 9-axis IMU (BMI270 + optional BMM150) and an iOS-style
compass + conformal aircraft HUD with IMX219 camera AR background (libcamera / rpicam-vid).

## Build

- Host (for screenshots / logic tests): `make host` (g++, needs libdl)
- Arm64 device: `make arm` — uses `python3 -m ziglang` (zig 0.17.1) targeting `aarch64-linux-gnu.2.28`; only needs libc/libm/libpthread/libdl on device; libcurl is `dlopen`ed at runtime (`libcurl.so.4` or `/usr/bin/curl` fallback).
- Package: `sh tools/build_deb.sh` → `out/mmxzero_1.0.2_arm64.deb`

## Install on CardputerZero

```sh
scp out/mmxzero_1.0.2_arm64.deb pi@<zero-ip>:/tmp/
ssh pi@<zero-ip> 'sudo dpkg -i /tmp/mmxzero_1.0.2_arm64.deb'
# postinst restarts the APPLaunch user service; or manually:
ssh pi@<zero-ip> 'systemctl --user restart APPLaunch.service'
```

Files land in `/usr/share/APPLaunch/{applications/mmxzero.desktop, bin/run-mmxzero, bin/mmxzero, share/images/mmxzero.png}`.

## Data

- Config / calibration: `$HOME/.config/mmxzero/{config.json, imu_cal.json}` (wrapper sets `MMX_HOME`).
- Web portal: `http://<device-ip>:8080/` — PIN is shown on device screen (系统 → Web 门户 or press `W`), random each launch. Add/remove AI accounts and watchlist there.
- Supported providers: minimax (5H/week window percent API or pay-as-you-go `sk-api-` balance), deepseek, kimi, siliconflow, openrouter; doubao saves key only.
- Stocks: Tencent `qt.gtimg.cn` quotes + minute sparkline.

## Keys

`TAB` next module · `▲▼◀▶` navigate / IMU sub-pages (实时→指南针→HUD→姿态→校准→手势) · `ENTER` open / start calibration / toggle gesture · `ESC` short = back, long (700ms) = exit
`I` IMU · `O` ECO page · `E` ECO on/off · `T` cycle theme · `S` simulate shake→theme · `Z` ECO demo cycle · `R` refresh · `W` portal · `C`/`H` camera AR · `M` mag-anomaly demo · `G` HUD color · `B` level-horizon bias · `1`-`6` theme.

## v1.0.3 fixes

- **HUD AR camera (IMX219) works on device**: `startProc()` read from the pipe's *write* end (EBADF errno 9 on every poll); it now closes the write end in the parent and reads from `pfd[0]` (read end), child stdout = write end, stdin/stderr = `/dev/null`. `--camtest` passes (first 320x240 YUV420 frame in ~5 s, cropped to 320x170) and the HUD page shows the live camera background after `C`.
- **IMU attitude no longer polluted by magnetometer**: BMM150 on this unit has a large hard-iron offset (~85 µT raw vs ~50 µT earth field); feeding it into Mahony tilted roll/pitch (e.g. pitch 61.9° vs 44° from accel). Attitude is now a 6-axis (accel + gyro) Mahony filter; yaw/heading is computed separately from the tilt-compensated magnetometer vector, so raw mag noise can't disturb roll/pitch. `--imutest` roll/pitch now agree with the accelerometer reading.
- UI wording/length: 姿态 footer says `6轴姿态 Mahony · 磁航向独立`; ECO battery line shortened (`电池 51% 3.71V -282mA 41°C`) so it is not truncated; 系统 footer shortened to `HW 0x06 · BMI270+BMM150`.
- Real-device verification (evdev key injection, framebuffer dumps): home (theme stays fixed without shaking), IMU live/compass/HUD/attitude/calibration/gesture, ECO, system, Web portal (WiFi SSID + URL + PIN), theme overlay, HUD with live camera.

## v1.0.2 fixes

- **9-axis units**: bmi270 exposes one shared `in_accel_scale` / `in_anglvel_scale` (not per-axis `*_x_scale`); the app now falls back to the shared attribute and converts m/s² → g, rad/s → °/s, bmm150 Gauss → µT, and `(raw+offset)*scale/1000` for temperature. Before this fix raw counts (~3300) were read as g, so `|a|` was always above the shake threshold and the theme kept switching by itself.
- **Shake-to-theme**: requires `|a| > threshold` **and** gravity high-pass dynamic accel **and** gyro > 100 °/s, on ≥2 samples inside 0.6 s, after a 2 s settle window, then 1.8 s cooldown. Only fires on the home screen, and the ON/OFF toggle (IMU → 手势 / 系统页) is persisted as `shakeEnabled` in config.json.
- **CardputerZero WiFi (STA, no AP portal)**: the app never creates a hotspot or WiFi config — it reuses the OS connection. Top bar shows a WiFi indicator, 系统页 shows SSID / IP / 门户在线状态, 门户页 shows WiFi SSID + URL and drops the old "AP 热点兜底" placeholder. Portal (port 8080, PIN) serves the LAN, adds a "立即刷新额度与行情" button and `/api/status` JSON (`ip`, `wifiUp`, `ssid`, version, counts), redirects keep the PIN so phone browsers don't re-prompt.
- **Auto refresh**: main loop polls every `pollSec` (default 60 s), retries every 15 s after a failed round, and refreshes immediately when wlan0 comes back up. Startup fetch happens without pressing `R`.

## Implemented / honest limits

- IMU: reads IIO sysfs (`bmi*` accel+gyro, `bmm*` magn) with unit conversion, Mahony 6-axis attitude (accel + gyro) with heading computed directly from the tilt-compensated BMM150 vector (heading N/A without magnetometer), robust shake detect (accel + high-pass + gyro double-confirm, 2 hits / 0.6 s, 1.8 s cooldown, home screen only), 3-step calibration (gyro bias / accel zero / mag hard-iron min-max) saved to `imu_cal.json`. If no IIO device is found or `--sim` is passed, clearly-labelled SIM data is shown.
- HUD: gnomonic boresight projection of world directions (R_b2nᵀ · n) → true conformal geometry; horizon + pitch ladder ±30°, roll scale arc, fixed aircraft symbol, absolute-heading tape (N/E/S/W + 10° labels), G, slip ball, relative-heading warning when no magnetometer or magnetic anomaly. Camera background uses IMX219 via rpicam-vid (I420 320×240 → centre crop 320×170).
- ECO-Zero: writes only the backlight (ACTIVE/ECO/DOZE/HIBERNATE); fb blank/cpufreq/RTC wakealarm/suspend are probed and reported as unsupported for the user session, SUSPEND never suspends. Auto policy: 15s idle → DOZE, charging → ACTIVE, 23:00–07:00 (Beijing) non-trading → HIBERNATE, 2.5s debounce, any key wakes. All fields degrade gracefully when sysfs nodes are missing.
- Gesture flags other than shake are marked 规划中 (not implemented).
- `--demo` fills demo data for screenshots; not used in normal launch. Screenshots in `store/screenshots` are from the host build with demo/SIM data.

## Test modes

- `./build/mmxzero-host --fb none --shots <dir>` — render all 16 screens to PPM (320×170).
- `./build/mmxzero-host --fb none --keytest <dir>` — feed real key codes through the UI handler and snapshot transitions.
- `./build/mmxzero-* --imutest` — 3 s live IIO sample: prints accel/gyro/mag (body frame), roll/pitch/yaw/heading, steps, sampling rates.
- `./build/mmxzero-* --fb none --camtest /tmp/cam.ppm` — starts rpicam-vid, waits for the first IMX219 frame, dumps the 320×170 crop.
