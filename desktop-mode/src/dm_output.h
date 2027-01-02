// dm_output.h —— 独立输出：在眼镜那块屏上开全屏窗口 + DXGI 交换链（不经过 SteamVR）
#pragma once
#include <windows.h>
#include <cstdint>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <string>
#include "../../ar_glasses_hid.h"

// 找眼镜屏（优先 CV10 3200x1600 / HWV，其次多品牌 AR 眼镜 3840x1080 SBS）；找不到返回 -1
int DmFindGlassesMonitorIndex();
// 当前输出是否为多品牌 AR 眼镜（RayNeo / XREAL / VITURE / Rokid），并可选输出设备信息
bool DmIsArGlassesDisplay(arglasses::DeviceInfo* outInfo = nullptr);
// 兼容旧名
inline bool DmIsRayNeoDisplay() { return DmIsArGlassesDisplay(nullptr); }
// 若桌面模式启动时自动把 AR 眼镜从 2D 切到了 3D SBS，退出时按需恢复 2D（SteamVR 接管或环境变量要求保持时跳过）
void DmRestoreRayNeoIfNeeded();

struct DmOutput {
    HWND hwnd = NULL;
    IDXGISwapChain1* swap = NULL;
    ID3D11Texture2D* backTex = NULL;
    ID3D11RenderTargetView* backRtv = NULL;
    uint32_t w = 0, h = 0;
    RECT rect = {0, 0, 0, 0};
    int monitorIndex = -1;
    std::wstring deviceName;
    bool exclusive = false;      // 是否已进入独占全屏
    HRESULT lastPresentHr = S_OK;
    int occludedStreak = 0;
    bool needRebind = false;

    bool Create(ID3D11Device* dev, int monitorIndex, std::string* err, bool wantExclusive = true);
    bool SyncPosition(ID3D11Device* dev = NULL);         // 显示器排布变更时自动跟随眼镜屏新坐标，避免错位/黑屏
    bool RebindRayNeoIfNeeded(ID3D11Device* dev, bool wantExclusive = true, bool forceCheck = false);
    HRESULT Present(ID3D11DeviceContext* ctx, ID3D11Texture2D* src, bool vsync = true);
    void Destroy();
    bool IsValid() const { return hwnd && swap && backTex; }
};

extern const wchar_t* kDmOutputClass;
extern volatile LONG g_dmDisplayChanged;
