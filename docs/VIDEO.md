# MMX-Zero 实机演示视频

- 文件：`MMX-ZERO.mp4`（MP4 / 11.6 MB）
- 观看：<https://github.com/sipjjeo/mmx-zero/releases/download/v1.3.1/MMX-ZERO.mp4>
- 拍摄：CardputerZero（CM0 / RP3A0，aarch64）真机，320×170 屏，系统时间 2026-12-25
- 版本：MMX-Zero v1.3.1（`mmxzero` arm64 deb）

## 镜头注释

| 段 | 画面 | 说明 |
|---|---|---|
| 1 | APPLaunch 轮播 | 在启动器里认出 MMX-Zero 图标并进入，验证 `.desktop` 注册与图标加载 |
| 2 | 首页 | MiniMax 5H / 周双环额度、节奏判断、延迟读数、底部自选股走马灯、右侧快捷键表 |
| 3 | 自选股 | 贵州茅台 / 宁德时代 / 腾讯控股 / Apple 四支，分时 sparkline，红涨绿跌 |
| 4 | 传感器 → 指南针 | 磁航向 + 真航向（磁偏角修正）、水平气泡、BMM150 状态，`◀▶` 换子页 |
| 5 | AR HUD | IMX219 实景 + 共形符号（方位带 / 俯仰梯 / 数据列 / 组合器框）；`G` 切换 5 档影调，`F` 切换 STD / WIDE / NAT 视野 |
| 6 | 退出 | 短按 `ESC` 逐级返回，长按 700ms 退出应用并回到启动器 |

## 用途

- Application Store 首次发布时需要人工审核，视频作为「真机可运行」的证据附在发布 PR 的评论里。
- README 顶部与本文件同步引用同一个 Release 附件地址，避免链接失效。
