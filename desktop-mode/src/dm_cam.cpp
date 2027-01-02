// dm_cam.cpp —— 6DoF 套件双目透视摄像头采集（DirectShow + 自动曝光帧过滤 + AGC + ATW 位姿历史）
#include "dm_cam.h"
#include "dm_log.h"
#include <dshow.h>
#include <qedit.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

static const CLSID kCLSID_SampleGrabber = {
    0xC1F400A0, 0x3F08, 0x11D3, { 0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37 }
};
static const CLSID kCLSID_NullRenderer = {
    0xC1F400A4, 0x3F08, 0x11D3, { 0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37 }
};

static const float kCamPi = 3.14159265358979323846f;

// ---------------------------------------------------------------- DirectShow SampleGrabber 回调
class DmGrabberCB : public ISampleGrabberCB {
    LONG ref_ = 1;
    DmCam* owner_ = NULL;
public:
    explicit DmGrabberCB(DmCam* o) : owner_(o) {}
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ISampleGrabberCB) {
            *ppv = static_cast<ISampleGrabberCB*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP SampleCB(double, IMediaSample*) override { return E_NOTIMPL; }
    STDMETHODIMP BufferCB(double, BYTE* pBuffer, long BufferLen) override {
        if (owner_ && pBuffer && BufferLen > 0) owner_->OnRawBuffer(pBuffer, BufferLen);
        return S_OK;
    }
};

// ---------------------------------------------------------------- 工具函数
static std::wstring ToLowerW(const std::wstring& s) {
    std::wstring r = s;
    for (size_t i = 0; i < r.size(); i++) r[i] = (wchar_t)towlower(r[i]);
    return r;
}

static bool Is6DofCamera(const std::wstring& name, const std::wstring& devPath) {
    std::wstring nl = ToLowerW(name);
    std::wstring pl = ToLowerW(devPath);
    if (pl.find(L"vid_12d1") != std::wstring::npos && pl.find(L"pid_3a09") != std::wstring::npos)
        return true;
    if (nl.find(L"6dof") != std::wstring::npos || nl.find(L"par-cg012") != std::wstring::npos ||
        nl.find(L"huawei vr") != std::wstring::npos || nl.find(L"vr glass") != std::wstring::npos)
        return true;
    return false;
}

static void FreeMediaType(AM_MEDIA_TYPE& mt);
static void DeleteMediaType(AM_MEDIA_TYPE* pmt);

// 兜底探测：华为 6DoF 套件 UVC 具有独特的 640x481 能力（第 480 行为曝光元数据）
// 即使其他电脑上设备名变成通用 "USB Video Device" 或 PID/路径异常，也能精准识别
static bool FilterHas640x481Cap(IBaseFilter* filter) {
    if (!filter) return false;
    IEnumPins* enumPins = NULL;
    if (FAILED(filter->EnumPins(&enumPins)) || !enumPins) return false;
    bool found = false;
    IPin* pin = NULL;
    while (!found && enumPins->Next(1, &pin, NULL) == S_OK) {
        PIN_DIRECTION dir = PINDIR_INPUT;
        if (SUCCEEDED(pin->QueryDirection(&dir)) && dir == PINDIR_OUTPUT) {
            IAMStreamConfig* cfg = NULL;
            if (SUCCEEDED(pin->QueryInterface(IID_IAMStreamConfig, (void**)&cfg)) && cfg) {
                int count = 0, sz = 0;
                if (SUCCEEDED(cfg->GetNumberOfCapabilities(&count, &sz)) && sz == (int)sizeof(VIDEO_STREAM_CONFIG_CAPS)) {
                    for (int i = 0; i < count; i++) {
                        AM_MEDIA_TYPE* pmt = NULL;
                        VIDEO_STREAM_CONFIG_CAPS scc;
                        if (SUCCEEDED(cfg->GetStreamCaps(i, &pmt, (BYTE*)&scc)) && pmt) {
                            if (pmt->formattype == FORMAT_VideoInfo && pmt->pbFormat && pmt->cbFormat >= sizeof(VIDEOINFOHEADER)) {
                                VIDEOINFOHEADER* vih = (VIDEOINFOHEADER*)pmt->pbFormat;
                                if (vih->bmiHeader.biWidth == 640 && abs(vih->bmiHeader.biHeight) == 481)
                                    found = true;
                            }
                            DeleteMediaType(pmt);
                            if (found) break;
                        }
                    }
                }
                cfg->Release();
            }
        }
        pin->Release();
    }
    enumPins->Release();
    return found;
}

static std::string FormatDShowError(const char* stage, HRESULT hr) {
    unsigned long code = (unsigned long)hr;
    char buf[256];
    if (hr == E_ACCESSDENIED) {
        sprintf(buf, "相机隐私权限被拒绝（请在 Windows 设置中允许桌面应用访问相机，hr=0x%08lX）", code);
    } else if (code == 0x8007001Fu || code == 0x800700AAu || code == 0x80040275u) {
        sprintf(buf, "摄像头被其他程序占用（请关闭官方助手/SteamVR/相机应用，hr=0x%08lX）", code);
    } else if (code == 0x800705AAu) {
        sprintf(buf, "系统/USB 资源不足（UVC 带宽或驱动缓冲耗尽，请换 USB 口或重启头显/电脑，hr=0x%08lX）", code);
    } else if (hr == REGDB_E_CLASSNOTREG) {
        sprintf(buf, "系统缺少 DirectShow 组件（qedit.dll 未注册，hr=0x%08lX）", code);
    } else {
        sprintf(buf, "%s 失败 hr=0x%08lX", stage, code);
    }
    return buf;
}

static void FreeMediaType(AM_MEDIA_TYPE& mt) {
    if (mt.cbFormat != 0) { CoTaskMemFree((PVOID)mt.pbFormat); mt.cbFormat = 0; mt.pbFormat = NULL; }
    if (mt.pUnk != NULL)  { mt.pUnk->Release(); mt.pUnk = NULL; }
}

static void DeleteMediaType(AM_MEDIA_TYPE* pmt) {
    if (pmt) { FreeMediaType(*pmt); CoTaskMemFree(pmt); }
}

static float ReadPatchFloat(const wchar_t* ini, const wchar_t* key, float def) {
    wchar_t d[64], b[128] = {0};
    swprintf(d, 64, L"%.6f", def);
    GetPrivateProfileStringW(L"patch", key, d, b, 128, ini);
    return (float)_wtof(b);
}

