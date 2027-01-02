// vr_capture.h —— SteamVR / OpenXR / 桌面模式 眼镜第一视角截屏与录屏
// 支持单视角左眼 / 双视角左右并排、16:9 / 1:1 裁剪、自定义目录、画质与 WASAPI 音频录制
#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <stdint.h>
#include <string>
#include <vector>
#include "audio_capture.h"
#include "desk_rec_shm.h"

struct VrCapCfg {
    std::wstring outDir;   // 空则默认 <ExeDir>\Captures
    int quality    = 1;    // 0=流畅(720p/30fps), 1=高清(1080p/30fps), 2=原画(最高1440p/60fps)
    int viewMode   = 0;    // 0=单视角(左眼), 1=双视角(左右并排)
    int aspectMode = 0;    // 0=16:9(居中裁剪), 1=1:1(完整方形)
    int audioMode  = 1;    // 0=无音频(静音), 1=仅内部音频, 2=麦克风+内部音频
};

namespace VrCap {

static volatile LONG g_recording = 0;
static volatile LONG g_stopReq   = 0;
static HANDLE        g_recThread = NULL;
static std::wstring  g_lastFile;
static std::wstring  g_lastErr;
static CRITICAL_SECTION g_cs;
static bool          g_csInit = false;

static void EnsureCs() {
    if (!g_csInit) { InitializeCriticalSection(&g_cs); g_csInit = true; }
}

static void EnsureDirRecursive(const std::wstring& dir) {
    if (dir.empty()) return;
    for (size_t i = 0; i < dir.size(); i++) {
        if ((dir[i] == L'\\' || dir[i] == L'/') && i > 2) {
            std::wstring sub = dir.substr(0, i);
            CreateDirectoryW(sub.c_str(), NULL);
        }
    }
    CreateDirectoryW(dir.c_str(), NULL);
}

static std::wstring ResolveDir(const VrCapCfg& cfg) {
    std::wstring d = cfg.outDir.empty() ? (ExeDir() + L"\\Captures") : cfg.outDir;
    while (!d.empty() && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    EnsureDirRecursive(d);
    return d;
}

static std::wstring MakeStampFile(const std::wstring& dir, const wchar_t* ext, const wchar_t* prefix = L"HwVR") {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t b[128];
    swprintf(b, 128, L"%ls_%04d%02d%02d_%02d%02d%02d.%ls",
             prefix, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, ext);
    return dir + L"\\" + b;
}

static void CalcUnifiedEyeSize(int aspectMode, int quality, uint32_t* outW, uint32_t* outH) {
    uint32_t h = (quality == 0) ? 720u : ((quality == 1) ? 1080u : 1440u);
    uint32_t w = (aspectMode == 1) ? h : ((h * 16u / 9u) & ~1u);
    *outW = w & ~1u;
    *outH = h & ~1u;
}

static std::wstring FindFfmpeg() {
    wchar_t buf[MAX_PATH] = {0};
    if (SearchPathW(NULL, L"ffmpeg.exe", NULL, MAX_PATH, buf, NULL) > 0) return buf;
    wchar_t lad[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", lad, MAX_PATH) > 0) {
        std::wstring p = std::wstring(lad) + L"\\Microsoft\\WinGet\\Links\\ffmpeg.exe";
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    }
    return L"";
}

static void CalcCropRect(uint32_t srcW, uint32_t srcH, int aspectMode,
                         uint32_t* x0, uint32_t* y0, uint32_t* cw, uint32_t* ch) {
    uint32_t w = srcW, h = srcH;
    if (aspectMode == 1) {
        uint32_t s = (srcW < srcH) ? srcW : srcH;
        w = s & ~1u; h = s & ~1u;
    } else {
        if ((uint64_t)srcW * 9 >= (uint64_t)srcH * 16) {
            h = srcH & ~1u;
            w = (uint32_t)((uint64_t)h * 16 / 9) & ~1u;
        } else {
            w = srcW & ~1u;
            h = (uint32_t)((uint64_t)w * 9 / 16) & ~1u;
        }
    }
    if (w < 16) w = 16;
    if (h < 16) h = 16;
    if (w > srcW) w = srcW & ~1u;
    if (h > srcH) h = srcH & ~1u;
    *cw = w; *ch = h;
    *x0 = (srcW - w) / 2;
    *y0 = (srcH - h) / 2;
}

static void CalcTargetEyeSize(uint32_t srcW, uint32_t srcH, int aspectMode, int quality, bool isVideo,
                              uint32_t* outW, uint32_t* outH) {
    uint32_t x0, y0, cw, ch;
    CalcCropRect(srcW, srcH, aspectMode, &x0, &y0, &cw, &ch);
    uint32_t maxH = ch;
    if (quality == 0)      maxH = 720;
    else if (quality == 1) maxH = 1080;
    else                   maxH = isVideo ? 1440 : ch;
    uint32_t w = cw, h = ch;
    if (h > maxH) {
        w = (uint32_t)((uint64_t)cw * maxH / ch) & ~1u;
        h = maxH & ~1u;
    }
    if (w < 64) w = 64;
    if (h < 64) h = 64;
    *outW = w & ~1u;
    *outH = h & ~1u;
}

struct MirrorSession {
    HMODULE hv = NULL;
    typedef uint32_t (*PFN_INIT)(vr::EVRInitError*, vr::EVRApplicationType, const char*);
    typedef void*    (*PFN_IFACE)(const char*, vr::EVRInitError*);
    typedef void     (*PFN_SHUT)();
    PFN_SHUT pShut = NULL;
    bool vrInited = false;

    vr::IVRCompositor* comp = NULL;
    ID3D11Device* dev = NULL;
    ID3D11DeviceContext* ctx = NULL;
    ID3D11ShaderResourceView* srv[2] = { NULL, NULL };
    ID3D11Texture2D* tex[2] = { NULL, NULL };
    ID3D11Texture2D* stg[2] = { NULL, NULL };
    uint32_t texW[2] = { 0, 0 }, texH[2] = { 0, 0 };
    bool isRgba[2] = { false, false };

    bool Open(bool needRight, std::wstring& errMsg, bool allowOverlayFallback = true) {
        D3D_FEATURE_LEVEL fl;
        HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
                                       NULL, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
        if (FAILED(hr) || !dev || !ctx) {
            errMsg = L"创建 D3D11 设备失败";
            return false;
        }
        std::wstring dll = SteamVRDir() + L"\\bin\\win64\\openvr_api.dll";
        if (!FileExists(dll)) dll = SteamVRDir() + L"\\bin\\win32\\openvr_api.dll";
        hv = LoadLibraryW(dll.c_str());
        if (!hv) { errMsg = L"加载 openvr_api.dll 失败"; Close(); return false; }
        PFN_INIT  pInit  = (PFN_INIT)GetProcAddress(hv, "VR_InitInternal2");
        PFN_IFACE pIface = (PFN_IFACE)GetProcAddress(hv, "VR_GetGenericInterface");
        pShut            = (PFN_SHUT)GetProcAddress(hv, "VR_ShutdownInternal");
        if (!pInit || !pIface) { errMsg = L"openvr_api.dll 缺少导出函数"; Close(); return false; }

        vr::EVRInitError e = vr::VRInitError_None;
        pInit(&e, vr::VRApplication_Background, NULL);
        if (e != vr::VRInitError_None && allowOverlayFallback) {
            e = vr::VRInitError_None;
            pInit(&e, vr::VRApplication_Overlay, NULL);
        }
        if (e != vr::VRInitError_None) {
            wchar_t b[96]; swprintf(b, 96, L"连接 SteamVR 失败 (err=%d)", (int)e);
            errMsg = b;
            Close();
            return false;
        }
        vrInited = true;

        vr::EVRInitError e2 = vr::VRInitError_None;
        comp = (vr::IVRCompositor*)pIface(vr::IVRCompositor_Version, &e2);
        if (!comp) { errMsg = L"获取 IVRCompositor 接口失败"; Close(); return false; }

        int count = needRight ? 2 : 1;
        for (int i = 0; i < count; i++) {
            vr::EVRCompositorError ce = comp->GetMirrorTextureD3D11(
                i == 0 ? vr::Eye_Left : vr::Eye_Right, dev, (void**)&srv[i]);
            if (ce != vr::VRCompositorError_None || !srv[i]) {
                wchar_t b[96]; swprintf(b, 96, L"获取 SteamVR 镜像纹理失败 (eye=%d, err=%d)", i, (int)ce);
                errMsg = b;
                Close();
                return false;
            }
            ID3D11Resource* res = NULL;
            srv[i]->GetResource(&res);
            if (!res || FAILED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex[i])) || !tex[i]) {
                if (res) res->Release();
                errMsg = L"读取 SteamVR 纹理资源失败";
                Close();
                return false;
            }
            res->Release();

            D3D11_TEXTURE2D_DESC td{};
            tex[i]->GetDesc(&td);
            texW[i] = td.Width;
            texH[i] = td.Height;
            isRgba[i] = (td.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                         td.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                         td.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS);

            D3D11_TEXTURE2D_DESC sd{};
            sd.Width = td.Width;
            sd.Height = td.Height;
            sd.MipLevels = 1;
            sd.ArraySize = 1;
            sd.Format = td.Format;
            sd.SampleDesc.Count = 1;
            sd.Usage = D3D11_USAGE_STAGING;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(dev->CreateTexture2D(&sd, NULL, &stg[i])) || !stg[i]) {
                errMsg = L"创建 Staging 纹理失败";
                Close();
                return false;
            }
        }
        return true;
    }

    bool ReadEyeBgra(int i, int aspectMode, uint32_t dstW, uint32_t dstH, std::vector<uint8_t>& out) {
        if (!ctx || !tex[i] || !stg[i]) return false;
        ctx->CopyResource(stg[i], tex[i]);
        ctx->Flush();
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(ctx->Map(stg[i], 0, D3D11_MAP_READ, 0, &map))) return false;

        uint32_t cx, cy, cw, ch;
        CalcCropRect(texW[i], texH[i], aspectMode, &cx, &cy, &cw, &ch);
        out.resize((size_t)dstW * dstH * 4);
        const uint8_t* base = (const uint8_t*)map.pData;
        bool swapRB = isRgba[i];
        for (uint32_t y = 0; y < dstH; y++) {
            uint32_t sy = cy + (uint32_t)((uint64_t)y * ch / dstH);
            const uint32_t* srow = (const uint32_t*)(base + (size_t)sy * map.RowPitch);
            uint32_t* drow = (uint32_t*)(out.data() + (size_t)y * dstW * 4);
            for (uint32_t x = 0; x < dstW; x++) {
                uint32_t sx = cx + (uint32_t)((uint64_t)x * cw / dstW);
                uint32_t px = srow[sx];
                if (swapRB) {
                    drow[x] = (px & 0xFF00FF00u) | ((px & 0x00FF0000u) >> 16) | ((px & 0x000000FFu) << 16) | 0xFF000000u;
                } else {
                    drow[x] = px | 0xFF000000u;
                }
            }
        }
        ctx->Unmap(stg[i], 0);
        return true;
    }

    void Close() {
        for (int i = 0; i < 2; i++) {
            if (stg[i]) { stg[i]->Release(); stg[i] = NULL; }
            if (tex[i]) { tex[i]->Release(); tex[i] = NULL; }
            if (srv[i]) {
                if (comp) comp->ReleaseMirrorTextureD3D11(srv[i]);
                srv[i] = NULL;
            }
        }
        if (vrInited && pShut) { pShut(); vrInited = false; }
        comp = NULL;
        if (ctx) { ctx->Release(); ctx = NULL; }
        if (dev) { dev->Release(); dev = NULL; }
        if (hv)  { FreeLibrary(hv); hv = NULL; }
    }
};

