// dm_output.cpp
#include "dm_output.h"
#include "dm_log.h"
#include "../../ar_glasses_hid.h"
#include <tlhelp32.h>
#include <stdio.h>
#include <vector>

const wchar_t* kDmOutputClass = L"DmOutputWnd";
volatile LONG g_dmDisplayChanged = 0;
static bool g_rayneoSwitchedTo3D = false;

struct MonEntry { HMONITOR h; RECT r; std::wstring dev, name, id, edidName, edidPath; };

static void QueryMonEdid(const std::wstring& gdiDev, std::wstring* friendlyOut, std::wstring* pathOut) {
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || np == 0) return;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), NULL) != ERROR_SUCCESS) return;
    for (UINT32 i = 0; i < np; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME sn; ZeroMemory(&sn, sizeof(sn));
        sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        sn.header.size = sizeof(sn);
        sn.header.adapterId = paths[i].sourceInfo.adapterId;
        sn.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS) continue;
        if (_wcsicmp(sn.viewGdiDeviceName, gdiDev.c_str()) != 0) continue;

        DISPLAYCONFIG_TARGET_DEVICE_NAME tn; ZeroMemory(&tn, sizeof(tn));
        tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tn.header.size = sizeof(tn);
        tn.header.adapterId = paths[i].targetInfo.adapterId;
        tn.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS) {
            if (friendlyOut && tn.monitorFriendlyDeviceName[0]) *friendlyOut = tn.monitorFriendlyDeviceName;
            if (pathOut && tn.monitorDevicePath[0]) *pathOut = tn.monitorDevicePath;
        }
        break;
    }
}

static BOOL CALLBACK MonProc(HMONITOR hm, HDC, LPRECT, LPARAM lp) {
    auto* v = (std::vector<MonEntry>*)lp;
    MONITORINFOEXW mi; mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hm, &mi)) return TRUE;
    MonEntry e;
    e.h = hm;
    e.r = mi.rcMonitor;
    e.dev = mi.szDevice;
    DISPLAY_DEVICEW dd; ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0)) {
        e.name = dd.DeviceString;
        e.id = dd.DeviceID;
    }
    DISPLAY_DEVICEW ddIf; ZeroMemory(&ddIf, sizeof(ddIf)); ddIf.cb = sizeof(ddIf);
    if (EnumDisplayDevicesW(mi.szDevice, 0, &ddIf, 1)) {
        if (!e.id.empty()) e.id += L" ";
        e.id += ddIf.DeviceID;
    }
    QueryMonEdid(e.dev, &e.edidName, &e.edidPath);
    v->push_back(e);
    return TRUE;
}

static std::vector<MonEntry> EnumMons() {
    std::vector<MonEntry> v;
    EnumDisplayMonitors(NULL, NULL, MonProc, (LPARAM)&v);
    return v;
}

static std::wstring MonCombinedUpper(const MonEntry& e) {
    return arglasses::ToUpperW(e.name + L" " + e.id + L" " + e.dev + L" " + e.edidName + L" " + e.edidPath);
}

static bool IsCv10MonEntry(const MonEntry& e) {
    int w = e.r.right - e.r.left, h = e.r.bottom - e.r.top;
    std::wstring n = MonCombinedUpper(e);
    return n.find(L"HUAWEI") != std::wstring::npos || n.find(L"HWV") != std::wstring::npos ||
           n.find(L"AV03") != std::wstring::npos ||
           (w == 3200 && h == 1600) || (w == 1600 && h == 3200);
}

static bool IsArMonEntry(const MonEntry& e) {
    int w = e.r.right - e.r.left, h = e.r.bottom - e.r.top;
    if (!arglasses::IsPlausibleArResolution(w, h)) return false;
    std::wstring n = MonCombinedUpper(e);
    return arglasses::IsArMonitorId(n) || (w == 3840 && (h == 1080 || h == 1200));
}