// ---------------------------------------------------------------- DmCam 构造/析构与标定
DmCam::DmCam() {
    InitializeCriticalSection(&cs_);
    InitializeCriticalSection(&poseCs_);
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    qpf_ = f.QuadPart;
    memset(poseRing_, 0, sizeof(poseRing_));
    LoadDefaultCalib();
}

DmCam::~DmCam() {
    Stop();
    ReleaseGpu();
    if (stageBuf_) { free(stageBuf_); stageBuf_ = NULL; }
    DeleteCriticalSection(&poseCs_);
    DeleteCriticalSection(&cs_);
}

void DmCam::LoadDefaultCalib() {
    // 华为官方 vrglass-handler-default.xml 实测标定参数（与 VR 模式 cam_producer.cpp 完全一致）
    calib.intr[0][0] = 235.2767797f; calib.intr[0][1] = 235.5430898f;
    calib.intr[0][2] = 318.8089292f; calib.intr[0][3] = 251.1888356f;
    calib.intr[1][0] = 235.4856016f; calib.intr[1][1] = 235.5916982f;
    calib.intr[1][2] = 324.4711362f; calib.intr[1][3] = 249.5338912f;

    calib.dist[0][0] =  0.2524703323f; calib.dist[0][1] = -0.2042829473f;
    calib.dist[0][2] =  0.07701506124f; calib.dist[0][3] = -0.0123649375f;
    calib.dist[1][0] =  0.2327232406f; calib.dist[1][1] = -0.1792714002f;
    calib.dist[1][2] =  0.06304298189f; calib.dist[1][3] = -0.009925827088f;

    // 官方半角立体校正旋转（yaw, pitch, roll，度；useBouguet=0 时使用）
    calib.rectYpr[0][0] =  22.59f; calib.rectYpr[0][1] = -2.30f; calib.rectYpr[0][2] =  10.81f;
    calib.rectYpr[1][0] = -22.61f; calib.rectYpr[1][1] = -2.05f; calib.rectYpr[1][2] = -10.86f;

    // 华为官方 Camera1.extrinsicTcm (vrglass-handler-default.xml)
    calib.tcmQ[0] = -0.002175464485f; calib.tcmQ[1] = 0.38407136f;
    calib.tcmQ[2] =  0.1877773233f;   calib.tcmQ[3] = -0.9040044992f;
    calib.tcmT[0] = -0.1141072638f;   calib.tcmT[1] = 0.01941963849f; calib.tcmT[2] = -0.044824695f;
    ComputeStereoRectify(calib.tcmQ, calib.tcmT, calib.rectMat[0], calib.rectMat[1]);
    calib.useBouguet = 1;
    calib.atwOn      = 1;
    calib.atwCapMs   = 42.0f;
    calib.atwPredMs  = 14.0f;
    calib.gamma      = 1.5f;

    calib.comYpr[0] = 0.0f; calib.comYpr[1] = 8.4f; calib.comYpr[2] = 0.0f;
    calib.realBaseMm = 124.1f;
    calib.syncDistMm = 1300.0f;
    calib.ipdMm      = 0.0f;
    calib.zoom       = 1.0f;
    calib.swapEyes   = 0;
    calib.mirrorX    = 0;
}

void DmCam::TryLoadCamPatchIni() {
    LoadDefaultCalib();
    std::wstring dir = DmExeDir();
    std::wstring candidates[5] = {
        dir + L"\\..\\steamVRDriver\\huaweiVR\\bin\\win64\\cam_patch.ini",
        dir + L"\\..\\patch\\cam_patch.ini",
        dir + L"\\cam_patch.ini",
        dir + L"\\..\\cam_patch.ini",
        dir + L"\\..\\driver\\cam_patch.ini",
    };
    for (int i = 0; i < 5; i++) {
        if (GetFileAttributesW(candidates[i].c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        const wchar_t* ini = candidates[i].c_str();
        wchar_t chk1[32] = {0}, chk2[32] = {0};
        GetPrivateProfileStringW(L"patch", L"cam_bouguet", L"", chk1, 32, ini);
        GetPrivateProfileStringW(L"patch", L"cam_proj_sx", L"", chk2, 32, ini);
        if (!chk1[0] && !chk2[0]) continue;   // 跳过缺失标定参数的空壳文件
        calib.rectYpr[0][0] = ReadPatchFloat(ini, L"cam_r0_yaw",   calib.rectYpr[0][0]);
        calib.rectYpr[0][1] = ReadPatchFloat(ini, L"cam_r0_pitch", calib.rectYpr[0][1]);
        calib.rectYpr[0][2] = ReadPatchFloat(ini, L"cam_r0_roll",  calib.rectYpr[0][2]);
        calib.rectYpr[1][0] = ReadPatchFloat(ini, L"cam_r1_yaw",   calib.rectYpr[1][0]);
        calib.rectYpr[1][1] = ReadPatchFloat(ini, L"cam_r1_pitch", calib.rectYpr[1][1]);
        calib.rectYpr[1][2] = ReadPatchFloat(ini, L"cam_r1_roll",  calib.rectYpr[1][2]);
        calib.comYpr[0]     = ReadPatchFloat(ini, L"cam_com_yaw",  calib.comYpr[0]);
        calib.comYpr[1]     = ReadPatchFloat(ini, L"cam_com_pitch",calib.comYpr[1]);
        calib.comYpr[2]     = ReadPatchFloat(ini, L"cam_com_roll", calib.comYpr[2]);
        calib.realBaseMm    = ReadPatchFloat(ini, L"cam_real_base_mm", calib.realBaseMm);
        calib.syncDistMm    = ReadPatchFloat(ini, L"cam_sync_dist_mm", calib.syncDistMm);
        calib.useBouguet    = (ReadPatchFloat(ini, L"cam_bouguet", (float)calib.useBouguet) > 0.5f) ? 1 : 0;
        // ★★ 桌面模式独立渲染（无 SteamVR 合成器），必须保持 90Hz 3DoF ATW 开启，
        //    绝不继承 VR 模式 cam_patch.ini 的 cam_atw=0；仅在显式配置 dm_atw 时覆盖。
        calib.atwOn         = (ReadPatchFloat(ini, L"dm_atw", 1.0f) > 0.5f) ? 1 : 0;
        calib.atwCapMs      = ReadPatchFloat(ini, L"dm_atw_cap_ms",  42.0f);
        calib.atwPredMs     = ReadPatchFloat(ini, L"dm_atw_pred_ms", 14.0f);
        calib.gamma         = ReadPatchFloat(ini, L"cam_gamma",       calib.gamma);
        float ipd = ReadPatchFloat(ini, L"cam_ipd_mm", 0.0f);
        if (ipd > 40.0f && ipd < 85.0f) calib.ipdMm = ipd;
        calib.swapEyes = (ReadPatchFloat(ini, L"cam_swap", 0.0f) > 0.5f) ? 1 : 0;
        DmLog("透视：已加载校准文件 %ls（bouguet=%d atw=%d base=%.1fmm z0=%.0fmm cap=%.1fms pred=%.1fms gamma=%.2f）",
              candidates[i].c_str(), calib.useBouguet, calib.atwOn, calib.realBaseMm, calib.syncDistMm,
              calib.atwCapMs, calib.atwPredMs, calib.gamma);
        break;
    }
}

static void RodriguesV2M(const double v[3], float R[3][3]) {
    double th = sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
    for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) R[a][b] = (a == b) ? 1.0f : 0.0f;
    if (th < 1e-12) return;
    double ux = v[0] / th, uy = v[1] / th, uz = v[2] / th;
    double c = cos(th), s = sin(th), t = 1.0 - c;
    R[0][0] = (float)(c + ux*ux*t);     R[0][1] = (float)(ux*uy*t - uz*s); R[0][2] = (float)(ux*uz*t + uy*s);
    R[1][0] = (float)(uy*ux*t + uz*s);  R[1][1] = (float)(c + uy*uy*t);    R[1][2] = (float)(uy*uz*t - ux*s);
    R[2][0] = (float)(uz*ux*t - uy*s);  R[2][1] = (float)(uz*uy*t + ux*s); R[2][2] = (float)(c + uz*uz*t);
}

static void TransposeMat3(const float A[3][3], float T[3][3]) {
    for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) T[a][b] = A[b][a];
}

