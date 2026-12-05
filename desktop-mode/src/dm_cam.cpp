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
    if (nl.find(L"6dof") != std::wstring::npos || nl.find(L"par-cg012") != std::wstring::npos)
        return true;
    return false;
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

    // 官方半角立体校正旋转（yaw, pitch, roll，度）
    calib.rectYpr[0][0] =  22.59f; calib.rectYpr[0][1] = -2.30f; calib.rectYpr[0][2] =  10.81f;
    calib.rectYpr[1][0] = -22.61f; calib.rectYpr[1][1] = -2.05f; calib.rectYpr[1][2] = -10.86f;

    calib.comYpr[0] = 0.0f; calib.comYpr[1] = 0.0f; calib.comYpr[2] = 0.0f;
    calib.realBaseMm = 124.1f;
    calib.syncDistMm = 2000.0f;
    calib.ipdMm      = 63.0f;
    calib.zoom       = 1.0f;
    calib.swapEyes   = 0;
    calib.mirrorX    = 0;
}

void DmCam::TryLoadCamPatchIni() {
    LoadDefaultCalib();
    std::wstring dir = DmExeDir();
    std::wstring candidates[4] = {
        dir + L"\\cam_patch.ini",
        dir + L"\\..\\cam_patch.ini",
        dir + L"\\..\\patch\\cam_patch.ini",
        dir + L"\\..\\driver\\cam_patch.ini",
    };
    for (int i = 0; i < 4; i++) {
        if (GetFileAttributesW(candidates[i].c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        const wchar_t* ini = candidates[i].c_str();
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
        float ipd = ReadPatchFloat(ini, L"cam_ipd_mm", 0.0f);
        if (ipd > 40.0f && ipd < 85.0f) calib.ipdMm = ipd;
        calib.swapEyes = (ReadPatchFloat(ini, L"cam_swap", 0.0f) > 0.5f) ? 1 : 0;
        DmLog("透视：已加载校准文件 %ls（r0=%.2f/%.2f/%.2f r1=%.2f/%.2f/%.2f base=%.1fmm z0=%.0fmm）",
              candidates[i].c_str(),
              calib.rectYpr[0][0], calib.rectYpr[0][1], calib.rectYpr[0][2],
              calib.rectYpr[1][0], calib.rectYpr[1][1], calib.rectYpr[1][2],
              calib.realBaseMm, calib.syncDistMm);
        break;
    }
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
    if (started) return true;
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
    lastErr.clear();
    LeaveCriticalSection(&cs_);

    stopping_ = 0;
    stopEvt_ = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!stopEvt_) { lastErr = "CreateEvent 失败"; return false; }

    started = true;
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

void DmCam::Stop() {
    if (!started && !thread_) return;
    InterlockedExchange(&stopping_, 1);
    if (stopEvt_) SetEvent(stopEvt_);
    if (thread_) {
        WaitForSingleObject(thread_, 2500);
        CloseHandle(thread_);
        thread_ = NULL;
    }
    if (stopEvt_) { CloseHandle(stopEvt_); stopEvt_ = NULL; }
    started = false;
    connected = false;
    ready = false;
    DmLog("透视：摄像头采集已停止（已释放 UVC 设备）");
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

        if (!srcFilter) {
            lastErr = "未检测到 6DoF 双目摄像头（Par-CG012）";
            static int warnOnce = 0;
            if ((warnOnce++ % 5) == 0) DmLog("透视：%s", lastErr.c_str());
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

        if (SUCCEEDED(hr))
            hr = CoCreateInstance(kCLSID_SampleGrabber, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IBaseFilter, (void**)&grabberFilter);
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

        if (SUCCEEDED(hr))
            hr = CoCreateInstance(kCLSID_NullRenderer, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IBaseFilter, (void**)&nullFilter);
        if (SUCCEEDED(hr)) hr = graph->AddFilter(nullFilter, L"NullRenderer");
        if (SUCCEEDED(hr))
            hr = capBuilder->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video,
                                          srcFilter, grabberFilter, nullFilter);
        if (SUCCEEDED(hr)) {
            // 取消参考时钟同步：帧到达即回调，最低延迟
            if (SUCCEEDED(graph->QueryInterface(IID_IMediaFilter, (void**)&mediaFilter)) && mediaFilter)
                mediaFilter->SetSyncSource(NULL);
            hr = graph->QueryInterface(IID_IMediaControl, (void**)&mediaCtrl);
        }
        if (SUCCEEDED(hr)) hr = mediaCtrl->Run();

        if (FAILED(hr)) {
            char eb[128];
            sprintf(eb, "DirectShow 启动失败 hr=0x%08lX", (unsigned long)hr);
            lastErr = eb;
            DmLog("透视：%s（设备=%ls）", eb, foundName.c_str());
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
    if (!data || len < kMinBytes) return;

    // 1) 行 480 元数据过滤 IR 追踪短曝光帧（~121us），保留正常环境透视帧（~21175us）
    uint16_t expUs = 0;
    if (len >= kMinBytes + 24) {
        const uint8_t* row480 = data + kMinBytes;
        expUs = (uint16_t)(row480[22] | ((uint16_t)row480[23] << 8));
        if (expUs > 0 && expUs <= 500) {
            irSkipped++;
            return;
        }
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
            float desired = (float)(102.0 / m);
            if (desired < 0.65f) desired = 0.65f;
            if (desired > 2.80f) desired = 2.80f;
            agcGain += (desired - agcGain) * 0.08f;
            if (agcGain < 0.65f) agcGain = 0.65f;
            if (agcGain > 2.80f) agcGain = 2.80f;
        }
    }
    rawMean = mean;

    // 4) 写入双目灰度暂存区
    EnterCriticalSection(&cs_);
    if (stageBuf_) {
        memcpy(stageBuf_, data, (size_t)kTexW * kTexH);
        stageQpc_ = (uint64_t)qpcNow.QuadPart;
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
    if (!headValid || uploadQpc_ == 0 || qpf_ <= 0) return;

    // 曝光时刻 ≈ 帧到达时刻 - 29.8ms（华为官方标定 delayCam2IMU = -0.0298s）
    const uint64_t delayTicks = (uint64_t)((double)qpf_ * 0.0298);
    const uint64_t tCap = (uploadQpc_ > delayTicks) ? (uploadQpc_ - delayTicks) : 0;
    Quat qCap;
    if (!PoseAtQpc(tCap, &qCap)) return;

    // R_rel (行向量约定) = rotNowEye * R_cap^T，将当前眼射线转到采集时刻的头显坐标系
    M4 rCap = M4FromQuat(qCap);
    M4 rCapT = Transpose(rCap);
    M4 rRel = Mul(rotNowEye, rCapT);

    // 限幅：如果刚做过姿态归零导致跳变超过 25°，压到安全角度避免画面扯飞
    Quat qRel = QuatFromM4(rRel);
    float w = fabsf(qRel.w);
    if (w > 1.0f) w = 1.0f;
    float angDeg = 2.0f * acosf(w) * (180.0f / kCamPi);
    if (angDeg > 25.0f) {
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
