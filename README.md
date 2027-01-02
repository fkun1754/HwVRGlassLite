# XGlassDesktop

面向 **华为 VR Glass（CV10）** 与主流 **AR 眼镜（RayNeo / XREAL / VITURE / Rokid）** 的 Windows **通用空间桌面与 VR 启动器**。插上即可在眼镜中获得高清多屏空间桌面、沉浸式虚拟环境、双目立体透视与一站式 VR 启动体验。

> LLM + harness (`agy`) 构建项目。

## 设备兼容性

| 品牌 | 支持型号 | 支持能力 | 测试状态 |
| :--- | :--- | :--- | :--- |
| **华为 VR Glass** | CV10（6DoF / 3DoF） | 多屏空间桌面、双目透视、6DoF 双手柄 / CF20 3DoF 手柄、SteamVR、外置 OpenXR 组件 | **已支持，实测可用** |
| **雷鸟 RayNeo** | Air 1S | 3DoF 空间桌面、3D SBS 切换、快速点头重置定位、SteamVR 3DoF | **已支持，实测可用** |
| **雷鸟 RayNeo** | Air / Air 2 / Air 2S / Air 3S / Air 3S Pro | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF | **已支持，未实机测试** |
| **XREAL** | Air / Air 2 / Air 2 Pro / Air 2 Ultra / One / One Pro | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF | **已支持，未实机测试** |
| **VITURE** | One / One Lite / Pro | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF | **已支持，未实机测试** |
| **Rokid** | Air / Max / Max 2 | 3DoF 空间桌面、3D SBS 切换、SteamVR 3DoF | **已支持，未实机测试** |

> **欢迎贡献**：如果你有「未实机测试」设备并愿意反馈体验，或希望添加更多 VR / AR 设备适配与新功能，**欢迎直接提交 Pull Request（PR）**，也可以在 Issues 中留言反馈。

## 主要功能

- **高清多屏空间桌面（无需 SteamVR）**：支持多物理屏与虚拟屏自由排布、2D / 3D 投屏、悬停 / 跟随模式与世界空间水平锁定（转头不漂移）；最高支持 **3.0× 超分**与 90Hz 流畅渲染，不同设备自动切换对应配置，未接设备时自动待机，断连自动退出（可选保持运行）。
- **沉浸式虚拟场景与双目透视**：内置「明亮云端露台」「宇宙星空」「柔和深灰」等多种 3D 背景，支持双目立体透视（`Ctrl+Alt+P` 一键开关）。
- **多方式空间交互**：自动识别并无缝切换 **6DoF 双手柄**与 **CF20 3DoF 蓝牙手柄**（内置蓝牙配对与按键自定义），支持监控窗拖拽缩放与自定义鼠标拖拽修饰键；另提供**头手交互（实验性）**与**空间自由鼠标指针（实验性，默认关闭）**。
- **一站式 VR 启动器**：一键启动 SteamVR 或兼容的外置 OpenXR 组件（如 [Huawei-Vrglass-Runtime](https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases)），退出后自动切回桌面；内置流畅带音录屏与 VR 视角截屏。

## 下载与使用

前往 [Releases](https://github.com/fkun1754/XGlassDesktop/releases) 下载最新安装包 `XGlassDesktop-Setup-1.6.6.exe`：

- **AR 眼镜**：安装后插上眼镜即可直接使用空间桌面与 3DoF SteamVR 模式。
- **华为 VR Glass（CV10）**：请先安装 Steam「HUAWEI VR Glass 6DoF Driver」或原厂 PC 助手，打开客户端后在「设备与驱动」中切换至补丁模式即可使用（随时可一键切回原厂）。
- 默认安装目录为 `C:\Program Files\XGlassDesktop`，已有旧版会自动覆盖升级并保留配置。

## 更新日志

- **1.6.6**：正式更名为 **XGlassDesktop**，升级为华为 VR / 多品牌 AR 通用空间桌面与 VR 启动器；新增 RayNeo / XREAL / VITURE / Rokid 支持与设备配置跟随、世界空间水平锁定、断连自动关闭、明亮云端露台场景、录屏流畅度优化、监控窗拖拽缩放与自定义修饰键、手柄自动切换及实验性空间自由鼠标指针。
- **1.6.5**：兼容外置 OpenXR 组件、高分屏自适应、宇宙星空背景、桌面多配置管理与 3.0× 超分、一键诊断导出。
- **1.6.3–1.6.0**：纯 3DoF SteamVR 与 CF20 手柄支持、非 N 卡兼容、带音录屏、相机标定同步与双目透视画质升级。

完整历史版本见 [GitHub Releases](https://github.com/fkun1754/XGlassDesktop/releases)。

## 从源码构建

仅依赖 MinGW-w64（`g++` / `windres`），静态链接无需额外运行库：

```powershell
.\build.ps1                    # 客户端 XGlassDesktop.exe
cd desktop-mode; .\build.ps1   # 桌面模式 DesktopMode.exe
```

## English

**XGlassDesktop** is a universal Windows **Spatial Desktop & VR Launcher** for **HUAWEI VR Glass (CV10 6DoF / 3DoF)** and multi-brand **AR glasses (RayNeo / XREAL / VITURE / Rokid)**.

- **Tested & Verified**: HUAWEI VR Glass (CV10 6DoF / 3DoF), RayNeo Air 1S.
- **Supported (Untested)**: RayNeo Air / Air 2 / Air 2S / Air 3S / Air 3S Pro, XREAL Air / Air 2 / Air 2 Pro / Air 2 Ultra / One / One Pro, VITURE One / One Lite / Pro, Rokid Air / Max / Max 2.
- **Contributions Welcome**: Pull Requests for new device support or features are always welcome!
- **Download**: Grab the latest installer from [Releases](https://github.com/fkun1754/XGlassDesktop/releases), or build with MinGW-w64 (`.\build.ps1` and `cd desktop-mode; .\build.ps1`).

Built with LLM + harness (`agy`).