static std::vector<uint8_t> StitchSbs(const std::vector<uint8_t>& l, const std::vector<uint8_t>& r,
                                      uint32_t eyeW, uint32_t eyeH) {
    uint32_t fullW = eyeW * 2;
    std::vector<uint8_t> out((size_t)fullW * eyeH * 4);
    size_t rb = (size_t)eyeW * 4;
    for (uint32_t y = 0; y < eyeH; y++) {
        memcpy(out.data() + (size_t)y * fullW * 4,      l.data() + (size_t)y * rb, rb);
        memcpy(out.data() + (size_t)y * fullW * 4 + rb, r.data() + (size_t)y * rb, rb);
    }
    return out;
}

static bool SaveBgraPng(const std::vector<uint8_t>& buf, uint32_t w, uint32_t h, const std::wstring& path) {
    bool ok = false;
    IWICImagingFactory* fac = NULL;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&fac))) && fac) {
        IWICStream* stream = NULL;
        if (SUCCEEDED(fac->CreateStream(&stream)) && stream) {
            if (SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) {
                IWICBitmapEncoder* enc = NULL;
                if (SUCCEEDED(fac->CreateEncoder(GUID_ContainerFormatPng, NULL, &enc)) && enc) {
                    if (SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache))) {
                        IWICBitmapFrameEncode* frame = NULL;
                        if (SUCCEEDED(enc->CreateNewFrame(&frame, NULL)) && frame) {
                            if (SUCCEEDED(frame->Initialize(NULL)) &&
                                SUCCEEDED(frame->SetSize(w, h))) {
                                WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
                                frame->SetPixelFormat(&pf);
                                if (SUCCEEDED(frame->WritePixels(h, w * 4, (UINT)buf.size(), (BYTE*)buf.data())) &&
                                    SUCCEEDED(frame->Commit()) &&
                                    SUCCEEDED(enc->Commit())) {
                                    ok = true;
                                }
                            }
                            frame->Release();
                        }
                    }
                    enc->Release();
                }
            }
            stream->Release();
        }
        fac->Release();
    }
    return ok;
}

static bool HasVisiblePixels(const std::vector<uint8_t>& bgra, uint32_t w, uint32_t h) {
    if (bgra.size() < (size_t)w * h * 4 || w == 0 || h == 0) return false;
    uint32_t stepY = (h >= 32) ? (h / 32) : 1;
    uint32_t stepX = (w >= 32) ? (w / 32) : 1;
    for (uint32_t y = 0; y < h; y += stepY) {
        const uint8_t* row = bgra.data() + (size_t)y * w * 4;
        for (uint32_t x = 0; x < w; x += stepX) {
            const uint8_t* p = row + (size_t)x * 4;
            if (p[0] > 2 || p[1] > 2 || p[2] > 2) return true;
        }
    }
    return false;
}