void DmCam::ComputeStereoRectify(const float tcmQ[4], const float tcmT[3],
                                 float outR0[3][3], float outR1[3][3]) {
    double qx = tcmQ[0], qy = tcmQ[1], qz = tcmQ[2], qw = tcmQ[3];
    double qn = sqrt(qx*qx + qy*qy + qz*qz + qw*qw);
    if (qn < 1e-12) qn = 1.0;
    qx /= qn; qy /= qn; qz /= qn; qw /= qn;
    double R[3][3] = {
        { 1.0 - 2.0*(qy*qy + qz*qz), 2.0*(qx*qy - qz*qw),       2.0*(qx*qz + qy*qw) },
        { 2.0*(qx*qy + qz*qw),       1.0 - 2.0*(qx*qx + qz*qz), 2.0*(qy*qz - qx*qw) },
        { 2.0*(qx*qz - qy*qw),       2.0*(qy*qz + qx*qw),       1.0 - 2.0*(qx*qx + qy*qy) }
    };
    double c = ((R[0][0] + R[1][1] + R[2][2]) - 1.0) * 0.5;
    if (c > 1.0) c = 1.0; else if (c < -1.0) c = -1.0;
    double th = acos(c);
    double omHalf[3] = { 0, 0, 0 };
    if (th > 1e-12 && sin(th) > 1e-8) {
        double k = -0.5 * th / (2.0 * sin(th));
        omHalf[0] = (R[2][1] - R[1][2]) * k;
        omHalf[1] = (R[0][2] - R[2][0]) * k;
        omHalf[2] = (R[1][0] - R[0][1]) * k;
    }
    float rr[3][3], rrT[3][3];
    RodriguesV2M(omHalf, rr);
    TransposeMat3(rr, rrT);

    double tx = rr[0][0]*tcmT[0] + rr[0][1]*tcmT[1] + rr[0][2]*tcmT[2];
    double ty = rr[1][0]*tcmT[0] + rr[1][1]*tcmT[1] + rr[1][2]*tcmT[2];
    double tz = rr[2][0]*tcmT[0] + rr[2][1]*tcmT[1] + rr[2][2]*tcmT[2];
    double nt = sqrt(tx*tx + ty*ty + tz*tz);
    double u0 = (tx >= 0.0) ? 1.0 : -1.0;
    double ww[3] = { 0.0, tz * u0, -ty * u0 };
    double nw = sqrt(ww[0]*ww[0] + ww[1]*ww[1] + ww[2]*ww[2]);
    float rEpi[3][3] = { {1,0,0}, {0,1,0}, {0,0,1} };
    if (nt > 1e-12 && nw > 1e-12) {
        double r = fabs(tx) / nt;
        if (r > 1.0) r = 1.0;
        double ang = acos(r);
        double wwScaled[3] = { ww[0]*ang/nw, ww[1]*ang/nw, ww[2]*ang/nw };
        RodriguesV2M(wwScaled, rEpi);
    }
    float R0cv[3][3], R1cv[3][3];
    MatMul3(rEpi, rrT, R0cv);
    MatMul3(rEpi, rr,  R1cv);
    TransposeMat3(R0cv, outR0);   // rect -> cam0
    TransposeMat3(R1cv, outR1);   // rect -> cam1
}

void DmCam::MakeYPRMat(float yawDeg, float pitchDeg, float rollDeg, float M[3][3]) {
    const float D = kCamPi / 180.0f;
    const float cy = cosf(yawDeg * D),   sy = sinf(yawDeg * D);
    const float cp = cosf(pitchDeg * D), sp = sinf(pitchDeg * D);
    const float cr = cosf(rollDeg * D),  sr = sinf(rollDeg * D);
    // R = Ry(yaw) * Rx(pitch) * Rz(roll)（列向量约定，与 VR 模式完全一致）
    M[0][0] =  cy * cr + sy * sp * sr; M[0][1] = -cy * sr + sy * sp * cr; M[0][2] =  sy * cp;
    M[1][0] =  cp * sr;                M[1][1] =  cp * cr;                M[1][2] = -sp;
    M[2][0] = -sy * cr + cy * sp * sr; M[2][1] =  sy * sr + cy * sp * cr; M[2][2] =  cy * cp;
}

void DmCam::MatMul3(const float A[3][3], const float B[3][3], float O[3][3]) {
    for (int a = 0; a < 3; a++)
        for (int b = 0; b < 3; b++)
            O[a][b] = A[a][0] * B[0][b] + A[a][1] * B[1][b] + A[a][2] * B[2][b];
}

