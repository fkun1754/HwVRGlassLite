// vr_capture.h —— SteamVR 模式下通过 OpenVR IVRCompositor::GetMirrorTextureD3D11
// 采集眼镜第一视角（支持单视角左眼 / 双视角左右并排、16:9 / 1:1 裁剪、自定义目录、画质与 WASAPI 音频录制）
#pragma once
#include <d3d11.h>
#include <wincodec.h>
#include <stdint.h>
#include <string>
#include <vector>
#include "audio_capture.h"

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

static std::wstring MakeStampFile(const std::wstring& dir, const wchar_t* ext) {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t b[128];
    swprintf(b, 128, L"HwVR_SteamVR_%04d%02d%02d_%02d%02d%02d.%ls",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, ext);
    return dir + L"\\" + b;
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

    bool Open(bool needRight, std::wstring& errMsg) {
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
        if (e != vr::VRInitError_None) {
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

struct RecThreadParam {
    VrCapCfg cfg;
    HWND notifyWnd;
};

static DWORD WINAPI RecThreadProc(LPVOID lp) {
    RecThreadParam* param = (RecThreadParam*)lp;
    VrCapCfg cfg = param->cfg;
    delete param;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    std::wstring err;
    std::wstring ff = FindFfmpeg();
    if (ff.empty()) {
        EnterCriticalSection(&g_cs); g_lastErr = L"未找到 ffmpeg.exe，无法录屏"; LeaveCriticalSection(&g_cs);
        InterlockedExchange(&g_recording, 0);
        CoUninitialize();
        return 0;
    }

    MirrorSession s;
    bool dual = (cfg.viewMode == 1);
    if (!s.Open(dual, err)) {
        EnterCriticalSection(&g_cs); g_lastErr = err; LeaveCriticalSection(&g_cs);
        InterlockedExchange(&g_recording, 0);
        CoUninitialize();
        return 0;
    }

    uint32_t eyeW = 0, eyeH = 0;
    CalcTargetEyeSize(s.texW[0], s.texH[0], cfg.aspectMode, cfg.quality, true, &eyeW, &eyeH);
    uint32_t recW = dual ? (eyeW * 2) : eyeW;
    uint32_t recH = eyeH;
    int fps = (cfg.quality >= 2) ? 60 : 30;
    int crf = (cfg.quality == 0) ? 25 : ((cfg.quality == 1) ? 20 : 16);

    std::wstring dir = ResolveDir(cfg);
    std::wstring outMp4 = MakeStampFile(dir, L"mp4");

    SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE hRead = NULL, hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, 8 * 1024 * 1024)) {
        EnterCriticalSection(&g_cs); g_lastErr = L"创建录屏管道失败"; LeaveCriticalSection(&g_cs);
        s.Close();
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
                 L"\"%ls\" -y -loglevel error -f rawvideo -pix_fmt bgra -s %ux%u -r %d -i - "
                 L"-f s16le -ar 48000 -ac 2 -i \"%ls\" "
                 L"-map 0:v:0 -map 1:a:0 -c:v libx264 -preset ultrafast -tune zerolatency -crf %d -pix_fmt yuv420p "
                 L"-c:a aac -b:a 192k -shortest \"%ls\"",
                 ff.c_str(), recW, recH, fps, audioRec.pipeName.c_str(), crf, outMp4.c_str());
    } else {
        swprintf(cmd, 1600,
                 L"\"%ls\" -y -loglevel error -f rawvideo -pix_fmt bgra -s %ux%u -r %d -i - "
                 L"-c:v libx264 -preset ultrafast -tune zerolatency -crf %d -pix_fmt yuv420p \"%ls\"",
                 ff.c_str(), recW, recH, fps, crf, outMp4.c_str());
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
        s.Close();
        InterlockedExchange(&g_recording, 0);
        CoUninitialize();
        return 0;
    }
    CloseHandle(pi.hThread);

    EnterCriticalSection(&g_cs);
    g_lastFile = outMp4;
    g_lastErr.clear();
    LeaveCriticalSection(&g_cs);

    // 等待镜像纹理首帧渲染完成，避免开头出现黑帧
    std::vector<uint8_t> left, right, frame;
    Sleep(40);
    for (int w = 0; w < 12 && !InterlockedCompareExchange(&g_stopReq, 0, 0); w++) {
        if (s.ReadEyeBgra(0, cfg.aspectMode, eyeW, eyeH, left) && HasVisiblePixels(left, eyeW, eyeH)) break;
        Sleep(25);
    }

    LARGE_INTEGER freq, tNext;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&tNext);
    LONGLONG step = freq.QuadPart / fps;

    while (!InterlockedCompareExchange(&g_stopReq, 0, 0)) {
        bool got = s.ReadEyeBgra(0, cfg.aspectMode, eyeW, eyeH, left);
        if (got && dual) {
            got = s.ReadEyeBgra(1, cfg.aspectMode, eyeW, eyeH, right);
            if (got) frame = StitchSbs(left, right, eyeW, eyeH);
        } else if (got) {
            frame.swap(left);
        }
        if (got && !frame.empty()) {
            const uint8_t* p = frame.data();
            size_t rem = frame.size();
            bool writeOk = true;
            while (rem > 0) {
                DWORD wr = 0;
                DWORD chunk = (rem > 1048576) ? 1048576 : (DWORD)rem;
                if (!WriteFile(hWrite, p, chunk, &wr, NULL) || wr == 0) { writeOk = false; break; }
                p += wr; rem -= wr;
            }
            if (!writeOk) break;
        }
        tNext.QuadPart += step;
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        double waitMs = (double)(tNext.QuadPart - now.QuadPart) * 1000.0 / (double)freq.QuadPart;
        if (waitMs > 1.0) Sleep((DWORD)waitMs);
        else if (waitMs < -200.0) tNext = now;
    }

    CloseHandle(hWrite);
    audioRec.Stop();
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hProcess);
    s.Close();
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