bool DmIsArGlassesDisplay(arglasses::DeviceInfo* outInfo) {
    auto v = EnumMons();
    bool hasCv10Mon = false;
    bool hasArMon = false;
    for (size_t i = 0; i < v.size(); i++) {
        if (IsCv10MonEntry(v[i])) hasCv10Mon = true;
        if (IsArMonEntry(v[i])) hasArMon = true;
    }
    if (hasCv10Mon || arglasses::HasCv10HmdHid()) return false;
    arglasses::DeviceInfo info{};
    if (arglasses::FindConnectedDevice(&info)) {
        if (outInfo) *outInfo = info;
        return true;
    }
    if (hasArMon) {
        if (outInfo) {
            arglasses::DeviceInfo def{};
            def.brandName    = "AR";
            def.modelName    = "AR Glasses";
            def.displayNameW = L"AR 眼镜";
            def.fovTanHalfX  = 0.369f;
            def.fovTanHalfY  = 0.208f;
            *outInfo = def;
        }
        return true;
    }
    return false;
}

int DmFindGlassesMonitorIndex() {
    auto v = EnumMons();
    // 1) 优先匹配 CV10 头显（双设备同时接入时优先 CV10）
    for (size_t i = 0; i < v.size(); i++) {
        if (IsCv10MonEntry(v[i])) return (int)i;
    }
    // 2) 使用严格 arglasses::FindDisplay() 匹配已处于 3D SBS 模式的 AR 眼镜（避免误匹配竖屏/离线幽灵屏）
    arglasses::DisplayInfo adi = arglasses::FindDisplay();
    if (adi.found && adi.is3D) {
        for (size_t i = 0; i < v.size(); i++) {
            int w = v[i].r.right - v[i].r.left, h = v[i].r.bottom - v[i].r.top;
            if (_wcsicmp(v[i].dev.c_str(), adi.devName.c_str()) == 0 &&
                w == adi.w && h == adi.h) {
                return (int)i;
            }
        }
    }
    // 3) 兜底：匹配 AR EDID 且分辨率为 3840x1080/3840x1200
    for (size_t i = 0; i < v.size(); i++) {
        int w = v[i].r.right - v[i].r.left, h = v[i].r.bottom - v[i].r.top;
        if (w == 3840 && (h == 1080 || h == 1200) && arglasses::IsArMonitorId(MonCombinedUpper(v[i])))
            return (int)i;
    }
    for (size_t i = 0; i < v.size(); i++) {
        int w = v[i].r.right - v[i].r.left, h = v[i].r.bottom - v[i].r.top;
        if (w == 3840 && h == 1080)
            return (int)i;
    }
    return -1;
}

static bool IsSteamVrTakingOver() {
    wchar_t envBuf[32] = {0};
    if (GetEnvironmentVariableW(L"HWVR_KEEP_RAYNEO_3D", envBuf, 32) > 0 && _wtoi(envBuf) != 0)
        return true;
    if (GetEnvironmentVariableW(L"HWVR_STEAMVR_TAKEOVER", envBuf, 32) > 0 && _wtoi(envBuf) != 0)
        return true;
    HANDLE hs = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hs == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe; ZeroMemory(&pe, sizeof(pe)); pe.dwSize = sizeof(pe);
    bool vrAlive = false;
    if (Process32FirstW(hs, &pe)) do {
        if (!_wcsicmp(pe.szExeFile, L"vrserver.exe") || !_wcsicmp(pe.szExeFile, L"vrmonitor.exe")) {
            vrAlive = true;
            break;
        }
    } while (Process32NextW(hs, &pe));
    CloseHandle(hs);
    return vrAlive;
}

void DmRestoreRayNeoIfNeeded() {
    if (!g_rayneoSwitchedTo3D) return;
    g_rayneoSwitchedTo3D = false;
    if (IsSteamVrTakingOver()) {
        DmLog("AR 眼镜: SteamVR 接管或配置要求保持 3D，退出时不切回 2D");
        return;
    }
    if (!arglasses::IsConnected()) return;
    bool ok = arglasses::SetMode2D();
    DmLog("AR 眼镜: 退出桌面模式，恢复 1920x1080 2D 模式 -> %s", ok ? "成功" : "失败");
}

static LRESULT CALLBACK OutWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    // ★ 必须处理 WM_PAINT：否则更新区永远不合法，系统会不停投递 WM_PAINT，
    //   主循环的 PeekMessage 就会一直返回 TRUE，渲染代码一帧都跑不到（表现为整屏黑）。
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_DISPLAYCHANGE) {
        InterlockedExchange(&g_dmDisplayChanged, 1);
        return 0;
    }
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_NCHITTEST) return HTTRANSPARENT;   // 别挡鼠标
    return DefWindowProcW(h, m, w, l);
}

