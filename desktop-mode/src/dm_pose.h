// dm_pose.h —— 统一头姿提供器接口（6DoF 优先，自动无缝回退 3DoF）
// 架构说明（已逆向核验 steamVRDriver\huaweiVR\bin\win64）：
//   - 切勿调用 Hmd.dll::getHWVR6DofPose（其调用 vtable[4]，与 VR6DOF.dll v11.0.0.105 的 4 槽 vtable 越界必崩）
//   - Tier 1 (6DoF): 直接调用 VR6DOF.dll::GetHwSlamClient() 的 4 槽 vtable[0..3]（vtable[2] 返回 280B HMD+左右手柄）
//   - Tier 2 (3DoF): Hmd.dll::getRawPose + DmFusion（当前主路径，VR6DOF 不可用/重定位/让出摄像头时无缝接管）
//   - Tier 3 (3DoF): DmImu (HID VID_12D1&PID_3A09&MI_02 @ 1kHz)
//   - UVC 摄像头互斥：VR6DOF.dll 会独占打开 PID_3A09；后续透视共存需走 DmCam 外部帧注入（BufferCB frame-tap）
//     或直接由 DmCam 持有 UVC 并喂给纯算法库 arvr_slam.dll::GetSlamInterface()（无 UVC/HID 锁）。
#pragma once
#include <stdint.h>
#include "dm_math.h"

enum DmPoseTier : uint8_t {
    DM_POSE_NONE        = 0,
    DM_POSE_3DOF_HID    = 1,  // DmImu (HID PID_3A09&MI_02 @ 1kHz)
    DM_POSE_3DOF_HMD    = 2,  // DmHmdPose (Hmd.dll::getRawPose + DmFusion)
    DM_POSE_6DOF_VR6DOF = 3,  // VR6DOF.dll::GetHwSlamClient (vtable[0..3], 280B struct)
    DM_POSE_6DOF_SLAM   = 4,  // 预留：DmCam 持有 UVC 喂给 arvr_slam.dll::GetSlamInterface()
};

struct DmHeadPose {
    Quat     rot;                 // 世界系朝向（OpenVR 右手系：+X右 +Y上 -Z前）
    Vec3     pos;                 // 世界系平移（米）；3DoF 下为 (0,0,0) 或平滑衰减保持值
    Vec3     vel;                 // 线速度（m/s）
    Vec3     angVel;              // 角速度（rad/s）
    uint64_t qpcTs        = 0;    // QueryPerformanceCounter 时间戳
    uint8_t  tier         = DM_POSE_NONE;
    bool     rotValid     = false;
    bool     posValid     = false;// true = 真实 6DoF 平移有效
    bool     relocalizing = false;
};

struct DmCtrlRawPose {
    Quat     rot;
    Vec3     pos;
    float    trigger   = 0.0f;    // 0..1
    float    grip      = 0.0f;    // 0..1
    float    joyX      = 0.0f;    // -1..1
    float    joyY      = 0.0f;    // -1..1
    uint32_t buttons   = 0;       // A/B/X/Y/Menu/Home/StickClick 位掩码
    uint8_t  battery   = 0;       // 0..100
    bool     connected = false;
    bool     posValid  = false;
};

// 供 DmCam 外部帧注入模式使用的原始 UVC 帧回调（由 VR6DOF.dll frame-tap 触发）
typedef void (*DmRawFrameTapFn)(const uint8_t* data, long len, void* user);

struct DmPoseConfig {
    bool  prefer6Dof        = true;
    bool  allow3DofFallback = true;
    bool  enableCameraTap   = true;  // 6DoF 开启时通过帧分流供 DmCam 透视，避免 UVC 冲突
    float posScale          = 1.0f;  // 坐姿平移缩放（默认 1.0）
    float posClampMeters    = 1.5f;  // 防止 SLAM 异常跳变把桌面甩飞
};

// VR6DOF.dll::GetHwSlamClient() 返回的 4 槽 COM 兼容 vtable（MinGW-w64 x64 ABI 兼容）
struct HwVr6DofRawBlock {
    uint8_t bytes[280];              // 0x118: 56B HMD + 112B LeftCtrl + 112B RightCtrl
};

class DmPoseProvider {
public:
    DmPoseProvider() = default;
    ~DmPoseProvider() = default;

    const DmHeadPose&    Head() const { return head_; }
    const DmCtrlRawPose& Controller(int hand) const { return ctrl_[hand & 1]; }
    DmPoseTier           ActiveTier() const { return (DmPoseTier)head_.tier; }
    bool                 OwnsUvcCamera() const { return ownsCamera_; }

    // 当前 3DoF 桥接更新（供后续接入 VR6DOF/arvr_slam 后端时零侵入替换）
    void UpdateFrom3Dof(const Quat& rot, uint64_t qpcTs, bool valid, DmPoseTier tier) {
        head_.rot = rot;
        head_.pos = Vec3(0, 0, 0);
        head_.qpcTs = qpcTs;
        head_.rotValid = valid;
        head_.posValid = false;
        head_.relocalizing = false;
        head_.tier = valid ? (uint8_t)tier : (uint8_t)DM_POSE_NONE;
    }

    // 预留 6DoF 更新入口（带坐姿安全限幅与失锁无缝平滑衰减回退 3DoF）
    void UpdateFrom6Dof(const Vec3& rawPos, const Quat& rot, uint64_t qpcTs,
                        bool rotOk, bool posOk, bool reloc, float dtSec) {
        head_.rot = rot;
        head_.qpcTs = qpcTs;
        head_.rotValid = rotOk;
        head_.relocalizing = reloc;
        if (posOk) {
            Vec3 rel = (rawPos - originPos_) * cfg_.posScale;
            float len = rel.Len();
            if (len > cfg_.posClampMeters && len > 1e-5f) {
                rel = rel * (cfg_.posClampMeters / len);
            }
            head_.pos = rel;
            head_.posValid = true;
            head_.tier = (uint8_t)DM_POSE_6DOF_VR6DOF;
        } else {
            // 6DoF 暂时失锁时平滑阻尼衰减，防止窗口瞬移跳变
            float damp = (dtSec > 0.0f && dtSec < 0.1f) ? (1.0f - dtSec * 3.0f) : 0.97f;
            if (damp < 0.0f) damp = 0.0f;
            head_.pos = head_.pos * damp;
            head_.posValid = false;
            head_.tier = rotOk ? (uint8_t)DM_POSE_3DOF_HMD : (uint8_t)DM_POSE_NONE;
        }
    }

    void SetOriginPos(const Vec3& p) { originPos_ = p; }
    Vec3 OriginPos() const { return originPos_; }
    void RecenterPos(const Vec3& rawPos) { originPos_ = rawPos; head_.pos = Vec3(0, 0, 0); }
    void SetConfig(const DmPoseConfig& c) { cfg_ = c; }
    const DmPoseConfig& Config() const { return cfg_; }
    void UpdateController(int hand, const DmCtrlRawPose& c) { ctrl_[hand & 1] = c; }
    void ClearControllers() { ctrl_[0] = DmCtrlRawPose{}; ctrl_[1] = DmCtrlRawPose{}; }
    void SetOwnsUvcCamera(bool owns) { ownsCamera_ = owns; }

private:
    DmPoseConfig  cfg_{};
    DmHeadPose    head_{};
    DmCtrlRawPose ctrl_[2]{};
    Vec3          originPos_{};
    bool          ownsCamera_ = false;
};
