// dm_cam.h —— 6DoF 套件双目透视摄像头采集（DirectShow，原生 UVC，零外部依赖）
// 硬件：6DoF Gaming Kit Par-CG012 (VID_12D1 & PID_3A09)
// 原始帧：DirectShow 640x481 YUY2 @ 45fps，实际为 1280x480 8bit 灰度双目拼接
//   行 0..479：左半 x=0..639 = 左摄像头(Cam0)，右半 x=640..1279 = 右摄像头(Cam1)
//   行 480   ：帧元数据，bytes[22..23] = 曝光微秒（~121us 为 IR 追踪暗帧，~21175us 为正常透视帧 15fps）
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <stdint.h>
#include <string>
#include "dm_math.h"

struct DmCamCalib {
    // 相机内参 [2][4]: fx, fy, cx, cy（640x480 坐标系）
    float intr[2][4];
    // FTheta 鱼眼畸变 [2][4]: k0, k1, k3, k4
    float dist[2][4];
    // 半角立体校正旋转 [2][3]: yaw, pitch, roll（度，bouguet 关闭时回退用）
    float rectYpr[2][3];
    // 华为官方 Camera1 相对 Camera0 外参 extrinsicTcm (q=[x,y,z,w], t=[tx,ty,tz])
    float tcmQ[4];
    float tcmT[3];
    // Bouguet stereoRectify 计算的共面校正矩阵 [2][3][3]（rect -> cam，列向量约定）
    float rectMat[2][3][3];
    int   useBouguet;     // 1 = 官方 Bouguet 共面立体校正（消掉垂直视差）
    int   atwOn;
    float atwCapMs;
    float atwPredMs;
    float gamma;
    // 公共视角微调（度）
    float comYpr[3];
    // 眼位重投影参数（mm）
    float realBaseMm;
    float syncDistMm;
    float ipdMm;
    // 视野缩放（1.0 = 1:1 真实世界角尺度）
    float zoom;
    int   swapEyes;
    int   mirrorX;
};

struct DmCam {
    static const uint32_t kEyeW  = 640;
    static const uint32_t kEyeH  = 480;
    static const uint32_t kTexW  = 1280;
    static const uint32_t kTexH  = 480;

    ID3D11Texture2D*          tex = NULL;
    ID3D11ShaderResourceView* srv = NULL;

    DmCamCalib calib;

    // 运行状态（只读查看）
    bool     started      = false;
    bool     externalMode = false;   // true = 外部帧注入模式（与 VR6DOF.dll 共存，不独占打开 UVC）
    bool     ready        = false;   // 已采集到至少 1 帧有效透视帧
    bool     connected    = false;   // DirectShow 管线或外部帧源正在流式传输
    uint32_t brightFrames = 0;       // 有效透视帧计数
    uint32_t irSkipped    = 0;       // 过滤掉的 IR 暗帧计数
    float    agcGain      = 1.6f;    // 当前平滑 AGC 增益
    float    rawMean      = 0.0f;    // 最近帧平均亮度（0..255）
    double   camFps       = 0.0;     // 实测有效透视帧率（~15fps）
    std::string lastErr;
    std::wstring devName;

    DmCam();
    ~DmCam();

    void LoadDefaultCalib();
    void TryLoadCamPatchIni();       // 可选：读取同目录或父目录的 cam_patch.ini 校准参数

    // 异步启动/停止采集线程（不阻塞渲染循环；关闭时立即释放 UVC 设备不与 VR 模式冲突）
    bool Start();
    // 外部帧注入模式（6DoF 活跃时由 VR6DOF.dll BufferCB frame-tap 喂帧，零 UVC 冲突）
    bool StartExternal();
    void PushExternalFrame(const uint8_t* data, long len);
    bool IsExternalMode() const { return externalMode; }
    uint64_t ExternalFrameCount() const { return extFrames_; }
    void Stop();

    // 每帧渲染前调用：记录当前头姿（用于 GPU 3DoF ATW 和 AGC 转动冻结）
    void RecordPose(const Quat& headRot, bool valid);

    // 将最新帧上传到 D3D11 R8_UNORM 纹理（1280x480）；无新帧时零开销
    bool UploadToGpu(ID3D11Device* dev, ID3D11DeviceContext* ctx);
    void ReleaseGpu();

    bool HasFrame() const { return ready && srv != NULL; }
    // 拷贝最新一帧 1280x480 8bit 灰度双目图（左 0..639 = Cam0，右 640..1279 = Cam1）；若 seq 未变化返回 false
    bool CopyLatestStereoGray(uint8_t* out1280x480, uint32_t* inOutSeq, uint64_t* outQpc = NULL) const;

    // 计算当前帧的 3DoF ATW 旋转矩阵（相机针孔坐标系，列向量约定，直接喂给 PSPass）
    // rotNowEye: 当前渲染眼的朝向矩阵（已含 rollLeft/rollRight）
    // headValid: IMU 是否有效
    void ComputeAtwMatrix(const M4& rotNowEye, bool headValid, float outAtwCam[3][3]) const;

    // 生成指定相机的立体校正 3x3 矩阵（MakeYPRMat，列向量约定）
    static void MakeYPRMat(float yawDeg, float pitchDeg, float rollDeg, float M[3][3]);
    static void MatMul3(const float A[3][3], const float B[3][3], float O[3][3]);
    // 官方 GAAVST3::stereoRectify（Bouguet 共面校正）：输入 Tcm (c0->c1)，输出 R0_inv/R1_inv（rect->cam）
    static void ComputeStereoRectify(const float tcmQ[4], const float tcmT[3],
                                     float outR0[3][3], float outR1[3][3]);

    // 内部回调（供 SampleGrabber 调用）
    void OnRawBuffer(const uint8_t* data, long len);

private:
    struct PoseRec {
        uint64_t qpc;
        Quat     rot;
        bool     valid;
    };
    static const int kPoseRingN = 128;

    CRITICAL_SECTION cs_;
    HANDLE           thread_    = NULL;
    HANDLE           stopEvt_   = NULL;
    volatile LONG    stopping_  = 0;

    uint8_t*         stageBuf_  = NULL;   // 1280*480 8bit 灰度
    uint64_t         stageQpc_  = 0;
    uint32_t         stageSeq_  = 0;
    uint32_t         uploadSeq_ = 0;
    uint64_t         uploadQpc_ = 0;

    // AGC 平滑状态
    double           smMean_    = 0.0;
    bool             agcFrozen_ = false;
    float            poseRate_  = 0.0f;   // 头部角速度（°/s）

    // FPS 统计
    uint64_t         fpsT0_     = 0;
    uint32_t         fpsCount_  = 0;
    int64_t          qpf_       = 0;

    // 位姿历史环形缓冲（主线程写，读/写均加轻量锁）
    mutable CRITICAL_SECTION poseCs_;
    PoseRec          poseRing_[kPoseRingN];
    int              poseHead_  = 0;
    int              poseCount_ = 0;

    // 帧到达节拍拟合（消除 USB/DirectShow 调度抖动）
    double           rcFitMs_   = 0.0;
    double           rcLastMs_  = 0.0;
    double           rcPeriod_  = 66.6667;
    int              rcSeen_    = 0;

    // 外部帧注入诊断统计
    volatile uint64_t extFrames_      = 0;
    bool              extLoggedFirst_ = false;

    bool PoseAtQpc(uint64_t targetQpc, Quat* outRot) const;
    static DWORD WINAPI ThreadEntry(LPVOID param);
    void ThreadMain();
};