// 把眼镜那块屏（CV10 3200x1600）在 Windows 里启用为扩展显示器；
// 若未找到 CV10 且接入支持的多品牌 AR 眼镜，则自动切换至 3840x1080@60Hz 3D SBS 模式
bool DmEnableGlassesDisplay() {
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ALL_PATHS, &np, &nm) != ERROR_SUCCESS) return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ALL_PATHS, &np, paths.data(), &nm, modes.data(), NULL) != ERROR_SUCCESS) return false;
    paths.resize(np);
    modes.resize(nm);

    int cand = -1;
    for (UINT32 i = 0; i < np; i++) {
        if (paths[i].flags & DISPLAYCONFIG_PATH_ACTIVE) continue;
        DISPLAYCONFIG_TARGET_DEVICE_NAME tn; ZeroMemory(&tn, sizeof(tn));
        tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tn.header.size = sizeof(tn);
        tn.header.adapterId = paths[i].targetInfo.adapterId;
        tn.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&tn.header) != ERROR_SUCCESS) continue;
        if (!paths[i].targetInfo.targetAvailable) continue;
        std::wstring name = tn.monitorFriendlyDeviceName;
        std::wstring path = tn.monitorDevicePath;
        for (auto& c : name) c = towupper(c);
        for (auto& c : path) c = towupper(c);
        if (name.find(L"HUAWEI") != std::wstring::npos || path.find(L"HWV") != std::wstring::npos ||
            name.find(L"AV03") != std::wstring::npos) {
            cand = (int)i;
            break;
        }
    }
    if (cand < 0) {
        arglasses::DeviceInfo arInfo{};
        if (!arglasses::HasCv10HmdHid() && arglasses::FindConnectedDevice(&arInfo)) {
            arglasses::DisplayInfo cur = arglasses::FindDisplay();
            bool was3D = (cur.found && cur.is3D);
            DmLog("未找到 CV10，检测到 %s，正在切换至 3840x1080 3D SBS 模式…", arInfo.modelName);
            if (arglasses::Ensure3DDisplay(5500, &cur)) {
                if (!was3D) g_rayneoSwitchedTo3D = true;
                DmLog("%s 3D SBS 已就绪：%S (%dx%d@%dHz)",
                      arInfo.modelName, cur.devName.c_str(), cur.w, cur.h, cur.hz);
                return true;
            }
            DmLog("%s 切换 3840x1080 3D SBS 超时", arInfo.modelName);
        }
        return false;
    }

    // 主屏右边缘
    LONG right = 0;
    for (UINT32 i = 0; i < np; i++) {
        if (!(paths[i].flags & DISPLAYCONFIG_PATH_ACTIVE)) continue;
        UINT32 mi = paths[i].sourceInfo.modeInfoIdx;
        if (mi < nm && modes[mi].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
            LONG r = modes[mi].sourceMode.position.x + (LONG)modes[mi].sourceMode.width;
            if (r > right) right = r;
        }
    }

    // 目标首选模式（EDID 给的）
    DISPLAYCONFIG_TARGET_PREFERRED_MODE pref; ZeroMemory(&pref, sizeof(pref));
    pref.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_PREFERRED_MODE;
    pref.header.size = sizeof(pref);
    pref.header.adapterId = paths[cand].targetInfo.adapterId;
    pref.header.id = paths[cand].targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&pref.header) != ERROR_SUCCESS) return false;

    UINT32 srcIdx = (UINT32)modes.size();
    DISPLAYCONFIG_MODE_INFO sm; ZeroMemory(&sm, sizeof(sm));
    sm.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    sm.id = paths[cand].sourceInfo.id;
    sm.adapterId = paths[cand].sourceInfo.adapterId;
    sm.sourceMode.width = pref.targetMode.targetVideoSignalInfo.activeSize.cx;
    sm.sourceMode.height = pref.targetMode.targetVideoSignalInfo.activeSize.cy;
    sm.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
    sm.sourceMode.position.x = right;
    sm.sourceMode.position.y = 0;
    modes.push_back(sm);

    UINT32 tgtIdx = (UINT32)modes.size();
    DISPLAYCONFIG_MODE_INFO tm; ZeroMemory(&tm, sizeof(tm));
    tm.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
    tm.id = paths[cand].targetInfo.id;
    tm.adapterId = paths[cand].targetInfo.adapterId;
    tm.targetMode.targetVideoSignalInfo = pref.targetMode.targetVideoSignalInfo;
    modes.push_back(tm);

    paths[cand].sourceInfo.modeInfoIdx = srcIdx;
    paths[cand].targetInfo.modeInfoIdx = tgtIdx;
    paths[cand].sourceInfo.statusFlags = DISPLAYCONFIG_SOURCE_IN_USE;
    paths[cand].targetInfo.statusFlags = DISPLAYCONFIG_TARGET_IN_USE;
    paths[cand].flags |= DISPLAYCONFIG_PATH_ACTIVE;

    LONG r = SetDisplayConfig((UINT32)paths.size(), paths.data(), (UINT32)modes.size(), modes.data(),
                              SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    DmLog("启用眼镜显示器：SetDisplayConfig 返回 %ld（%ux%u @ %ld）", r,
          sm.sourceMode.width, sm.sourceMode.height, sm.sourceMode.position.x);
    return r == ERROR_SUCCESS;
}