static bool TakeScreenshot(const VrCapCfg& cfg, std::wstring& outPath, std::wstring& errMsg) {
    EnsureCs();
    MirrorSession s;
    bool dual = (cfg.viewMode == 1);
    if (!s.Open(dual, errMsg)) return false;

    uint32_t eyeW = 0, eyeH = 0;
    CalcTargetEyeSize(s.texW[0], s.texH[0], cfg.aspectMode, cfg.quality, false, &eyeW, &eyeH);
    std::vector<uint8_t> left, right, finalBuf;
    uint32_t outW = eyeW, outH = eyeH;

    // SteamVR 首次 GetMirrorTextureD3D11 分配的镜像纹理初始为全黑，需等待合成器刷新至少 1~2 帧
    Sleep(45);
    bool ok = false;
    for (int attempt = 0; attempt < 25; attempt++) {
        ok = s.ReadEyeBgra(0, cfg.aspectMode, eyeW, eyeH, left);
        if (ok && HasVisiblePixels(left, eyeW, eyeH)) {
            if (dual) {
                ok = s.ReadEyeBgra(1, cfg.aspectMode, eyeW, eyeH, right);
                if (ok && HasVisiblePixels(right, eyeW, eyeH)) break;
            } else {
                break;
            }
        }
        Sleep(25);
    }
    if (ok && dual) {
        if (right.empty()) ok = s.ReadEyeBgra(1, cfg.aspectMode, eyeW, eyeH, right);
        if (ok) {
            finalBuf = StitchSbs(left, right, eyeW, eyeH);
            outW = eyeW * 2;
        }
    } else if (ok) {
        finalBuf.swap(left);
    }
    s.Close();
    if (!ok) { errMsg = L"读取 SteamVR 画面失败"; return false; }

    std::wstring dir = ResolveDir(cfg);
    outPath = MakeStampFile(dir, L"png");
    if (!SaveBgraPng(finalBuf, outW, outH, outPath)) {
        errMsg = L"保存 PNG 文件失败";
        return false;
    }
    EnterCriticalSection(&g_cs);
    g_lastFile = outPath;
    LeaveCriticalSection(&g_cs);
    return true;
}

// ================================================================
// OpenXR 采集：优先 DXGI Desktop Duplication 采集 CV10 扩展屏，
// 若被 Monado/Vulkan Direct Mode 独占则自动回退到 OpenXR 游戏/预览窗口或主显示器
// ================================================================
static bool IsApproxSbs2to1(uint32_t w, uint32_t h) {
    if (w == 0 || h == 0) return false;
    double r = (double)w / (double)h;
    return (r >= 1.85 && r <= 2.15);
}

static void ScaleCropBgra(const uint8_t* src, uint32_t srcW, uint32_t srcH,
                          uint32_t cx, uint32_t cy, uint32_t cw, uint32_t ch,
                          uint8_t* dst, uint32_t dstStrideBytes, uint32_t dstW, uint32_t dstH) {
    if (!src || !dst || srcW == 0 || srcH == 0 || cw == 0 || ch == 0 || dstW == 0 || dstH == 0) return;
    for (uint32_t y = 0; y < dstH; ++y) {
        uint32_t sy = cy + (uint32_t)((uint64_t)y * ch / dstH);
        if (sy >= srcH) sy = srcH - 1;
        const uint32_t* srow = (const uint32_t*)(src + (size_t)sy * srcW * 4);
        uint32_t* drow = (uint32_t*)(dst + (size_t)y * dstStrideBytes);
        for (uint32_t x = 0; x < dstW; ++x) {
            uint32_t sx = cx + (uint32_t)((uint64_t)x * cw / dstW);
            if (sx >= srcW) sx = srcW - 1;
            drow[x] = srow[sx] | 0xFF000000u;
        }
    }
}

static void FormatOpenXrRecFrame(const std::vector<uint8_t>& src, uint32_t srcW, uint32_t srcH,
                                 int viewMode, int aspectMode,
                                 uint32_t eyeW, uint32_t eyeH, uint32_t recW, uint32_t recH,
                                 std::vector<uint8_t>& out) {
    out.assign((size_t)recW * recH * 4, 0);
    for (size_t i = 3; i < out.size(); i += 4) out[i] = 0xFF;
    if (src.size() < (size_t)srcW * srcH * 4 || srcW == 0 || srcH == 0) return;

    const bool sbs = IsApproxSbs2to1(srcW, srcH);
    const uint32_t stride = recW * 4;
    if (sbs) {
        uint32_t halfW = srcW / 2;
        if (halfW < 2) halfW = srcW;
        uint32_t cx = 0, cy = 0, cw = halfW, ch = srcH;
        CalcCropRect(halfW, srcH, aspectMode, &cx, &cy, &cw, &ch);
        if (viewMode == 0) {
            ScaleCropBgra(src.data(), srcW, srcH, cx, cy, cw, ch, out.data(), stride, recW, recH);
        } else {
            // 双视角 SBS：左右眼分别映射至左半与右半，保持无拉伸的完整左右并排画面
            ScaleCropBgra(src.data(), srcW, srcH, cx, cy, cw, ch, out.data(), stride, eyeW, eyeH);
            ScaleCropBgra(src.data(), srcW, srcH, halfW + cx, cy, cw, ch,
                          out.data() + (size_t)eyeW * 4, stride, eyeW, eyeH);
        }
    } else {
        if (viewMode == 0) {
            uint32_t cx = 0, cy = 0, cw = srcW, ch = srcH;
            CalcCropRect(srcW, srcH, aspectMode, &cx, &cy, &cw, &ch);
            ScaleCropBgra(src.data(), srcW, srcH, cx, cy, cw, ch, out.data(), stride, recW, recH);
        } else {
            // 非 2:1 预览窗口/主屏在双视角录屏时等比居中适配，避免 2 倍横向拉伸
            uint32_t fitW = recW, fitH = recH;
            if ((uint64_t)srcW * recH > (uint64_t)recW * srcH) {
                fitW = recW;
                fitH = (uint32_t)((uint64_t)recW * srcH / srcW);
            } else {
                fitH = recH;
                fitW = (uint32_t)((uint64_t)recH * srcW / srcH);
            }
            if (fitW < 2) fitW = 2;
            if (fitH < 2) fitH = 2;
            uint32_t ox = (recW - fitW) / 2;
            uint32_t oy = (recH - fitH) / 2;
            uint8_t* dst = out.data() + (size_t)oy * stride + (size_t)ox * 4;
            ScaleCropBgra(src.data(), srcW, srcH, 0, 0, srcW, srcH, dst, stride, fitW, fitH);
        }
    }
}

struct OpenXrWndPick {
    DWORD selfPid = 0;
    HWND  best = NULL;
    int   bestScore = -1;
};

