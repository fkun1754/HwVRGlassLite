// dm_6dof.h —— 华为 VR 6DoF 套件直接接入层（方案 A：直调 VR6DOF.dll 4 槽 vtable + BufferCB 帧分流）
//
// 逆向核验记录（VR6DOF.dll v11.0.0.105 & driver_huaweiVR.dll，x64）：
//   - 严禁调用 Hmd.dll::getHWVR6DofPose（其调用 vtable[4]，与 VR6DOF.dll 4 槽 vtable 越界必崩）
//   - 导出函数：VR6DOF.dll::GetHwSlamClient() 返回 Vr6DofPose*（基类 HWVR_API，仅 4 槽 vtable）
//       vtable[0]: int   Init(void* self)                             // >= 0 成功
//       vtable[1]: void  DeInit(void* self)
//       vtable[2]: void* GetTrackingInfo(void* self, void* out280B)   // 填充 280B (0x118) 并返回 out280B
//       vtable[3]: int   SendHapticFeedback(void* self, const void* arg)
//
//   - 已核验 280B (0x118) 结构体布局（HwVr6DofRawBlock，OpenVR 右手系 +X右 +Y上 -Z前）：
//       [0x00..0x37] HMD (56B):
//         +0x00 uint32_t flags        (bit0=0x01 位姿有效, bit1=0x02 SLAM 状态标志)
//         +0x04 uint32_t pad0
//         +0x08 uint64_t timestamp
//         +0x10 uint64_t frameIndex
//         +0x18 float    qx, qy, qz, qw   (注意：xyzw 顺序！)
//         +0x28 float    px, py, pz       (米)
//         +0x34 uint32_t pad1
//       [0x38..0xA7] LeftController  (112B = 0x70)
//       [0xA8..0x117] RightController (112B = 0x70)
//         每只手柄相对偏移：
//         +0x00 uint32_t flags        (bit0=0x01 追踪有效, bit1=0x02 质量标志, bit4=0x10 已连接)
//         +0x04 uint32_t pad0
//         +0x08 uint64_t buttons      (0x1=左Menu, 0x2=右System, 0x4=GripClick, 0x10=GripTouch,
//                                      0x200/0x400=右A Click/Touch, 0x800/0x1000=右B Click/Touch,
//                                      0x2000/0x4000=左X Click/Touch, 0x8000/0x10000=左Y Click/Touch,
//                                      1ULL<<33=Home重置, 1ULL<<34=TriggerClick, 1ULL<<36=TriggerTouch)
//         +0x10 float    joyX         (-1..1)
//         +0x14 float    joyY         (-1..1)
//         +0x18 float    trigger      (0..1)
//         +0x1C float    grip         (0..1)
//         +0x20 uint8_t  battery      (0..100，后 3B 对齐)
//         +0x24 float    qx, qy, qz, qw
//         +0x34 float    px, py, pz
//         +0x40..+0x6F float[12]      (角速度/线速度/角加速度/线加速度)
//
//   - UVC 摄像头共存：
//       VR6DOF.dll 内置 CCameraDS::SampleGrabberCallback（ISampleGrabberCB）独占打开 PID_3A09。
//       本模块通过动态 RTTI 扫描定位 SampleGrabberCallback vtable，安全挂钩 vtable[4] (BufferCB)，
//       在零拷贝转发原始 640x481 YUY2 帧给原回调的同时分流给 DmCam::PushExternalFrame，实现 6DoF+透视共存。
#pragma once
#include <windows.h>
#include <stdint.h>
#include <string>
#include "dm_pose.h"

enum Dm6DofState : uint8_t {
    DM_6DOF_STOPPED  = 0,
    DM_6DOF_STARTING = 1,
    DM_6DOF_RUNNING  = 2,
    DM_6DOF_FAILED   = 3,
};

struct Dm6DofSample {
    Quat          headRot;
    Vec3          headPos;
    bool          headRotOk    = false;
    bool          headPosOk    = false;
    bool          relocalizing = false;
    uint64_t      timestamp    = 0;
    uint64_t      frameIndex   = 0;
    uint32_t      rawFlags     = 0;
    DmCtrlRawPose ctrl[2];       // 0 = 左手, 1 = 右手
};