bool DmOutput::Create(ID3D11Device* dev, int monitorIndex, std::string* err, bool wantExclusive) {
    Destroy();
    auto mons = EnumMons();
    if (mons.empty()) { if (err) *err = "没有显示器"; return false; }
    int idx = monitorIndex;
    if (idx < 0 || idx >= (int)mons.size()) idx = DmFindGlassesMonitorIndex();
    if (idx < 0) {
        // 眼镜屏被 SteamVR 直显关掉了（或 RayNeo 仍处于 2D 模式）→ 自动启用/切换后再试一次
        if (DmEnableGlassesDisplay()) {
            Sleep(1200);
            mons = EnumMons();
            idx = DmFindGlassesMonitorIndex();
        }
    }
    if (idx < 0 || idx >= (int)mons.size()) { if (err) *err = "找不到眼镜显示器（3200x1600 / 3840x1080）"; return false; }
    monitorIndex = idx;
    deviceName = mons[idx].dev;
    RECT r = mons[idx].r;
    rect = r;
    w = (uint32_t)(r.right - r.left);
    h = (uint32_t)(r.bottom - r.top);
    lastPresentHr = S_OK;
    occludedStreak = 0;
    needRebind = false;

    static bool clsReg = false;
    if (!clsReg) {
        WNDCLASSEXW wc = { sizeof(WNDCLASSEXW) };
        wc.lpfnWndProc = OutWndProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = NULL;
        wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        wc.lpszClassName = kDmOutputClass;
        RegisterClassExW(&wc);
        clsReg = true;
    }
    hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, kDmOutputClass,
                           L"XGlassDesktop Desktop", WS_POPUP | WS_VISIBLE,
                           r.left, r.top, (int)w, (int)h, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!hwnd) { if (err) *err = "创建输出窗口失败"; return false; }
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    SetWindowPos(hwnd, HWND_TOPMOST, r.left, r.top, (int)w, (int)h, SWP_NOACTIVATE | SWP_SHOWWINDOW);

    IDXGIDevice* dxdev = NULL;
    dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxdev);
    if (!dxdev) { if (err) *err = "取 IDXGIDevice 失败"; return false; }
    IDXGIAdapter* ad = NULL;
    dxdev->GetAdapter(&ad);
    dxdev->Release();
    IDXGIFactory2* fac = NULL;
    if (ad) { ad->GetParent(__uuidof(IDXGIFactory2), (void**)&fac); ad->Release(); }
    if (!fac) { if (err) *err = "取 IDXGIFactory2 失败"; return false; }

    DXGI_SWAP_CHAIN_DESC1 sd; ZeroMemory(&sd, sizeof(sd));
    sd.Width = w; sd.Height = h;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.Stereo = FALSE;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 3;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    HRESULT hr = fac->CreateSwapChainForHwnd(dev, hwnd, &sd, NULL, NULL, &swap);
    fac->Release();
    if (FAILED(hr)) {
        char b[80]; sprintf(b, "CreateSwapChainForHwnd 失败 0x%08lX", (unsigned long)hr);
        if (err) *err = b;
        return false;
    }
    // ★ 独占全屏：让 GPU 直接把我们的后备缓冲扫到这块屏上，绕过 DWM 合成。
    //   HMD 面板（尤其被厂商驱动接管过的）用窗口模式常常只显示黑底，独占全屏才是标准做法。
    exclusive = false;
    if (wantExclusive) {
        IDXGIAdapter* ad2 = NULL;
        IDXGIDevice* dx2 = NULL;
        dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dx2);
        if (dx2) { dx2->GetAdapter(&ad2); dx2->Release(); }
        if (ad2) {
            // 按设备名（\\.\DISPLAY3）找对应的 DXGI 输出
            MONITORINFOEXW mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
            GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
            IDXGIOutput* target = NULL;
            for (UINT i = 0; ; i++) {
                IDXGIOutput* o = NULL;
                if (ad2->EnumOutputs(i, &o) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_OUTPUT_DESC od; o->GetDesc(&od);
                if (wcscmp(od.DeviceName, mi.szDevice) == 0) { target = o; break; }
                o->Release();
            }
            ad2->Release();
            if (target) {
                HRESULT eh = swap->SetFullscreenState(TRUE, target);
                target->Release();
                exclusive = SUCCEEDED(eh);
                DmLog("独占全屏 -> hr=0x%08lX %s", (unsigned long)eh, exclusive ? "成功" : "失败，退回窗口模式");
            } else {
                DmLog("独占全屏 -> 找不到对应的 DXGI 输出，保持窗口模式");
            }
        }
    }
    if (FAILED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&backTex))) {
        if (err) *err = "取交换链后备缓冲失败";
        return false;
    }
    if (FAILED(dev->CreateRenderTargetView(backTex, NULL, &backRtv))) {
        if (err) *err = "建后备缓冲 RTV 失败";
        return false;
    }
    {
        RECT wr = {0,0,0,0}, cr = {0,0,0,0};
        GetWindowRect(hwnd, &wr);
        GetClientRect(hwnd, &cr);
        HMONITOR hm = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
        GetMonitorInfoW(hm, &mi);
        DmLog("窗口所在显示器=%S rect=(%ld,%ld)-(%ld,%ld) dpi=%.0f", mi.szDevice,
              mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom,
              (double)96.0);
        DmLog("输出：显示器 %S 目标=%ux%u @ (%d,%d) | 窗口=(%d,%d)-(%d,%d) 客户区=%dx%d visible=%d",
              mons[idx].name.c_str(), w, h, r.left, r.top,
              wr.left, wr.top, wr.right, wr.bottom,
              cr.right - cr.left, cr.bottom - cr.top, IsWindowVisible(hwnd) ? 1 : 0);
    }
    return true;
}

