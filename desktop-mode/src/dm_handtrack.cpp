// dm_handtrack.cpp —— 原生双目光学手部追踪实现（Monado Mercury 灰度 ONNX + 时序稳定化）
// 稳定化设计（对照 RayforLoy/Monado_CV10 PR #3: hg_sync.cpp / hg_depth_filter.hpp / hg_pinch.hpp）：
//   1. 时序 ROI 跟踪 + lastKeypoints 反馈：跟踪中复用上一帧 21 关节包络框 + EMA 平滑，
//      并将上一帧归一化关节送入 lastKeypoints[1,42] (useLastKeypoints=1)，大幅消除 160x160 检测框跳动。
//   2. 稳健双目三角化 + 异常值抑制：掌部中位深度 + 专用慢速 Z 轴 1€ 滤波；单目回退平滑衔接不跳变；
//      工作空间深度限幅 (0.18m..0.85m)、单帧跳变限幅（腕<=10cm / 指<=6cm）、20 根骨骼生理长度约束。
//   3. HMD 局部系 3D 1€ 滤波（XY 1.2Hz / Z 0.55Hz, beta=0.8）+ 2.5mm 静止死区 + 实时头姿重投影：
//      平滑在 HMD 局部系完成，读取时用当前渲染帧头姿实时变换到世界系，转头零滞后零跳动。
//   4. 存在性迟滞（连续 2 帧确认上线 + 180ms 丢帧滑行）与捏合双帧迟滞 + 3 帧中值滤波防双击抖动。
#include "dm_handtrack.h"
#include "dm_log.h"
#include "dm_oneeuro.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

// ---------------------------------------------------------------- 最小内嵌 ONNX Runtime C API 子集
// 槽位索引对照 Microsoft ONNX Runtime v1.20.1 onnxruntime_c_api.h（0..100 自 ORT 1.0 起 ABI 向后兼容）
namespace {

struct OrtEnv;
struct OrtStatus;
struct OrtMemoryInfo;
struct OrtSession;
struct OrtValue;
struct OrtRunOptions;
struct OrtSessionOptions;

typedef const void* const* OrtApiTable;

struct OrtApiBaseMin {
    const void* (WINAPI *GetApi)(uint32_t version);
    const char* (WINAPI *GetVersionString)(void);
};

typedef const OrtApiBaseMin* (WINAPI *PFN_OrtGetApiBase)(void);

typedef const char* (WINAPI *PFN_OrtGetErrorMessage)(const OrtStatus* status);
typedef OrtStatus*  (WINAPI *PFN_OrtCreateEnv)(int log_severity_level, const char* logid, OrtEnv** out);
typedef OrtStatus*  (WINAPI *PFN_OrtCreateSession)(const OrtEnv* env, const wchar_t* model_path,
                                                   const OrtSessionOptions* options, OrtSession** out);
typedef OrtStatus*  (WINAPI *PFN_OrtRun)(OrtSession* session, const OrtRunOptions* run_options,
                                         const char* const* input_names, const OrtValue* const* inputs, size_t input_len,
                                         const char* const* output_names, size_t output_names_len, OrtValue** outputs);
typedef OrtStatus*  (WINAPI *PFN_OrtCreateSessionOptions)(OrtSessionOptions** options);
typedef OrtStatus*  (WINAPI *PFN_OrtSetGraphOptLevel)(OrtSessionOptions* options, int level);
typedef OrtStatus*  (WINAPI *PFN_OrtSetIntraOpThreads)(OrtSessionOptions* options, int n);
typedef OrtStatus*  (WINAPI *PFN_OrtSetInterOpThreads)(OrtSessionOptions* options, int n);
typedef OrtStatus*  (WINAPI *PFN_OrtCreateTensorWithData)(const OrtMemoryInfo* info, void* p_data, size_t p_data_len,
                                                          const int64_t* shape, size_t shape_len, int type, OrtValue** out);
typedef OrtStatus*  (WINAPI *PFN_OrtGetTensorMutableData)(OrtValue* value, void** out);
typedef OrtStatus*  (WINAPI *PFN_OrtCreateCpuMemoryInfo)(int alloc_type, int mem_type, OrtMemoryInfo** out);
typedef void        (WINAPI *PFN_OrtReleaseEnv)(OrtEnv* p);
typedef void        (WINAPI *PFN_OrtReleaseStatus)(OrtStatus* p);
typedef void        (WINAPI *PFN_OrtReleaseMemoryInfo)(OrtMemoryInfo* p);
typedef void        (WINAPI *PFN_OrtReleaseSession)(OrtSession* p);
typedef void        (WINAPI *PFN_OrtReleaseValue)(OrtValue* p);
typedef void        (WINAPI *PFN_OrtReleaseSessionOptions)(OrtSessionOptions* p);

struct OrtRuntime {
    HMODULE dll = NULL;
    PFN_OrtGetErrorMessage       GetErrorMessage       = NULL;
    PFN_OrtCreateEnv             CreateEnv             = NULL;
    PFN_OrtCreateSession         CreateSession         = NULL;
    PFN_OrtRun                   Run                   = NULL;
    PFN_OrtCreateSessionOptions  CreateSessionOptions  = NULL;
    PFN_OrtSetGraphOptLevel      SetGraphOptLevel      = NULL;
    PFN_OrtSetIntraOpThreads     SetIntraOpThreads     = NULL;
    PFN_OrtSetInterOpThreads     SetInterOpThreads     = NULL;
    PFN_OrtCreateTensorWithData  CreateTensorWithData  = NULL;
    PFN_OrtGetTensorMutableData  GetTensorMutableData  = NULL;
    PFN_OrtCreateCpuMemoryInfo   CreateCpuMemoryInfo   = NULL;
    PFN_OrtReleaseEnv            ReleaseEnv            = NULL;
    PFN_OrtReleaseStatus         ReleaseStatus         = NULL;
    PFN_OrtReleaseMemoryInfo     ReleaseMemoryInfo     = NULL;
    PFN_OrtReleaseSession        ReleaseSession        = NULL;
    PFN_OrtReleaseValue          ReleaseValue          = NULL;
    PFN_OrtReleaseSessionOptions ReleaseSessionOptions = NULL;

    bool Load(const std::wstring& dllPath, std::string* outErr) {
        dll = LoadLibraryW(dllPath.c_str());
        if (!dll) {
            if (outErr) *outErr = "LoadLibraryW(onnxruntime.dll) failed";
            return false;
        }
        PFN_OrtGetApiBase pGetBase = (PFN_OrtGetApiBase)(void*)GetProcAddress(dll, "OrtGetApiBase");
        if (!pGetBase) {
            if (outErr) *outErr = "GetProcAddress(OrtGetApiBase) failed";
            Unload();
            return false;
        }
        const OrtApiBaseMin* base = pGetBase();
        if (!base || !base->GetApi) {
            if (outErr) *outErr = "OrtGetApiBase returned null";
            Unload();
            return false;
        }
        OrtApiTable tbl = (OrtApiTable)base->GetApi(16);
        if (!tbl) tbl = (OrtApiTable)base->GetApi(14);
        if (!tbl) {
            if (outErr) *outErr = "OrtApiBase::GetApi(16) returned null";
            Unload();
            return false;
        }
        GetErrorMessage       = (PFN_OrtGetErrorMessage)tbl[2];
        CreateEnv             = (PFN_OrtCreateEnv)tbl[3];
        CreateSession         = (PFN_OrtCreateSession)tbl[7];
        Run                   = (PFN_OrtRun)tbl[9];
        CreateSessionOptions  = (PFN_OrtCreateSessionOptions)tbl[10];
        SetGraphOptLevel      = (PFN_OrtSetGraphOptLevel)tbl[23];
        SetIntraOpThreads     = (PFN_OrtSetIntraOpThreads)tbl[24];
        SetInterOpThreads     = (PFN_OrtSetInterOpThreads)tbl[25];
        CreateTensorWithData  = (PFN_OrtCreateTensorWithData)tbl[49];
        GetTensorMutableData  = (PFN_OrtGetTensorMutableData)tbl[51];
        CreateCpuMemoryInfo   = (PFN_OrtCreateCpuMemoryInfo)tbl[69];
        ReleaseEnv            = (PFN_OrtReleaseEnv)tbl[92];
        ReleaseStatus         = (PFN_OrtReleaseStatus)tbl[93];
        ReleaseMemoryInfo     = (PFN_OrtReleaseMemoryInfo)tbl[94];
        ReleaseSession        = (PFN_OrtReleaseSession)tbl[95];
        ReleaseValue          = (PFN_OrtReleaseValue)tbl[96];
        ReleaseSessionOptions = (PFN_OrtReleaseSessionOptions)tbl[100];

        if (!CreateEnv || !CreateSession || !Run || !CreateSessionOptions ||
            !CreateTensorWithData || !GetTensorMutableData || !CreateCpuMemoryInfo ||
            !ReleaseEnv || !ReleaseStatus || !ReleaseMemoryInfo || !ReleaseSession ||
            !ReleaseValue || !ReleaseSessionOptions) {
            if (outErr) *outErr = "OrtApi missing required function pointers";
            Unload();
            return false;
        }
        return true;
    }