static bool IsOpenXrCandidateWindow(HWND hwnd, DWORD selfPid, int& outScore) {
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == selfPid) return false;

    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w < 320 || h < 200) return false;

    wchar_t cls[128] = {0};
    GetClassNameW(hwnd, cls, 128);
    if (_wcsicmp(cls, L"Shell_TrayWnd") == 0 ||
        _wcsicmp(cls, L"Progman") == 0 ||
        _wcsicmp(cls, L"WorkerW") == 0 ||
        _wcsicmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
        _wcsicmp(cls, L"ApplicationFrameWindow") == 0) {
        return false;
    }

    wchar_t title[256] = {0};
    GetWindowTextW(hwnd, title, 256);
    if (!title[0]) return false;

    // 排除本机 OpenXR 控制面板自身，优先游戏/渲染预览窗口
    std::wstring lowTitle;
    for (wchar_t c : std::wstring(title)) lowTitle += (wchar_t)towlower(c);
    if (lowTitle.find(L"xglassdesktop") != std::wstring::npos ||
        lowTitle.find(L"hwvrglasslite") != std::wstring::npos ||
        lowTitle.find(L"hwlite") != std::wstring::npos) return false;

    int score = (w * h) / 10000;
    if (hwnd == GetForegroundWindow()) score += 500;
    if (lowTitle.find(L"openxr") != std::wstring::npos ||
        lowTitle.find(L"vr") != std::wstring::npos ||
        lowTitle.find(L"mirror") != std::wstring::npos ||
        lowTitle.find(L"preview") != std::wstring::npos ||
        lowTitle.find(L"unity") != std::wstring::npos ||
        lowTitle.find(L"unreal") != std::wstring::npos) {
        score += 300;
    }
    // 排除桌面资源管理器窗口作为预览窗口候选
    if (_wcsicmp(cls, L"CabinetWClass") == 0) score -= 400;
    outScore = score;
    return (score > 0);
}

static BOOL CALLBACK EnumOpenXrWndProc(HWND hwnd, LPARAM lp) {
    OpenXrWndPick* p = (OpenXrWndPick*)lp;
    int score = 0;
    if (IsOpenXrCandidateWindow(hwnd, p->selfPid, score)) {
        if (score > p->bestScore) {
            p->bestScore = score;
            p->best = hwnd;
        }
    }
    return TRUE;
}

static HWND FindOpenXrPreviewWindow() {
    DWORD selfPid = GetCurrentProcessId();
    HWND fg = GetForegroundWindow();
    int fgScore = 0;
    if (IsOpenXrCandidateWindow(fg, selfPid, fgScore) && fgScore >= 500) {
        return fg;
    }
    OpenXrWndPick pick{};
    pick.selfPid = selfPid;
    EnumWindows(EnumOpenXrWndProc, (LPARAM)&pick);
    return pick.best;
}

static bool CaptureWindowGdiBgra(HWND hwnd, std::vector<uint8_t>& out, uint32_t& outW, uint32_t& outH) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w < 64 || h < 64) return false;

    HDC hdcScreen = GetDC(NULL);
    if (!hdcScreen) return false;
    HDC memDC = CreateCompatibleDC(hdcScreen);
    if (!memDC) { ReleaseDC(NULL, hdcScreen); return false; }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = NULL;
    HBITMAP hbm = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbm || !bits) {
        if (hbm) DeleteObject(hbm);
        DeleteDC(memDC);
        ReleaseDC(NULL, hdcScreen);
        return false;
    }
    HGDIOBJ old = SelectObject(memDC, hbm);

    // PW_RENDERFULLCONTENT = 0x00000002，支持捕获 D3D/Vulkan/DXGI 合成窗口
    BOOL ok = PrintWindow(hwnd, memDC, 0x00000002u);
    if (!ok) {
        ok = BitBlt(memDC, 0, 0, w, h, hdcScreen, rc.left, rc.top, SRCCOPY | CAPTUREBLT);
    }

    bool valid = false;
    if (ok) {
        outW = (uint32_t)w;
        outH = (uint32_t)h;
        size_t bytes = (size_t)outW * outH * 4;
        out.resize(bytes);
        memcpy(out.data(), bits, bytes);
        for (size_t i = 3; i < bytes; i += 4) out[i] = 0xFF;
        valid = true;
    }

    SelectObject(memDC, old);
    DeleteObject(hbm);
    DeleteDC(memDC);
    ReleaseDC(NULL, hdcScreen);
    return valid;
}

static bool CapturePrimaryGdiBgra(std::vector<uint8_t>& out, uint32_t& outW, uint32_t& outH) {
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    if (w < 64 || h < 64) return false;
    HDC hdcScreen = GetDC(NULL);
    if (!hdcScreen) return false;
    HDC memDC = CreateCompatibleDC(hdcScreen);
    if (!memDC) { ReleaseDC(NULL, hdcScreen); return false; }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = NULL;
    HBITMAP hbm = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbm || !bits) {
        if (hbm) DeleteObject(hbm);
        DeleteDC(memDC);
        ReleaseDC(NULL, hdcScreen);
        return false;
    }
    HGDIOBJ old = SelectObject(memDC, hbm);
    BOOL ok = BitBlt(memDC, 0, 0, w, h, hdcScreen, 0, 0, SRCCOPY | CAPTUREBLT);
    bool valid = false;
    if (ok) {
        outW = (uint32_t)w;
        outH = (uint32_t)h;
        size_t bytes = (size_t)outW * outH * 4;
        out.resize(bytes);
        memcpy(out.data(), bits, bytes);
        for (size_t i = 3; i < bytes; i += 4) out[i] = 0xFF;
        valid = true;
    }
    SelectObject(memDC, old);
    DeleteObject(hbm);
    DeleteDC(memDC);
    ReleaseDC(NULL, hdcScreen);
    return valid;
}

struct OpenXrCapSession {
    enum Mode {
        MODE_NONE = 0,
        MODE_DXGI_GLASSES = 1,
        MODE_WINDOW = 2,
        MODE_DXGI_PRIMARY = 3,
        MODE_GDI_PRIMARY = 4
    };

    Mode mode = MODE_NONE;
    std::wstring sourceDesc;
    HMODULE hDxgi = NULL;
    ID3D11Device* dev = NULL;
    ID3D11DeviceContext* ctx = NULL;
    IDXGIOutputDuplication* dupl = NULL;
    ID3D11Texture2D* stg = NULL;
    uint32_t stgW = 0, stgH = 0;
    DXGI_FORMAT stgFmt = DXGI_FORMAT_UNKNOWN;
    HWND targetWnd = NULL;

    bool IsOpen() const { return mode != MODE_NONE; }