bool DmOutput::SyncPosition(ID3D11Device* dev) {
    if (!hwnd) return false;
    auto mons = EnumMons();
    int idx = -1;
    if (!deviceName.empty()) {
        for (size_t i = 0; i < mons.size(); i++) {
            if (_wcsicmp(mons[i].dev.c_str(), deviceName.c_str()) == 0) { idx = (int)i; break; }
        }
    }
    if (idx < 0) idx = DmFindGlassesMonitorIndex();
    if (idx < 0 || idx >= (int)mons.size()) return false;

    deviceName = mons[idx].dev;
    RECT mr = mons[idx].r;
    rect = mr;
    int mw = mr.right - mr.left;
    int mh = mr.bottom - mr.top;
    if (mw <= 0 || mh <= 0) return false;

    RECT wr = {0, 0, 0, 0};
    GetWindowRect(hwnd, &wr);
    bool moved = (wr.left != mr.left || wr.top != mr.top || (wr.right - wr.left) != mw || (wr.bottom - wr.top) != mh);
    bool resized = ((uint32_t)mw != w || (uint32_t)mh != h);
    if (moved) {
        SetWindowPos(hwnd, HWND_TOPMOST, mr.left, mr.top, mw, mh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        DmLog("输出窗口已跟随眼镜屏新排布：%S -> (%ld,%ld) %dx%d",
              deviceName.c_str(), mr.left, mr.top, mw, mh);
    }
    if (resized && swap && dev) {
        if (backRtv) { backRtv->Release(); backRtv = NULL; }
        if (backTex) { backTex->Release(); backTex = NULL; }
        HRESULT hr = swap->ResizeBuffers(0, (UINT)mw, (UINT)mh, DXGI_FORMAT_UNKNOWN, 0);
        if (SUCCEEDED(hr) && SUCCEEDED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&backTex))) {
            dev->CreateRenderTargetView(backTex, NULL, &backRtv);
            w = (uint32_t)mw;
            h = (uint32_t)mh;
            DmLog("输出交换链已重建尺寸：%ux%u", w, h);
        } else {
            DmLog("输出交换链 ResizeBuffers 失败 hr=0x%08lX", (unsigned long)hr);
        }
    }
    return moved || resized;
}

