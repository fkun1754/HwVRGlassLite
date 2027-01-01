// dm_recorder.h —— 眼镜第一视角截屏 PNG + 录屏 MP4（支持自定义目录、画质、单/双视角、16:9 与 1:1）
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <wincodec.h>
#include <stdio.h>
#include <stdint.h>
#include <string>
#include <vector>
#include <deque>
#include "dm_log.h"
#include "audio_capture.h"
#include "../../desk_rec_shm.h"

struct DmCaptureConfig {
    std::wstring outDir;   // 空则默认 <HwVRGlassLite>\Captures
    int quality    = 1;    // 0=流畅(720p/30fps), 1=高清(1080p/30fps), 2=原画(高码率/45fps)
    int viewMode   = 0;    // 0=单视角(左眼), 1=双视角(左右并排)
    int aspectMode = 0;    // 0=16:9(居中裁剪), 1=1:1(完整方形)
    int audioMode  = 1;    // 0=无音频(静音), 1=仅内部音频, 2=麦克风+内部音频
};

struct DmRecorder {
    bool recording = false;
    DmCaptureConfig cfg;
    uint32_t eyeOutW = 0, eyeOutH = 0;   // 单眼输出尺寸
    uint32_t recW = 0, recH = 0;         // 最终合成输出尺寸（双视角时 recW = eyeOutW * 2）
    int recFps = 30;
    int recStride = 3;                   // 90Hz 下采样步长（30fps=3, 45fps=2）
    int frameSkip = 0;
    std::wstring lastFile;
    std::wstring activeDir;

    ID3D11Texture2D* stg = NULL;
    uint32_t stgW = 0, stgH = 0;

    // 双视角缓存：渲染 e==0 时暂存左眼 BGRA，渲染 e==1 时与右眼左右拼接
    std::vector<uint8_t> leftCache;
    uint32_t leftCacheW = 0, leftCacheH = 0;
    bool leftCacheValid = false;
    bool pendingShot = false;
    bool pendingRecFrame = false;
    int shotBlackRetries = 0;

    // 异步录制线程 + 管道
    HwAudioCap::AudioPipeRecorder audioRec;
    HANDLE hProc = NULL;
    HANDLE hPipeWrite = NULL;
    HANDLE hThread = NULL;
    HANDLE hEvt = NULL;
    CRITICAL_SECTION cs;
    bool csInit = false;
    bool stopReq = false;
    std::deque<std::vector<uint8_t>> queue;

    // 跨模式无缝录屏：向主程序 HwVRGlassLite.exe 共享内存推送桌面模式眼图
    HANDLE shmMap = NULL;
    DeskRecShm* shm = NULL;
    ULONGLONG shmLastProbeMs = 0;
    ULONGLONG shmLastPushMs = 0;
    std::vector<uint8_t> shmLeftCache;
    bool shmPendingRight = false;
    uint32_t shmEyeW = 0, shmEyeH = 0, shmAspect = 0;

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

    void EnsureInit(const std::wstring& exeDir) {
        if (!csInit) { InitializeCriticalSection(&cs); csInit = true; }
        if (!cfg.outDir.empty()) {
            activeDir = cfg.outDir;
        } else {
            std::wstring base = exeDir;
            size_t p = base.find_last_of(L"\\/");
            if (p != std::wstring::npos) base = base.substr(0, p);
            activeDir = base + L"\\Captures";
        }
        while (!activeDir.empty() && (activeDir.back() == L'\\' || activeDir.back() == L'/'))
            activeDir.pop_back();
        EnsureDirRecursive(activeDir);
    }