// ---------------------------------------------------------------- 启动/停止
bool DmCam::Start() {
    if (started && !externalMode) return true;
    if (started && externalMode) Stop();
    TryLoadCamPatchIni();
    if (!stageBuf_) stageBuf_ = (uint8_t*)malloc((size_t)kTexW * kTexH);
    if (!stageBuf_) { lastErr = "分配双目帧缓冲失败"; return false; }

    EnterCriticalSection(&cs_);
    stageSeq_ = 0;
    uploadSeq_ = 0;
    stageQpc_ = 0;
    uploadQpc_ = 0;
    smMean_ = 0.0;
    agcFrozen_ = false;
    agcGain = 1.6f;
    rawMean = 0.0f;
    brightFrames = 0;
    irSkipped = 0;
    camFps = 0.0;
    fpsT0_ = 0;
    fpsCount_ = 0;
    ready = false;
    connected = false;
    extFrames_ = 0;
    extLoggedFirst_ = false;
    rcFitMs_ = 0.0; rcLastMs_ = 0.0; rcPeriod_ = 66.6667; rcSeen_ = 0;
    lastErr.clear();
    LeaveCriticalSection(&cs_);

    stopping_ = 0;
    stopEvt_ = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!stopEvt_) { lastErr = "CreateEvent 失败"; return false; }

    started = true;
    externalMode = false;
    thread_ = CreateThread(NULL, 0, ThreadEntry, this, 0, NULL);
    if (!thread_) {
        CloseHandle(stopEvt_); stopEvt_ = NULL;
        started = false;
        lastErr = "创建摄像头线程失败";
        return false;
    }
    DmLog("透视：摄像头采集线程已启动");
    return true;
}

bool DmCam::StartExternal() {
    if (started && externalMode) return true;
    if (started && !externalMode) Stop();

    TryLoadCamPatchIni();
    if (!stageBuf_) stageBuf_ = (uint8_t*)malloc((size_t)kTexW * kTexH);
    if (!stageBuf_) { lastErr = "分配双目帧缓冲失败"; return false; }

    EnterCriticalSection(&cs_);
    stageSeq_ = 0;
    uploadSeq_ = 0;
    stageQpc_ = 0;
    uploadQpc_ = 0;
    smMean_ = 0.0;
    agcFrozen_ = false;
    agcGain = 1.6f;
    rawMean = 0.0f;
    brightFrames = 0;
    irSkipped = 0;
    camFps = 0.0;
    fpsT0_ = 0;
    fpsCount_ = 0;
    ready = false;
    connected = true;
    extFrames_ = 0;
    extLoggedFirst_ = false;
    rcFitMs_ = 0.0; rcLastMs_ = 0.0; rcPeriod_ = 66.6667; rcSeen_ = 0;
    lastErr.clear();
    devName = L"VR6DOF BufferCB Tap";
    LeaveCriticalSection(&cs_);

    InterlockedExchange(&stopping_, 0);
    externalMode = true;
    started = true;
    DmLog("透视：已启动外部帧注入模式（共享 VR6DOF.dll 双目视频流）");
    return true;
}

void DmCam::PushExternalFrame(const uint8_t* data, long len) {
    if (!started || !externalMode) return;
    if (InterlockedCompareExchange(&stopping_, 0, 0)) return;
    if (!data || len <= 0) return;
    uint64_t n = (uint64_t)InterlockedIncrement64((volatile LONG64*)&extFrames_);
    if (n == 1 && !extLoggedFirst_) {
        extLoggedFirst_ = true;
        DmLog("透视：外部帧注入首包到达（len=%ld）", len);
    }
    OnRawBuffer(data, len);
}

void DmCam::Stop() {
    if (!started && !thread_) return;
    bool wasExternal = externalMode;
    uint64_t extCount = extFrames_;
    InterlockedExchange(&stopping_, 1);
    if (stopEvt_) SetEvent(stopEvt_);
    if (thread_) {
        WaitForSingleObject(thread_, 2500);
        CloseHandle(thread_);
        thread_ = NULL;
    }
    if (stopEvt_) { CloseHandle(stopEvt_); stopEvt_ = NULL; }
    started = false;
    externalMode = false;
    connected = false;
    ready = false;
    extFrames_ = 0;
    extLoggedFirst_ = false;
    if (wasExternal) {
        DmLog("透视：已停止外部帧注入模式（累计收到原始帧=%llu，有效透视帧=%u）",
              (unsigned long long)extCount, (unsigned)brightFrames);
    } else {
        DmLog("透视：摄像头采集已停止（已释放 UVC 设备）");
    }
}

// ---------------------------------------------------------------- DirectShow 采集线程
DWORD WINAPI DmCam::ThreadEntry(LPVOID param) {
    ((DmCam*)param)->ThreadMain();
    return 0;
}