bool DmOutput::RebindRayNeoIfNeeded(ID3D11Device* dev, bool wantExclusive, bool forceCheck) {
    if (!dev) return false;
    arglasses::DeviceInfo arInfo{};
    if (!arglasses::FindConnectedDevice(&arInfo)) {
        // 眼镜已拔出：等待重新接入
        return false;
    }

    static ULONGLONG s_lastHid3DAttemptMs = 0;
    arglasses::DisplayInfo di = arglasses::FindDisplay();
    if (!di.found || !di.is3D) {
        ULONGLONG now = GetTickCount64();
        if (s_lastHid3DAttemptMs == 0 || (now - s_lastHid3DAttemptMs) >= 3500ULL) {
            s_lastHid3DAttemptMs = now;
            DmLog("AR 重连检测：检测到 %s HID 但当前非 3840x1080 3D 模式 (found=%d %dx%d)，发送 3D SBS 切换…",
                  arInfo.modelName, di.found ? 1 : 0, di.w, di.h);
            if (arglasses::Ensure3DDisplay(5500, &di) && di.found && di.is3D) {
                g_rayneoSwitchedTo3D = true;
                DmLog("%s 重连已切回 3840x1080 3D SBS：%S @ (%d,%d)",
                      arInfo.modelName, di.devName.c_str(), di.x, di.y);
            } else {
                DmLog("%s 重连切换 3D SBS 尚未就绪，稍后重试", arInfo.modelName);
                return false;
            }
        } else {
            return false;
        }
    }

    // 校验当前窗口 + 交换链是否确实位于 RayNeo 3840x1080 显示器且状态健康
    bool valid = IsValid();
    bool devMatch = (!deviceName.empty() && _wcsicmp(deviceName.c_str(), di.devName.c_str()) == 0);
    bool sizeMatch = (w == (uint32_t)di.w && h == (uint32_t)di.h);
    bool rectMatch = (rect.left == di.x && rect.top == di.y &&
                      rect.right == di.x + di.w && rect.bottom == di.y + di.h);
    bool wndMatch = false;
    if (hwnd && IsWindow(hwnd)) {
        RECT wr = {0, 0, 0, 0};
        if (GetWindowRect(hwnd, &wr)) {
            bool posOk = (wr.left == di.x && wr.top == di.y &&
                          wr.right == di.x + di.w && wr.bottom == di.y + di.h);
            HMONITOR hm = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFOEXW mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
            bool monOk = (hm && GetMonitorInfoW(hm, &mi) &&
                          _wcsicmp(mi.szDevice, di.devName.c_str()) == 0);
            wndMatch = posOk && monOk;
        }
    }
    bool presentBad = needRebind ||
                      lastPresentHr == DXGI_ERROR_DEVICE_REMOVED ||
                      lastPresentHr == DXGI_ERROR_DEVICE_RESET ||
                      lastPresentHr == DXGI_ERROR_INVALID_CALL ||
                      (lastPresentHr == DXGI_STATUS_OCCLUDED && occludedStreak >= 90);

    if (valid && devMatch && sizeMatch && rectMatch && wndMatch && !presentBad) {
        (void)forceCheck;
        return false;
    }

    DmLog("RayNeo 输出需要重绑：valid=%d devMatch=%d sizeMatch=%d rectMatch=%d wndMatch=%d presentBad=%d (hr=0x%08lX occ=%d)",
          valid ? 1 : 0, devMatch ? 1 : 0, sizeMatch ? 1 : 0, rectMatch ? 1 : 0,
          wndMatch ? 1 : 0, presentBad ? 1 : 0, (unsigned long)lastPresentHr, occludedStreak);

    // 查枚举列表里对应的 RayNeo 3840x1080 索引（刚切完 3D 时若 EnumMons 尚未同步，短等一次再查）
    int targetIdx = -1;
    for (int tries = 0; tries < 2 && targetIdx < 0; tries++) {
        auto mons = EnumMons();
        for (size_t i = 0; i < mons.size(); i++) {
            int mw = mons[i].r.right - mons[i].r.left;
            int mh = mons[i].r.bottom - mons[i].r.top;
            if (_wcsicmp(mons[i].dev.c_str(), di.devName.c_str()) == 0 && mw == di.w && mh == di.h) {
                targetIdx = (int)i;
                break;
            }
        }
        if (targetIdx < 0) targetIdx = DmFindGlassesMonitorIndex();
        if (targetIdx < 0 && tries == 0) Sleep(350);
    }
    if (targetIdx < 0) {
        DmLog("RayNeo 重绑失败：EnumMons 中暂未找到 %S (%dx%d)", di.devName.c_str(), di.w, di.h);
        return false;
    }

    // 优先彻底重建窗口 + 交换链 + RTV，清除热插拔残留的失效 DXGI Output 状态
    std::string err;
    if (Create(dev, targetIdx, &err, wantExclusive)) {
        DmLog("RayNeo 重连恢复成功：%ux%u @ (%ld,%ld) dev=%S",
              w, h, rect.left, rect.top, deviceName.c_str());
        return true;
    }

    // 若 Create 失败但已有窗口，退回尝试就地挪回坐标并 ResizeBuffers
    DmLog("RayNeo 重建输出失败（%s），尝试就地重定位", err.c_str());
    if (hwnd && IsWindow(hwnd)) {
        SetWindowPos(hwnd, HWND_TOPMOST, di.x, di.y, di.w, di.h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        deviceName = di.devName;
        rect = { di.x, di.y, di.x + di.w, di.y + di.h };
        if (swap) {
            if (backRtv) { backRtv->Release(); backRtv = NULL; }
            if (backTex) { backTex->Release(); backTex = NULL; }
            HRESULT rhr = swap->ResizeBuffers(0, (UINT)di.w, (UINT)di.h, DXGI_FORMAT_UNKNOWN, 0);
            if (SUCCEEDED(rhr) && SUCCEEDED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&backTex))) {
                dev->CreateRenderTargetView(backTex, NULL, &backRtv);
                w = (uint32_t)di.w;
                h = (uint32_t)di.h;
                lastPresentHr = S_OK;
                occludedStreak = 0;
                needRebind = false;
                DmLog("RayNeo 重连恢复成功（就地 ResizeBuffers）：%ux%u @ (%ld,%ld)", w, h, rect.left, rect.top);
                return true;
            }
        }
    }
    return false;
}