    bool Check(OrtStatus* st, const char* tag) const {
        if (!st) return true;
        const char* msg = GetErrorMessage ? GetErrorMessage(st) : "unknown ORT error";
        DmLog("手部追踪：ORT %s 失败: %s", tag, msg ? msg : "null");
        if (ReleaseStatus) ReleaseStatus(st);
        return false;
    }

    void Unload() {
        if (dll) { FreeLibrary(dll); dll = NULL; }
    }
};

// ---------------------------------------------------------------- 常量与生理约束参数
static const int      kDetSize       = 160;
static const int      kKpSize        = 128;
static const int      kHmSize        = 22;
static const float    kDetMinConf    = 0.62f;   // 贴近 Mercury 0.70，过滤背景误检
static const float    kHandMinConf   = 0.94f;   // Mercury 注释: 真实手部 sigmoid 通常 >= 0.97
static const float    kMinDepthM     = 0.18f;   // 合理臂展近限（米）
static const float    kMaxDepthM     = 0.85f;   // 合理臂展远限（米）
static const float    kMaxWristStepM = 0.10f;   // 单帧手腕最大允许位移（米）
static const float    kMaxFingerStepM= 0.06f;   // 单帧指节相对手腕最大变化（米）
static const float    kDeadzoneM     = 0.0025f; // 静止死区 2.5mm
static const uint64_t kCoastMs       = 180;     // 丢帧滑行保持时间（ms）
static const int      kShowConfirmN  = 2;       // 连续 2 帧有效才上线显示

// 20 根骨骼生理长度上下限（米，对应 kDmHandBones[0..19]）
static const float kBoneMinLen[20] = {
    0.022f, 0.022f, 0.018f, 0.015f,  // 拇指 0-1-2-3-4
    0.055f, 0.022f, 0.014f, 0.012f,  // 食指 0-5-6-7-8
    0.055f, 0.024f, 0.015f, 0.012f,  // 中指 0-9-10-11-12
    0.050f, 0.022f, 0.014f, 0.012f,  // 无名指 0-13-14-15-16
    0.045f, 0.018f, 0.012f, 0.010f,  // 小指 0-17-18-19-20
};
static const float kBoneMaxLen[20] = {
    0.065f, 0.055f, 0.048f, 0.042f,  // 拇指
    0.115f, 0.060f, 0.045f, 0.036f,  // 食指
    0.115f, 0.065f, 0.048f, 0.036f,  // 中指
    0.110f, 0.060f, 0.045f, 0.036f,  // 无名指
    0.105f, 0.050f, 0.038f, 0.032f,  // 小指
};

static bool FileExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return (a != INVALID_FILE_ATTRIBUTES) && ((a & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

static inline Vec3 Cross3(const Vec3& a, const Vec3& b) {
    return Vec3(a.y * b.z - a.z * b.y,
                a.z * b.x - a.x * b.z,
                a.x * b.y - a.y * b.x);
}

static inline float Dot3(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static inline float Sigmoidf(float x) {
    if (x > 20.0f) return 1.0f;
    if (x < -20.0f) return 0.0f;
    return 1.0f / (1.0f + expf(-x));
}

static inline float MapRange(float v, float inMin, float inMax, float outMin, float outMax) {
    return outMin + (v - inMin) * (outMax - outMin) / (inMax - inMin);
}

static inline float Median3(float a, float b, float c) {
    if (a > b) { float t = a; a = b; b = t; }
    if (b > c) { float t = b; b = c; c = t; }
    if (a > b) { float t = a; a = b; b = t; }
    return b;
}

static inline uint8_t SampleBilinearU8(const uint8_t* img, int w, int h, int stride, float x, float y) {
    if (x < 0.0f || y < 0.0f || x >= (float)(w - 1) || y >= (float)(h - 1)) {
        int ix = (int)floorf(x + 0.5f);
        int iy = (int)floorf(y + 0.5f);
        if (ix < 0 || iy < 0 || ix >= w || iy >= h) return 0;
        return img[iy * stride + ix];
    }
    int x0 = (int)x;
    int y0 = (int)y;
    float fx = x - (float)x0;
    float fy = y - (float)y0;
    const uint8_t* r0 = img + y0 * stride + x0;
    const uint8_t* r1 = r0 + stride;
    float v0 = (float)r0[0] * (1.0f - fx) + (float)r0[1] * fx;
    float v1 = (float)r1[0] * (1.0f - fx) + (float)r1[1] * fx;
    float v  = v0 * (1.0f - fy) + v1 * fy;
    int iv   = (int)(v + 0.5f);
    return (uint8_t)(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
}

// Monado Mercury 标准灰度归一化：均值 0.5、标准差 0.25
static bool NormalizeGrayToFloat(const uint8_t* src, int w, int h, float* dst) {
    const int n = w * h;
    double sum = 0.0, sumSq = 0.0;
    for (int i = 0; i < n; i++) {
        double v = (double)src[i] / 255.0;
        sum += v;
        sumSq += v * v;
    }
    double mean = sum / (double)n;
    double var  = sumSq / (double)n - mean * mean;
    if (var <= 1e-8) {
        for (int i = 0; i < n; i++) dst[i] = 0.5f;
        return false;
    }
    double sd = sqrt(var);
    float gain  = (float)(0.25 / sd);
    float shift = (float)(0.5 - mean * 0.25 / sd);
    for (int i = 0; i < n; i++) {
        dst[i] = ((float)src[i] / 255.0f) * gain + shift;
    }
    return true;
}

// 640x480 灰度图等比黑边缩放到 160x160（宽满 160、高 120 居中，上下各 20px 黑边）
static void PrepareDetectorInput(const uint8_t* eye640x480, int stride,
                                 uint8_t tmp160[kDetSize * kDetSize],
                                 float dst160[kDetSize * kDetSize],
                                 float* outScale, float* outPadY) {
    const float scale = (float)kDetSize / (float)DmCam::kEyeW; // 0.25
    const int scaledH = (int)(DmCam::kEyeH * scale + 0.5f);    // 120
    const int padY    = (kDetSize - scaledH) / 2;              // 20
    memset(tmp160, 0, kDetSize * kDetSize);

    for (int dy = 0; dy < scaledH; dy++) {
        int sy0 = dy * 4;
        uint8_t* drow = tmp160 + (dy + padY) * kDetSize;
        for (int dx = 0; dx < kDetSize; dx++) {
            int sx0 = dx * 4;
            int acc = 0;
            for (int ky = 0; ky < 4; ky++) {
                const uint8_t* srow = eye640x480 + (sy0 + ky) * stride + sx0;
                acc += srow[0] + srow[1] + srow[2] + srow[3];
            }
            drow[dx] = (uint8_t)((acc + 8) >> 4);
        }
    }
    NormalizeGrayToFloat(tmp160, kDetSize, kDetSize, dst160);
    *outScale = 1.0f / scale; // 4.0
    *outPadY  = (float)padY;
}

// 裁切 128x128 手部区域并归一化；右手 (handIdx==1) 水平翻转以匹配 Mercury 左手训练分布
static bool PrepareKeypointCrop(const uint8_t* eye640x480, int stride,
                                float cx, float cy, float boxSize, bool flipX,
                                uint8_t tmp128[kKpSize * kKpSize],
                                float dst128[kKpSize * kKpSize]) {
    float half = boxSize * 0.5f;
    if (half < 20.0f) half = 20.0f;
    for (int dy = 0; dy < kKpSize; dy++) {
        float v = ((float)dy + 0.5f) / (float)kKpSize;
        float sy = cy - half + v * (2.0f * half);
        uint8_t* drow = tmp128 + dy * kKpSize;
        for (int dx = 0; dx < kKpSize; dx++) {
            float u = ((float)dx + 0.5f) / (float)kKpSize;
            if (flipX) u = 1.0f - u;
            float sx = cx - half + u * (2.0f * half);
            drow[dx] = SampleBilinearU8(eye640x480, DmCam::kEyeW, DmCam::kEyeH, stride, sx, sy);
        }
    }
    return NormalizeGrayToFloat(tmp128, kKpSize, kKpSize, dst128);
}

// 22x22 热图亚像素质心解码（对齐 hg_model.cpp::refine_center_of_distribution）
static void DecodeHeatmap2D(const float* hm, float* outX, float* outY, float* outConf) {
    int bestIdx = 0;
    float bestVal = hm[0];
    for (int i = 1; i < kHmSize * kHmSize; i++) {
        if (hm[i] > bestVal) { bestVal = hm[i]; bestIdx = i; }
    }
    int cy = bestIdx / kHmSize;
    int cx = bestIdx % kHmSize;
    int r = 3;
    int x0 = (cx - r < 0) ? 0 : (cx - r);
    int x1 = (cx + r >= kHmSize) ? (kHmSize - 1) : (cx + r);
    int y0 = (cy - r < 0) ? 0 : (cy - r);
    int y1 = (cy + r >= kHmSize) ? (kHmSize - 1) : (cy + r);
    float sum = 0.0f, sx = 0.0f, sy = 0.0f;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            float v = hm[y * kHmSize + x];
            if (v > 0.0f) {
                sum += v;
                sx += v * ((float)x + 0.5f);
                sy += v * ((float)y + 0.5f);
            }
        }
    }
    if (sum > 1e-6f) {
        *outX = sx / sum;
        *outY = sy / sum;
    } else {
        *outX = (float)cx + 0.5f;
        *outY = (float)cy + 0.5f;
    }
    *outConf = bestVal;
}

static float DecodeDepth1D(const float* bins) {
    float sum = 0.0f, acc = 0.0f;
    for (int i = 0; i < kHmSize; i++) {
        float v = Clampf(bins[i], 0.0f, 1.0f);
        sum += v;
        acc += v * (float)i;
    }
    if (sum < 1e-5f) return 0.0f;
    float c = acc / sum;
    return ((c + 0.5f) / (float)kHmSize - 0.5f) * 3.0f; // [-1.5, 1.5]
}

// FTheta 鱼眼像素 -> 相机归一化射线（OpenCV 坐标系：+X右 +Y下 +Z前）
static Vec3 UnprojectFTheta(float u, float v, const float intr[4], const float dist[4]) {
    float xd = (u - intr[2]) / intr[0];
    float yd = (v - intr[3]) / intr[1];
    float rd = sqrtf(xd * xd + yd * yd);
    if (rd < 1e-6f) return Vec3(0.0f, 0.0f, 1.0f);

    float th = Clampf(rd, 0.0f, 1.45f);
    for (int it = 0; it < 5; it++) {
        float t2 = th * th;
        float t4 = t2 * t2;
        float t6 = t4 * t2;
        float t8 = t4 * t4;
        float f  = th * (1.0f + dist[0]*t2 + dist[1]*t4 + dist[2]*t6 + dist[3]*t8) - rd;
        float df = 1.0f + 3.0f*dist[0]*t2 + 5.0f*dist[1]*t4 + 7.0f*dist[2]*t6 + 9.0f*dist[3]*t8;
        if (fabsf(df) < 1e-5f) break;
        th = Clampf(th - f / df, 0.0f, 1.45f);
    }
    float s = tanf(th) / rd;
    return Vec3(xd * s, yd * s, 1.0f).Norm();
}

// 相机射线 -> 共面校正系射线（rectMat 是 rect -> cam，转置后为 cam -> rect）
static Vec3 CamToRectRay(const Vec3& rayCam, const float rectMat[3][3]) {
    return Vec3(rectMat[0][0] * rayCam.x + rectMat[1][0] * rayCam.y + rectMat[2][0] * rayCam.z,
                rectMat[0][1] * rayCam.x + rectMat[1][1] * rayCam.y + rectMat[2][1] * rayCam.z,
                rectMat[0][2] * rayCam.x + rectMat[1][2] * rayCam.y + rectMat[2][2] * rayCam.z);
}

// 由前向方向向量（-Z 局部轴指向 dir）构造无万向锁朝向四元数
static Quat QuatFromForward(const Vec3& fwdIn) {
    Vec3 fwd = fwdIn.Norm();
    Vec3 upRef(0.0f, 1.0f, 0.0f);
    if (fabsf(Dot3(fwd, upRef)) > 0.98f) upRef = Vec3(0.0f, 0.0f, -1.0f);
    Vec3 right = Cross3(fwd, upRef).Norm();
    Vec3 up    = Cross3(right, fwd).Norm();
    M4 m = M4::Identity();
    m.m[0][0] = right.x; m.m[0][1] = right.y; m.m[0][2] = right.z;
    m.m[1][0] = up.x;    m.m[1][1] = up.y;    m.m[1][2] = up.z;
    m.m[2][0] = -fwd.x;  m.m[2][1] = -fwd.y;  m.m[2][2] = -fwd.z;
    return QuatFromM4(m);
}

// 沿 20 根骨骼由腕部向外执行生理长度约束，防止单指拉伸或塌缩
static void EnforceAnatomicalBones(Vec3 joints[21]) {
    for (int b = 0; b < 20; b++) {
        int p = kDmHandBones[b][0];
        int c = kDmHandBones[b][1];
        Vec3 d = joints[c] - joints[p];
        float len = d.Len();
        if (len < 1e-5f) {
            joints[c] = joints[p] + Vec3(0.0f, kBoneMinLen[b], 0.0f);
        } else if (len < kBoneMinLen[b]) {
            joints[c] = joints[p] + d * (kBoneMinLen[b] / len);
        } else if (len > kBoneMaxLen[b]) {
            joints[c] = joints[p] + d * (kBoneMaxLen[b] / len);
        }
    }
}

// 平滑死区：微小抖动 (< deadzone) 完全锁定，deadzone..2*deadzone 平滑过渡
static inline Vec3 ApplyDeadzone(const Vec3& prev, const Vec3& cur, float dz) {
    Vec3 d = cur - prev;
    float len = d.Len();
    if (len <= dz) return prev;
    if (len < dz * 2.0f) {
        float t = (len - dz) / dz;
        return prev + d * t;
    }
    return cur;
}

struct EyeDet {
    bool  found = false;
    float conf  = 0.0f;
    float cx    = 0.0f;
    float cy    = 0.0f;
    float size  = 0.0f;
};

struct EyeKp {
    bool  valid = false;
    float conf  = 0.0f;
    float u[21];
    float v[21];
    float relDepth[21];
    float kpConf[21];
};

// 每只手、每只眼的时序 ROI 跟踪状态（借鉴 Monado Mercury hg_sync.cpp）
struct EyeTrackState {
    bool  hasRoi       = false;
    float cx           = 320.0f;
    float cy           = 240.0f;
    float size         = 180.0f;
    bool  hasLastKp    = false;
    float lastU[21];
    float lastV[21];
    int   missedFrames = 0;

    void Reset() {
        hasRoi       = false;
        hasLastKp    = false;
        missedFrames = 0;
    }

    // 用新检测框平滑更新 ROI（消除 160x160 逐帧框抖动）
    void UpdateFromDet(const EyeDet& d) {
        if (!hasRoi) {
            cx   = d.cx;
            cy   = d.cy;
            size = d.size;
        } else {
            cx   = 0.65f * cx   + 0.35f * d.cx;
            cy   = 0.65f * cy   + 0.35f * d.cy;
            size = 0.75f * size + 0.25f * d.size;
        }
        hasRoi       = true;
        missedFrames = 0;
    }

    // 用已追踪到的 21 关节包络框更新下一帧 ROI（更稳且允许跳过检测模型）
    void UpdateFromKp(const EyeKp& kp) {
        float minX = kp.u[0], maxX = kp.u[0];
        float minY = kp.v[0], maxY = kp.v[0];
        for (int j = 0; j < 21; j++) {
            lastU[j] = kp.u[j];
            lastV[j] = kp.v[j];
            if (kp.u[j] < minX) minX = kp.u[j];
            if (kp.u[j] > maxX) maxX = kp.u[j];
            if (kp.v[j] < minY) minY = kp.v[j];
            if (kp.v[j] > maxY) maxY = kp.v[j];
        }
        float ncx = 0.5f * (minX + maxX);
        float ncy = 0.5f * (minY + maxY);
        float span = (maxX - minX) > (maxY - minY) ? (maxX - minX) : (maxY - minY);
        float nsz = Clampf(span * 1.48f, 76.0f, 440.0f);
        if (!hasRoi) {
            cx = ncx; cy = ncy; size = nsz;
        } else {
            cx   = 0.58f * cx   + 0.42f * ncx;
            cy   = 0.58f * cy   + 0.42f * ncy;
            size = 0.72f * size + 0.28f * nsz;
        }
        hasRoi       = true;
        hasLastKp    = true;
        missedFrames = 0;
    }
};

// HMD 局部系平滑后的单手状态（读取时再按 liveHeadRot / liveHeadPos 实时投影到世界系）
struct LocalHandState {
    bool     valid          = false;
    bool     isRight        = true;
    float    confidence     = 0.0f;
    Vec3     joints[21];          // HMD 局部系 (+X右 +Y上 -Z前)
    float    pinchStrength  = 0.0f;
    bool     pinching       = false;
    bool     middlePinching = false;
    Vec3     aimOrigin;           // HMD 局部系
    Vec3     aimDir;              // HMD 局部系单位方向
    uint64_t lastValidMs    = 0;
};

struct HandFilterState {
    DmOneEuro jx[21], jy[21], jz[21];
    DmOneEuro palmZFilter;
    DmOneEuro aimOx, aimOy, aimOz;
    DmOneEuro aimDx, aimDy, aimDz;

    bool     initialized      = false;
    bool     hasEmitted       = false;
    Vec3     prevLocal[21];
    Vec3     emittedLocal[21];
    float    lastPalmZ        = 0.45f;
    bool     hasStereoZ       = false;
    int      palmZOutlierCnt  = 0;

    // 存在性迟滞
    int      validStreak      = 0;
    uint64_t lastFrameMs      = 0;
    uint64_t lastValidMs      = 0;

    // 捏合稳定性（中值窗 + 双帧迟滞）
    float    pinchHist[3]     = { 0.08f, 0.08f, 0.08f };
    int      pinchHistIdx     = 0;
    bool     pinching         = false;
    int      pinchOnStreak    = 0;
    int      pinchOffStreak   = 0;
    float    pinchStrengthSm  = 0.0f;

    float    midHist[3]       = { 0.08f, 0.08f, 0.08f };
    int      midHistIdx       = 0;
    bool     midPinching      = false;
    int      midOnStreak      = 0;
    int      midOffStreak     = 0;

    void InitParams() {
        for (int i = 0; i < 21; i++) {
            // 规格要求：HMD 局部系 3D 1€ 滤波，Z 轴更低截止频率抑制深度抖动
            jx[i].setParams(15.0, 1.2, 0.8, 1.0);
            jy[i].setParams(15.0, 1.2, 0.8, 1.0);
            jz[i].setParams(15.0, 0.55, 0.8, 1.0);
        }
        palmZFilter.setParams(15.0, 0.35, 0.25, 1.0);
        aimOx.setParams(15.0, 1.4, 0.6, 1.0);
        aimOy.setParams(15.0, 1.4, 0.6, 1.0);
        aimOz.setParams(15.0, 0.6, 0.6, 1.0);
        aimDx.setParams(15.0, 1.4, 0.6, 1.0);
        aimDy.setParams(15.0, 1.4, 0.6, 1.0);
        aimDz.setParams(15.0, 1.4, 0.6, 1.0);
    }

    void UpdateFreq(double hz) {
        double f = (hz < 5.0) ? 5.0 : (hz > 60.0 ? 60.0 : hz);
        for (int i = 0; i < 21; i++) {
            jx[i].setFrequency(f);
            jy[i].setFrequency(f);
            jz[i].setFrequency(f);
        }
        palmZFilter.setFrequency(f);
        aimOx.setFrequency(f); aimOy.setFrequency(f); aimOz.setFrequency(f);
        aimDx.setFrequency(f); aimDy.setFrequency(f); aimDz.setFrequency(f);
    }

    void Reset() {
        for (int i = 0; i < 21; i++) { jx[i].reset(); jy[i].reset(); jz[i].reset(); }
        palmZFilter.reset();
        aimOx.reset(); aimOy.reset(); aimOz.reset();
        aimDx.reset(); aimDy.reset(); aimDz.reset();
        initialized     = false;
        hasEmitted      = false;
        hasStereoZ      = false;
        palmZOutlierCnt = 0;
        validStreak     = 0;
        pinching        = false;
        pinchOnStreak   = 0;
        pinchOffStreak  = 0;
        pinchStrengthSm = 0.0f;
        midPinching     = false;
        midOnStreak     = 0;
        midOffStreak    = 0;
        for (int i = 0; i < 3; i++) { pinchHist[i] = 0.08f; midHist[i] = 0.08f; }
    }
};

// 将 HMD 局部系骨架投影到世界系（供实时头姿同步使用）
static void LocalToWorldSkeleton(const LocalHandState& loc, const Quat& headRot, const Vec3& headPos,
                                 uint64_t nowMs, DmHandSkeleton* out) {
    *out = DmHandSkeleton{};
    out->isRight = loc.isRight;
    if (!loc.valid) return;
    if (loc.lastValidMs == 0 || (nowMs > loc.lastValidMs && (nowMs - loc.lastValidMs) > kCoastMs)) {
        return;
    }
    M4 Rhead = M4FromQuat(headRot);
    out->valid          = true;
    out->confidence     = loc.confidence;
    out->pinchStrength  = loc.pinchStrength;
    out->pinching       = loc.pinching;
    out->middlePinching = loc.middlePinching;
    for (int j = 0; j < 21; j++) {
        out->joints[j] = XformDir(Rhead, loc.joints[j]) + headPos;
    }
    out->aimOrigin = XformDir(Rhead, loc.aimOrigin) + headPos;
    out->aimDir    = XformDir(Rhead, loc.aimDir).Norm();
}

} // anonymous namespace

// ---------------------------------------------------------------- DmHandTrack::Impl
struct DmHandTrack::Impl {
    OrtRuntime         ort;
    OrtEnv*            env      = NULL;
    OrtSessionOptions* opts     = NULL;
    OrtMemoryInfo*     memInfo  = NULL;
    OrtSession*        detSess  = NULL;
    OrtSession*        kpSess   = NULL;

    // 预分配推理输入缓冲与 OrtValue（单线程后台复用，零每帧堆分配）
    float     detBuf[kDetSize * kDetSize];
    uint8_t   detU8[kDetSize * kDetSize];
    OrtValue* detTensor = NULL;

    float     kpImgBuf[kKpSize * kKpSize];
    uint8_t   kpU8[kKpSize * kKpSize];
    float     kpLastBuf[42];
    float     kpUseLastBuf[1];
    OrtValue* kpImgTensor     = NULL;
    OrtValue* kpLastTensor    = NULL;
    OrtValue* kpUseLastTensor = NULL;

    // 单槽邮箱（渲染线程写，推理线程读）
    CRITICAL_SECTION mailCs;
    HANDLE           frameEvt = NULL;
    HANDLE           thread   = NULL;
    volatile LONG    stopping = 0;
    uint8_t          mailGray[DmCam::kTexW * DmCam::kTexH];
    DmCamCalib       mailCalib{};
    bool             mailHasFrame = false;

    // 推理工作副本
    uint8_t          workGray[DmCam::kTexW * DmCam::kTexH];
    DmCamCalib       workCalib{};
    uint32_t         frameCounter = 0;

    // 时序 ROI 状态：[eye 0=L,1=R][hand 0=L,1=R]
    EyeTrackState    eyeTrack[2][2];

    // 输出结果（HMD 局部系）+ 最近提交的头姿（供无参 GetHands 回退使用）
    mutable CRITICAL_SECTION outCs;
    LocalHandState   localHands[2];
    Quat             latestHeadRot;
    Vec3             latestHeadPos;
    HandFilterState  flt[2];

    Impl() {
        InitializeCriticalSection(&mailCs);
        InitializeCriticalSection(&outCs);
        memset(kpLastBuf, 0, sizeof(kpLastBuf));
        kpUseLastBuf[0] = 0.0f;
        localHands[0].isRight = false;
        localHands[1].isRight = true;
        flt[0].InitParams();
        flt[1].InitParams();
    }

    ~Impl() {
        Shutdown();
        DeleteCriticalSection(&outCs);
        DeleteCriticalSection(&mailCs);
    }

    bool InitModels() {
        std::wstring exeDir = DmExeDir();
        std::wstring dllCands[2] = {
            exeDir + L"\\models\\onnxruntime.dll",
            exeDir + L"\\onnxruntime.dll",
        };
        std::wstring dllPath;
        for (int i = 0; i < 2; i++) {
            if (FileExistsW(dllCands[i])) { dllPath = dllCands[i]; break; }
        }
        if (dllPath.empty()) {
            DmLog("手部追踪：未找到 models\\onnxruntime.dll，已安全禁用（零开销）");
            return false;
        }

        std::wstring detPath = exeDir + L"\\models\\grayscale_detection_160x160.onnx";
        std::wstring kpPath  = exeDir + L"\\models\\grayscale_keypoint_jan18.onnx";
        if (!FileExistsW(detPath) || !FileExistsW(kpPath)) {
            DmLog("手部追踪：未找到 Mercury 模型文件（grayscale_detection_160x160.onnx / grayscale_keypoint_jan18.onnx），已安全禁用");
            return false;
        }

        std::string err;
        if (!ort.Load(dllPath, &err)) {
            DmLog("手部追踪：动态加载 ORT 失败: %s", err.c_str());
            return false;
        }

        if (!ort.Check(ort.CreateEnv(3, "hwvr_handtrack", &env), "CreateEnv")) return false;
        if (!ort.Check(ort.CreateSessionOptions(&opts), "CreateSessionOptions")) return false;
        if (ort.SetIntraOpThreads) ort.Check(ort.SetIntraOpThreads(opts, 2), "SetIntraOpThreads");
        if (ort.SetInterOpThreads) ort.Check(ort.SetInterOpThreads(opts, 1), "SetInterOpThreads");
        if (ort.SetGraphOptLevel)  ort.Check(ort.SetGraphOptLevel(opts, 99), "SetGraphOptLevel");

        if (!ort.Check(ort.CreateSession(env, detPath.c_str(), opts, &detSess), "CreateSession(det)")) return false;
        if (!ort.Check(ort.CreateSession(env, kpPath.c_str(),  opts, &kpSess),  "CreateSession(kp)"))  return false;

        if (!ort.Check(ort.CreateCpuMemoryInfo(1, 0, &memInfo), "CreateCpuMemoryInfo")) return false;

        const int64_t detShape[4] = { 1, 1, kDetSize, kDetSize };
        if (!ort.Check(ort.CreateTensorWithData(memInfo, detBuf, sizeof(detBuf), detShape, 4, 1, &detTensor),
                       "CreateTensor(det)")) return false;

        const int64_t kpImgShape[4] = { 1, 1, kKpSize, kKpSize };
        if (!ort.Check(ort.CreateTensorWithData(memInfo, kpImgBuf, sizeof(kpImgBuf), kpImgShape, 4, 1, &kpImgTensor),
                       "CreateTensor(kpImg)")) return false;

        const int64_t kpLastShape[2] = { 1, 42 };
        if (!ort.Check(ort.CreateTensorWithData(memInfo, kpLastBuf, sizeof(kpLastBuf), kpLastShape, 2, 1, &kpLastTensor),
                       "CreateTensor(kpLast)")) return false;

        const int64_t kpUseShape[1] = { 1 };
        if (!ort.Check(ort.CreateTensorWithData(memInfo, kpUseLastBuf, sizeof(kpUseLastBuf), kpUseShape, 1, 1, &kpUseLastTensor),
                       "CreateTensor(kpUseLast)")) return false;

        DmLog("手部追踪：Monado Mercury ONNX 已就绪（%ls）", dllPath.c_str());
        return true;
    }

    void ReleaseOrt() {
        if (detTensor       && ort.ReleaseValue)          { ort.ReleaseValue(detTensor);          detTensor = NULL; }
        if (kpImgTensor     && ort.ReleaseValue)          { ort.ReleaseValue(kpImgTensor);        kpImgTensor = NULL; }
        if (kpLastTensor    && ort.ReleaseValue)          { ort.ReleaseValue(kpLastTensor);       kpLastTensor = NULL; }
        if (kpUseLastTensor && ort.ReleaseValue)          { ort.ReleaseValue(kpUseLastTensor);    kpUseLastTensor = NULL; }
        if (detSess         && ort.ReleaseSession)        { ort.ReleaseSession(detSess);          detSess = NULL; }
        if (kpSess          && ort.ReleaseSession)        { ort.ReleaseSession(kpSess);           kpSess = NULL; }
        if (memInfo         && ort.ReleaseMemoryInfo)     { ort.ReleaseMemoryInfo(memInfo);       memInfo = NULL; }
        if (opts            && ort.ReleaseSessionOptions) { ort.ReleaseSessionOptions(opts);      opts = NULL; }
        if (env             && ort.ReleaseEnv)            { ort.ReleaseEnv(env);                  env = NULL; }
        ort.Unload();
    }

    void Shutdown() {
        InterlockedExchange(&stopping, 1);
        if (frameEvt) SetEvent(frameEvt);
        if (thread) {
            WaitForSingleObject(thread, 2500);
            CloseHandle(thread);
            thread = NULL;
        }
        if (frameEvt) {
            CloseHandle(frameEvt);
            frameEvt = NULL;
        }
        ReleaseOrt();
    }

    void RunDetectorEye(const uint8_t* eyePtr, EyeDet outDet[2]) {
        outDet[0] = EyeDet{};
        outDet[1] = EyeDet{};
        float scaleBack = 4.0f, padY = 20.0f;
        PrepareDetectorInput(eyePtr, DmCam::kTexW, detU8, detBuf, &scaleBack, &padY);

        const char* inNames[1]  = { "inputImg" };
        const OrtValue* ins[1]  = { detTensor };
        const char* outNames[4] = { "hand_exists", "cx", "cy", "size" };
        OrtValue* outs[4]       = { NULL, NULL, NULL, NULL };

        if (!ort.Check(ort.Run(detSess, NULL, inNames, ins, 1, outNames, 4, outs), "Run(det)")) {
            for (int i = 0; i < 4; i++) if (outs[i]) ort.ReleaseValue(outs[i]);
            return;
        }
        float *pExists = NULL, *pCx = NULL, *pCy = NULL, *pSize = NULL;
        bool ok = ort.Check(ort.GetTensorMutableData(outs[0], (void**)&pExists), "det[0]") &&
                  ort.Check(ort.GetTensorMutableData(outs[1], (void**)&pCx),     "det[1]") &&
                  ort.Check(ort.GetTensorMutableData(outs[2], (void**)&pCy),     "det[2]") &&
                  ort.Check(ort.GetTensorMutableData(outs[3], (void**)&pSize),   "det[3]");
        if (ok && pExists && pCx && pCy && pSize) {
            for (int h = 0; h < 2; h++) {
                if (pExists[h] > kDetMinConf) {
                    float detX = MapRange(pCx[h], -1.0f, 1.0f, 0.0f, (float)kDetSize);
                    float detY = MapRange(pCy[h], -1.0f, 1.0f, 0.0f, (float)kDetSize);
                    float box  = pSize[h] * (float)kDetSize * 2.0f * scaleBack;
                    outDet[h].found = true;
                    outDet[h].conf  = pExists[h];
                    outDet[h].cx    = Clampf(detX * scaleBack, 20.0f, (float)DmCam::kEyeW - 20.0f);
                    outDet[h].cy    = Clampf((detY - padY) * scaleBack, 20.0f, (float)DmCam::kEyeH - 20.0f);
                    outDet[h].size  = Clampf(box, 76.0f, 440.0f);
                }
            }
        }
        for (int i = 0; i < 4; i++) if (outs[i]) ort.ReleaseValue(outs[i]);
    }

    // 使用平滑 ROI + 上一帧 lastKeypoints 先验运行 21 关节推理
    void RunKeypointEye(const uint8_t* eyePtr, const EyeTrackState& track, int handIdx, EyeKp* outKp) {
        *outKp = EyeKp{};
        if (!track.hasRoi) return;

        bool flipX = (handIdx == 1);
        float boxSize = Clampf(track.size * 1.12f, 76.0f, 460.0f);
        float half    = boxSize * 0.5f;
        if (!PrepareKeypointCrop(eyePtr, DmCam::kTexW, track.cx, track.cy, boxSize, flipX, kpU8, kpImgBuf)) {
            return;
        }

        // 传入上一帧追踪到的 21 关节归一化坐标作为 Mercury 时序先验（对齐 hg_model.cpp）
        if (track.hasLastKp && track.missedFrames == 0) {
            for (int j = 0; j < 21; j++) {
                float nx = (track.lastU[j] - track.cx) / half; // -1..1 (左负右正)
                float ny = (track.cy - track.lastV[j]) / half; // -1..1 (上正下负，对齐 Mercury pos_2d.y)
                if (flipX) nx = -nx;
                kpLastBuf[j * 2 + 0] = Clampf(nx, -1.2f, 1.2f);
                kpLastBuf[j * 2 + 1] = Clampf(ny, -1.2f, 1.2f);
            }
            kpUseLastBuf[0] = 1.0f;
        } else {
            memset(kpLastBuf, 0, sizeof(kpLastBuf));
            kpUseLastBuf[0] = 0.0f;
        }

        const char* inNames[3]  = { "inputImg", "lastKeypoints", "useLastKeypoints" };
        const OrtValue* ins[3]  = { kpImgTensor, kpLastTensor, kpUseLastTensor };
        const char* outNames[4] = { "heatmap_xy", "heatmap_depth", "scalar_extras", "curls" };
        OrtValue* outs[4]       = { NULL, NULL, NULL, NULL };

        if (!ort.Check(ort.Run(kpSess, NULL, inNames, ins, 3, outNames, 4, outs), "Run(kp)")) {
            for (int i = 0; i < 4; i++) if (outs[i]) ort.ReleaseValue(outs[i]);
            return;
        }

        float *pHmXY = NULL, *pHmD = NULL, *pExtras = NULL;
        bool ok = ort.Check(ort.GetTensorMutableData(outs[0], (void**)&pHmXY),   "kp[0]") &&
                  ort.Check(ort.GetTensorMutableData(outs[1], (void**)&pHmD),    "kp[1]") &&
                  ort.Check(ort.GetTensorMutableData(outs[2], (void**)&pExtras), "kp[2]");
        if (ok && pHmXY && pHmD && pExtras) {
            float isHand = Sigmoidf(pExtras[0]);
            // 追踪中略微放宽维持阈值 (0.90) 避免边界帧抖动丢失，新入场严格要求 kHandMinConf (0.94)
            float minThr = track.hasLastKp ? 0.90f : kHandMinConf;
            if (isHand >= minThr) {
                outKp->valid = true;
                outKp->conf  = isHand;
                for (int j = 0; j < 21; j++) {
                    float hx = 0.0f, hy = 0.0f, hc = 0.0f;
                    DecodeHeatmap2D(pHmXY + j * (kHmSize * kHmSize), &hx, &hy, &hc);
                    float nx = hx / (float)kHmSize;
                    float ny = hy / (float)kHmSize;
                    if (flipX) nx = 1.0f - nx;
                    outKp->u[j] = track.cx - half + nx * boxSize;
                    outKp->v[j] = track.cy - half + ny * boxSize;
                    outKp->relDepth[j] = DecodeDepth1D(pHmD + j * kHmSize);
                    outKp->kpConf[j]   = hc;
                }
            }
        }
        for (int i = 0; i < 4; i++) if (outs[i]) ort.ReleaseValue(outs[i]);
    }

    // 双目三角化 + 异常值抑制 + 生理骨骼约束 + HMD 局部系 1€ 滤波
    void ReconstructHand(int handIdx, const EyeKp& kpL, const EyeKp& kpR,
                         const DmCamCalib& cal, uint64_t nowMs) {
        HandFilterState& fs = flt[handIdx];

        if (!kpL.valid && !kpR.valid) {
            fs.validStreak = 0;
            // 180ms 滑行保持：超时后再正式下线并重置滤波器
            EnterCriticalSection(&outCs);
            if (localHands[handIdx].valid &&
                (nowMs > localHands[handIdx].lastValidMs) &&
                (nowMs - localHands[handIdx].lastValidMs) > kCoastMs) {
                localHands[handIdx].valid          = false;
                localHands[handIdx].pinching       = false;
                localHands[handIdx].middlePinching = false;
                localHands[handIdx].pinchStrength  = 0.0f;
                fs.Reset();
            }
            LeaveCriticalSection(&outCs);
            return;
        }

        // 更新动态帧率（供 1€ 滤波器准确计算时间常数）
        if (fs.lastFrameMs > 0 && nowMs > fs.lastFrameMs) {
            double dt = (double)(nowMs - fs.lastFrameMs) * 0.001;
            if (dt >= 0.015 && dt <= 0.15) {
                fs.UpdateFreq(1.0 / dt);
            }
        }
        fs.lastFrameMs = nowMs;

        // 公共相机俯仰补偿矩阵（rect -> hmd OpenCV）
        float comR[3][3];
        DmCam::MakeYPRMat(cal.comYpr[0], cal.comYpr[1], cal.comYpr[2], comR);

        const float B = (cal.realBaseMm > 20.0f ? cal.realBaseMm : 124.1f) * 0.001f;
        Vec3 rayRectL[21], rayRectR[21];
        if (kpL.valid) {
            for (int j = 0; j < 21; j++) {
                Vec3 rc = UnprojectFTheta(kpL.u[j], kpL.v[j], cal.intr[0], cal.dist[0]);
                rayRectL[j] = CamToRectRay(rc, cal.rectMat[0]);
            }
        }
        if (kpR.valid) {
            for (int j = 0; j < 21; j++) {
                Vec3 rc = UnprojectFTheta(kpR.u[j], kpR.v[j], cal.intr[1], cal.dist[1]);
                rayRectR[j] = CamToRectRay(rc, cal.rectMat[1]);
            }
        }

        // 1) 掌部 5 个稳定关节（0,5,9,13,17）计算双目稳健中位深度
        static const int kPalmIdx[5] = { 0, 5, 9, 13, 17 };
        float stereoZs[5];
        int stereoN = 0;
        if (kpL.valid && kpR.valid) {
            for (int k = 0; k < 5; k++) {
                int j = kPalmIdx[k];
                if (rayRectL[j].z > 0.15f && rayRectR[j].z > 0.15f) {
                    float xL = rayRectL[j].x / rayRectL[j].z;
                    float yL = rayRectL[j].y / rayRectL[j].z;
                    float xR = rayRectR[j].x / rayRectR[j].z;
                    float yR = rayRectR[j].y / rayRectR[j].z;
                    float disp = xL - xR;
                    if (disp > 0.09f && disp < 0.90f && fabsf(yL - yR) < 0.22f) {
                        float z = B / disp;
                        if (z >= kMinDepthM && z <= kMaxDepthM) stereoZs[stereoN++] = z;
                    }
                }
            }
        }

        float rawPalmZ = fs.lastPalmZ;
        bool hasStereo = (stereoN >= 2);
        if (hasStereo) {
            for (int a = 0; a < stereoN - 1; a++) {
                for (int b = a + 1; b < stereoN; b++) {
                    if (stereoZs[b] < stereoZs[a]) {
                        float t = stereoZs[a]; stereoZs[a] = stereoZs[b]; stereoZs[b] = t;
                    }
                }
            }
            rawPalmZ = stereoZs[stereoN / 2];
            // 拒绝单帧深度突跳（>12cm），除非连续 2 帧确认
            if (fs.hasStereoZ && fabsf(rawPalmZ - fs.lastPalmZ) > 0.12f) {
                fs.palmZOutlierCnt++;
                if (fs.palmZOutlierCnt < 2) {
                    rawPalmZ = fs.lastPalmZ + Clampf(rawPalmZ - fs.lastPalmZ, -0.04f, 0.04f);
                } else {
                    fs.palmZOutlierCnt = 0;
                }
            } else {
                fs.palmZOutlierCnt = 0;
            }
            fs.hasStereoZ = true;
        } else {
            // 单目回退：掌宽/掌长估算，并与上一帧有效双目深度温和融合，避免单帧切单目时 Z 猛跳
            const Vec3* rr = kpL.valid ? rayRectL : rayRectR;
            auto normXY = [&](int j, float& nx, float& ny) {
                float invZ = (rr[j].z > 0.15f) ? (1.0f / rr[j].z) : 1.0f;
                nx = rr[j].x * invZ;
                ny = rr[j].y * invZ;
            };
            float x5, y5, x17, y17, x0, y0, x9, y9;
            normXY(5, x5, y5); normXY(17, x17, y17);
            normXY(0, x0, y0); normXY(9,  x9,  y9);
            float wAng = sqrtf((x5 - x17)*(x5 - x17) + (y5 - y17)*(y5 - y17));
            float lAng = sqrtf((x0 - x9)*(x0 - x9)   + (y0 - y9)*(y0 - y9));
            float zW = (wAng > 0.05f) ? (0.085f / wAng) : fs.lastPalmZ;
            float zL = (lAng > 0.05f) ? (0.090f / lAng) : fs.lastPalmZ;
            float monoZ = Clampf(0.5f * (zW + zL), kMinDepthM, kMaxDepthM);
            rawPalmZ = fs.hasStereoZ ? (0.75f * fs.lastPalmZ + 0.25f * monoZ) : monoZ;
        }

        float palmZ = Clampf((float)fs.palmZFilter.filter(rawPalmZ), kMinDepthM, kMaxDepthM);
        fs.lastPalmZ = palmZ;

        // 2) 逐关节 3D 坐标（以平滑 palmZ + Mercury 相对深度为主锚点，避免单指视差噪声引发跳动）
        Vec3 camJointsCv[21];
        for (int j = 0; j < 21; j++) {
            float relD = 0.0f;
            if (kpL.valid && kpR.valid) relD = 0.5f * (kpL.relDepth[j] + kpR.relDepth[j]);
            else relD = kpL.valid ? kpL.relDepth[j] : kpR.relDepth[j];
            float priorZ = Clampf(palmZ + relD * 0.060f, kMinDepthM, kMaxDepthM);

            if (hasStereo && rayRectL[j].z > 0.15f && rayRectR[j].z > 0.15f) {
                float xL = rayRectL[j].x / rayRectL[j].z;
                float yL = rayRectL[j].y / rayRectL[j].z;
                float xR = rayRectR[j].x / rayRectR[j].z;
                float yR = rayRectR[j].y / rayRectR[j].z;
                float disp = xL - xR;
                float z = priorZ;
                if (disp > 0.09f && disp < 0.90f && fabsf(yL - yR) < 0.20f) {
                    float zTri = B / disp;
                    if (fabsf(zTri - priorZ) < 0.07f) z = 0.50f * zTri + 0.50f * priorZ;
                    else                              z = 0.15f * Clampf(zTri, palmZ - 0.10f, palmZ + 0.10f) + 0.85f * priorZ;
                }
                camJointsCv[j] = Vec3(0.5f * (xL + xR) * z, 0.5f * (yL + yR) * z, z);
            } else {
                const Vec3& r = kpL.valid ? rayRectL[j] : rayRectR[j];
                float invZ = (r.z > 0.15f) ? (1.0f / r.z) : 1.0f;
                float eyeOffX = kpL.valid ? (-0.5f * B) : (0.5f * B);
                camJointsCv[j] = Vec3(r.x * invZ * priorZ + eyeOffX, r.y * invZ * priorZ, priorZ);
            }
        }

        // 3) 转换到 HMD 局部系 (+X右 +Y上 -Z前)
        Vec3 rawLocal[21];
        for (int j = 0; j < 21; j++) {
            const Vec3& p = camJointsCv[j];
            Vec3 pr(comR[0][0]*p.x + comR[0][1]*p.y + comR[0][2]*p.z,
                    comR[1][0]*p.x + comR[1][1]*p.y + comR[1][2]*p.z,
                    comR[2][0]*p.x + comR[2][1]*p.y + comR[2][2]*p.z);
            rawLocal[j] = Vec3(pr.x, -pr.y, -Clampf(pr.z, kMinDepthM, kMaxDepthM));
        }

        // 4) 单帧跳变限幅 + 生理骨骼长度约束
        if (!fs.initialized || (nowMs > fs.lastValidMs && (nowMs - fs.lastValidMs) > 350)) {
            fs.Reset();
            fs.initialized = true;
            EnforceAnatomicalBones(rawLocal);
            for (int j = 0; j < 21; j++) fs.prevLocal[j] = rawLocal[j];
        } else {
            // 腕部单帧最大步进 <= 0.10m
            Vec3 wristDelta = rawLocal[0] - fs.prevLocal[0];
            float wLen = wristDelta.Len();
            if (wLen > kMaxWristStepM && wLen > 1e-5f) {
                Vec3 clampShift = wristDelta * (kMaxWristStepM / wLen) - wristDelta;
                for (int j = 0; j < 21; j++) rawLocal[j] = rawLocal[j] + clampShift;
            }
            // 各指节相对手腕单帧最大变化 <= 0.06m
            for (int j = 1; j < 21; j++) {
                Vec3 relNow  = rawLocal[j] - rawLocal[0];
                Vec3 relPrev = fs.prevLocal[j] - fs.prevLocal[0];
                Vec3 d = relNow - relPrev;
                float dl = d.Len();
                if (dl > kMaxFingerStepM && dl > 1e-5f) {
                    rawLocal[j] = rawLocal[0] + relPrev + d * (kMaxFingerStepM / dl);
                }
            }
            EnforceAnatomicalBones(rawLocal);
        }

        // 5) HMD 局部系 3D 1€ 滤波 + 2.5mm 静止死区 + 再次确认骨骼长度
        Vec3 smLocal[21];
        for (int j = 0; j < 21; j++) {
            Vec3 f((float)fs.jx[j].filter(rawLocal[j].x),
                   (float)fs.jy[j].filter(rawLocal[j].y),
                   (float)fs.jz[j].filter(rawLocal[j].z));
            if (fs.hasEmitted) {
                f = ApplyDeadzone(fs.emittedLocal[j], f, kDeadzoneM);
            }
            smLocal[j] = f;
            fs.prevLocal[j] = f;
            fs.emittedLocal[j] = f;
        }
        EnforceAnatomicalBones(smLocal);
        fs.hasEmitted  = true;
        fs.lastValidMs = nowMs;
        fs.validStreak++;

        // 存在性迟滞：新出现的手需连续 2 帧有效才输出，杜绝单帧幽灵手
        if (fs.validStreak < kShowConfirmN) {
            return;
        }

        // 6) 捏合与中指捏合（3 帧中值滤波 + 2 帧迟滞防双击误触）
        float rawPinch3D = (smLocal[4] - smLocal[8]).Len();
        fs.pinchHist[fs.pinchHistIdx] = rawPinch3D;
        fs.pinchHistIdx = (fs.pinchHistIdx + 1) % 3;
        float pinchDist3D = Median3(fs.pinchHist[0], fs.pinchHist[1], fs.pinchHist[2]);
        float pinchDist2D = sqrtf((smLocal[4].x - smLocal[8].x)*(smLocal[4].x - smLocal[8].x) +
                                  (smLocal[4].y - smLocal[8].y)*(smLocal[4].y - smLocal[8].y));

        float rawStrength = Clampf((0.065f - pinchDist3D) / (0.065f - 0.022f), 0.0f, 1.0f);
        fs.pinchStrengthSm = 0.55f * fs.pinchStrengthSm + 0.45f * rawStrength;

        if (!fs.pinching) {
            if (pinchDist3D < 0.026f && pinchDist2D < 0.024f) {
                fs.pinchOnStreak++;
                if (fs.pinchOnStreak >= 2) {
                    fs.pinching = true;
                    fs.pinchOffStreak = 0;
                }
            } else {
                fs.pinchOnStreak = 0;
            }
        } else {
            if (pinchDist3D > 0.045f || pinchDist2D > 0.042f) {
                fs.pinchOffStreak++;
                if (fs.pinchOffStreak >= 2) {
                    fs.pinching = false;
                    fs.pinchOnStreak = 0;
                }
            } else {
                fs.pinchOffStreak = 0;
            }
        }

        float rawMid3D = (smLocal[4] - smLocal[12]).Len();
        fs.midHist[fs.midHistIdx] = rawMid3D;
        fs.midHistIdx = (fs.midHistIdx + 1) % 3;
        float midDist3D = Median3(fs.midHist[0], fs.midHist[1], fs.midHist[2]);
        float midDist2D = sqrtf((smLocal[4].x - smLocal[12].x)*(smLocal[4].x - smLocal[12].x) +
                                (smLocal[4].y - smLocal[12].y)*(smLocal[4].y - smLocal[12].y));

        if (!fs.midPinching) {
            if (!fs.pinching && midDist3D < 0.026f && midDist2D < 0.024f) {
                fs.midOnStreak++;
                if (fs.midOnStreak >= 2) {
                    fs.midPinching = true;
                    fs.midOffStreak = 0;
                }
            } else {
                fs.midOnStreak = 0;
            }
        } else {
            if (midDist3D > 0.045f || midDist2D > 0.042f) {
                fs.midOffStreak++;
                if (fs.midOffStreak >= 2) {
                    fs.midPinching = false;
                    fs.midOnStreak = 0;
                }
            } else {
                fs.midOffStreak = 0;
            }
        }

        // 7) HMD 局部系人体工学瞄准射线（肩/眼锚点 -> 食指 MCP 与捏合中点加权目标）
        Vec3 palmCenter = (smLocal[0] + smLocal[5] + smLocal[9] + smLocal[13] + smLocal[17]) * 0.2f;
        Vec3 rawOrigin  = smLocal[5] * 0.6f + palmCenter * 0.4f;
        Vec3 pinchMid   = (smLocal[4] + smLocal[8]) * 0.5f;
        Vec3 aimTarget  = smLocal[5] * 0.65f + pinchMid * 0.35f;
        Vec3 shoulderLocal((handIdx == 1) ? 0.16f : -0.16f, -0.18f, 0.0f);
        Vec3 rawDir = (aimTarget - shoulderLocal).Norm();

        LocalHandState loc;
        loc.valid          = true;
        loc.isRight        = (handIdx == 1);
        loc.confidence     = (kpL.valid && kpR.valid) ? (0.5f * (kpL.conf + kpR.conf))
                                                      : (kpL.valid ? kpL.conf : kpR.conf);
        for (int j = 0; j < 21; j++) loc.joints[j] = smLocal[j];
        loc.pinchStrength  = fs.pinchStrengthSm;
        loc.pinching       = fs.pinching;
        loc.middlePinching = fs.midPinching;
        loc.aimOrigin      = Vec3((float)fs.aimOx.filter(rawOrigin.x),
                                  (float)fs.aimOy.filter(rawOrigin.y),
                                  (float)fs.aimOz.filter(rawOrigin.z));
        loc.aimDir         = Vec3((float)fs.aimDx.filter(rawDir.x),
                                  (float)fs.aimDy.filter(rawDir.y),
                                  (float)fs.aimDz.filter(rawDir.z)).Norm();
        loc.lastValidMs    = nowMs;

        EnterCriticalSection(&outCs);
        localHands[handIdx] = loc;
        LeaveCriticalSection(&outCs);
    }

    void ProcessOneFrame() {
        const uint8_t* eyePtrs[2] = { workGray, workGray + DmCam::kEyeW };
        frameCounter++;

        // 时序 ROI 策略：已稳定追踪的眼睛直接复用上一帧关节包络框；
        // 仅当有手未追踪，或每 8 帧周期性重检以捕获新入场手时才运行 160x160 检测器。
        EyeDet det[2][2];
        for (int e = 0; e < 2; e++) {
            bool bothTracked = eyeTrack[e][0].hasRoi && eyeTrack[e][1].hasRoi &&
                               eyeTrack[e][0].missedFrames == 0 && eyeTrack[e][1].missedFrames == 0;
            bool needDet = (!bothTracked) || ((frameCounter % 8) == 0);
            if (needDet) {
                RunDetectorEye(eyePtrs[e], det[e]);
                for (int h = 0; h < 2; h++) {
                    if (det[e][h].found) {
                        // 若该手正在稳定跟踪且检测框与当前跟踪框偏离不大，平滑融合；未跟踪则直接采用检测框
                        if (!eyeTrack[e][h].hasRoi || eyeTrack[e][h].missedFrames > 0) {
                            eyeTrack[e][h].UpdateFromDet(det[e][h]);
                        }
                    }
                }
            }
        }

        uint64_t nowMs = GetTickCount64();
        for (int h = 0; h < 2; h++) {
            EyeKp kp[2];
            for (int e = 0; e < 2; e++) {
                if (eyeTrack[e][h].hasRoi) {
                    RunKeypointEye(eyePtrs[e], eyeTrack[e][h], h, &kp[e]);
                    if (kp[e].valid) {
                        eyeTrack[e][h].UpdateFromKp(kp[e]);
                    } else {
                        eyeTrack[e][h].missedFrames++;
                        if (eyeTrack[e][h].missedFrames >= 2) {
                            eyeTrack[e][h].Reset();
                        }
                    }
                }
            }
            ReconstructHand(h, kp[0], kp[1], workCalib, nowMs);
        }
    }

    static DWORD WINAPI ThreadEntry(LPVOID param) {
        Impl* self = (Impl*)param;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        while (!InterlockedCompareExchange(&self->stopping, 0, 0)) {
            DWORD w = WaitForSingleObject(self->frameEvt, 100);
            if (InterlockedCompareExchange(&self->stopping, 0, 0)) break;
            if (w != WAIT_OBJECT_0) continue;

            bool has = false;
            EnterCriticalSection(&self->mailCs);
            if (self->mailHasFrame) {
                memcpy(self->workGray, self->mailGray, sizeof(self->workGray));
                self->workCalib    = self->mailCalib;
                self->mailHasFrame = false;
                has = true;
            }
            LeaveCriticalSection(&self->mailCs);

            if (has) self->ProcessOneFrame();
        }
        return 0;
    }
};

// ---------------------------------------------------------------- DmHandTrack 公共接口
DmHandTrack::DmHandTrack()  {}
DmHandTrack::~DmHandTrack() { Stop(); }

bool DmHandTrack::Start() {
    if (available_ && impl_) return true;
    Stop();
    Impl* p = new Impl();
    if (!p->InitModels()) {
        delete p;
        return false;
    }
    p->frameEvt = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!p->frameEvt) {
        delete p;
        return false;
    }
    p->stopping = 0;
    p->thread = CreateThread(NULL, 0, &Impl::ThreadEntry, p, 0, NULL);
    if (!p->thread) {
        delete p;
        return false;
    }
    impl_      = p;
    available_ = true;
    return true;
}

void DmHandTrack::Stop() {
    available_ = false;
    if (impl_) {
        delete impl_;
        impl_ = NULL;
    }
}

void DmHandTrack::SubmitStereoFrame(const uint8_t* gray1280x480,
                                    const DmCamCalib& calib,
                                    const Quat& headRot,
                                    const Vec3& headPos) {
    if (!available_ || !impl_ || !gray1280x480) return;

    // 始终更新最近头姿（无锁或极短锁，供无参 GetHands 回退使用）
    if (TryEnterCriticalSection(&impl_->outCs)) {
        impl_->latestHeadRot = headRot;
        impl_->latestHeadPos = headPos;
        LeaveCriticalSection(&impl_->outCs);
    }

    if (TryEnterCriticalSection(&impl_->mailCs)) {
        memcpy(impl_->mailGray, gray1280x480, sizeof(impl_->mailGray));
        impl_->mailCalib    = calib;
        impl_->mailHasFrame = true;
        LeaveCriticalSection(&impl_->mailCs);
        SetEvent(impl_->frameEvt);
    }
}

bool DmHandTrack::GetHands(DmHandSkeleton outHands[2]) const {
    if (!outHands) return false;
    outHands[0] = DmHandSkeleton{}; outHands[0].isRight = false;
    outHands[1] = DmHandSkeleton{}; outHands[1].isRight = true;
    if (!available_ || !impl_) return false;

    LocalHandState loc[2];
    Quat hRot;
    Vec3 hPos;
    EnterCriticalSection(&impl_->outCs);
    loc[0] = impl_->localHands[0];
    loc[1] = impl_->localHands[1];
    hRot   = impl_->latestHeadRot;
    hPos   = impl_->latestHeadPos;
    LeaveCriticalSection(&impl_->outCs);

    uint64_t nowMs = GetTickCount64();
    LocalToWorldSkeleton(loc[0], hRot, hPos, nowMs, &outHands[0]);
    LocalToWorldSkeleton(loc[1], hRot, hPos, nowMs, &outHands[1]);
    return outHands[0].valid || outHands[1].valid;
}

bool DmHandTrack::GetHands(DmHandSkeleton outHands[2], const Quat& liveHeadRot, const Vec3& liveHeadPos) const {
    if (!outHands) return false;
    outHands[0] = DmHandSkeleton{}; outHands[0].isRight = false;
    outHands[1] = DmHandSkeleton{}; outHands[1].isRight = true;
    if (!available_ || !impl_) return false;

    LocalHandState loc[2];
    EnterCriticalSection(&impl_->outCs);
    loc[0] = impl_->localHands[0];
    loc[1] = impl_->localHands[1];
    LeaveCriticalSection(&impl_->outCs);

    uint64_t nowMs = GetTickCount64();
    LocalToWorldSkeleton(loc[0], liveHeadRot, liveHeadPos, nowMs, &outHands[0]);
    LocalToWorldSkeleton(loc[1], liveHeadRot, liveHeadPos, nowMs, &outHands[1]);
    return outHands[0].valid || outHands[1].valid;
}

void DmHandTrack::BuildCtrlPose(int handIdx, DmCtrlRawPose* outCtrl) const {
    if (!outCtrl) return;
    *outCtrl = DmCtrlRawPose{};
    if (!available_ || !impl_) return;

    int idx = handIdx & 1;
    LocalHandState loc;
    Quat hRot;
    Vec3 hPos;
    EnterCriticalSection(&impl_->outCs);
    loc  = impl_->localHands[idx];
    hRot = impl_->latestHeadRot;
    hPos = impl_->latestHeadPos;
    LeaveCriticalSection(&impl_->outCs);

    DmHandSkeleton skel;
    LocalToWorldSkeleton(loc, hRot, hPos, GetTickCount64(), &skel);
    if (!skel.valid) return;

    outCtrl->connected = true;
    outCtrl->posValid  = true;
    outCtrl->pos       = skel.aimOrigin;
    outCtrl->rot       = QuatFromForward(skel.aimDir);
    outCtrl->trigger   = skel.pinching ? 1.0f : (skel.pinchStrength * 0.5f);
    outCtrl->grip      = 0.0f;
    outCtrl->buttons   = 0;
    if (skel.pinching)       outCtrl->buttons |= 0x01u;
    if (skel.middlePinching) outCtrl->buttons |= 0x02u;
    outCtrl->battery   = 100;
}

void DmHandTrack::BuildCtrlPose(int handIdx, DmCtrlRawPose* outCtrl,
                                const Quat& liveHeadRot, const Vec3& liveHeadPos) const {
    if (!outCtrl) return;
    *outCtrl = DmCtrlRawPose{};
    if (!available_ || !impl_) return;

    int idx = handIdx & 1;
    LocalHandState loc;
    EnterCriticalSection(&impl_->outCs);
    loc = impl_->localHands[idx];
    LeaveCriticalSection(&impl_->outCs);

    DmHandSkeleton skel;
    LocalToWorldSkeleton(loc, liveHeadRot, liveHeadPos, GetTickCount64(), &skel);
    if (!skel.valid) return;

    outCtrl->connected = true;
    outCtrl->posValid  = true;
    outCtrl->pos       = skel.aimOrigin;
    outCtrl->rot       = QuatFromForward(skel.aimDir);
    outCtrl->trigger   = skel.pinching ? 1.0f : (skel.pinchStrength * 0.5f);
    outCtrl->grip      = 0.0f;
    outCtrl->buttons   = 0;
    if (skel.pinching)       outCtrl->buttons |= 0x01u;
    if (skel.middlePinching) outCtrl->buttons |= 0x02u;
    outCtrl->battery   = 100;
}
