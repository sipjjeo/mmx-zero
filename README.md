<div align="center">

<img src="docs/cover.png" alt="MMX-Zero · CardputerZero 掌上终端" width="100%" />

# MMX-Zero 🛩️

**跑在 M5Stack CardputerZero 上的原生 C++ 掌上终端**
AI 额度站 · 股票行情 · 九轴指南针 · 战斗机风格 AR 飞行 HUD

![version](https://img.shields.io/badge/version-1.3.0-3ef28a?style=flat-square)
![platform](https://img.shields.io/badge/platform-CardputerZero%20%2F%20aarch64-2ea043?style=flat-square)
![fb](https://img.shields.io/badge/framebuffer-320%C3%97170%20RGB565-1f6feb?style=flat-square)
![fps](https://img.shields.io/badge/AR%20HUD-25%20fps-f0b429?style=flat-square)
![c++](https://img.shields.io/badge/C%2B%2B-17-00599c?style=flat-square)
![deb](https://img.shields.io/badge/package-.deb%20arm64-cb3837?style=flat-square)

</div>

> 🎯 **一句话**：一台手掌大的 Linux 终端，屏幕里同时塞进了「AI 额度余额」「股票分时」「9 轴姿态」，再加一层**半透明战斗机 HUD 的实景 AR 取景器**。

---

## ✨ 它到底能干什么

| | 功能 | 说明 |
|---|---|---|
| 💳 | **AI 额度站** | MiniMax / DeepSeek / Kimi / SiliconFlow / OpenRouter 多账号轮询，余额与用量窗口一眼看清 |
| 📈 | **股票行情** | 腾讯行情接口，自选股 + 分时迷你曲线，涨跌带提示音 |
| 🧭 | **九轴姿态** | BMI270（加速度+陀螺）+ BMM150（磁力计），Mahony 姿态解算 → iOS 风格指南针 |
| 🛩️ | **AR 飞行 HUD** | IMX219 全画幅实景 + 共形俯仰梯 / 方位带 / 数据列，**半透明读数不挡画面** |
| 🌗 | **5 档影调** | 自然彩色 / 琥珀 P43 / 夜视 NVG / 冷蓝 LLLTV / 白热 —— 画面与 HUD 同色系 |
| 🔅 | **ECO 节能** | 无人操作自动降亮 → 熄屏，运动 / 按键 / 后台操作都能唤醒，AR 页常亮 |
| 🌐 | **Web 后台** | 设备自带 8080 端口：配置、账号、自选股、截屏、重启，全在浏览器里点 |
| ⌨️ | **PTY 终端** | 后台里直接开一个真 PTY，就是设备的 shell —— 不用 SSH 也能救砖 |

---

## 📸 看一眼

<div align="center">
<img src="docs/cover-immersive.png" alt="实景 AR 取景" width="100%" />
</div>

**AR HUD 五档影调**（真机抓帧，同一场景同一姿态，只换影调）：

<div align="center">
<img src="docs/hud-themes.png" alt="五档影调" width="100%" />
</div>

界面截图（320×170 原生分辨率，无缩放）：

<div align="center">
<img src="docs/screens/01-home.png" width="24%" /> <img src="docs/screens/02-imu-live.png" width="24%" /> <img src="docs/screens/03-compass.png" width="24%" /> <img src="docs/screens/04-hud.png" width="24%" />
</div>

---

## 🚀 装到你的 Zero 上

**方式一：一条命令（推荐）**

```bash
scp dist/mmxzero_1.3.0_arm64.deb pi@<zero-ip>:/tmp/
ssh pi@<zero-ip> 'sudo dpkg -i /tmp/mmxzero_1.3.0_arm64.deb'
```

安装脚本会自动把文件铺到 `/usr/share/APPLaunch/`，并重启 `APPLaunch.service`，回到桌面就能看到 **MMX 额度站** 图标。

**方式二：手动摆放**（无 dpkg 时）

```bash
sudo install -d /usr/share/APPLaunch/{applications,bin,share/images}
sudo cp assets/mmxzero.desktop      /usr/share/APPLaunch/applications/
sudo cp assets/run-mmxzero          /usr/share/APPLaunch/bin/
sudo cp assets/mmxzero.png          /usr/share/APPLaunch/share/images/
sudo cp out/mmxzero-arm64           /usr/share/APPLaunch/bin/mmxzero
sudo systemctl --user restart APPLaunch.service
```

---

## ⌨️ 键位（背下来只要一分钟）

| 键 | 作用 |
|---|---|
| `TAB` | 下一个模块（额度 → 行情 → 系统…） |
| `▲▼◀▶` | 列表导航 / IMU 子页切换（实时 → 指南针 → HUD → 姿态 → 校准 → 手势） |
| `ENTER` | 进入 / 开始校准 / 切换手势开关 |
| `ESC` | 短按返回上一级，**长按 700ms 退出应用** |
| `C` | AR 镜头开 / 关 |
| `F` | 视野档位：STD / WIDE / NAT |
| `G` | 影调循环：彩色 → 琥珀 → 夜视 → 冷蓝 → 白热 |
| `T` | UI 配色主题（6 套） |
| `E` | ECO 节能开关　`R` 立即刷新　`W` 显示后台 PIN |
| `B` | 水平基准微调　`I` IMU 页　`O` ECO 页 |

---

## 🌐 Web 后台

设备开机后同网段访问 `http://<zero-ip>:8080/`，PIN 每次启动随机，显示在设备屏幕上（按 `W`）。

- 🔑 账号：增删 AI 供应商、填 API Key、开关启用
- ⭐ 自选股：`sh600519` / `sz300750` / `hk00700` / `usAAPL` 直接粘
- 🎛 参数：轮询间隔、亮度、ECO 空闲秒数、IMU 校准、AR 视野与影调
- 🖥 运维：一键截屏、重启应用、**PTY 终端**（真 shell）

---

## 🧩 支持的供应商

| 供应商 | 额度口径 |
|---|---|
| MiniMax | 5 小时 / 周窗口百分比，或 `sk-api-` 按量余额 |
| DeepSeek | 余额 |
| Kimi (Moonshot) | 余额 |
| SiliconFlow | 余额 |
| OpenRouter | 余额 / 限额 |
| 豆包 | 仅保存 Key（暂无公开额度接口） |

---

## 🔧 自己编译

```bash
make host     # 本机逻辑/截图版（SDL 无依赖，产物 build/mmxzero-host）
make arm      # 交叉编译 aarch64（zig c++，目标 aarch64-linux-gnu.2.28）
sh tools/build_deb.sh   # 出包 → out/mmxzero_1.3.0_arm64.deb
```

只依赖 libc / libm / libpthread / libdl；`libcurl` 运行时 `dlopen`，找不到时回退调用 `/usr/bin/curl`。

**调试开关**：`--arshot out.ppm`（真机 AR 抓帧）、`--camtest`、`--shots <dir>`、`--sim`、`--no-portal`、`--no-eco`、`--imutest`。

---

## 🗂 目录结构

```
src/            C++17 源码（gfx 帧缓冲 / ui 界面与 HUD / imu / camera / portal / providers / eco）
src/font/       内嵌 CJK 点阵字体（Source Han 派生，避免方块字）
assets/         .desktop、wrapper、图标、postinst/prerm
tools/          打包脚本 build_deb.sh
docs/           封面、影调图、界面截图、开发日志
dist/           预编译 .deb（arm64）
store/          Application Store 上架素材
```

---

---

## 🎬 演示视频

[![MMX-Zero 实机演示](docs/screens/01-home.png)](https://github.com/sipjjeo/mmx-zero/releases/download/v1.3.1/MMX-ZERO.mp4)

▶️ 实机录像（MP4，11.6 MB）：<https://github.com/sipjjeo/mmx-zero/releases/download/v1.3.1/MMX-ZERO.mp4>

镜头注释：

1. **启动器**：APPLaunch 轮播里认出 MMX-Zero 图标，回车进入。
2. **首页**：MiniMax 5H / 周双环额度、节奏与延迟、底部自选股走马灯、右侧快捷键。
3. **自选股**：A 股 / 港股 / 美股四支，分时 sparkline，红涨绿跌。
4. **传感器 → 指南针**：磁航向 / 真航向（含磁偏角）、水平气泡、BMM150 状态。
5. **AR HUD**：摄像头实景 + 航空共形符号；`G` 逐档切影调（自然 / 琥珀 / 夜视 / 冷蓝 / 白热），`F` 切视野 STD / WIDE / NAT。
6. **退出**：短按 `ESC` 逐级返回，长按 700ms 干净退回启动器。

---

## 📝 更新日志

**v1.3.1 — 上架应用商店** 🏪

- 🐛 修掉首页两条重置倒计时在 320px 下压字（改成 `剩 3天` 极短文案）
- 🏪 补齐商店元数据（share_code `MMXZ`、source_repo、AI / System Tools 分类），4 张截图换成真机抓帧
- 🎬 首次收录实机演示视频

**v1.3.0 — 实景 AR 大改版** 🛩️

- 🎥 IMX219 改用全画幅 1640×1232 采集（640×480 输出），视野从 39% 拉满 100%，广角终于像广角
- 🎛 HUD 重写为战斗机式：方位带 + 共形俯仰梯 + 坡度尺 + 数据列（G/VS/SLP/HDG/MAG/FOV）+ 侧滑球 + 组合器框
- 🫧 读数半透明（主笔触 78% / 辅助 60%）+ 每像素暗描边，白墙亮天空上也读得清
- 🌗 新增 5 档影调与配套 HUD 配色，`G` 键即时切换，不重启采集进程
- ⚡ 合成路径优化：565 空间单次 `>>8` 混合、压暗走 `memcpy` 快路径、环形缓冲只留 2 帧，稳定 25 fps
- 🐛 修掉 `config.cpp` 把 `camGrade` 夹到 0..2 导致「白热」静默退化成夜视的问题

更早版本（v1.0.x → v1.2.0：AR 画面倒置、HUD 姿态、熄屏太快、Web 后台重写）见 [docs/DEVLOG.md](docs/DEVLOG.md)。

---

## ⚠️ 免责声明

本项目**与 M5Stack 无官方关联**，是个人折腾产物。HUD 只是姿态可视化玩具，❌ **不可用于真实飞行、导航或任何安全相关场景**。刷机 / 装包风险自负，出问题先看 `journalctl --user -u APPLaunch -n 50`。

## 🙏 致谢

libcamera / rpicam-apps（相机管线）· cJSON（配置解析）· Zig（交叉编译）· 以及每一个在 320×170 里被压榨出来的像素 😅