HRESULT DmOutput::Present(ID3D11DeviceContext* ctx, ID3D11Texture2D* src, bool vsync) {
    if (!swap || !backTex || !src) return E_FAIL;
    ctx->CopyResource(backTex, src);
    HRESULT hr = swap->Present(vsync ? 1 : 0, 0);   // 跟显示器刷新（90Hz / 60Hz）
    lastPresentHr = hr;
    if (hr == DXGI_STATUS_OCCLUDED) {
        occludedStreak++;
        if (occludedStreak == 90) {
            needRebind = true;
            DmLog("Present 持续处于 DXGI_STATUS_OCCLUDED (%d 帧)，标记输出恢复", occludedStreak);
        }
    } else if (SUCCEEDED(hr)) {
        occludedStreak = 0;
    }
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_INVALID_CALL) {
        needRebind = true;
    }
    static int n = 0;
    static int errLogged = 0;
    if (n == 0) {
        DmLog("Present #0 hr=0x%08lX", (unsigned long)hr);
    } else if (FAILED(hr) && (errLogged++ < 5 || (errLogged % 120) == 0)) {
        DmLog("Present #%d 异常 hr=0x%08lX", n, (unsigned long)hr);
    }
    n++;
    return hr;
}

void DmOutput::Destroy() {
    if (swap && exclusive) { swap->SetFullscreenState(FALSE, NULL); exclusive = false; }
    if (backRtv) { backRtv->Release(); backRtv = NULL; }
    if (backTex) { backTex->Release(); backTex = NULL; }
    if (swap) { swap->Release(); swap = NULL; }
    if (hwnd) { DestroyWindow(hwnd); hwnd = NULL; }
    deviceName.clear();
    w = h = 0;
    rect = {0, 0, 0, 0};
    lastPresentHr = S_OK;
    occludedStreak = 0;
    needRebind = false;
}
