# HwVRGlassLite

华为 VR Glass（CV10）的轻量级 Windows 客户端：替代官方 PC 助手做日常管理，全兼容 **6DoF 与 3DoF** 两类设备，内置独立**桌面模式**、多方式空间交互、双目透视、震动补丁、驱动模式切换与手柄姿态修正。

> 纯 AI 构建项目（DeepSeek V4.1 Flash + DSH）。

## 功能

- **6DoF & 3DoF 全兼容**：自动检测 6DoF 套件并在无 6DoF 套件时无缝回退至 3DoF，覆盖 3DoF 与 6DoF 两类华为 VR Glass 设备
- **桌面模式**：无需启动 SteamVR 即可将 Windows 多屏桌面直接投射进头显
  - 支持跟随 / 悬停、曲面 / 距离 / 大小 / 透明度调节、桌面平移与回中、多显示器与虚拟屏管理
  - 支持 3D 显示：左右并排（半宽 / 全宽）、上下并排
  - 静止防抖（速度自适应滤波）与快速点头触发重置朝向
- **多方式空间交互**：支持按下对应手柄按键自动切换交互模式
  - **6DoF 双手柄**：3D 手柄模型与射线、握持抓取移动 / 推拉调距与缩放、全按键自定义
  - **3DoF 蓝牙手柄（CF20）**：内置蓝牙配对、3D 模型与射线、触控板顺滑滚轮、全按键自定义
  - **头手交互**：头部小白点准星（防抖与静置自动隐藏）+ 双目裸手捏合手势与 21 关节 3D 骨架
- **透视与 VR 模式**
  - 桌面模式与 SteamVR 模式采用同源 D3D11 GPU 鱼眼立体校正透视管线（8.4° 仰俯校准、AGC 曝光优化、Gamma 1.5 色调），支持 `Ctrl+Alt+P` 一键在透视与上次背景之间切换
  - **合规驱动架构**：安装包与仓库均不内置华为原厂私有驱动；首次安装或运行时自动检测本机已安装的 Steam「HUAWEI VR Glass 6DoF Driver」或华为官方 PC 助手并自动提取，补丁模式仅屏蔽官方组件而不卸载，切回原厂即可恢复
  - **外置 OnlyLix的OpenXR 联动与防冲突**：支持可选外置 [OnlyLix的OpenXR（Huawei-Vrglass-Runtime）](https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases)，启动时自动切为扩展模式，退出后自动恢复 SteamVR OpenXR 运行时并切回桌面模式；兼容截屏/录屏，并以非提权方式启动 SteamVR 避免 OpenXR 应用权限拒绝
  - 直连模式 ⇄ 扩展模式一键互切、SteamVR 非 N 卡兼容模式（方案 A 扩展 / 方案 B 实验性原生直连，性能更优）、震动模式（透传 / 翻译 / 静音）、手柄姿态微调、原生亮度调节、VR 视角截图与录屏

## 构建

只依赖 MinGW-w64（g++ / windres），静态链接，无第三方运行库依赖（可选光学手部追踪通过运行时动态加载 `models\onnxruntime.dll` 实现，缺失时自动静默禁用）。

```powershell
.\build.ps1                    # 客户端 HwVRGlassLite.exe
cd desktop-mode; .\build.ps1   # 桌面模式 HwVRDesktop.exe
```