    bool OpenDxgiOutput(const std::wstring& matchDevName, bool wantPrimary) {
        typedef HRESULT (WINAPI* PFN_CREATE_FACTORY1)(REFIID, void**);
        hDxgi = LoadLibraryW(L"dxgi.dll");
        if (!hDxgi) return false;
        PFN_CREATE_FACTORY1 pCreate = (PFN_CREATE_FACTORY1)GetProcAddress(hDxgi, "CreateDXGIFactory1");
        if (!pCreate) { FreeLibrary(hDxgi); hDxgi = NULL; return false; }

        IDXGIFactory1* fac = NULL;
        if (FAILED(pCreate(__uuidof(IDXGIFactory1), (void**)&fac)) || !fac) {
            FreeLibrary(hDxgi); hDxgi = NULL; return false;
        }

        bool ok = false;
        for (UINT ai = 0; !ok; ++ai) {
            IDXGIAdapter1* ad = NULL;
            if (fac->EnumAdapters1(ai, &ad) == DXGI_ERROR_NOT_FOUND) break;
            if (!ad) continue;

            for (UINT oi = 0; !ok; ++oi) {
                IDXGIOutput* out = NULL;
                if (ad->EnumOutputs(oi, &out) == DXGI_ERROR_NOT_FOUND) break;
                if (!out) continue;

                DXGI_OUTPUT_DESC desc{};
                if (SUCCEEDED(out->GetDesc(&desc)) && desc.AttachedToDesktop) {
                    bool match = false;
                    if (!matchDevName.empty()) {
                        match = (_wcsicmp(desc.DeviceName, matchDevName.c_str()) == 0);
                    } else if (wantPrimary) {
                        match = (desc.DesktopCoordinates.left == 0 && desc.DesktopCoordinates.top == 0);
                    }
                    if (match) {
                        IDXGIOutput1* out1 = NULL;
                        if (SUCCEEDED(out->QueryInterface(__uuidof(IDXGIOutput1), (void**)&out1)) && out1) {
                            D3D_FEATURE_LEVEL fl;
                            ID3D11Device* d = NULL;
                            ID3D11DeviceContext* c = NULL;
                            HRESULT hr = D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0,
                                                           NULL, 0, D3D11_SDK_VERSION, &d, &fl, &c);
                            if (SUCCEEDED(hr) && d && c) {
                                IDXGIOutputDuplication* dp = NULL;
                                if (SUCCEEDED(out1->DuplicateOutput(d, &dp)) && dp) {
                                    dev = d; ctx = c; dupl = dp;
                                    ok = true;
                                } else {
                                    c->Release();
                                    d->Release();
                                }
                            }
                            out1->Release();
                        }
                    }
                }
                out->Release();
            }
            ad->Release();
        }
        fac->Release();
        if (!ok) {
            FreeLibrary(hDxgi);
            hDxgi = NULL;
        }
        return ok;
    }

    bool Open(std::wstring& errMsg) {
        Close();
        // 1) 优先通过 DXGI Desktop Duplication 采集 CV10 扩展屏
        std::wstring glassesDev;
        int gw = 0, gh = 0;
        if (HvFindGlassesDisplay(&glassesDev, &gw, &gh) && !glassesDev.empty()) {
            if (OpenDxgiOutput(glassesDev, false)) {
                mode = MODE_DXGI_GLASSES;
                sourceDesc = L"CV10 扩展屏";
                return true;
            }
        }
        // 2) 若眼镜被 Direct Mode 独占无法 DXGI 捕获，回退到 OpenXR 游戏/预览窗口
        HWND wnd = FindOpenXrPreviewWindow();
        if (wnd) {
            targetWnd = wnd;
            mode = MODE_WINDOW;
            sourceDesc = L"OnlyLix的OpenXR 预览窗口";
            return true;
        }
        // 3) 回退到主显示器 DXGI Desktop Duplication
        if (OpenDxgiOutput(L"", true)) {
            mode = MODE_DXGI_PRIMARY;
            sourceDesc = L"主显示器";
            return true;
        }
        // 4) 最终兜底：主显示器 GDI 抓取
        mode = MODE_GDI_PRIMARY;
        sourceDesc = L"主显示器";
        errMsg.clear();
        return true;
    }

    bool AcquireFrame(std::vector<uint8_t>& outBgra, uint32_t& outW, uint32_t& outH,
                      bool& needReopen, UINT timeoutMs = 40) {
        needReopen = false;
        if (mode == MODE_DXGI_GLASSES || mode == MODE_DXGI_PRIMARY) {
            if (!dupl || !dev || !ctx) { needReopen = true; return false; }
            DXGI_OUTDUPL_FRAME_INFO fi{};
            IDXGIResource* res = NULL;
            HRESULT hr = dupl->AcquireNextFrame(timeoutMs, &fi, &res);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) return false;
            if (FAILED(hr) || !res) {
                needReopen = true;
                return false;
            }
            ID3D11Texture2D* tex = NULL;
            bool ok = false;
            if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex)) && tex) {
                D3D11_TEXTURE2D_DESC td{};
                tex->GetDesc(&td);
                if (!stg || stgW != td.Width || stgH != td.Height || stgFmt != td.Format) {
                    if (stg) { stg->Release(); stg = NULL; }
                    D3D11_TEXTURE2D_DESC sd{};
                    sd.Width = td.Width;
                    sd.Height = td.Height;
                    sd.MipLevels = 1;
                    sd.ArraySize = 1;
                    sd.Format = td.Format;
                    sd.SampleDesc.Count = 1;
                    sd.Usage = D3D11_USAGE_STAGING;
                    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    if (SUCCEEDED(dev->CreateTexture2D(&sd, NULL, &stg)) && stg) {
                        stgW = td.Width; stgH = td.Height; stgFmt = td.Format;
                    }
                }
                if (stg) {
                    ctx->CopyResource(stg, tex);
                    ctx->Flush();
                    D3D11_MAPPED_SUBRESOURCE map{};
                    if (SUCCEEDED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &map))) {
                        outW = stgW;
                        outH = stgH;
                        outBgra.resize((size_t)outW * outH * 4);
                        const bool isRgba = (stgFmt == DXGI_FORMAT_R8G8B8A8_UNORM ||
                                             stgFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                                             stgFmt == DXGI_FORMAT_R8G8B8A8_TYPELESS);
                        const uint8_t* base = (const uint8_t*)map.pData;
                        for (uint32_t y = 0; y < outH; ++y) {
                            const uint32_t* srow = (const uint32_t*)(base + (size_t)y * map.RowPitch);
                            uint32_t* drow = (uint32_t*)(outBgra.data() + (size_t)y * outW * 4);
                            if (isRgba) {
                                for (uint32_t x = 0; x < outW; ++x) {
                                    uint32_t px = srow[x];
                                    drow[x] = (px & 0xFF00FF00u) | ((px & 0x00FF0000u) >> 16) |
                                              ((px & 0x000000FFu) << 16) | 0xFF000000u;
                                }
                            } else {
                                for (uint32_t x = 0; x < outW; ++x) {
                                    drow[x] = srow[x] | 0xFF000000u;
                                }
                            }
                        }
                        ctx->Unmap(stg, 0);
                        ok = true;
                    }
                }
                tex->Release();
            }
            res->Release();
            dupl->ReleaseFrame();
            return ok;
        }
        if (mode == MODE_WINDOW) {
            if (!targetWnd || !IsWindow(targetWnd) || !IsWindowVisible(targetWnd) || IsIconic(targetWnd)) {
                targetWnd = FindOpenXrPreviewWindow();
                if (!targetWnd) { needReopen = true; return false; }
            }
            if (!CaptureWindowGdiBgra(targetWnd, outBgra, outW, outH)) {
                needReopen = true;
                return false;
            }
            return true;
        }
        if (mode == MODE_GDI_PRIMARY) {
            return CapturePrimaryGdiBgra(outBgra, outW, outH);
        }
        return false;
    }

    void Close() {
        if (stg)  { stg->Release();  stg = NULL; }
        if (dupl) { dupl->Release(); dupl = NULL; }
        if (ctx)  { ctx->Release();  ctx = NULL; }
        if (dev)  { dev->Release();  dev = NULL; }
        if (hDxgi) { FreeLibrary(hDxgi); hDxgi = NULL; }
        stgW = 0; stgH = 0; stgFmt = DXGI_FORMAT_UNKNOWN;
        targetWnd = NULL;
        mode = MODE_NONE;
        sourceDesc.clear();
    }
};