void DmCam::ThreadMain() {
    HRESULT hrCo = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool coInit = SUCCEEDED(hrCo);

    while (!InterlockedCompareExchange(&stopping_, 0, 0)) {
        ICreateDevEnum* devEnum = NULL;
        IEnumMoniker* enumMon = NULL;
        IBaseFilter* srcFilter = NULL;
        IGraphBuilder* graph = NULL;
        ICaptureGraphBuilder2* capBuilder = NULL;
        IBaseFilter* grabberFilter = NULL;
        ISampleGrabber* grabber = NULL;
        IBaseFilter* nullFilter = NULL;
        IMediaControl* mediaCtrl = NULL;
        IMediaFilter* mediaFilter = NULL;
        DmGrabberCB* cb = NULL;
        std::wstring foundName;
        std::wstring allNames;
        static bool loggedDevList = false;

        auto Cleanup = [&]() {
            if (mediaCtrl) { mediaCtrl->Stop(); mediaCtrl->Release(); mediaCtrl = NULL; }
            if (grabber) { grabber->SetCallback(NULL, 1); grabber->Release(); grabber = NULL; }
            if (cb) { cb->Release(); cb = NULL; }
            if (mediaFilter) { mediaFilter->Release(); mediaFilter = NULL; }
            if (nullFilter) { nullFilter->Release(); nullFilter = NULL; }
            if (grabberFilter) { grabberFilter->Release(); grabberFilter = NULL; }
            if (srcFilter) { srcFilter->Release(); srcFilter = NULL; }
            if (capBuilder) { capBuilder->Release(); capBuilder = NULL; }
            if (graph) { graph->Release(); graph = NULL; }
            if (enumMon) { enumMon->Release(); enumMon = NULL; }
            if (devEnum) { devEnum->Release(); devEnum = NULL; }
            connected = false;
        };

        HRESULT hr = CoCreateInstance(CLSID_SystemDeviceEnum, NULL, CLSCTX_INPROC_SERVER,
                                      IID_ICreateDevEnum, (void**)&devEnum);
        if (FAILED(hr) || !devEnum) {
            lastErr = "无法枚举系统摄像头设备";
            Cleanup();
            if (WaitForSingleObject(stopEvt_, 1500) == WAIT_OBJECT_0) break;
            continue;
        }

        hr = devEnum->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &enumMon, 0);
        if (hr != S_OK || !enumMon) {
            lastErr = "系统未检测到视频采集设备";
            Cleanup();
            if (WaitForSingleObject(stopEvt_, 1500) == WAIT_OBJECT_0) break;
            continue;
        }

        IMoniker* mon = NULL;
        while (enumMon->Next(1, &mon, NULL) == S_OK) {
            IPropertyBag* bag = NULL;
            if (SUCCEEDED(mon->BindToStorage(NULL, NULL, IID_IPropertyBag, (void**)&bag)) && bag) {
                VARIANT vName, vPath;
                VariantInit(&vName); VariantInit(&vPath);
                std::wstring nm, dp;
                if (SUCCEEDED(bag->Read(L"FriendlyName", &vName, NULL)) && vName.vt == VT_BSTR && vName.bstrVal)
                    nm = vName.bstrVal;
                if (SUCCEEDED(bag->Read(L"DevicePath", &vPath, NULL)) && vPath.vt == VT_BSTR && vPath.bstrVal)
                    dp = vPath.bstrVal;
                VariantClear(&vName); VariantClear(&vPath);
                bag->Release();
                if (!loggedDevList) { allNames += nm + L" | " + dp + L"; "; }
                if (Is6DofCamera(nm, dp)) {
                    if (SUCCEEDED(mon->BindToObject(NULL, NULL, IID_IBaseFilter, (void**)&srcFilter)) && srcFilter) {
                        foundName = nm;
                        mon->Release();
                        break;
                    }
                }
            }
            mon->Release();
        }

        // 第二遍兜底：若按 VID/PID 与名称未匹配（例如其他电脑显示为通用 USB Video Device），按 640x481 能力指纹识别
        if (!srcFilter && SUCCEEDED(enumMon->Reset())) {
            while (enumMon->Next(1, &mon, NULL) == S_OK) {
                std::wstring nm;
                IPropertyBag* bag = NULL;
                if (SUCCEEDED(mon->BindToStorage(NULL, NULL, IID_IPropertyBag, (void**)&bag)) && bag) {
                    VARIANT vName; VariantInit(&vName);
                    if (SUCCEEDED(bag->Read(L"FriendlyName", &vName, NULL)) && vName.vt == VT_BSTR && vName.bstrVal)
                        nm = vName.bstrVal;
                    VariantClear(&vName);
                    bag->Release();
                }
                IBaseFilter* cand = NULL;
                if (SUCCEEDED(mon->BindToObject(NULL, NULL, IID_IBaseFilter, (void**)&cand)) && cand) {
                    if (FilterHas640x481Cap(cand)) {
                        srcFilter = cand;
                        foundName = nm.empty() ? L"6DoF UVC (640x481)" : nm;
                        DmLog("透视：通过 640x481 能力指纹匹配到摄像头 %ls", foundName.c_str());
                        mon->Release();
                        break;
                    }
                    cand->Release();
                }
                mon->Release();
            }
        }

        if (!srcFilter) {
            lastErr = "未检测到 6DoF 双目摄像头（Par-CG012）";
            if (!loggedDevList) {
                loggedDevList = true;
                DmLog("透视：当前系统视频设备：%ls", allNames.empty() ? L"(无)" : allNames.c_str());
            }
            static int warnOnce = 0;
            if ((warnOnce++) == 0) DmLog("透视：%s", lastErr.c_str());
            Cleanup();
            if (WaitForSingleObject(stopEvt_, 2000) == WAIT_OBJECT_0) break;
            continue;
        }
        devName = foundName;

        hr = CoCreateInstance(CLSID_FilterGraph, NULL, CLSCTX_INPROC_SERVER,
                              IID_IGraphBuilder, (void**)&graph);
        if (SUCCEEDED(hr))
            hr = CoCreateInstance(CLSID_CaptureGraphBuilder2, NULL, CLSCTX_INPROC_SERVER,
                                  IID_ICaptureGraphBuilder2, (void**)&capBuilder);
        if (SUCCEEDED(hr)) hr = capBuilder->SetFiltergraph(graph);
        if (SUCCEEDED(hr)) hr = graph->AddFilter(srcFilter, L"6DoFCam");

        // 优先锁定 640x481 YUY2 @ 45fps（含行 480 曝光元数据）
        if (SUCCEEDED(hr)) {
            IAMStreamConfig* cfg = NULL;
            if (SUCCEEDED(capBuilder->FindInterface(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video,
                                                    srcFilter, IID_IAMStreamConfig, (void**)&cfg)) && cfg) {
                int count = 0, sz = 0;
                if (SUCCEEDED(cfg->GetNumberOfCapabilities(&count, &sz)) && sz == (int)sizeof(VIDEO_STREAM_CONFIG_CAPS)) {
                    AM_MEDIA_TYPE* bestMt = NULL;
                    int bestScore = -1;
                    for (int i = 0; i < count; i++) {
                        AM_MEDIA_TYPE* pmt = NULL;
                        VIDEO_STREAM_CONFIG_CAPS scc;
                        if (SUCCEEDED(cfg->GetStreamCaps(i, &pmt, (BYTE*)&scc)) && pmt) {
                            int score = 0;
                            if (pmt->formattype == FORMAT_VideoInfo && pmt->pbFormat && pmt->cbFormat >= sizeof(VIDEOINFOHEADER)) {
                                VIDEOINFOHEADER* vih = (VIDEOINFOHEADER*)pmt->pbFormat;
                                int w = vih->bmiHeader.biWidth;
                                int h = abs(vih->bmiHeader.biHeight);
                                if (pmt->subtype == MEDIASUBTYPE_YUY2) score += 100;
                                if (w == 640 && h == 481) score += 1000;
                                else if (w == 640 && h == 480) score += 500;
                                if (vih->AvgTimePerFrame > 0) {
                                    int fps = (int)(10000000LL / vih->AvgTimePerFrame);
                                    if (fps >= 40) score += 50;
                                }
                            }
                            if (score > bestScore) {
                                if (bestMt) DeleteMediaType(bestMt);
                                bestMt = pmt;
                                bestScore = score;
                            } else {
                                DeleteMediaType(pmt);
                            }
                        }
                    }
                    if (bestMt) {
                        cfg->SetFormat(bestMt);
                        DeleteMediaType(bestMt);
                    }
                }
                cfg->Release();
            }
        }

        const char* failStage = "FilterGraph";
        if (SUCCEEDED(hr)) {
            failStage = "SampleGrabber";
            hr = CoCreateInstance(kCLSID_SampleGrabber, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IBaseFilter, (void**)&grabberFilter);
        }
        if (SUCCEEDED(hr)) hr = graph->AddFilter(grabberFilter, L"SampleGrabber");
        if (SUCCEEDED(hr)) hr = grabberFilter->QueryInterface(IID_ISampleGrabber, (void**)&grabber);
        if (SUCCEEDED(hr)) {
            AM_MEDIA_TYPE mt; ZeroMemory(&mt, sizeof(mt));
            mt.majortype = MEDIATYPE_Video;
            mt.subtype = MEDIASUBTYPE_YUY2;
            grabber->SetMediaType(&mt);
            grabber->SetOneShot(FALSE);
            grabber->SetBufferSamples(FALSE);
            cb = new DmGrabberCB(this);
            grabber->SetCallback(cb, 1);
        }

        if (SUCCEEDED(hr)) {
            failStage = "NullRenderer";
            hr = CoCreateInstance(kCLSID_NullRenderer, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IBaseFilter, (void**)&nullFilter);
        }
        if (SUCCEEDED(hr)) hr = graph->AddFilter(nullFilter, L"NullRenderer");
        if (SUCCEEDED(hr)) {
            failStage = "RenderStream";
            hr = capBuilder->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video,
                                          srcFilter, grabberFilter, nullFilter);
        }
        if (SUCCEEDED(hr)) {
            // 取消参考时钟同步：帧到达即回调，最低延迟
            if (SUCCEEDED(graph->QueryInterface(IID_IMediaFilter, (void**)&mediaFilter)) && mediaFilter)
                mediaFilter->SetSyncSource(NULL);
            failStage = "MediaControl";
            hr = graph->QueryInterface(IID_IMediaControl, (void**)&mediaCtrl);
        }
        if (SUCCEEDED(hr)) {
            failStage = "MediaControl::Run";
            hr = mediaCtrl->Run();
        }

        if (FAILED(hr)) {
            lastErr = FormatDShowError(failStage, hr);
            DmLog("透视：%s（设备=%ls）", lastErr.c_str(), foundName.c_str());
            Cleanup();
            if (WaitForSingleObject(stopEvt_, 2000) == WAIT_OBJECT_0) break;
            continue;
        }

        connected = true;
        lastErr.clear();
        DmLog("透视：摄像头已就绪 %ls（DirectShow 640x481 -> 双目 1280x480）", foundName.c_str());

        // 运行期间低开销等待退出信号，同时检查是否长时间断流（如 USB 拔插）
        uint32_t lastBright = brightFrames;
        uint32_t lastIr = irSkipped;
        int stallTicks = 0;
        while (!InterlockedCompareExchange(&stopping_, 0, 0)) {
            DWORD wr = WaitForSingleObject(stopEvt_, 500);
            if (wr == WAIT_OBJECT_0) break;
            if (brightFrames == lastBright && irSkipped == lastIr) {
                stallTicks++;
                if (stallTicks >= 8) {
                    DmLog("透视：摄像头超过 4 秒无帧，准备自动重连…");
                    break;
                }
            } else {
                lastBright = brightFrames;
                lastIr = irSkipped;
                stallTicks = 0;
            }
        }

        Cleanup();
    }

    if (coInit) CoUninitialize();
}

