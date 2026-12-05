# HwVRGlassLite

华为 VR Glass（CV10）的轻量级 Windows 客户端：替代官方 PC 助手做日常管理，自带**桌面模式**，并提供震动补丁、驱动模式切换和手柄姿态修正。

> 纯 AI 构建项目（DeepSeek V4.1 Flash + DSH）。

## 功能

- **桌面模式（3DOF）**：不启动 SteamVR，把 Windows 桌面直接画进眼镜，能跟随头部、也能悬停在空间里
  - 曲面 / 透明度 / 距离 / 大小可调，桌面可平移、可回中，支持多显示器切换
  - 6DoF 套件双目摄像头透视（GPU 实时鱼眼立体校正 + 3DoF ATW 稳像 + `Ctrl+Alt+P` 快捷开关）
  - 静止防抖（速度自适应滤波），拿起或快速点头后自动重置朝向
- **3D 显示**：左右并排（半宽 / 全宽）、上下并排
- 原厂驱动 ⇄ 补丁驱动一键切换（切换前自动询问并关闭 SteamVR / Steam）
- 震动模式：透传 / 翻译 / 静音（补丁驱动生效）
- 手柄姿态微调（旋转）
- 与官方助手共存：切补丁时临时改名屏蔽，切回原厂自动恢复
- SteamVR 原生透视、原生亮度调节

## 构建

只依赖 MinGW-w64（g++ / windres），静态链接，无第三方运行库依赖。

```powershell
.\build.ps1                    # 客户端 HwVRGlassLite.exe
cd desktop-mode; .\build.ps1   # 桌面模式 HwVRDesktop.exe
```

桌面模式需要与客户端同目录部署：客户端目录下建 `desktop-mode\`，把 `HwVRDesktop.exe`、`desktop_mode.ini` 放进去，客户端点「启动桌面模式」即可。

## 下载 / 安装

安装包在 [Releases](https://github.com/fkun1754/HwVRGlassLite/releases) 发布，内置驱动（补丁驱动、原厂备份、渲染资源、透视参数）与桌面模式，可独立安装。

- 新装默认目录：`C:\Program Files\HwVRGlassLite`；
- 已安装过：沿用注册表 `HKLM\SOFTWARE\HwVRGlassLite\InstallPath` 记录的目录覆盖升级；
- 安装后打开客户端 → 高级设置 → 切换到补丁模式 → 启动 VR。

## 说明

- 本仓库源码**不包含**华为官方驱动二进制与安装包；安装包请从 Releases 下载，并确认你拥有对应设备。
- 驱动切换逻辑默认以注册表记录的安装目录为准，可通过 `--register` 重新登记。
- CLI：`--status`、`--start-vr`、`--stop-vr`、`--to-patch`、`--to-factory`、`--to-desktop`、`--to-vr`、`--register`、`--unregister`、`--verify`、`--autostart [off]`、`--tray`。

## 更新日志

- 1.5.3 桌面模式适配 6DoF 双目摄像头透视（GPU 实时鱼眼去畸变、立体校正、IPD 重投影、平滑 AGC 与 3DoF ATW；控制面板切换 + `Ctrl+Alt+P` 一键开关）；将自动重置改为「快速点头触发重置」
- 1.5.2 修复部分显示器采集为线性浮点格式（fmt=10）导致桌面发黑；优化采集同步与帧排队延迟；修复修改设置时误重建采集
- 1.5.1 修复桌面模式纯黑背景无效；新增多屏投影管理（控制面板选择 + `Ctrl+Alt+N` 快捷键切换，忽略眼镜屏幕并保持真实分辨率比例）
- 1.5.0 添加桌面模式（支持 3DOF）；3D 功能支持；桌面可跟随、可悬停；修复 SteamVR 中与华为 VR 官方、NOLO 驱动的冲突
- 1.4.5 优化与官方助手的共存；优化客户端 UI
- 1.4.1 适配 SteamVR 亮度控制
- 1.4.0 增加 SteamVR 原生透视功能
- 1.3.0 修复手柄震动 BUG
- 1.2.0 修复 SteamVR 关掉后自动重启的 BUG，修复手柄偏移
- 1.1.0 修复每次都拉取房间设置的 bug
- 1.0 重构客户端

## English

A lightweight Windows client for Huawei VR Glass (CV10). It replaces the official PC assistant for day-to-day control, ships a **desktop mode**, and adds a haptic patch, driver mode switching and controller pose correction.

Features: **desktop mode (3DOF)** — renders the Windows desktop into the glasses without SteamVR, with head-follow or world-locked window placement, adjustable curvature / opacity / distance / size, and automatic recenter; **3D output** — side-by-side (half/full) and top-bottom; one-click factory/patch driver switching (asks before closing SteamVR/Steam); haptic modes (passthrough / translate / mute); controller pose tuning; coexistence with the official assistant; SteamVR native passthrough and native brightness control.

Build with MinGW-w64: `.\build.ps1` for the client, `desktop-mode\build.ps1` for the desktop renderer. The repository source does not include Huawei proprietary driver binaries or the installer; download the package from Releases. Only use it with hardware you own.

Pure-AI-built project (DeepSeek V4.1 Flash + DSH).