桌面模式与客户端同目录部署：在客户端目录下建立 `desktop-mode\`，放入 `HwVRDesktop.exe`、`desktop_mode.ini`（以及可选的 `models\` 目录），在客户端点击「启动桌面模式」即可。

## 下载 / 安装

安装包在 [Releases](https://github.com/fkun1754/HwVRGlassLite/releases) 发布，内置轻量客户端、补丁组件、渲染资源、透视参数与桌面模式，**不内置华为原厂私有驱动**。首次安装或运行时会自动检测本机已安装的 Steam「HUAWEI VR Glass 6DoF Driver」或华为官方 PC 助手并自动提取。

- 新装默认目录：`C:\Program Files\HwVRGlassLite`；
- 已安装过：沿用注册表 `HKLM\SOFTWARE\HwVRGlassLite\InstallPath` 记录的目录覆盖升级；
- 安装后打开客户端 → 设备与驱动 → 切换到补丁模式 → 启动 VR（SteamVR 或外置 OnlyLix的OpenXR），或直接进入桌面投屏。

## 说明

- 本仓库源码与安装包均**不包含**华为官方私有驱动二进制；首次运行前请确保本机已安装 Steam「HUAWEI VR Glass 6DoF Driver」或华为官方 PC 助手，并确认你拥有对应设备。
- 驱动切换逻辑默认以注册表记录的安装目录为准，可通过 `--register` 重新登记。
- CLI：`--status`、`--start-vr`、`--stop-vr`、`--to-patch`、`--to-factory`、`--to-desktop`、`--to-vr`、`--register`、`--unregister`、`--verify`、`--autostart [off]`、`--tray`。

## 更新日志

- 1.6.4 **合规驱动架构**：安装包不再内置华为原厂私有驱动，首次安装或运行时自动检测本机 Steam「HUAWEI VR Glass 6DoF Driver」或华为官方助手并自动提取，补丁模式仅屏蔽官方组件而不卸载；**外置 OnlyLix的OpenXR 联动与防冲突**：首页统一「启动 VR 模式 ▾」支持启动时选择或固定 SteamVR / OnlyLix的OpenXR，启动自动切扩展模式、退出自动恢复 SteamVR OpenXR 运行时并切回桌面模式、兼容录屏截屏，并以非提权方式启动 SteamVR 避免 OpenXR 应用权限拒绝；**现代 UI 与清晰字体**：自定义圆角滑条/下拉框/暗色滚动条与灰度抗锯齿、切页缓存零闪烁优化，桌面模式超分上限提升至 3.0×；**直连模式 ⇄ 扩展模式一键互切与术语统一**，优化 SteamVR 非 N 卡兼容模式（方案 B 性能更优）；彻底优化 **3DoF SteamVR 休眠唤醒、IMU 追踪与防误重试**，新增一键诊断日志 ZIP 导出
- 1.6.3 纯 3DoF 模式全面支持 SteamVR（无 6DoF 套件时自动伪装初始化并通过 `Hmd.dll` 90Hz 直喂头显 3DoF 姿态；CF20 蓝牙手柄自动模拟为 Vive 手柄并换装磨砂黑 3DoF 实模）；桌面模式 90Hz 多屏渲染降载（修复 RTX 3060 卡顿）并兼容 AMD/Intel 非 N 卡桌面模式与 VR 模式方案 A/B 切换；3DoF 触控板灵敏度翻倍、滑动零卡顿与点击防抖；首页直连模式精准识别 CV10 头显、实时显示 3DoF/6DoF 模式与手柄真实电量；修复首次截屏黑屏，录屏新增 WASAPI 内部音频 / 麦克风+内部音频录制
- 1.6.2 修复不同电脑/头显下 VR 透视视角与现实不平齐的问题（驱动启动时动态读取当前头显 `vrglass-handler.xml` 出厂标定，切换补丁模式自动同步 `cam_patch.ini` 并对齐驱动缺省参数）；优化 VR 透视曝光与 GPU 高光滚降以消除画面过曝；统一相机外参坐标系并关闭像素镜像，彻底修复 SteamVR 手柄旁透视小窗口左右反转且不影响主屏 RoomView 清晰度与对齐
- 1.6.1 修复 VR 模式下退出 SteamVR 后反复自动重启的问题；SteamVR 透视升级 2x 超采样（1280×960/眼 + CAS 锐化）并接入同步双目帧回调，彻底消除闪烁并同步桌面亮度与色调曲线；使用 RouteClock 到达时间戳精准对齐头姿以消除转头卡顿与果冻晃动；桌面模式独立保留 90Hz ATW 流畅重投影
- 1.6.0 全面兼容 6DoF 与 3DoF（自动检测 6DoF 套件并无缝回退 3DoF）；新增 6DoF 双手柄交互（3D 模型、握持抓取移动/推拉调距与缩放、全按键自定义）、CF20 3DoF 蓝牙手柄支持（内置配对、3D 模型与射线、触控板滚轮、全按键自定义）及头手交互（防抖/静置隐藏头瞄准星 + 双目裸手捏合与 21 关节骨架），支持按键自动切换交互模式；透视管线升级 8.4° 仰俯校准、AGC 曝光优化与一键切换上次背景；新增 VR 视角截图/录屏与客户端四分页重构
- 1.5.4 桌面模式与 SteamVR 透视移植官方 GAAVST3 核心管线（Bouguet 共面立体校正消垂直视差、修正眼位会聚方向并对齐官方 +0.012 UV、官方 Gamma 1.5 色调曲线、桌面端无滞后原始头姿 + 到达节拍拟合 + 前向预测 ATW）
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

A lightweight Windows client for Huawei VR Glass (CV10) supporting both **6DoF and 3DoF** headsets (auto-detects the 6DoF kit and seamlessly falls back to 3DoF when absent). It replaces the official PC assistant for day-to-day management and provides a standalone **desktop mode**, spatial interaction, stereo passthrough, haptic patching, driver switching, and controller pose tuning.

### Highlights (v1.6.4)

- **Compliant Driver Architecture**: Neither the repository nor the installer bundles Huawei proprietary driver binaries; on first install/launch it automatically detects and extracts from the locally installed Steam "HUAWEI VR Glass 6DoF Driver" or official Huawei PC assistant. Patch mode masks official components without uninstalling them.
- **External OnlyLix的OpenXR Integration & Conflict-Free Coexistence**: Seamless coexistence with external [OnlyLix的OpenXR (Huawei-Vrglass-Runtime)](https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases) — auto-switches the headset to Extended Mode on launch, auto-restores the SteamVR OpenXR ActiveRuntime and returns to Desktop Mode on exit, supports screenshot/recording capture, and launches SteamVR non-elevated to avoid OpenXR application permission denials.
- **Modern UI, Clear Typography & 3.0× Desktop Supersampling**: Custom rounded sliders/comboboxes, dark scrollbars, grayscale anti-aliased fonts, cached flicker-free tab switching, up to 3.0× Desktop Mode supersampling, one-click Direct Mode ⇄ Extended Mode switching with unified terminology, and improved non-NVIDIA SteamVR compatibility (Plan B for better performance).
- **3DoF SteamVR Wake, IMU Tracking & Full 6DoF/3DoF Support**: Fixed 3DoF SteamVR sleep/wake recovery, IMU multi-HID interface filtering, and spurious retry handling; 90Hz `Hmd.dll` 3DoF head tracking + CF20 Bluetooth controller emulated as a Vive Wand with matte-black 3DoF 3D model, plus live battery telemetry & 3DoF/6DoF status.
- **Desktop Mode**: Projects Windows multi-monitor desktops directly into the headset without launching SteamVR — head-follow or world-locked placement, adjustable curvature / distance / size / opacity, SBS & Top-Bottom 3D display, 90Hz ATW stereo passthrough, stationary anti-jitter filtering, and quick nod-to-recenter.
- **Spatial Interaction**: Supports **6DoF dual controllers** (3D models, grip-to-grab move/push-pull distance & scaling, full button remapping), **CF20 3DoF Bluetooth controller** (built-in Bluetooth pairing, 3D model & ray, smooth touchpad scrolling, full button remapping), and **head/hand interaction** (stabilized auto-hiding gaze reticle + optical bare-hand 21-joint skeleton & pinch), with automatic mode switching on controller button press.
- **Passthrough & VR Mode**: Unified D3D11 GPU fisheye stereo-rectified passthrough pipeline with 2x supersampling (1280×960/eye + CAS sharpening), synchronized stereo frame capture (zero flash), per-device `vrglass-handler.xml` factory calibration loading, automatic `cam_patch.ini` sync, soft highlight roll-off to prevent overexposure, unified OpenVR camera extrinsics fixing mirrored SteamVR controller PIP preview, and RouteClock-aligned frame timestamps; clean SteamVR shutdown without auto-restart loops, one-click factory/patch driver switching, haptic modes (passthrough / translate / mute), controller pose tuning, native brightness control, VR view screenshot/recording with WASAPI audio, and coexistence with the official assistant.

### Build & Install

Build with MinGW-w64: `.\build.ps1` for `HwVRGlassLite.exe` and `cd desktop-mode; .\build.ps1` for `HwVRDesktop.exe` (statically linked; optional optical hand tracking dynamically loads `models\onnxruntime.dll` at runtime). Neither the repository source nor the installer includes Huawei proprietary driver binaries; install Steam "HUAWEI VR Glass 6DoF Driver" or the official Huawei PC assistant first, download the installer from [Releases](https://github.com/fkun1754/HwVRGlassLite/releases), and only use it with hardware you own.

Pure-AI-built project (DeepSeek V4.1 Flash + DSH).