// ---------------------------------------------------------------- 帧过滤 + AGC + 暂存
void DmCam::OnRawBuffer(const uint8_t* data, long len) {
    if (InterlockedCompareExchange(&stopping_, 0, 0)) return;
    const long kMinBytes = (long)(kTexW * kTexH);          // 614,400
    if (!data || len < kMinBytes) {
        static long sLoggedBadLen = 0;
        if (len != sLoggedBadLen) {
            sLoggedBadLen = len;
            DmLog("透视：收到异常帧大小 len=%ld（期望 >= %ld，可能是驱动协商了非 640x481 YUY2 格式）", len, kMinBytes);
        }
        return;
    }

    // 1) 行 480 元数据过滤 IR 追踪短曝光帧（~121us），保留正常环境透视帧（~21175us）
    uint16_t expUs = 0;
    bool irCandidate = false;
    if (len >= kMinBytes + 24) {
        const uint8_t* row480 = data + kMinBytes;
        expUs = (uint16_t)(row480[22] | ((uint16_t)row480[23] << 8));
        // 仅凭曝光判 IR 帧会在强光环境误杀正常帧（自动曝光变短），改为"曝光短 且 画面近乎全黑"才丢
        irCandidate = (expUs > 0 && expUs <= 500);
    }

    // 2) 快速稀疏采样中心区平均亮度（<2us）
    uint32_t sum = 0, cnt = 0;
    for (uint32_t y = 80; y < 400; y += 20) {
        const uint8_t* row = data + (size_t)y * kTexW;
        for (uint32_t x = 160; x < 480; x += 20) {
            sum += row[x];
            sum += row[x + kEyeW];
            cnt += 2;
        }
    }
    float mean = cnt ? ((float)sum / (float)cnt) : 0.0f;
    if (irCandidate && mean < 12.0f) {
        irSkipped++;
        return;
    }
    // 无元数据时的兜底暗帧过滤
    if (expUs == 0 && mean < 4.5f && brightFrames > 10) {
        irSkipped++;
        return;
    }

    LARGE_INTEGER qpcNow{};
    QueryPerformanceCounter(&qpcNow);

    // 3) 平滑 AGC（快速转头时冻结，防止画面忽明忽暗）
    float curRate = poseRate_;
    if (mean > 4.0f) {
        if (curRate > 25.0f)      agcFrozen_ = true;
        else if (curRate < 12.0f) agcFrozen_ = false;
        if (smMean_ < 1.0) smMean_ = mean;
        if (!agcFrozen_) {
            smMean_ = smMean_ * 0.94 + mean * 0.06;
            const double m = (smMean_ < 4.0) ? 4.0 : smMean_;
            // Gamma 1.5 非线性提亮后，目标线性亮度 ~74/255 (=0.29 -> 0.44 约 112/255)
            float desired = (float)(74.0 / m);
            if (desired < 0.65f) desired = 0.65f;
            if (desired > 2.80f) desired = 2.80f;
            agcGain += (desired - agcGain) * 0.08f;
            if (agcGain < 0.65f) agcGain = 0.65f;
            if (agcGain > 2.80f) agcGain = 2.80f;
        }
    }
    rawMean = mean;

    // 3b) RouteClock 帧到达周期拟合：硬件 15fps 严格等间隔（~66.67ms），消除 USB/DirectShow 调度抖动
    uint64_t nomQpc = (uint64_t)qpcNow.QuadPart;
    if (qpf_ > 0) {
        double ms = 1000.0 * (double)nomQpc / (double)qpf_;
        if (rcSeen_ == 0 || fabs(ms - rcFitMs_) > 500.0) {
            rcFitMs_ = ms; rcLastMs_ = ms; rcSeen_ = 1;
        } else {
            double dt = ms - rcLastMs_;
            int periods = (int)floor((ms - rcFitMs_) / rcPeriod_ + 0.5);
            if (periods >= 1 && periods <= 4 && (double)periods * rcPeriod_ < 300.0) {
                double d = (ms - rcFitMs_) / (double)periods;
                if (d > 40.0 && d < 120.0) rcPeriod_ = rcPeriod_ * 0.9 + d * 0.1;
            }
            rcFitMs_ += rcPeriod_ * (double)periods;
            double jit = ms - rcFitMs_;
            rcFitMs_ += jit * 0.06;
            if (dt > 1.0) rcLastMs_ = ms;
        }
        nomQpc = (uint64_t)(rcFitMs_ * (double)qpf_ / 1000.0);
    }

    // 4) 写入双目灰度暂存区
    EnterCriticalSection(&cs_);
    if (stageBuf_) {
        memcpy(stageBuf_, data, (size_t)kTexW * kTexH);
        stageQpc_ = nomQpc;
        stageSeq_++;
    }
    LeaveCriticalSection(&cs_);

    brightFrames++;
    fpsCount_++;
    uint64_t nowMs = GetTickCount64();
    if (fpsT0_ == 0) {
        fpsT0_ = nowMs;
    } else if (nowMs - fpsT0_ >= 1000) {
        camFps = (double)fpsCount_ * 1000.0 / (double)(nowMs - fpsT0_);
        fpsT0_ = nowMs;
        fpsCount_ = 0;
    }
    if (brightFrames == 1) {
        DmLog("透视：首帧到达（exp=%uus mean=%.1f agc=%.2f）", (unsigned)expUs, mean, agcGain);
    }
}

