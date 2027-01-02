# XGlassDesktop

面向 **华为 VR Glass（CV10 6DoF / 3DoF）** 与主流 **AR 眼镜（RayNeo / XREAL / VITURE / Rokid）** 的轻量级 Windows **通用空间桌面与 VR 启动器**。即插即用提供高清晰度多屏空间桌面、沉浸式虚拟环境、双目立体透视、SteamVR / OpenXR 联动以及合规可逆的驱动管理。

> LLM + harness (`agy`) 构建项目。

## 设备兼容性列表

| 设备 / 品牌 | 支持型号 | 支持能力 | 测试状态 |
| :--- | :--- | :--- | :--- |
| **华为 VR Glass** | CV10（6DoF / 3DoF） | 空间桌面、双目透视、6DoF 双手柄 / CF20 3DoF 手柄、SteamVR、外置 OpenXR 联动 | **已支持，实测可用** |
| **雷鸟 RayNeo** | Air 1S | 3DoF 空间桌面、3D SBS 切换、快速点头重置定位、SteamVR 3DoF | **已支持，实测可用** |
| **雷鸟 RayNeo** | Air / Air 2 / Air 2S / Air 3S / Air 3S Pro | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF（VID `0x1BBB` / `0x3941`） | **已支持，未实机测试** |
| **XREAL** | Air / Air 2 / Air 2 Pro / Air 2 Ultra / One / One Pro | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF（VID `0x3318`） | **已支持，未实机测试** |
| **VITURE** | One / One Lite / Pro | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF（VID `0x35CA`） | **已支持，未实机测试** |
| **Rokid** | Air / Max / Max 2 | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF（VID `0x04D2`） | **已支持，未实机测试** |

> **欢迎贡献**：如果你拥有列表中的「未实机测试」设备并愿意反馈实测结果，或希望添加更多 VR / AR 眼镜型号适配、手柄支持与新功能，**欢迎直接提交 Pull Request（PR）**，也可以在 Issues 中附上设备的 USB VID/PID 与协议说明。

## 核心特性

- **华为 VR & 多品牌 AR 通用兼容**：自动识别兼容设备，按型号自动匹配光学 FOV、零畸变输出、3D SBS 切换、快速点头重置定位，并支持桌面配置方案随绑定设备自动跟随。
- **独立空间桌面模式**：无需启动 SteamVR，支持多屏 / 虚拟屏自由排布、世界空间水平锁定（不随头部歪斜或漂移）、2D / 左右 3D / 上下 3D 投屏、悬停 / 跟随、最高 **3.0× 超分**与 90Hz ATW、未连接设备静默待机防卡顿、断连自动退出（可选保持运行）。
- **沉浸式虚拟空间 & 双目透视**：内置「明亮云端露台」「宇宙星空」「柔和深灰」等多种 3D 背景环境，支持与桌面/VR 同源的 D3D11 双目立体校正透视（`Ctrl+Alt+P` 一键切换）。
- **多方式空间交互**：自动识别并无缝切换 **6DoF 双手柄**与 **CF20 3DoF 蓝牙手柄**（内置蓝牙配对、按键自定义与监控窗拖拽缩放）；另提供**头手交互（头瞄 + 裸手手势，实验性）**与**空间自由鼠标指针（实验性，默认关闭，支持跨屏与监控窗拖拽缩放，自定义鼠标拖拽修饰键）**。
- **统一 VR 启动器 & 外置 OpenXR 联动**：一键启动 VR 模式，与 [Huawei-Vrglass-Runtime](https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases)（OnlyLix 的 OpenXR）防冲突共存，退出后自动恢复 SteamVR OpenXR 运行时并切回桌面模式；内置高精度异步无卡顿带音录屏（WASAPI）与 VR 视角截屏。
- **合规驱动架构**：仓库与安装包均不内置任何厂商私有驱动文件，CV10 首次安装或运行时自动从本机 Steam 6DoF 驱动或原厂助手提取，补丁模式随时可一键切回原厂。

## 构建

仅依赖 MinGW-w64（`g++` / `windres`），纯静态链接，无第三方运行库依赖（可选光学手部追踪动态加载 `models\onnxruntime.dll`）。

```powershell
.\build.ps1                    # 客户端 XGlassDesktop.exe
cd desktop-mode; .\build.ps1   # 桌面模式 DesktopMode.exe
```

## 下载与安装

