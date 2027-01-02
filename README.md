# XGlassDesktop

面向 **华为 VR Glass（CV10 6DoF / 3DoF）** 与主流 **AR 眼镜（RayNeo / XREAL / VITURE / Rokid）** 的 Windows **通用空间桌面与 VR 启动器**。插上即可获得高清多屏空间桌面、沉浸式虚拟场景、双目立体透视与一站式 VR 启动体验。

> LLM + harness (`agy`) 构建项目。

## 设备兼容性列表

| 设备 / 品牌 | 支持型号 | 支持能力 | 测试状态 |
| :--- | :--- | :--- | :--- |
| **华为 VR Glass** | CV10（6DoF / 3DoF） | 空间桌面、双目透视、6DoF 双手柄 / CF20 3DoF 手柄、SteamVR、外置 OpenXR 组件 | **已支持，实测可用** |
| **雷鸟 RayNeo** | Air 1S | 3DoF 空间桌面、3D SBS 切换、快速点头重置定位、SteamVR 3DoF | **已支持，实测可用** |
| **雷鸟 RayNeo** | Air / Air 2 / Air 2S / Air 3S / Air 3S Pro | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF（VID `0x1BBB` / `0x3941`） | **已支持，未实机测试** |
| **XREAL** | Air / Air 2 / Air 2 Pro / Air 2 Ultra / One / One Pro | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF（VID `0x3318`） | **已支持，未实机测试** |
| **VITURE** | One / One Lite / Pro | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF（VID `0x35CA`） | **已支持，未实机测试** |
| **Rokid** | Air / Max / Max 2 | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF（VID `0x04D2`） | **已支持，未实机测试** |

> **欢迎贡献**：如果你有「未实机测试」列表中的设备并愿意反馈使用情况，或希望添加更多 VR / AR 设备适配与新功能，**欢迎直接提交 Pull Request（PR）**（或在 Issues 中提供设备的 USB VID/PID 与协议信息）。

## 核心功能

- **多屏空间桌面（无需 SteamVR）**：支持多物理屏与虚拟屏自由排布、2D / 左右 3D / 上下 3D 投屏、悬停 / 跟随模式、世界空间水平锁定（转头不漂移）、最高 **3.0× 超分**与 90Hz ATW；桌面配置方案自动跟随绑定设备，未连接设备时静默待机，断连自动退出（可选保持运行）。
- **沉浸场景与双目透视**：内置「明亮云端露台」「宇宙星空」「柔和深灰」等 3D 虚拟环境，支持双目立体校正透视（`Ctrl+Alt+P` 随时切换）。
- **自然空间交互**：自动识别并切换 **6DoF 双手柄**与 **CF20 3DoF 蓝牙手柄**（内置配对与按键自定义），监控窗支持手柄/鼠标拖拽缩放，鼠标拖拽修饰键可自定义；另提供**头手交互（头瞄 + 手势，实验性）**与**空间自由鼠标指针（实验性，默认关闭）**。
- **一站式 VR 启动器**：一键进入 VR 模式，兼容外置 OpenXR 组件（如 [Huawei-Vrglass-Runtime](https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases)），退出后自动切回桌面；内置流畅低卡顿带音录屏（WASAPI）与 VR 视角截屏。
- **合规驱动管理**：不含厂商私有驱动文件，CV10 首次使用时自动从本机 Steam 6DoF 驱动或原厂助手提取，补丁模式随时可一键还原。

## 下载与快速上手

前往 [Releases](https://github.com/fkun1754/XGlassDesktop/releases) 下载最新安装包 `XGlassDesktop-Setup-1.6.6.exe`：

- **AR 眼镜用户**：安装后插上眼镜即可直接使用空间桌面与 3DoF SteamVR 模式。
- **华为 VR Glass（CV10）用户**：请先安装 Steam「HUAWEI VR Glass 6DoF Driver」或原厂 PC 助手，打开客户端后在「设备与驱动」切至补丁模式即可。
- 默认安装目录为 `C:\Program Files\XGlassDesktop`，已安装旧版会自动沿用原路径覆盖升级。

## 从源码构建

仅需 MinGW-w64（`g++` / `windres`），纯静态链接，无第三方运行库依赖：

```powershell
.\build.ps1                    # 客户端 XGlassDesktop.exe
cd desktop-mode; .\build.ps1   # 桌面模式 DesktopMode.exe
```

常用 CLI 参数：`--status`、`--start-vr`、`--stop-vr`、`--to-patch`、`--to-factory`、`--to-desktop`、`--to-vr`、`--register`、`--unregister`、`--verify`、`--autostart [off]`、`--tray`。

## 更新日志

- **1.6.6**：正式更名为 **XGlassDesktop**，定位为华为 VR / 多品牌 AR 通用空间桌面与 VR 启动器；新增 RayNeo / XREAL / VITURE / Rokid 多品牌 AR 眼镜支持与设备配置跟随、世界空间水平锁定、断连自动退出、明亮云端露台场景、高精度异步无卡顿录屏、监控窗拖拽缩放与自定义修饰键、手柄自动切换及实验性空间自由鼠标指针。
- **1.6.5**：合规驱动架构、兼容外置 OpenXR 组件、Per-Monitor V2 高 DPI 适配、宇宙星空背景、桌面多配置管理与 3.0× 超分、一键诊断导出。
- **1.6.3–1.6.0**：纯 3DoF SteamVR 与 CF20 模拟 Vive 手柄、非 N 卡兼容、WASAPI 音频录屏、相机标定动态同步与双目透视超采样升级。

完整更新记录见 [GitHub Releases](https://github.com/fkun1754/XGlassDesktop/releases)。

## English

**XGlassDesktop** is a universal Windows **Spatial Desktop & VR Launcher** for **HUAWEI VR Glass (CV10 6DoF / 3DoF)** and multi-brand **AR glasses (RayNeo / XREAL / VITURE / Rokid)**.

- **Tested & Verified**: HUAWEI VR Glass (CV10 6DoF / 3DoF), RayNeo Air 1S.
- **Supported (Untested)**: RayNeo Air / Air 2 / Air 2S / Air 3S / Air 3S Pro, XREAL Air / Air 2 / Air 2 Pro / Air 2 Ultra / One / One Pro, VITURE One / One Lite / Pro, Rokid Air / Max / Max 2.
- **Contributions Welcome**: Pull Requests for new device protocols, controllers, or features are always welcome!
- **Install**: Download the latest installer from [Releases](https://github.com/fkun1754/XGlassDesktop/releases). Build from source with MinGW-w64 (`.\build.ps1` and `cd desktop-mode; .\build.ps1`).

Built with LLM + harness (`agy`).