static bool TakeOpenXrScreenshot(const VrCapCfg& cfg, std::wstring& outPath, std::wstring& errMsg,
                                 std::wstring* outSrcDesc = nullptr) {
    EnsureCs();
    OpenXrCapSession cap;
    if (!cap.Open(errMsg)) return false;

    std::vector<uint8_t> raw;
    uint32_t srcW = 0, srcH = 0;
    bool got = false;
    for (int attempt = 0; attempt < 20; ++attempt) {
        bool needReopen = false;
        if (cap.AcquireFrame(raw, srcW, srcH, needReopen, 60)) {
            got = true;
            if (HasVisiblePixels(raw, srcW, srcH)) break;
        }
        if (needReopen) {
            cap.Close();
            break;
        }
        Sleep(25);
    }

    // 若预览窗口捕获失败或全黑，兜底抓取主显示器
    if ((!got || !HasVisiblePixels(raw, srcW, srcH)) && cap.mode == OpenXrCapSession::MODE_WINDOW) {
        cap.Close();
        if (CapturePrimaryGdiBgra(raw, srcW, srcH)) {
            got = true;
            cap.sourceDesc = L"主显示器";
        }
    }

    std::wstring srcDesc = cap.sourceDesc;
    cap.Close();
    if (!got || srcW == 0 || srcH == 0) {
        errMsg = L"获取 OnlyLix的OpenXR 画面失败（未采集到有效帧）";
        return false;
    }

    std::vector<uint8_t> finalBuf;
    uint32_t outW = 0, outH = 0;
    const bool sbs = IsApproxSbs2to1(srcW, srcH);
    if (sbs && cfg.viewMode == 0) {
        uint32_t halfW = srcW / 2;
        uint32_t cx = 0, cy = 0, cw = halfW, ch = srcH;
        CalcCropRect(halfW, srcH, cfg.aspectMode, &cx, &cy, &cw, &ch);
        CalcTargetEyeSize(halfW, srcH, cfg.aspectMode, cfg.quality, false, &outW, &outH);
        finalBuf.resize((size_t)outW * outH * 4);
        ScaleCropBgra(raw.data(), srcW, srcH, cx, cy, cw, ch, finalBuf.data(), outW * 4, outW, outH);
    } else if (sbs && cfg.viewMode == 1) {
        // 双视角保留完整左右并排画面
        uint32_t maxH = (cfg.quality == 0) ? 720u : ((cfg.quality == 1) ? 1080u : srcH);
        if (srcH > maxH) {
            outH = maxH & ~1u;
            outW = (uint32_t)((uint64_t)srcW * outH / srcH) & ~1u;
        } else {
            outW = srcW & ~1u;
            outH = srcH & ~1u;
        }
        if (outW < 64) outW = 64;
        if (outH < 64) outH = 64;
        finalBuf.resize((size_t)outW * outH * 4);
        ScaleCropBgra(raw.data(), srcW, srcH, 0, 0, srcW, srcH, finalBuf.data(), outW * 4, outW, outH);
    } else {
        uint32_t cx = 0, cy = 0, cw = srcW, ch = srcH;
        CalcCropRect(srcW, srcH, cfg.aspectMode, &cx, &cy, &cw, &ch);
        CalcTargetEyeSize(srcW, srcH, cfg.aspectMode, cfg.quality, false, &outW, &outH);
        finalBuf.resize((size_t)outW * outH * 4);
        ScaleCropBgra(raw.data(), srcW, srcH, cx, cy, cw, ch, finalBuf.data(), outW * 4, outW, outH);
    }

    std::wstring dir = ResolveDir(cfg);
    outPath = MakeStampFile(dir, L"png");
    if (!SaveBgraPng(finalBuf, outW, outH, outPath)) {
        errMsg = L"保存 PNG 文件失败";
        return false;
    }
    if (outSrcDesc) *outSrcDesc = srcDesc;
    EnterCriticalSection(&g_cs);
    g_lastFile = outPath;
    LeaveCriticalSection(&g_cs);
    return true;
}

struct RecThreadParam {
    VrCapCfg cfg;
    HWND notifyWnd;
};

static bool ReadDeskShmFrame(DeskRecShm* shm, uint32_t expectW, uint32_t expectH, std::vector<uint8_t>& out) {
    if (!shm) return false;
    ULONGLONG now = GetTickCount64();
    uint64_t ts = shm->tickMs;
    if (ts == 0 || now < ts || (now - ts) > 500ULL) return false;
    if (shm->frameW != expectW || shm->frameH != expectH) return false;
    size_t bytes = (size_t)expectW * (size_t)expectH * 4;
    if (bytes > kDeskRecMaxBytes) return false;
    if (out.size() != bytes) out.resize(bytes);
    for (int retry = 0; retry < 8; retry++) {
        LONG s1 = InterlockedCompareExchange(&shm->seq, 0, 0);
        if (s1 & 1) { SwitchToThread(); continue; }
        memcpy(out.data(), shm->bgra, bytes);
        LONG s2 = InterlockedCompareExchange(&shm->seq, 0, 0);
        if (s1 == s2) return true;
        SwitchToThread();
    }
    return false;
}

// 异步管道写入环形队列：解耦抓帧节拍与 ffmpeg 编码关键帧阻塞，消除录屏周期性卡顿
struct AsyncPipeWriter {
    static constexpr int kSlots = 4;
    HANDLE hPipe = NULL;
    HANDLE hThread = NULL;
    HANDLE hEvData = NULL;
    HANDLE hEvSpace = NULL;
    CRITICAL_SECTION cs{};
    bool csInit = false;
    std::vector<uint8_t> ring[kSlots];
    int head = 0, tail = 0, count = 0;
    volatile LONG stop = 0;
    volatile LONG failed = 0;

    static DWORD WINAPI WriterProc(LPVOID lp) {
        AsyncPipeWriter* self = (AsyncPipeWriter*)lp;
        std::vector<uint8_t> cur;
        for (;;) {
            WaitForSingleObject(self->hEvData, 50);
            for (;;) {
                EnterCriticalSection(&self->cs);
                if (self->count == 0) {
                    bool doStop = (InterlockedCompareExchange(&self->stop, 0, 0) != 0);
                    LeaveCriticalSection(&self->cs);
                    if (doStop) return 0;
                    break;
                }
                cur.swap(self->ring[self->head]);
                self->head = (self->head + 1) % kSlots;
                self->count--;
                LeaveCriticalSection(&self->cs);
                SetEvent(self->hEvSpace);

                const uint8_t* p = cur.data();
                size_t rem = cur.size();
                while (rem > 0) {
                    DWORD wr = 0;
                    DWORD chunk = (rem > 2097152) ? 2097152 : (DWORD)rem;
                    if (!WriteFile(self->hPipe, p, chunk, &wr, NULL) || wr == 0) {
                        InterlockedExchange(&self->failed, 1);
                        return 0;
                    }
                    p += wr;
                    rem -= wr;
                }
            }
        }
    }

