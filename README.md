# HwVRGlassLite

华为 VR Glass（CV10）的轻量级 Windows 客户端：替代官方 PC 助手做日常管理，全兼容 **6DoF 与 3DoF** 设备，提供独立桌面投屏、多方式空间交互、双目透视、驱动补丁切换与外置 OpenXR 联动。

> 纯 AI 构建项目（DeepSeek V4.1 Flash + DSH）。

## 功能

- **6DoF & 3DoF 全兼容**：自动检测 6DoF 套件并在无套件时无缝回退至 3DoF，覆盖全部华为 VR Glass 设备。
- **独立桌面模式**：无需启动 SteamVR，支持多屏/虚拟屏与 SBS/上下 3D 投屏、悬停/跟随、最高 3.0× 超分与 90Hz ATW。
- **多方式空间交互**：支持 6DoF 双手柄、CF20 3DoF 蓝牙手柄（内置配对与滚轮优化）以及头瞄/双目裸手手势，按手柄按键自动切换。
- **双目透视与 VR 模式**：SteamVR 与桌面同源 D3D11 鱼眼立体校正透视（`Ctrl+Alt+P` 切换）、直连 ⇄ 扩展一键互切、非 N 卡兼容模式、震动补丁与带音录屏/截屏。
- **合规驱动架构**：仓库与安装包均不内置华为私有驱动，首次安装或运行时自动从本机 Steam「HUAWEI VR Glass 6DoF Driver」或官方助手提取，补丁模式可随时切回原厂。
- **外置 OnlyLix的OpenXR 联动**：与 [Huawei-Vrglass-Runtime](https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases) 防冲突共存，启动自动切扩展模式，退出自动恢复 SteamVR OpenXR 运行时并切回桌面模式。

## 构建

只依赖 MinGW-w64（`g++` / `windres`），静态链接，无第三方运行库依赖（可选光学手部追踪动态加载 `models\onnxruntime.dll`）。

```powershell
.\build.ps1                    # 客户端 HwVRGlassLite.exe
cd desktop-mode; .\build.ps1   # 桌面模式 HwVRDesktop.exe
```

## 下载 / 安装

前往 [Releases](https://github.com/fkun1754/HwVRGlassLite/releases) 下载安装包（包含客户端、补丁组件、渲染资源与桌面模式，不含华为私有驱动）：

- 新装默认目录：`C:\Program Files\HwVRGlassLite`；已安装过沿用注册表 `HKLM\SOFTWARE\HwVRGlassLite\InstallPath` 覆盖升级；
- 首次运行前请确保本机已安装 Steam「HUAWEI VR Glass 6DoF Driver」或华为官方 PC 助手，进入「设备与驱动」切至补丁模式后即可启动 VR 或桌面投屏。

## 说明

- 本仓库源码与安装包均不包含华为官方私有驱动二进制，请仅在你拥有对应硬件时使用。
- 驱动切换默认以注册表记录的安装目录为准，可通过 `--register` 重新登记。
- CLI：`--status`、`--start-vr`、`--stop-vr`、`--to-patch`、`--to-factory`、`--to-desktop`、`--to-vr`、`--register`、`--unregister`、`--verify`、`--autostart [off]`、`--tray`。

## 更新日志

- **1.6.5**：合规驱动架构（不内置私有驱动、自动提取）、外置 OnlyLix的OpenXR 联动与防冲突、现代高 DPI 界面与零闪烁切页、桌面 3.0× 超分、直连/扩展一键互切、3DoF SteamVR 追踪与唤醒修复、一键诊断日志导出
- **1.6.3**：纯 3DoF 模式全面支持 SteamVR（90Hz 头姿 + CF20 模拟 Vive 手柄）、桌面模式多屏降载与非 N 卡兼容、录屏新增 WASAPI 音频录制
- **1.6.2**：动态加载出厂相机标定并同步 `cam_patch.ini`，优化 VR 透视曝光与高光滚降，修复 SteamVR 手柄透视小窗镜像
- **1.6.1**：修复退出 SteamVR 后自动重启，SteamVR 透视升级 2x 超采样 + 同步双目帧回调与 RouteClock 头姿对齐
- **1.6.0**：全面兼容 6DoF/3DoF，新增双方式手柄与裸手交互、透视管线升级、VR 视角截屏/录屏与四分页重构
- **1.5.x–1.0**：独立桌面模式、3D 投屏、多屏投影、双目摄像头透视与客户端基础重构

完整详细更新日志请查看 [GitHub Releases](https://github.com/fkun1754/HwVRGlassLite/releases)。

## English

A lightweight Windows client for Huawei VR Glass (CV10) supporting both **6DoF and 3DoF** headsets, providing a standalone desktop mode, spatial interaction, stereo passthrough, driver patching, and conflict-free external OpenXR integration.

### Highlights (v1.6.5)

- **Compliant Driver Architecture**: Bundles no Huawei proprietary driver binaries; auto-detects and extracts from local Steam "HUAWEI VR Glass 6DoF Driver" or official Huawei PC assistant, with reversible patch mode.
- **External OnlyLix的OpenXR Coexistence**: Unified VR launch entry with [Huawei-Vrglass-Runtime](https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases), auto Extended Mode on launch, auto SteamVR OpenXR ActiveRuntime restore & Desktop Mode return on exit, and non-elevated SteamVR launch.
- **Modern UI & 3.0× Desktop Mode**: High-DPI custom controls, cached flicker-free tab switching, up to 3.0× Desktop Mode supersampling, one-click Direct ⇄ Extended Mode toggle, and non-NVIDIA GPU compatibility.
- **Full 6DoF/3DoF VR & Spatial Interaction**: Fixed 3DoF SteamVR wake and IMU tracking, 6DoF/CF20/gaze+hand interaction, 90Hz ATW stereo passthrough, WASAPI audio capture, and one-click diagnostic ZIP export.

### Build & Install

Build with MinGW-w64 (`.\build.ps1` and `cd desktop-mode; .\build.ps1`). Install Steam "HUAWEI VR Glass 6DoF Driver" or the official Huawei PC assistant first, then download the installer from [Releases](https://github.com/fkun1754/HwVRGlassLite/releases).

Pure-AI-built project (DeepSeek V4.1 Flash + DSH).