// ---------------------------------------------------------------- GPU 上传
bool DmCam::UploadToGpu(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    if (!dev || !ctx || !started) return false;
    if (!tex) {
        D3D11_TEXTURE2D_DESC td; ZeroMemory(&td, sizeof(td));
        td.Width = kTexW;
        td.Height = kTexH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(dev->CreateTexture2D(&td, NULL, &tex)) || !tex) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd; ZeroMemory(&vd, sizeof(vd));
        vd.Format = td.Format;
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        vd.Texture2D.MipLevels = 1;
        if (FAILED(dev->CreateShaderResourceView(tex, &vd, &srv)) || !srv) {
            tex->Release(); tex = NULL;
            return false;
        }
    }

    uint32_t seq = 0;
    EnterCriticalSection(&cs_);
    seq = stageSeq_;
    if (seq != uploadSeq_ && seq > 0 && stageBuf_) {
        D3D11_MAPPED_SUBRESOURCE ms;
        if (SUCCEEDED(ctx->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            if (ms.RowPitch == kTexW) {
                memcpy(ms.pData, stageBuf_, (size_t)kTexW * kTexH);
            } else {
                for (uint32_t y = 0; y < kTexH; y++) {
                    memcpy((uint8_t*)ms.pData + (size_t)y * ms.RowPitch,
                           stageBuf_ + (size_t)y * kTexW, kTexW);
                }
            }
            ctx->Unmap(tex, 0);
            uploadSeq_ = seq;
            uploadQpc_ = stageQpc_;
            ready = true;
        }
    }
    LeaveCriticalSection(&cs_);
    return ready && srv != NULL;
}

void DmCam::ReleaseGpu() {
    if (srv) { srv->Release(); srv = NULL; }
    if (tex) { tex->Release(); tex = NULL; }
    uploadSeq_ = 0;
    ready = false;
}

bool DmCam::CopyLatestStereoGray(uint8_t* out1280x480, uint32_t* inOutSeq, uint64_t* outQpc) const {
    if (!out1280x480 || !started) return false;
    bool copied = false;
    CRITICAL_SECTION* pcs = const_cast<CRITICAL_SECTION*>(&cs_);
    EnterCriticalSection(pcs);
    if (stageBuf_ && stageSeq_ > 0 && (!inOutSeq || stageSeq_ != *inOutSeq)) {
        memcpy(out1280x480, stageBuf_, (size_t)kTexW * kTexH);
        if (inOutSeq) *inOutSeq = stageSeq_;
        if (outQpc)   *outQpc   = stageQpc_;
        copied = true;
    }
    LeaveCriticalSection(pcs);
    return copied;
}

// ---------------------------------------------------------------- 头姿历史 & 3DoF ATW
void DmCam::RecordPose(const Quat& headRot, bool valid) {
    LARGE_INTEGER q{};
    QueryPerformanceCounter(&q);
    uint64_t nowQ = (uint64_t)q.QuadPart;

    EnterCriticalSection(&poseCs_);
    poseRing_[poseHead_] = { nowQ, QNorm(headRot), valid };
    poseHead_ = (poseHead_ + 1) % kPoseRingN;
    if (poseCount_ < kPoseRingN) poseCount_++;

    // 估算约 100ms 窗口内的角速度（供 AGC 快速转头冻结）
    if (valid && qpf_ > 0 && poseCount_ >= 2) {
        uint64_t tBack = (nowQ > (uint64_t)(qpf_ / 10)) ? (nowQ - (uint64_t)(qpf_ / 10)) : 0;
        Quat qOld;
        bool found = false;
        for (int k = 1; k < poseCount_; k++) {
            int idx = (poseHead_ - 1 - k + kPoseRingN) % kPoseRingN;
            if (!poseRing_[idx].valid) break;
            if (poseRing_[idx].qpc <= tBack) {
                qOld = poseRing_[idx].rot;
                double dt = (double)(nowQ - poseRing_[idx].qpc) / (double)qpf_;
                if (dt > 0.02) {
                    float dot = headRot.w * qOld.w + headRot.x * qOld.x + headRot.y * qOld.y + headRot.z * qOld.z;
                    if (dot < 0.0f) dot = -dot;
                    if (dot > 1.0f) dot = 1.0f;
                    float deg = 2.0f * acosf(dot) * (180.0f / kCamPi);
                    poseRate_ = (float)(deg / dt);
                }
                found = true;
                break;
            }
        }
        if (!found) poseRate_ = 0.0f;
    } else {
        poseRate_ = 0.0f;
    }
    LeaveCriticalSection(&poseCs_);
}