    bool Start(HANDLE pipe, size_t frameBytes) {
        hPipe = pipe;
        InitializeCriticalSection(&cs);
        csInit = true;
        for (int i = 0; i < kSlots; i++) ring[i].resize(frameBytes);
        hEvData  = CreateEventW(NULL, FALSE, FALSE, NULL);
        hEvSpace = CreateEventW(NULL, FALSE, FALSE, NULL);
        stop = 0; failed = 0; head = tail = count = 0;
        hThread = CreateThread(NULL, 0, WriterProc, this, 0, NULL);
        return hThread != NULL;
    }

    bool Enqueue(const std::vector<uint8_t>& frame) {
        if (InterlockedCompareExchange(&failed, 0, 0) != 0) return false;
        EnterCriticalSection(&cs);
        if (count >= kSlots) {
            // 编码端瞬时背压：覆盖最新槽位，绝不阻塞抓帧主循环
            int lastIdx = (tail + kSlots - 1) % kSlots;
            if (ring[lastIdx].size() != frame.size()) ring[lastIdx].resize(frame.size());
            memcpy(ring[lastIdx].data(), frame.data(), frame.size());
            LeaveCriticalSection(&cs);
            return true;
        }
        if (ring[tail].size() != frame.size()) ring[tail].resize(frame.size());
        memcpy(ring[tail].data(), frame.data(), frame.size());
        tail = (tail + 1) % kSlots;
        count++;
        LeaveCriticalSection(&cs);
        SetEvent(hEvData);
        return true;
    }

    void Stop() {
        InterlockedExchange(&stop, 1);
        if (hEvData) SetEvent(hEvData);
        if (hThread) {
            WaitForSingleObject(hThread, 3000);
            CloseHandle(hThread);
            hThread = NULL;
        }
        if (hEvData)  { CloseHandle(hEvData);  hEvData  = NULL; }
        if (hEvSpace) { CloseHandle(hEvSpace); hEvSpace = NULL; }
        if (csInit)   { DeleteCriticalSection(&cs); csInit = false; }
    }
};

