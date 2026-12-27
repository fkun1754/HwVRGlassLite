// dm_handtrack.h —— 原生双目光学手部追踪 + 21 关节 3D 骨架估算（Monado Mercury ONNX + 动态 ORT 加载）
// 零编译期外部依赖：运行时动态加载 models\onnxruntime.dll，缺失时静默禁用零崩溃、零 CPU 开销。
#pragma once
#include <windows.h>
#include <stdint.h>
#include "dm_math.h"
#include "dm_cam.h"
#include "dm_pose.h"

// 21 关节连接骨骼表（MediaPipe / Monado Mercury 21 关节顺序）：
//   0=Wrist
//   1..4=Thumb (CMC, MCP, IP, TIP)
//   5..8=Index (MCP, PIP, DIP, TIP)
//   9..12=Middle (MCP, PIP, DIP, TIP)
//   13..16=Ring (MCP, PIP, DIP, TIP)
//   17..20=Pinky (MCP, PIP, DIP, TIP)
static const int kDmHandBones[20][2] = {
    // 拇指
    { 0,  1}, { 1,  2}, { 2,  3}, { 3,  4},
    // 食指
    { 0,  5}, { 5,  6}, { 6,  7}, { 7,  8},
    // 中指
    { 0,  9}, { 9, 10}, {10, 11}, {11, 12},
    // 无名指
    { 0, 13}, {13, 14}, {14, 15}, {15, 16},
    // 小指
    { 0, 17}, {17, 18}, {18, 19}, {19, 20},
};

struct DmHandSkeleton {
    bool  valid          = false;
    bool  isRight        = true;
    float confidence     = 0.0f;
    Vec3  joints[21];                // 世界系 3D 位置（米，OpenVR 右手系：+X右 +Y上 -Z前）
    float pinchStrength  = 0.0f;     // 0..1（拇指尖#4 与 食指尖#8 3D 距离：<=2.2cm=1.0, >=6.5cm=0.0）
    bool  pinching       = false;    // 主捏合（带双帧迟滞，映射左键/触发器）
    bool  middlePinching = false;    // 中指捏合（拇指尖#4 与 中指尖#12，映射右键）
    Vec3  aimOrigin;                 // 平滑后的食指掌指关节 / 掌心原点（世界系）
    Vec3  aimDir;                    // 归一化人体工学瞄准射线（肩/眼锚点穿过捏合稳定点）
};

class DmHandTrack {
public:
    DmHandTrack();
    ~DmHandTrack();

    // 动态加载 onnxruntime.dll 与 Mercury 灰度手部模型并启动后台推理线程；
    // 缺少 DLL 或模型时记录日志并返回 false（安全禁用，零崩溃、零 CPU 开销）。
    bool Start();
    void Stop();

    bool IsAvailable() const { return available_; }

    // 非阻塞投递最新双目灰度帧（1280x480 8bit，左 640x480 + 右 640x480）及同步头姿。
    // 单槽邮箱覆盖旧帧，绝不阻塞 90Hz 渲染主线程。
    void SubmitStereoFrame(const uint8_t* gray1280x480,
                           const DmCamCalib& calib,
                           const Quat& headRot,
                           const Vec3& headPos);

    // 线程安全读取最新双手骨架（outHands[0]=左手，outHands[1]=右手）；使用最近提交的头姿变换到世界系。
    bool GetHands(DmHandSkeleton outHands[2]) const;

    // 实时头姿同步版本：使用当前渲染帧的 liveHeadRot / liveHeadPos 将 HMD 局部系平滑骨架实时投影到世界系，
    // 转头时骨架零滞后、零跳动。
    bool GetHands(DmHandSkeleton outHands[2], const Quat& liveHeadRot, const Vec3& liveHeadPos) const;

    // 将指定手（0=左，1=右）的捏合与瞄准射线映射为 DmCtrlRawPose，供 DmHandInteractor 无缝消费。
    void BuildCtrlPose(int handIdx, DmCtrlRawPose* outCtrl) const;
    void BuildCtrlPose(int handIdx, DmCtrlRawPose* outCtrl, const Quat& liveHeadRot, const Vec3& liveHeadPos) const;

private:
    struct Impl;
    Impl* impl_      = NULL;
    bool  available_ = false;
};