bool DmCam::PoseAtQpc(uint64_t targetQpc, Quat* outRot) const {
    EnterCriticalSection(&poseCs_);
    if (poseCount_ == 0) { LeaveCriticalSection(&poseCs_); return false; }

    int newestIdx = (poseHead_ - 1 + kPoseRingN) % kPoseRingN;
    if (!poseRing_[newestIdx].valid) { LeaveCriticalSection(&poseCs_); return false; }
    if (targetQpc >= poseRing_[newestIdx].qpc || poseCount_ == 1) {
        *outRot = poseRing_[newestIdx].rot;
        LeaveCriticalSection(&poseCs_);
        return true;
    }

    for (int k = 0; k + 1 < poseCount_; k++) {
        int ia = (poseHead_ - 1 - k + kPoseRingN) % kPoseRingN;
        int ib = (poseHead_ - 2 - k + kPoseRingN) % kPoseRingN;
        const PoseRec& a = poseRing_[ia];
        const PoseRec& b = poseRing_[ib];
        if (!a.valid || !b.valid) break;
        if (b.qpc <= targetQpc && targetQpc <= a.qpc) {
            double span = (double)(a.qpc - b.qpc);
            float t = (span > 0.0) ? (float)((double)(targetQpc - b.qpc) / span) : 0.0f;
            *outRot = QSlerp(b.rot, a.rot, t);
            LeaveCriticalSection(&poseCs_);
            return true;
        }
    }

    int oldestIdx = (poseHead_ - poseCount_ + kPoseRingN) % kPoseRingN;
    bool ok = poseRing_[oldestIdx].valid;
    if (ok) *outRot = poseRing_[oldestIdx].rot;
    LeaveCriticalSection(&poseCs_);
    return ok;
}

void DmCam::ComputeAtwMatrix(const M4& rotNowEye, bool headValid, float outAtwCam[3][3]) const {
    // 默认单位阵
    memset(outAtwCam, 0, sizeof(float) * 9);
    outAtwCam[0][0] = outAtwCam[1][1] = outAtwCam[2][2] = 1.0f;
    if (!calib.atwOn || !headValid || uploadQpc_ == 0 || qpf_ <= 0) return;

    // 曝光时刻 ≈ 拟合帧到达时刻 - atwCapMs（含官方 29.8ms delayCam2IMU 与 DirectShow/USB 缓冲）
    double capTicksF = (double)qpf_ * (double)calib.atwCapMs * 0.001;
    uint64_t tCap = ((double)uploadQpc_ > capTicksF) ? (uint64_t)((double)uploadQpc_ - capTicksF) : 0;
    Quat qCap;
    if (!PoseAtQpc(tCap, &qCap)) return;

    // 前向预测到面板扫描中点（+atwPredMs）：仅在明显转头（poseRate_ > 3.0°/s）时启用，
    // 静止时关闭外推，防止放大 IMU 微小噪声导致透视画面颤动。
    M4 rotShow = rotNowEye;
    if (fabsf(calib.atwPredMs) > 0.5f && poseRate_ > 3.0f) {
        LARGE_INTEGER qNow{}; QueryPerformanceCounter(&qNow);
        const uint64_t winTicks = (uint64_t)((double)qpf_ * 0.018);
        uint64_t tOld = ((uint64_t)qNow.QuadPart > winTicks) ? ((uint64_t)qNow.QuadPart - winTicks) : 0;
        Quat qA, qB;
        if (PoseAtQpc((uint64_t)qNow.QuadPart, &qA) && PoseAtQpc(tOld, &qB)) {
            Quat qBInv(qB.w, -qB.x, -qB.y, -qB.z);
            Quat dq = QNorm(QMul(qBInv, qA));   // qB * dq == qA
            float w = fabsf(dq.w); if (w > 1.0f) w = 1.0f;
            float deg = 2.0f * acosf(w) * (180.0f / kCamPi);
            if (deg > 0.08f && deg < 15.0f) {
                float predRatio = calib.atwPredMs / 18.0f;
                if (predRatio > 1.5f) predRatio = 1.5f;
                float predDeg = deg * predRatio;
                if (predDeg > 6.0f) predRatio *= (6.0f / predDeg);
                Quat qShow = QNorm(QMul(qA, QSlerp(Quat(), dq, predRatio)));
                M4 pMat = Mul(M4FromQuat(qShow), Transpose(M4FromQuat(qA)));
                rotShow = Mul(pMat, rotNowEye);     // (qShow * qA^T) * qA == qShow
            }
        }
    }

    // R_rel (行向量约定) = rotShow * R_cap^T，将目标显示射线转到采集时刻的头显坐标系
    M4 rCap = M4FromQuat(qCap);
    M4 rCapT = Transpose(rCap);
    M4 rRel = Mul(rotShow, rCapT);

    // 静止微抖死区 + 跳变限幅：
    // 静止时微小角度差直接归零（单位阵），0.10°~0.35° 区间平滑过渡，彻底消除透视静止颤动
    Quat qRel = QuatFromM4(rRel);
    float w = fabsf(qRel.w);
    if (w > 1.0f) w = 1.0f;
    float angDeg = 2.0f * acosf(w) * (180.0f / kCamPi);
    if (angDeg < 0.10f && poseRate_ < 2.5f) {
        return;
    } else if (angDeg < 0.35f && poseRate_ < 3.0f) {
        float t = (angDeg - 0.10f) / 0.25f;
        if (t < 0.0f) t = 0.0f;
        t = t * t * (3.0f - 2.0f * t);
        qRel = QSlerp(Quat(), qRel, t);
        rRel = M4FromQuat(qRel);
    } else if (angDeg > 25.0f) {
        if (angDeg > 45.0f) return;     // 大概率发生了姿态重置，本帧先不补偿
        qRel = QSlerp(Quat(), qRel, 25.0f / angDeg);
        rRel = M4FromQuat(qRel);
    }

    // 坐标轴变换：OpenVR (+X 右, +Y 上, -Z 前) ↔ 相机针孔 (+X 右, +Y 下, +Z 前)
    // S = diag(1, -1, -1)，列向量矩阵 M[a][b] = S[a] * rRel[b][a] * S[b]
    const float S[3] = { 1.0f, -1.0f, -1.0f };
    for (int a = 0; a < 3; a++) {
        for (int b = 0; b < 3; b++) {
            outAtwCam[a][b] = S[a] * rRel.m[b][a] * S[b];
        }
    }
}
