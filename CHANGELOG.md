# Changelog

本项目遵循语义化版本；包名 `mmxzero`，版本号在 `src/app.h`、`tools/build_deb.sh`、`app-builder.json` 三处保持一致。

## v1.3.1 — 2026-12-25 🏪 上架 CardputerZero AppStore

### Fixed
- **首页窗口卡重置倒计时压字**：5H 与「周」两条 `重置 xx天xx时` 长文案在 320px 宽度下互相覆盖。改为环下方极短的 `剩 3天 / 剩 9时` 单段文案（`fmtDurShort`），并对不合理的 `resetAt` 兜底成 `--`。
- `tools/build_deb.sh` 的 `Homepage` 指向旧仓库，改为 `sipjjeo/mmx-zero`。

### Added
- **Application Store 元数据**：补齐 `share_code: MMXZ`、`source_repo`、`author.github`，分类改为商店枚举 `AI` / `System Tools`，图标路径改为 `assets/mmxzero.png`，4 张**真机 320×170 截图**（首页 / 自选股 / 指南针 / AR HUD）。
- `docs/VIDEO.md`：实机演示视频的镜头注释与观看入口。

### Verified
- `prepublish_check.py` 严格预检通过（`.desktop` / 图标 / 截图尺寸 / control 字段 / arm64）。
- 真机 192.168.3.51：`dpkg -i` 覆盖安装 1.3.0 → 1.3.1，`APPLaunch.service` active；四屏均可经 `POST /api/screen` 切换并用 `/dev/fb0` 抓帧。

## v1.3.0 — 2026-12-24 🛩️ 实景 AR 大改版

### Added
- **5 档影调**：自然彩色 / 琥珀 P43 / 夜视 NVG / 冷蓝 LLLTV / 白热 WHT，画面与 HUD 同色系联动；`G` 键循环，后台 `camGrade` 可设。
- **HUD 数据列**：G / VS / SLP / HDG / MAG / FOV，加侧滑球、四角组合器框、磁异常告警条、帧率读数。
- **半透明绘制能力**：`gfx` 全局 alpha + 每像素暗描边（`gfxSetShadow`）。
- 后台新增 `camGrade`、`camFov` 字段与设置项；非法值返回带中文提示的 400。
- 设备侧自检：`--arshot`（AR 抓帧 + 持续帧率探针）。

### Changed
- **视野**：IMX219 由 640×480 只读 39% 窗口，改为全画幅 `--mode 1640:1232` → 640×480，视野 100%。
- **HUD 重写**：方位带、共形俯仰梯 ±30°、坡度尺、端钩地平线、水线符号，替换旧版简易姿态条。
- **亮度**：视频层恢复全亮（不再压暗 25%），曝光 `--ev 0.35`，色调 LUT gamma 0.86；暗角 0.30→0.17。
- **性能**：混合改 565 空间单次 `>>8`；无压暗走 `memcpy`；环形缓冲 3→2 帧（丢积压取最新帧）；AR 页绘制 32ms、菜单 20ms；采集请求 30fps，实测稳定 **25 fps**。
- 默认组合器墨色改为 P43 绿（可在后台切琥珀）。

### Fixed
- `config.cpp` 把 `camGrade` 夹在 0..2，导致 3/4 被静默压回夜视（白热主题失效）。
- HUD 自写裁剪逻辑区间反向，导致线条被整段丢弃（只剩标签）。
- 单色影调下 HUD 与画面同亮度造成层次缺失 → 单色档压暗视频约 13% 并将 HUD 提亮。

## v1.2.0

- AR 画面 180° 倒置修正（`camRot180`，YUV420 色度对齐旋转）；新增 `camMirrorH`。
- HUD 姿态改到相机坐标系（固定 `imuMount=1`，Mahony 四元数算 roll/pitch，BMM150 做倾斜补偿航向），正立时 roll≈+0.7°、pitch≈-0.3°。
- 熄屏空闲时间可配（`ecoIdleSec`，默认 240s）；AR/HUD 页常亮，运动/按键/后台操作计为活动。

## v1.1.0

- 后台 `portal.cpp` 重写：每连接独立线程、keep-alive / chunked、REST API、单页后台、PTY Web 终端。

## v1.0.3 / v1.0.2 / v1.0.1

- 相机管道 EBADF 修复、磁力计污染姿态修复、文案与截断修复；见 `docs/DEVLOG.md`。