    std::wstring MakeStampName(const wchar_t* ext) {
        SYSTEMTIME st; GetLocalTime(&st);
        wchar_t b[128];
        swprintf(b, 128, L"HwVR_%04d%02d%02d_%02d%02d%02d.%ls",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, ext);
        return activeDir + L"\\" + b;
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

    bool EnsureStaging(ID3D11Device* dev, ID3D11Texture2D* src) {
        D3D11_TEXTURE2D_DESC d{};
        src->GetDesc(&d);
        if (stg && stgW == d.Width && stgH == d.Height) return true;
        if (stg) { stg->Release(); stg = NULL; }
        D3D11_TEXTURE2D_DESC sd{};
        sd.Width = d.Width;
        sd.Height = d.Height;
        sd.MipLevels = 1;
        sd.ArraySize = 1;
        sd.Format = d.Format;
        sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateTexture2D(&sd, NULL, &stg))) return false;
        stgW = d.Width; stgH = d.Height;
        return true;
    }

    static bool HasVisiblePixels(const std::vector<uint8_t>& bgra, uint32_t w, uint32_t h) {
        if (w == 0 || h == 0) return false;
        const size_t need = (size_t)w * (size_t)h * 4;
        if (bgra.size() < need) return false;
        for (uint32_t y = 0; y < h; y += 16) {
            const uint8_t* row = bgra.data() + (size_t)y * w * 4;
            for (uint32_t x = 0; x < w; x += 16) {
                const uint8_t* p = row + (size_t)x * 4;
                if (p[0] > 2 || p[1] > 2 || p[2] > 2) return true;
            }
        }
        return false;
    }

    // 读取当前眼纹理，按 aspectMode 居中裁剪并缩放到 (dstW, dstH) BGRA
    bool ReadEyeCropped(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* eyeTex,
                        int aspectMode, uint32_t dstW, uint32_t dstH, std::vector<uint8_t>& dst) {
        if (!dev || !ctx || !eyeTex) return false;
        if (!EnsureStaging(dev, eyeTex)) return false;
        ctx->Flush();
        ctx->CopyResource(stg, eyeTex);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &map))) return false;

        uint32_t cx, cy, cw, ch;
        CalcCropRect(stgW, stgH, aspectMode, &cx, &cy, &cw, &ch);
        dst.resize((size_t)dstW * dstH * 4);
        const uint8_t* base = (const uint8_t*)map.pData;
        for (uint32_t y = 0; y < dstH; y++) {
            uint32_t sy = cy + (uint32_t)((uint64_t)y * ch / dstH);
            const uint32_t* srow = (const uint32_t*)(base + (size_t)sy * map.RowPitch);
            uint32_t* drow = (uint32_t*)(dst.data() + (size_t)y * dstW * 4);
            if (cw == dstW) {
                for (uint32_t x = 0; x < dstW; x++) drow[x] = srow[cx + x] | 0xFF000000u;
            } else {
                for (uint32_t x = 0; x < dstW; x++) {
                    uint32_t sx = cx + (uint32_t)((uint64_t)x * cw / dstW);
                    drow[x] = srow[sx] | 0xFF000000u;
                }
            }
        }
        ctx->Unmap(stg, 0);
        return true;
    }

    static std::vector<uint8_t> StitchSideBySide(const std::vector<uint8_t>& left,
                                                 const std::vector<uint8_t>& right,
                                                 uint32_t eyeW, uint32_t eyeH) {
        uint32_t fullW = eyeW * 2;
        std::vector<uint8_t> out((size_t)fullW * eyeH * 4);
        size_t rowBytes = (size_t)eyeW * 4;
        for (uint32_t y = 0; y < eyeH; y++) {
            memcpy(out.data() + (size_t)y * fullW * 4,            left.data()  + (size_t)y * rowBytes, rowBytes);
            memcpy(out.data() + (size_t)y * fullW * 4 + rowBytes, right.data() + (size_t)y * rowBytes, rowBytes);
        }
        return out;
    }

    bool SaveBgraPng(const std::vector<uint8_t>& buf, uint32_t w, uint32_t h,
                     const std::wstring& exeDir, std::wstring* outPath) {
        EnsureInit(exeDir);
        std::wstring path = MakeStampName(L"png");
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
        if (ok) {
            lastFile = path;
            if (outPath) *outPath = path;
            DmLog("眼镜视角截屏已保存：%S (%ux%u, view=%d, aspect=%d, qual=%d)",
                  path.c_str(), w, h, cfg.viewMode, cfg.aspectMode, cfg.quality);
        } else {
            DmLog("眼镜视角截屏失败（WIC PNG 编码错误）");
        }
        return ok;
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

    static DWORD WINAPI WriterThread(LPVOID lp) {
        DmRecorder* r = (DmRecorder*)lp;
        while (true) {
            std::vector<uint8_t> frame;
            EnterCriticalSection(&r->cs);
            if (!r->queue.empty()) {
                frame.swap(r->queue.front());
                r->queue.pop_front();
            } else if (r->stopReq) {
                LeaveCriticalSection(&r->cs);
                break;
            }
            LeaveCriticalSection(&r->cs);

            if (!frame.empty()) {
                if (r->hPipeWrite) {
                    const uint8_t* p = frame.data();
                    size_t left = frame.size();
                    while (left > 0) {
                        DWORD wr = 0;
                        DWORD chunk = (left > 1048576) ? 1048576 : (DWORD)left;
                        if (!WriteFile(r->hPipeWrite, p, chunk, &wr, NULL) || wr == 0) break;
                        p += wr; left -= wr;
                    }
                }
            } else {
                WaitForSingleObject(r->hEvt, 30);
            }
        }
        return 0;
    }

    bool StartRecording(uint32_t srcW, uint32_t srcH, const std::wstring& exeDir, std::wstring* errMsg) {
        if (recording) return true;
        EnsureInit(exeDir);
        std::wstring ff = FindFfmpeg();
        if (ff.empty()) {
            if (errMsg) *errMsg = L"未找到 ffmpeg.exe，无法录屏";
            DmLog("录屏启动失败：未找到 ffmpeg.exe");
            return false;
        }

        CalcTargetEyeSize(srcW, srcH, cfg.aspectMode, cfg.quality, true, &eyeOutW, &eyeOutH);
        recW = (cfg.viewMode == 1) ? (eyeOutW * 2) : eyeOutW;
        recH = eyeOutH;
        recFps    = (cfg.quality >= 2) ? 45 : 30;
        recStride = (cfg.quality >= 2) ? 2  : 3;
        int crf   = (cfg.quality == 0) ? 25 : ((cfg.quality == 1) ? 20 : 16);

        std::wstring outMp4 = MakeStampName(L"mp4");
        SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
        HANDLE hRead = NULL, hWrite = NULL;
        if (!CreatePipe(&hRead, &hWrite, &sa, 8 * 1024 * 1024)) {
            if (errMsg) *errMsg = L"创建录屏管道失败";
            return false;
        }
        SetHandleInformation(hWrite, HANDLE_FLAG_INHERIT, 0);

        bool useAudio = (cfg.audioMode > 0) && audioRec.Start(cfg.audioMode);

        wchar_t cmd[1600];
        if (useAudio) {
            swprintf(cmd, 1600,
                     L"\"%ls\" -y -loglevel error -f rawvideo -pix_fmt bgra -s %ux%u -r %d -i - "
                     L"-f s16le -ar 48000 -ac 2 -i \"%ls\" "
                     L"-map 0:v:0 -map 1:a:0 -c:v libx264 -preset ultrafast -tune zerolatency -crf %d -pix_fmt yuv420p "
                     L"-c:a aac -b:a 192k -shortest \"%ls\"",
                     ff.c_str(), recW, recH, recFps, audioRec.pipeName.c_str(), crf, outMp4.c_str());
        } else {
            swprintf(cmd, 1600,
                     L"\"%ls\" -y -loglevel error -f rawvideo -pix_fmt bgra -s %ux%u -r %d -i - "
                     L"-c:v libx264 -preset ultrafast -tune zerolatency -crf %d -pix_fmt yuv420p \"%ls\"",
                     ff.c_str(), recW, recH, recFps, crf, outMp4.c_str());
        }

        STARTUPINFOW si{}; si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdInput = hRead;
        si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        si.hStdError  = GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION pi{};
        BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
        CloseHandle(hRead);
        if (!ok) {
            CloseHandle(hWrite);
            audioRec.Stop();
            if (errMsg) *errMsg = L"启动 ffmpeg 录屏进程失败";
            DmLog("录屏启动失败：CreateProcessW err=%lu", (unsigned long)GetLastError());
            return false;
        }
        CloseHandle(pi.hThread);
        hProc = pi.hProcess;
        hPipeWrite = hWrite;
        lastFile = outMp4;
        stopReq = false;
        frameSkip = 0;
        leftCacheValid = false;
        pendingRecFrame = false;
        if (!hEvt) hEvt = CreateEventW(NULL, FALSE, FALSE, NULL);
        hThread = CreateThread(NULL, 0, WriterThread, this, 0, NULL);
        recording = true;
        DmLog("眼镜视角录屏已开始：%S (%ux%u @ %dfps, crf=%d, view=%d, aspect=%d, audio=%d)",
              outMp4.c_str(), recW, recH, recFps, crf, cfg.viewMode, cfg.aspectMode, useAudio ? cfg.audioMode : 0);
        return true;
    }

    // 渲染每只眼后调用（e=0 左眼，e=1 右眼）。支持单视角与双视角同步截屏和录屏。
    void OnEyeRendered(int e, ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* eyeTex,
                       const std::wstring& exeDir, bool* ioShotReq, std::wstring* outShotPath, bool* outShotDone) {
        if (outShotDone) *outShotDone = false;
        if (!dev || !ctx || !eyeTex) return;

        // 1) 截屏
        if (e == 0 && ioShotReq && *ioShotReq) {
            D3D11_TEXTURE2D_DESC td{}; eyeTex->GetDesc(&td);
            uint32_t sw = 0, sh = 0;
            CalcTargetEyeSize(td.Width, td.Height, cfg.aspectMode, cfg.quality, false, &sw, &sh);
            if (cfg.viewMode == 0) {
                std::vector<uint8_t> buf;
                if (ReadEyeCropped(dev, ctx, eyeTex, cfg.aspectMode, sw, sh, buf)) {
                    if (!HasVisiblePixels(buf, sw, sh) && shotBlackRetries < 12) {
                        shotBlackRetries++;
                        *ioShotReq = true;
                    } else {
                        shotBlackRetries = 0;
                        *ioShotReq = false;
                        bool ok = SaveBgraPng(buf, sw, sh, exeDir, outShotPath);
                        if (outShotDone) *outShotDone = ok;
                    }
                } else {
                    shotBlackRetries = 0;
                    *ioShotReq = false;
                }
            } else {
                // 双视角：先采左眼，等 e==1 采右眼拼接
                if (ReadEyeCropped(dev, ctx, eyeTex, cfg.aspectMode, sw, sh, leftCache)) {
                    if (!HasVisiblePixels(leftCache, sw, sh) && shotBlackRetries < 12) {
                        shotBlackRetries++;
                        *ioShotReq = true;
                        pendingShot = false;
                    } else {
                        leftCacheW = sw; leftCacheH = sh;
                        pendingShot = true;
                    }
                } else {
                    shotBlackRetries = 0;
                    *ioShotReq = false;
                }
            }
        } else if (e == 1 && pendingShot) {
            pendingShot = false;
            std::vector<uint8_t> rightBuf;
            if (ReadEyeCropped(dev, ctx, eyeTex, cfg.aspectMode, leftCacheW, leftCacheH, rightBuf)) {
                auto sbs = StitchSideBySide(leftCache, rightBuf, leftCacheW, leftCacheH);
                if (!HasVisiblePixels(sbs, leftCacheW * 2, leftCacheH) && shotBlackRetries < 12) {
                    shotBlackRetries++;
                    if (ioShotReq) *ioShotReq = true;
                } else {
                    shotBlackRetries = 0;
                    if (ioShotReq) *ioShotReq = false;
                    bool ok = SaveBgraPng(sbs, leftCacheW * 2, leftCacheH, exeDir, outShotPath);
                    if (outShotDone) *outShotDone = ok;
                }
            } else {
                shotBlackRetries = 0;
                if (ioShotReq) *ioShotReq = false;
            }
        }

        // 1.5) 跨模式无缝录屏：若主程序正在统一录屏，将桌面模式画面推送到共享内存
        {
            ULONGLONG nowMs = GetTickCount64();
            if (!shm && (nowMs - shmLastProbeMs >= 250ULL)) {
                shmLastProbeMs = nowMs;
                HANDLE hm = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kDeskRecShmName);
                if (hm) {
                    DeskRecShm* p = (DeskRecShm*)MapViewOfFile(hm, FILE_MAP_ALL_ACCESS, 0, 0, DeskRecShmTotalSize());
                    if (p) { shmMap = hm; shm = p; }
                    else { CloseHandle(hm); }
                }
            }
            if (shm && InterlockedCompareExchange(&shm->active, 0, 0) != 0) {
                uint32_t wantW = shm->eyeW, wantH = shm->eyeH;
                uint32_t wantView = shm->viewMode, wantAsp = shm->aspectMode;
                uint32_t wantFps = (shm->fps >= 15 && shm->fps <= 60) ? shm->fps : 30;
                size_t frameBytes = (size_t)(wantView ? wantW * 2 : wantW) * (size_t)wantH * 4;
                if (wantW >= 64 && wantH >= 64 && frameBytes <= kDeskRecMaxBytes) {
                    if (e == 0) {
                        shmPendingRight = false;
                        ULONGLONG minInt = (wantFps >= 55) ? 15ULL : 30ULL;
                        if (nowMs - shmLastPushMs >= minInt) {
                            shmLastPushMs = nowMs;
                            if (wantView == 0) {
                                std::vector<uint8_t> buf;
                                if (ReadEyeCropped(dev, ctx, eyeTex, (int)wantAsp, wantW, wantH, buf) &&
                                    buf.size() == frameBytes) {
                                    InterlockedIncrement(&shm->seq);
                                    memcpy(shm->bgra, buf.data(), frameBytes);
                                    shm->frameW = wantW;
                                    shm->frameH = wantH;
                                    shm->tickMs = GetTickCount64();
                                    InterlockedIncrement(&shm->seq);
                                }
                            } else {
                                if (ReadEyeCropped(dev, ctx, eyeTex, (int)wantAsp, wantW, wantH, shmLeftCache)) {
                                    shmEyeW = wantW; shmEyeH = wantH; shmAspect = wantAsp;
                                    shmPendingRight = true;
                                }
                            }
                        }
                    } else if (e == 1 && shmPendingRight) {
                        shmPendingRight = false;
                        std::vector<uint8_t> rightBuf;
                        if (ReadEyeCropped(dev, ctx, eyeTex, (int)shmAspect, shmEyeW, shmEyeH, rightBuf)) {
                            auto sbs = StitchSideBySide(shmLeftCache, rightBuf, shmEyeW, shmEyeH);
                            if (sbs.size() <= kDeskRecMaxBytes) {
                                InterlockedIncrement(&shm->seq);
                                memcpy(shm->bgra, sbs.data(), sbs.size());
                                shm->frameW = shmEyeW * 2;
                                shm->frameH = shmEyeH;
                                shm->tickMs = GetTickCount64();
                                InterlockedIncrement(&shm->seq);
                            }
                        }
                    }
                }
            } else {
                shmPendingRight = false;
            }
        }

        // 2) 录屏
        if (!recording) return;
        if (e == 0) {
            pendingRecFrame = false;
            if ((frameSkip++ % recStride) != 0) return;
            EnterCriticalSection(&cs);
            bool full = (queue.size() >= 6);
            LeaveCriticalSection(&cs);
            if (full) return;

            if (cfg.viewMode == 0) {
                std::vector<uint8_t> buf;
                if (ReadEyeCropped(dev, ctx, eyeTex, cfg.aspectMode, eyeOutW, eyeOutH, buf)) {
                    EnterCriticalSection(&cs);
                    queue.push_back(std::move(buf));
                    LeaveCriticalSection(&cs);
                    if (hEvt) SetEvent(hEvt);
                }
            } else {
                if (ReadEyeCropped(dev, ctx, eyeTex, cfg.aspectMode, eyeOutW, eyeOutH, leftCache)) {
                    leftCacheW = eyeOutW; leftCacheH = eyeOutH;
                    pendingRecFrame = true;
                }
            }
        } else if (e == 1 && pendingRecFrame) {
            pendingRecFrame = false;
            std::vector<uint8_t> rightBuf;
            if (ReadEyeCropped(dev, ctx, eyeTex, cfg.aspectMode, eyeOutW, eyeOutH, rightBuf)) {
                auto sbs = StitchSideBySide(leftCache, rightBuf, eyeOutW, eyeOutH);
                EnterCriticalSection(&cs);
                queue.push_back(std::move(sbs));
                LeaveCriticalSection(&cs);
                if (hEvt) SetEvent(hEvt);
            }
        }
    }

    void StopRecording() {
        if (!recording) return;
        recording = false;
        pendingRecFrame = false;
        EnterCriticalSection(&cs);
        stopReq = true;
        LeaveCriticalSection(&cs);
        if (hEvt) SetEvent(hEvt);
        if (hThread) { WaitForSingleObject(hThread, 4000); CloseHandle(hThread); hThread = NULL; }
        if (hPipeWrite) { CloseHandle(hPipeWrite); hPipeWrite = NULL; }
        audioRec.Stop();
        if (hProc) { WaitForSingleObject(hProc, 5000); CloseHandle(hProc); hProc = NULL; }
        EnterCriticalSection(&cs);
        queue.clear();
        LeaveCriticalSection(&cs);
        DmLog("眼镜视角录屏已保存：%S", lastFile.c_str());
    }

    void Destroy() {
        StopRecording();
        if (shm) { UnmapViewOfFile(shm); shm = NULL; }
        if (shmMap) { CloseHandle(shmMap); shmMap = NULL; }
        if (stg) { stg->Release(); stg = NULL; }
        if (hEvt) { CloseHandle(hEvt); hEvt = NULL; }
        if (csInit) { DeleteCriticalSection(&cs); csInit = false; }
    }
};
