// audio_capture.h —— Windows WASAPI 内部音频（Loopback）+ 麦克风实时混音采集，通过命名管道直喂 ffmpeg
// 供 HwVRGlassLite.exe (vr_capture.h) 与 HwVRDesktop.exe (dm_recorder.h) 共用
#pragma once
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#include <stdint.h>
#include <stdio.h>
#include <math.h>
#include <string>
#include <vector>
#include <deque>

namespace HwAudioCap {

static const GUID kClsidMMDeviceEnumerator = { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
static const GUID kIidIMMDeviceEnumerator  = { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
static const GUID kIidIAudioClient         = { 0x1cb9ad4c, 0xdbfa, 0x4c32, { 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2 } };
static const GUID kIidIAudioCaptureClient  = { 0xc8adbd64, 0xe71e, 0x48a0, { 0xa4, 0xde, 0x18, 0x5c, 0x39, 0x5c, 0xd3, 0x17 } };
static const GUID kSubFormatFloat          = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID kSubFormatPcm            = { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

struct WasapiStream {
    IMMDevice*          dev     = NULL;
    IAudioClient*       client  = NULL;
    IAudioCaptureClient* cap    = NULL;
    WAVEFORMATEX*       wfx     = NULL;
    uint32_t            srcRate = 48000;
    uint16_t            srcCh   = 2;
    bool                isFloat = true;
    uint16_t            bits    = 32;
    bool                active  = false;
    double              phase   = 0.0;
    float               prevL   = 0.0f;
    float               prevR   = 0.0f;

    bool Open(IMMDeviceEnumerator* en, bool loopback) {
        if (!en) return false;
        EDataFlow flow = loopback ? eRender : eCapture;
        HRESULT hr = en->GetDefaultAudioEndpoint(flow, eConsole, &dev);
        if (FAILED(hr) || !dev) {
            hr = en->GetDefaultAudioEndpoint(flow, eMultimedia, &dev);
            if (FAILED(hr) || !dev) return false;
        }
        hr = dev->Activate(kIidIAudioClient, CLSCTX_ALL, NULL, (void**)&client);
        if (FAILED(hr) || !client) { Close(); return false; }

        hr = client->GetMixFormat(&wfx);
        if (FAILED(hr) || !wfx) { Close(); return false; }

        srcRate = wfx->nSamplesPerSec ? wfx->nSamplesPerSec : 48000;
        srcCh   = wfx->nChannels ? wfx->nChannels : 2;
        bits    = wfx->wBitsPerSample ? wfx->wBitsPerSample : 32;
        isFloat = false;
        if (wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
            isFloat = true;
        } else if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wfx->cbSize >= 22) {
            const WAVEFORMATEXTENSIBLE* ext = (const WAVEFORMATEXTENSIBLE*)wfx;
            if (IsEqualGUID(ext->SubFormat, kSubFormatFloat)) isFloat = true;
        }

        DWORD flags = loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
        REFERENCE_TIME bufDur = 1000000; // 100ms
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufDur, 0, wfx, NULL);
        if (FAILED(hr)) { Close(); return false; }

        hr = client->GetService(kIidIAudioCaptureClient, (void**)&cap);
        if (FAILED(hr) || !cap) { Close(); return false; }

        hr = client->Start();
        if (FAILED(hr)) { Close(); return false; }

        active = true;
        phase = 0.0;
        prevL = prevR = 0.0f;
        return true;
    }

    void ReadSampleLR(const BYTE* p, uint32_t frameIdx, float& outL, float& outR) const {
        if (isFloat && bits == 32) {
            const float* f = (const float*)p + (size_t)frameIdx * srcCh;
            outL = f[0];
            outR = (srcCh >= 2) ? f[1] : f[0];
        } else if (!isFloat && bits == 16) {
            const int16_t* s = (const int16_t*)p + (size_t)frameIdx * srcCh;
            outL = (float)s[0] / 32768.0f;
            outR = (srcCh >= 2) ? ((float)s[1] / 32768.0f) : outL;
        } else if (!isFloat && bits == 32) {
            const int32_t* s = (const int32_t*)p + (size_t)frameIdx * srcCh;
            outL = (float)((double)s[0] / 2147483648.0);
            outR = (srcCh >= 2) ? (float)((double)s[1] / 2147483648.0) : outL;
        } else {
            outL = outR = 0.0f;
        }
    }

    void DrainToStereo48k(std::deque<float>& q) {
        if (!active || !cap) return;
        UINT32 pktFrames = 0;
        while (SUCCEEDED(cap->GetNextPacketSize(&pktFrames)) && pktFrames > 0) {
            BYTE* data = NULL;
            UINT32 numFrames = 0;
            DWORD flags = 0;
            HRESULT hr = cap->GetBuffer(&data, &numFrames, &flags, NULL, NULL);
            if (FAILED(hr)) break;

            bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !data;
            if (srcRate == 48000) {
                for (UINT32 i = 0; i < numFrames; i++) {
                    float l = 0.0f, r = 0.0f;
                    if (!silent) ReadSampleLR(data, i, l, r);
                    q.push_back(l);
                    q.push_back(r);
                    prevL = l; prevR = r;
                }
            } else {
                const double step = (double)srcRate / 48000.0;
                double pos = phase;
                while (pos < (double)numFrames) {
                    int i0 = (int)floor(pos);
                    float frac = (float)(pos - (double)i0);
                    float l0 = prevL, r0 = prevR, l1 = 0.0f, r1 = 0.0f;
                    if (!silent) {
                        if (i0 >= 0 && (UINT32)i0 < numFrames) ReadSampleLR(data, (UINT32)i0, l0, r0);
                        int i1 = i0 + 1;
                        if (i1 < 0) { l1 = prevL; r1 = prevR; }
                        else if ((UINT32)i1 < numFrames) ReadSampleLR(data, (UINT32)i1, l1, r1);
                        else { l1 = l0; r1 = r0; }
                    }
                    q.push_back(l0 + (l1 - l0) * frac);
                    q.push_back(r0 + (r1 - r0) * frac);
                    pos += step;
                }
                phase = pos - (double)numFrames;
                if (!silent && numFrames > 0) ReadSampleLR(data, numFrames - 1, prevL, prevR);
                else if (silent) { prevL = prevR = 0.0f; }
            }
            cap->ReleaseBuffer(numFrames);
        }
        // 上限 250ms（24000 个 float = 12000 帧），防止长期漂移积压延迟
        const size_t kMaxFloats = 48000 / 4 * 2;
        if (q.size() > kMaxFloats) {
            q.erase(q.begin(), q.begin() + (q.size() - kMaxFloats));
        }
    }

    void Close() {
        if (client && active) client->Stop();
        active = false;
        if (cap)    { cap->Release(); cap = NULL; }
        if (client) { client->Release(); client = NULL; }
        if (wfx)    { CoTaskMemFree(wfx); wfx = NULL; }
        if (dev)    { dev->Release(); dev = NULL; }
    }
};

struct AudioPipeRecorder {
    HANDLE        hPipe    = INVALID_HANDLE_VALUE;
    HANDLE        hThread  = NULL;
    volatile LONG stopReq  = 0;
    int           mode     = 0; // 0=静音, 1=仅内部音频, 2=麦克风+内部音频
    std::wstring  pipeName;

    bool Start(int audioMode) {
        Stop();
        if (audioMode <= 0) return false;
        mode = (audioMode >= 2) ? 2 : 1;

        wchar_t nameBuf[128];
        swprintf(nameBuf, 128, L"\\\\.\\pipe\\HwVRGlassAudio_%lu_%llu",
                 (unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64());
        pipeName = nameBuf;

        hPipe = CreateNamedPipeW(
            pipeName.c_str(),
            PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_WAIT,
            1,
            512 * 1024,
            64 * 1024,
            0,
            NULL);
        if (hPipe == INVALID_HANDLE_VALUE) {
            pipeName.clear();
            return false;
        }

        InterlockedExchange(&stopReq, 0);
        hThread = CreateThread(NULL, 0, ThreadProc, this, 0, NULL);
        if (!hThread) {
            CloseHandle(hPipe);
            hPipe = INVALID_HANDLE_VALUE;
            pipeName.clear();
            return false;
        }
        return true;
    }

    void Stop() {
        InterlockedExchange(&stopReq, 1);
        if (hThread) {
            WaitForSingleObject(hThread, 3500);
            CloseHandle(hThread);
            hThread = NULL;
        }
        if (hPipe != INVALID_HANDLE_VALUE) {
            CloseHandle(hPipe);
            hPipe = INVALID_HANDLE_VALUE;
        }
        pipeName.clear();
        mode = 0;
    }

    bool Active() const { return hThread != NULL && !pipeName.empty(); }

    static bool WritePipeOverlapped(HANDLE hPipe, HANDLE hEvt, const void* data, DWORD len, volatile LONG* stopReq) {
        OVERLAPPED ov{};
        ov.hEvent = hEvt;
        ResetEvent(hEvt);
        DWORD wr = 0;
        BOOL ok = WriteFile(hPipe, data, len, &wr, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return false;
            while (true) {
                DWORD w = WaitForSingleObject(hEvt, 50);
                if (w == WAIT_OBJECT_0) {
                    if (!GetOverlappedResult(hPipe, &ov, &wr, FALSE)) return false;
                    break;
                }
                if (InterlockedCompareExchange(stopReq, 0, 0) != 0) {
                    CancelIo(hPipe);
                    return false;
                }
            }
        }
        return (wr == len);
    }

    static DWORD WINAPI ThreadProc(LPVOID lp) {
        AudioPipeRecorder* self = (AudioPipeRecorder*)lp;
        CoInitializeEx(NULL, COINIT_MULTITHREADED);

        HANDLE hEvt = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!hEvt) {
            CoUninitialize();
            return 0;
        }

        // 等待 ffmpeg 连接到命名管道（最长 8 秒，可随时被 stopReq 打断）
        OVERLAPPED ov{};
        ov.hEvent = hEvt;
        BOOL connOk = ConnectNamedPipe(self->hPipe, &ov);
        bool connected = false;
        if (connOk) {
            connected = true;
        } else {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = true;
            } else if (err == ERROR_IO_PENDING) {
                ULONGLONG t0 = GetTickCount64();
                while (InterlockedCompareExchange(&self->stopReq, 0, 0) == 0 && (GetTickCount64() - t0 < 8000ULL)) {
                    if (WaitForSingleObject(hEvt, 50) == WAIT_OBJECT_0) {
                        DWORD dummy = 0;
                        if (GetOverlappedResult(self->hPipe, &ov, &dummy, FALSE)) connected = true;
                        break;
                    }
                }
                if (!connected) CancelIo(self->hPipe);
            }
        }

        if (connected) {
            IMMDeviceEnumerator* en = NULL;
            CoCreateInstance(kClsidMMDeviceEnumerator, NULL, CLSCTX_ALL, kIidIMMDeviceEnumerator, (void**)&en);

            WasapiStream sysLoop;
            WasapiStream micCap;
            if (en) {
                sysLoop.Open(en, true);
                if (self->mode >= 2) micCap.Open(en, false);
            }

            std::deque<float> qSys, qMic;
            std::vector<int16_t> pcm(480 * 2); // 每 10ms 输出 480 帧立体声 48kHz s16le

            LARGE_INTEGER freq, tNext;
            QueryPerformanceFrequency(&freq);
            QueryPerformanceCounter(&tNext);
            const LONGLONG step10ms = freq.QuadPart / 100;

            while (InterlockedCompareExchange(&self->stopReq, 0, 0) == 0) {
                sysLoop.DrainToStereo48k(qSys);
                if (self->mode >= 2) micCap.DrainToStereo48k(qMic);

                for (int i = 0; i < 480; i++) {
                    float sl = 0.0f, sr = 0.0f, ml = 0.0f, mr = 0.0f;
                    if (qSys.size() >= 2) { sl = qSys.front(); qSys.pop_front(); sr = qSys.front(); qSys.pop_front(); }
                    if (qMic.size() >= 2) { ml = qMic.front(); qMic.pop_front(); mr = qMic.front(); qMic.pop_front(); }
                    float l = sl + ml;
                    float r = sr + mr;
                    if (l > 1.0f) l = 1.0f; else if (l < -1.0f) l = -1.0f;
                    if (r > 1.0f) r = 1.0f; else if (r < -1.0f) r = -1.0f;
                    pcm[i * 2 + 0] = (int16_t)(l * 32767.0f);
                    pcm[i * 2 + 1] = (int16_t)(r * 32767.0f);
                }

                if (!WritePipeOverlapped(self->hPipe, hEvt, pcm.data(), (DWORD)(pcm.size() * sizeof(int16_t)), &self->stopReq)) {
                    break;
                }

                tNext.QuadPart += step10ms;
                LARGE_INTEGER now;
                QueryPerformanceCounter(&now);
                double waitMs = (double)(tNext.QuadPart - now.QuadPart) * 1000.0 / (double)freq.QuadPart;
                if (waitMs > 1.0) Sleep((DWORD)waitMs);
                else if (waitMs < -100.0) tNext = now;
            }

            sysLoop.Close();
            micCap.Close();
            if (en) en->Release();

            FlushFileBuffers(self->hPipe);
            DisconnectNamedPipe(self->hPipe);
        }

        CloseHandle(hEvt);
        if (self->hPipe != INVALID_HANDLE_VALUE) {
            CloseHandle(self->hPipe);
            self->hPipe = INVALID_HANDLE_VALUE;
        }
        CoUninitialize();
        return 0;
    }
};

} // namespace HwAudioCap