// 归一化手柄按键位掩码（写入 DmCtrlRawPose::buttons）
enum DmCtrlButtonBits : uint32_t {
    DM_BTN_PRIMARY   = 0x01u,    // A（右手）或 X（左手）
    DM_BTN_SECONDARY = 0x02u,    // B（右手）或 Y（左手）—— 右键点击
    DM_BTN_MENU      = 0x04u,    // Menu / System
    DM_BTN_RECENTER  = 0x08u,    // Home 重置（bit 33）
    DM_BTN_GRIP      = 0x10u,    // Grip Click
    DM_BTN_TRIGGER   = 0x20u,    // Trigger Click
    DM_BTN_JOY_CLICK = 0x40u,    // Joystick Click
};

class Dm6Dof {
public:
    Dm6Dof();
    ~Dm6Dof();

    // 同步探测 6DoF 套件硬件（VID_12D1&PID_3A09）是否在位
    static bool HasHardware();

    // 查找并异步初始化 VR6DOF.dll；若本地未找到硬件或 DLL 则立即同步返回 false（零延迟回退 3DoF）
    bool Start(bool enableFrameTap = true);
    void Stop();

    // 轮询最新 6DoF 头显与双手手柄位姿（线程安全；未就绪或异常时返回 false）
    bool Poll(Dm6DofSample* out);

    // 注册/注销 BufferCB 原始 UVC 帧分流回调（供 DmCam 外部帧注入模式使用）
    void SetFrameTapCallback(DmRawFrameTapFn fn, void* user);

    Dm6DofState State() const { return (Dm6DofState)InterlockedCompareExchange((volatile LONG*)&state_, 0, 0); }
    bool        IsRunning() const { return State() == DM_6DOF_RUNNING; }
    bool        IsStarting() const { return State() == DM_6DOF_STARTING; }
    // true = 正在启动或运行且正常接管 UVC（DmCam 应走外部帧注入而非直开 UVC）；
    // 若运行超 4 秒仍未收到任何 BufferCB 帧则返回 false，防止透视永久黑屏
    bool        OwnsCamera() const;
    bool        TapInstalled() const { return tapInstalled_; }
    bool        HasReceivedTapFrames() const { return tapFrames_ > 0; }
    uint64_t    TapFrameCount() const { return tapFrames_; }
    const std::string& LastError() const { return lastErr_; }

private:
    volatile LONG    state_          = DM_6DOF_STOPPED;
    volatile LONG    stopping_       = 0;
    bool             enableTap_      = true;
    bool             tapInstalled_   = false;
    bool             initGuardInst_  = false;
    volatile uint64_t tapFrames_     = 0;
    uint64_t         runningSinceMs_ = 0;

    HMODULE          dll_            = NULL;
    void*            client_         = NULL;
    void**           vtable_         = NULL;
    std::wstring     dllDir_;
    std::string      lastErr_;

    HANDLE           workerThread_   = NULL;
    HANDLE           stopEvt_        = NULL;
    CRITICAL_SECTION apiCs_;

    // Poll 诊断状态（限频日志，避免刷屏）
    uint64_t         pollCount_         = 0;
    uint32_t         lastLoggedFlags_   = 0xFFFFFFFFu;
    uint32_t         lastLoggedCtrl_    = 0xFFFFFFFFu;
    uint64_t         lastPollLogMs_     = 0;
    bool             everGotValidPose_  = false;
    bool             warnedNoTapFrames_ = false;

    static DWORD WINAPI WorkerThreadEntry(LPVOID param);
    void WorkerThreadMain();
    bool InstallBufferCBTap(HMODULE mod);
    void UninstallBufferCBTap();
    bool InstallInitGuard(void** vt);
    void UninstallInitGuard();
    static bool ParseRawBlock(const HwVr6DofRawBlock& blk, Dm6DofSample* out);
};