static DWORD WINAPI RecThreadProc(LPVOID lp) {
    RecThreadParam* param = (RecThreadParam*)lp;
    VrCapCfg cfg = param->cfg;
    delete param;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    std::wstring ff = FindFfmpeg();
    if (ff.empty()) {
        EnterCriticalSection(&g_cs); g_lastErr = L"未找到 ffmpeg.exe，无法录屏"; LeaveCriticalSection(&g_cs);
        InterlockedExchange(&g_recording, 0);
        CoUninitialize();
        return 0;
    }

    bool dual = (cfg.viewMode == 1);
    uint32_t eyeW = 0, eyeH = 0;
    CalcUnifiedEyeSize(cfg.aspectMode, cfg.quality, &eyeW, &eyeH);
    uint32_t recW = dual ? (eyeW * 2) : eyeW;
    uint32_t recH = eyeH;
    int fps = (cfg.quality >= 2) ? 60 : 30;
    int crf = (cfg.quality == 0) ? 25 : ((cfg.quality == 1) ? 20 : 16);

    // 建立跨模式共享内存帧桥：桌面模式运行时自动将裁剪好的 BGRA 帧写入，切换到 SteamVR 时无缝接管镜像纹理
    HANDLE shmMap = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                       0, (DWORD)DeskRecShmTotalSize(), kDeskRecShmName);
    DeskRecShm* shm = shmMap ? (DeskRecShm*)MapViewOfFile(shmMap, FILE_MAP_ALL_ACCESS, 0, 0, DeskRecShmTotalSize()) : NULL;
    if (shm) {
        shm->eyeW       = eyeW;
        shm->eyeH       = eyeH;
        shm->viewMode   = dual ? 1u : 0u;
        shm->aspectMode = (uint32_t)cfg.aspectMode;
        shm->fps        = (uint32_t)fps;
        shm->frameW     = 0;
        shm->frameH     = 0;
        shm->tickMs     = 0;
        shm->seq        = 0;
        InterlockedExchange(&shm->active, 1);
    }

    std::wstring dir = ResolveDir(cfg);
    std::wstring outMp4 = MakeStampFile(dir, L"mp4", L"HwVR");

    SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE hRead = NULL, hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, 32 * 1024 * 1024)) {
        EnterCriticalSection(&g_cs); g_lastErr = L"创建录屏管道失败"; LeaveCriticalSection(&g_cs);
        if (shm) { InterlockedExchange(&shm->active, 0); UnmapViewOfFile(shm); }
        if (shmMap) CloseHandle(shmMap);
        InterlockedExchange(&g_recording, 0);
        CoUninitialize();
        return 0;
    }
    SetHandleInformation(hWrite, HANDLE_FLAG_INHERIT, 0);

    HwAudioCap::AudioPipeRecorder audioRec;
    bool useAudio = (cfg.audioMode > 0) && audioRec.Start(cfg.audioMode);

    wchar_t cmd[1600];
    if (useAudio) {
        swprintf(cmd, 1600,
                 L"\"%ls\" -y -loglevel error -thread_queue_size 64 -f rawvideo -pix_fmt bgra -s %ux%u -r %d -i - "
                 L"-thread_queue_size 64 -f s16le -ar 48000 -ac 2 -i \"%ls\" "
                 L"-map 0:v:0 -map 1:a:0 -c:v libx264 -preset ultrafast -tune zerolatency -threads 0 -bf 0 -g %d -crf %d -pix_fmt yuv420p "
                 L"-c:a aac -b:a 192k -shortest \"%ls\"",
                 ff.c_str(), recW, recH, fps, audioRec.pipeName.c_str(), fps * 2, crf, outMp4.c_str());
    } else {
        swprintf(cmd, 1600,
                 L"\"%ls\" -y -loglevel error -thread_queue_size 64 -f rawvideo -pix_fmt bgra -s %ux%u -r %d -i - "
                 L"-c:v libx264 -preset ultrafast -tune zerolatency -threads 0 -bf 0 -g %d -crf %d -pix_fmt yuv420p \"%ls\"",
                 ff.c_str(), recW, recH, fps, fps * 2, crf, outMp4.c_str());
    }

    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput  = hRead;
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError  = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(hRead);
    if (!ok) {
        CloseHandle(hWrite);
        audioRec.Stop();
        EnterCriticalSection(&g_cs); g_lastErr = L"启动 ffmpeg 录屏失败"; LeaveCriticalSection(&g_cs);
        if (shm) { InterlockedExchange(&shm->active, 0); UnmapViewOfFile(shm); }
        if (shmMap) CloseHandle(shmMap);
        InterlockedExchange(&g_recording, 0);
        CoUninitialize();
        return 0;
    }
    CloseHandle(pi.hThread);

    EnterCriticalSection(&g_cs);
    g_lastFile = outMp4;
    g_lastErr.clear();
    LeaveCriticalSection(&g_cs);

    MirrorSession s;
    OpenXrCapSession oxr;
    ULONGLONG lastVrTryMs = 0;
    ULONGLONG lastOxrTryMs = 0;
    std::vector<uint8_t> left, right, oxrRaw, frame, lastGood((size_t)recW * (size_t)recH * 4, 0);
    // 填充深灰过渡底色，避免刚起录时出现纯黑无效 Alpha
    for (size_t i = 3; i < lastGood.size(); i += 4) lastGood[i] = 0xFF;

    LARGE_INTEGER freq, tNext;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&tNext);
    LONGLONG step = freq.QuadPart / fps;

    // 启用 1ms 高精度多媒体定时器 + 独立异步管道写入线程，彻底消除 15.6ms Sleep 抖动与编码阻塞卡顿
    typedef UINT (WINAPI *PFN_TimePeriod)(UINT);
    HMODULE hWinmm = LoadLibraryW(L"winmm.dll");
    PFN_TimePeriod pBeginPeriod = hWinmm ? (PFN_TimePeriod)GetProcAddress(hWinmm, "timeBeginPeriod") : NULL;
    PFN_TimePeriod pEndPeriod   = hWinmm ? (PFN_TimePeriod)GetProcAddress(hWinmm, "timeEndPeriod")   : NULL;
    if (pBeginPeriod) pBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    AsyncPipeWriter pipeWriter;
    pipeWriter.Start(hWrite, lastGood.size());

    while (!InterlockedCompareExchange(&g_stopReq, 0, 0)) {
        bool got = false;
        ULONGLONG nowMs = GetTickCount64();

        // 优先 1：桌面模式共享内存实时帧
        if (ReadDeskShmFrame(shm, recW, recH, frame)) {
            got = true;
            if (s.vrInited) s.Close();
            if (oxr.IsOpen()) oxr.Close();
        }
        // 优先 2：SteamVR OpenVR 镜像纹理（仅在 SteamVR 运行时连接，绝不反拉起已退出的 SteamVR）
        else if (SteamVrRunning()) {
            if (oxr.IsOpen()) oxr.Close();
            if (!s.vrInited && (nowMs - lastVrTryMs >= 1000ULL)) {
                lastVrTryMs = nowMs;
                std::wstring tmpErr;
                s.Open(dual, tmpErr, false);
            }
            if (s.vrInited) {
                bool okEye = s.ReadEyeBgra(0, cfg.aspectMode, eyeW, eyeH, left);
                if (okEye && dual) {
                    okEye = s.ReadEyeBgra(1, cfg.aspectMode, eyeW, eyeH, right);
                    if (okEye) frame = StitchSbs(left, right, eyeW, eyeH);
                } else if (okEye) {
                    frame.swap(left);
                }
                if (okEye && frame.size() == lastGood.size()) {
                    got = true;
                } else {
                    s.Close();
                }
            }
        }
        // 优先 3：OpenXR 模式（DXGI Desktop Duplication 采集 CV10 扩展屏，回退至预览窗口/主屏）
        else if (OpenXrIsRunning()) {
            if (s.vrInited) s.Close();
            if (!oxr.IsOpen() && (nowMs - lastOxrTryMs >= 1000ULL)) {
                lastOxrTryMs = nowMs;
                std::wstring tmpErr;
                oxr.Open(tmpErr);
            }
            if (oxr.IsOpen()) {
                uint32_t oxrW = 0, oxrH = 0;
                bool needReopen = false;
                if (oxr.AcquireFrame(oxrRaw, oxrW, oxrH, needReopen, 16) && oxrW > 0 && oxrH > 0) {
                    FormatOpenXrRecFrame(oxrRaw, oxrW, oxrH, cfg.viewMode, cfg.aspectMode,
                                         eyeW, eyeH, recW, recH, frame);
                    if (frame.size() == lastGood.size()) got = true;
                } else if (needReopen) {
                    oxr.Close();
                }
            }
        } else {
            // 切换间隙或待机：及时释放 SteamVR / OpenXR 句柄，保持上一帧输出不中断 MP4 与音轨
            if (s.vrInited) s.Close();
            if (oxr.IsOpen()) oxr.Close();
        }

        if (got && frame.size() == lastGood.size()) {
            lastGood.swap(frame);
        }

        if (!pipeWriter.Enqueue(lastGood)) break;

        tNext.QuadPart += step;
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        double waitMs = (double)(tNext.QuadPart - now.QuadPart) * 1000.0 / (double)freq.QuadPart;
        if (waitMs > 2.2) {
            Sleep((DWORD)(waitMs - 1.5));
        }
        for (;;) {
            QueryPerformanceCounter(&now);
            if (now.QuadPart >= tNext.QuadPart) break;
            if ((double)(tNext.QuadPart - now.QuadPart) * 1000.0 / (double)freq.QuadPart > 1.5) Sleep(1);
            else SwitchToThread();
        }
        if ((double)(now.QuadPart - tNext.QuadPart) * 1000.0 / (double)freq.QuadPart > 100.0) {
            tNext = now;
        }
    }

    pipeWriter.Stop();
    if (pEndPeriod) pEndPeriod(1);
    if (hWinmm) FreeLibrary(hWinmm);
    if (shm) { InterlockedExchange(&shm->active, 0); UnmapViewOfFile(shm); }
    if (shmMap) CloseHandle(shmMap);
    CloseHandle(hWrite);
    audioRec.Stop();
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hProcess);
    s.Close();
    oxr.Close();
    InterlockedExchange(&g_recording, 0);
    CoUninitialize();
    return 0;
}

static bool IsRecording() { return InterlockedCompareExchange(&g_recording, 0, 0) != 0; }

static bool StartRecording(const VrCapCfg& cfg, HWND notifyWnd) {
    EnsureCs();
    if (IsRecording()) return true;
    InterlockedExchange(&g_stopReq, 0);
    InterlockedExchange(&g_recording, 1);
    EnterCriticalSection(&g_cs); g_lastErr.clear(); LeaveCriticalSection(&g_cs);
    RecThreadParam* p = new RecThreadParam{ cfg, notifyWnd };
    g_recThread = CreateThread(NULL, 0, RecThreadProc, p, 0, NULL);
    if (!g_recThread) {
        delete p;
        InterlockedExchange(&g_recording, 0);
        return false;
    }
    return true;
}

static void StopRecording() {
    if (!IsRecording() && !g_recThread) return;
    InterlockedExchange(&g_stopReq, 1);
    if (g_recThread) {
        WaitForSingleObject(g_recThread, 6000);
        CloseHandle(g_recThread);
        g_recThread = NULL;
    }
    InterlockedExchange(&g_recording, 0);
}

static std::wstring LastFile() {
    EnsureCs();
    EnterCriticalSection(&g_cs);
    std::wstring s = g_lastFile;
    LeaveCriticalSection(&g_cs);
    return s;
}

static std::wstring TakeLastError() {
    EnsureCs();
    EnterCriticalSection(&g_cs);
    std::wstring s = g_lastErr;
    g_lastErr.clear();
    LeaveCriticalSection(&g_cs);
    return s;
}

} // namespace VrCap