前往 [Releases](https://github.com/fkun1754/XGlassDesktop/releases) 下载最新安装包（包含客户端、桌面模式、渲染资源与合规补丁组件，不含厂商私有驱动）：

- 新装默认目录：`C:\Program Files\XGlassDesktop`；已安装过自动沿用注册表 `HKLM\SOFTWARE\XGlassDesktop\InstallPath` 覆盖升级。
- **华为 VR Glass（CV10）**：请先安装 Steam「HUAWEI VR Glass 6DoF Driver」或原厂 PC 助手，进入「设备与驱动」切换至补丁模式后即可使用 VR 启动器与空间桌面。
- **多品牌 AR 眼镜**：即插即用独立空间桌面模式与 3DoF SteamVR 模式。

## 说明

- 本仓库源码与安装包均不包含厂商私有驱动二进制，请仅在你拥有对应硬件时使用。
- 驱动切换默认以注册表记录的安装目录为准，可通过 `--register` 重新登记。
- 常用 CLI 参数：`--status`、`--start-vr`、`--stop-vr`、`--to-patch`、`--to-factory`、`--to-desktop`、`--to-vr`、`--register`、`--unregister`、`--verify`、`--autostart [off]`、`--tray`。

## 更新日志

- **1.6.6**：正式更名为 **XGlassDesktop**（华为 VR / 多品牌 AR 通用空间桌面与 VR 启动器）：
  - 新增 RayNeo / XREAL / VITURE / Rokid 多品牌 AR 眼镜 3DoF 桌面与 SteamVR 支持，配置按绑定设备自动跟随；
  - 空间桌面增强：世界空间水平锁定、断连 15 秒自动关闭（可选保持运行）、未连设备静默待机防卡顿、新增「明亮云端露台」3D 场景、可自定义鼠标拖拽/缩放修饰键、监控窗支持手柄/鼠标自由拖拽缩放、定位重置自动将光标归位主屏中心；
  - 交互升级：桌面模式交互下拉移除冗余「关闭」改为手柄自动切换；新增实验性「空间自由鼠标指针」（原生光标样式、禁用/自动还原 Windows 跨屏跳边、高速出入屏连续过渡，默认关闭），头手交互标注实验性；
  - 修复 VR 透视显示、CV10 3DoF 手柄与点头重置定位，录屏升级高精度定时 + 异步管道写入消除卡顿。
- **1.6.5**：合规驱动架构（不内置私有驱动、自动提取）、外置 OnlyLix 的 OpenXR 防冲突联动、Per-Monitor V2 高 DPI 与 2K 自动缩放、宇宙星空背景、桌面多配置管理与 3.0× 超分、一键诊断日志导出。
- **1.6.3**：纯 3DoF 模式全面支持 SteamVR（90Hz 头姿 + CF20 模拟 Vive 手柄）、桌面模式多屏降载与非 N 卡兼容、录屏新增 WASAPI 音频录制。
- **1.6.2**：动态加载出厂相机标定并同步 `cam_patch.ini`，优化 VR 透视曝光与高光滚降，修复 SteamVR 手柄透视小窗镜像。
- **1.6.1**：修复退出 SteamVR 后自动重启，SteamVR 透视升级 2× 超采样 + 同步双目帧回调与 RouteClock 头姿对齐。
- **1.6.0**：全面兼容 6DoF / 3DoF，新增双方式手柄与裸手交互、透视管线升级、VR 视角截屏/录屏与四分页重构。
- **1.5.x–1.0**：独立桌面模式、3D 投屏、多屏投影、双目摄像头透视与客户端基础重构。

完整历史版本与安装包请查看 [GitHub Releases](https://github.com/fkun1754/XGlassDesktop/releases)。

## English

**XGlassDesktop** is a lightweight universal **Spatial Desktop & VR Launcher** for Windows, supporting **HUAWEI VR Glass (CV10 6DoF / 3DoF)** and multi-brand **AR glasses (RayNeo / XREAL / VITURE / Rokid)**.

### Device Compatibility

- **Tested & Verified**: HUAWEI VR Glass (CV10 6DoF / 3DoF), RayNeo Air 1S.
- **Supported (Untested on physical hardware)**: RayNeo Air / Air 2 / Air 2S / Air 3S / Air 3S Pro, XREAL Air / Air 2 / Air 2 Pro / Air 2 Ultra / One / One Pro, VITURE One / One Lite / Pro, Rokid Air / Max / Max 2.
- **Contributions Welcome**: Want to add support for more AR/VR devices, controllers, or features? **Pull Requests are welcome!**

### Build & Install

Build with MinGW-w64 (`.\build.ps1` and `cd desktop-mode; .\build.ps1`). For CV10, install the Steam 6DoF driver or vendor PC assistant first, then download the installer from [Releases](https://github.com/fkun1754/XGlassDesktop/releases).

Built with LLM + harness (`agy`).
