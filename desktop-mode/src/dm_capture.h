// dm_capture.h —— DXGI Desktop Duplication 屏幕采集
#pragma once
#include <windows.h>
#include <cstdint>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <string>
#include <vector>

struct DmMonitorInfo {
    std::wstring device;      // \\.\DISPLAY1
    std::wstring name;        // 友好名（优先 EDID 显示器名）
    RECT rect;
    bool primary;
    uint32_t w, h;            // 真实物理像素分辨率
};

// 枚举可用显示器（自动过滤掉华为 VR 眼镜自己的屏幕，主屏排第一，其余按从左到右排序）
std::vector<DmMonitorInfo> DmEnumMonitors(const std::wstring& excludeDevice = L"");

struct DmCapture {
    ID3D11Device* dev = NULL;
    ID3D11DeviceContext* ctx = NULL;

    // 跨显卡采集兜底（如笔记本核显屏幕 + 独显渲染）
    ID3D11Device* capDev = NULL;
    ID3D11DeviceContext* capCtx = NULL;
    ID3D11Texture2D* capStaging = NULL;
    uint32_t capStgW = 0, capStgH = 0;

    IDXGIOutputDuplication* dup = NULL;
    ID3D11Texture2D* tex = NULL;
    ID3D11ShaderResourceView* srv = NULL;
    DXGI_FORMAT texFmt = DXGI_FORMAT_UNKNOWN;
    uint32_t w = 0, h = 0;         // 实际采集到的纹理尺寸
    uint32_t monW = 0, monH = 0;   // 目标显示器的物理分辨率（首帧前即可用于宽高比）
    int index = -1;
    int monitorCount = 0;
    std::wstring device;
    std::wstring name;
    std::wstring excludeDevice;
    RECT rect = {0, 0, 0, 0};
    bool started = false;
    bool needRestart = false;      // DXGI_ERROR_ACCESS_LOST / 分辨率变更时置位，由主循环热重建
    double fps = 0;
    uint64_t frames = 0;
    int lastErr = 0;

    // 光标
    ID3D11ShaderResourceView* curSrv = NULL;
    uint32_t curW = 0, curH = 0, curHotX = 0, curHotY = 0;
    HCURSOR curHandle = NULL;
    bool curVisible = false;
    float curU = 0, curV = 0;      // 0..1 相对屏幕
    float curAspect = 1.0f;        // 宽/高

    bool Start(ID3D11Device* d, ID3D11DeviceContext* c, int monitorIndex,
               const std::wstring& preferDevice = L"",
               const std::wstring& excludeDev = L"",
               std::string* err = NULL);
    void Stop();
    bool Acquire();                 // 有新帧则更新 tex，返回是否更新
    void UpdateCursor(ID3D11Device* d, bool forceShape = false);
};
