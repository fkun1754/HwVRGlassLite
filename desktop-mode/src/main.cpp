// main.cpp —— 华为 VR Glass 桌面模式（独立渲染，不启动 SteamVR）
// 输出：在眼镜那块 3200x1600 屏上开全屏窗口，左半/右半各画一只眼
// 头姿：6DoF 套件 IMU（3DoF 旋转；没有平移数据）
// 功能：桌面镜像 / 跟随与悬停 / 曲面 / 透明度 / 背景 / SBS 3D / 热键 / HUD
#include <windows.h>
#include <mmsystem.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <math.h>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include "dm_log.h"
#include "dm_math.h"
#include "dm_settings.h"
#include "dm_gfx.h"
#include "dm_capture.h"
#include "dm_scene.h"
#include "dm_hud.h"
#include "dm_hotkeys.h"
#include "dm_ui_settings.h"
#include "dm_imu.h"
#include "dm_hmdpose.h"
#include "dm_fusion.h"
#include "dm_oneeuro.h"
#include <wbemidl.h>
#include <pdh.h>
#include <pdhmsg.h>
#include "dm_output.h"
#include "dm_cam.h"
#include "dm_recorder.h"
#include "dm_pose.h"
#include "dm_hand.h"
#include "dm_6dof.h"
#include "dm_cf20.h"
#include "dm_handtrack.h"
#include "dm_ctrlmesh.h"
#include "../../ctrl_telemetry.h"

static const float kPi = 3.14159265358979f;
static bool g_oeResetReq = false;      // 姿态归零时同步复位 1€ 滤波器
static inline float Rad(float d) { return d * kPi / 180.0f; }

static DmSettings g_st;
static DmSettings g_visSt;        // 流式平滑后的渲染参数（90Hz 插值，拖拽滑条无阶梯感）
static bool       g_visInit = false;
static DmScene    g_scene;
static DmHotkeys  g_hk;
static DmGfx      g_gfx;
static DmOutput   g_out;
static const int kMaxScreens = 4;
static DmCapture  g_caps[kMaxScreens];
static int        g_capCount = 0;
static std::wstring g_monTopoSig;
static ULONGLONG  g_lastTopoCheck = 0;
static ULONGLONG  g_capRetryAt = 0;
static std::map<std::wstring, int> g_monS3d;   // 每块桌面独立的 3D 模式（key=大写设备名）
struct MonPan { float x = 0.0f, y = 0.0f; };
static std::map<std::wstring, MonPan> g_monPan;     // 每块桌面独立的同平面拖动偏移
static std::map<std::wstring, MonPan> g_visMonPan;  // 90Hz 流式插值后的每屏拖动偏移
static std::map<std::wstring, float>  g_monScale;   // 每块桌面独立的滚轮缩放倍率（默认 1.0）
static std::map<std::wstring, float>  g_visMonScale;// 90Hz 流式插值后的每屏缩放倍率
static std::map<std::wstring, float>  g_monDist;    // 每块桌面独立的距离偏移（米，默认 0.0）
static std::map<std::wstring, float>  g_visMonDist; // 90Hz 流式插值后的每屏距离偏移
static ULONGLONG  g_monLayoutDirtyAt = 0;

static void MarkMonitorLayoutDirty() {
    g_monLayoutDirtyAt = GetTickCount64() + 500;
}

static void SaveMonitorLayout() {
    std::wstring ini = DmIniPath();
    std::vector<std::wstring> keys;
    auto addKey = [&](const std::wstring& k) {
        for (size_t i = 0; i < keys.size(); i++) if (keys[i] == k) return;
        keys.push_back(k);
    };
    for (auto& kv : g_monPan)   addKey(kv.first);
    for (auto& kv : g_monScale) addKey(kv.first);
    for (auto& kv : g_monDist)  addKey(kv.first);
    WritePrivateProfileStringW(L"monitor_layout", NULL, NULL, ini.c_str());
    wchar_t cntBuf[32]; swprintf(cntBuf, 32, L"%d", (int)keys.size());
    WritePrivateProfileStringW(L"monitor_layout", L"count", cntBuf, ini.c_str());
    for (size_t i = 0; i < keys.size(); i++) {
        const std::wstring& k = keys[i];
        MonPan mp;
        auto itP = g_monPan.find(k);
        if (itP != g_monPan.end()) mp = itP->second;
        float sc = 1.0f;
        auto itS = g_monScale.find(k);
        if (itS != g_monScale.end() && itS->second > 0.05f) sc = itS->second;
        float dOff = 0.0f;
        auto itD = g_monDist.find(k);
        if (itD != g_monDist.end()) dOff = itD->second;
        wchar_t kDev[32], kVal[32], vBuf[128];
        swprintf(kDev, 32, L"dev%d", (int)i);
        swprintf(kVal, 32, L"val%d", (int)i);
        swprintf(vBuf, 128, L"%.4f,%.4f,%.4f,%.4f", mp.x, mp.y, sc, dOff);
        WritePrivateProfileStringW(L"monitor_layout", kDev, k.c_str(), ini.c_str());
        WritePrivateProfileStringW(L"monitor_layout", kVal, vBuf, ini.c_str());
    }
    g_monLayoutDirtyAt = 0;
}

static void LoadMonitorLayout() {
    std::wstring ini = DmIniPath();
    int cnt = GetPrivateProfileIntW(L"monitor_layout", L"count", 0, ini.c_str());
    if (cnt <= 0 || cnt > 32) return;
    g_monPan.clear();
    g_visMonPan.clear();
    g_monScale.clear();
    g_visMonScale.clear();
    g_monDist.clear();
    g_visMonDist.clear();
    int loaded = 0;
    for (int i = 0; i < cnt; i++) {
        wchar_t kDev[32], kVal[32], devBuf[128] = {0}, valBuf[128] = {0};
        swprintf(kDev, 32, L"dev%d", i);
        swprintf(kVal, 32, L"val%d", i);
        GetPrivateProfileStringW(L"monitor_layout", kDev, L"", devBuf, 128, ini.c_str());
        GetPrivateProfileStringW(L"monitor_layout", kVal, L"", valBuf, 128, ini.c_str());
        if (!devBuf[0] || !valBuf[0]) continue;
        float px = 0.0f, py = 0.0f, sc = 1.0f, dOff = 0.0f;
        int nRead = swscanf(valBuf, L"%f,%f,%f,%f", &px, &py, &sc, &dOff);
        if (nRead >= 2) {
            std::wstring key = devBuf;
            for (size_t j = 0; j < key.size(); j++) key[j] = (wchar_t)towupper(key[j]);
            if (fabsf(px) > 0.0005f || fabsf(py) > 0.0005f) {
                MonPan mp{ px, Clampf(py, -4.0f, 4.0f) };
                g_monPan[key] = mp;
                g_visMonPan[key] = mp;
            }
            if (sc >= 0.35f && sc <= 3.0f && fabsf(sc - 1.0f) > 0.001f) {
                g_monScale[key] = sc;
                g_visMonScale[key] = sc;
            }
            if (nRead >= 4 && fabsf(dOff) > 0.001f) {
                dOff = Clampf(dOff, -1.2f, 2.2f);
                g_monDist[key] = dOff;
                g_visMonDist[key] = dOff;
            }
            loaded++;
        }
    }
    if (loaded > 0) DmLog("Loaded %d saved monitor layout entries", loaded);
}
static std::wstring g_anchorDev;                    // 主锚点屏幕（固定在弧面 0 位，增减多屏不移动原有排布）
static std::map<std::wstring, RECT> g_lastWinRects; // 上次记录的 Windows 显示器矩形（检测排布变化并跟随）
static bool       g_multiModeActive = false;
static bool       g_multiForceHover = false;
static DmRecorder g_rec;
static bool       g_screenshotReq = false;

// 低级鼠标钩子：1) 任意位置按住修饰键左键拖动/滚轮缩放当前鼠标所在屏幕 2) 禁止鼠标滑入眼镜屏
static HHOOK      g_mouseHook = NULL;
static bool       g_llDragging = false;
static POINT      g_llAnchor = {0, 0};
static LONG       g_llDragDx = 0;
static LONG       g_llDragDy = 0;
static LONG       g_llWheelDelta = 0;
static std::wstring g_llDragTargetDev;
static std::wstring g_llWheelTargetDev;
static ULONGLONG  g_lastGlassesPushAt = 0;
static volatile ULONGLONG g_lastPhysMouseAt = 0;   // PC physical mouse last activity (priority > headset)
static ULONGLONG  g_gazeLastMoveAt = 0;
static float      g_gazeLastU = -1.0f, g_gazeLastV = -1.0f;
static int        g_gazeLastScreen = -1;
static float      g_gazeReticleAlpha = 0.0f;
static float      g_lastSlotArc[kMaxScreens] = {0};
static float      g_lastSlotY[kMaxScreens]   = {0};
static float      g_lastSlotHW[kMaxScreens]  = {0};
static float      g_lastSlotHH[kMaxScreens]  = {0};
static int        g_lastAnchorIdx = 0;
static RECT       g_glassesRect = {0, 0, 0, 0};
static bool       g_glassesRectValid = false;
static std::vector<RECT> g_safeRects;          // 所有非眼镜屏的物理矩形，用于精准挡回鼠标

static std::wstring MonKeyUpper(const std::wstring& dev) {
    std::wstring s = dev;
    for (size_t i = 0; i < s.size(); i++) s[i] = (wchar_t)towupper(s[i]);
    return s;
}
static int GetMonS3d(const std::wstring& dev) {
    if (dev.empty()) return 0;
    auto it = g_monS3d.find(MonKeyUpper(dev));
    return (it != g_monS3d.end()) ? it->second : 0;
}
static std::wstring GetCursorTargetDevice() {
    POINT pt;
    if (GetCursorPos(&pt)) {
        HMONITOR hm = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
        if (hm && GetMonitorInfoW(hm, &mi)) {
            for (int i = 0; i < g_capCount && i < kMaxScreens; i++) {
                if (_wcsicmp(g_caps[i].device.c_str(), mi.szDevice) == 0)
                    return g_caps[i].device;
            }
        }
    }
    return (g_capCount > 0) ? g_caps[0].device : L"";
}
static bool DragModsPressed() {
    int m = g_st.dragMods;
    if (m == 0) return false;
    if ((m & DMK_CTRL)  && !(GetAsyncKeyState(VK_CONTROL) & 0x8000)) return false;
    if ((m & DMK_ALT)   && !(GetAsyncKeyState(VK_MENU)    & 0x8000)) return false;
    if ((m & DMK_SHIFT) && !(GetAsyncKeyState(VK_SHIFT)   & 0x8000)) return false;
    if ((m & DMK_WIN)   && !((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000)) return false;
    return true;
}
static void RefreshGlassesRect() {
    g_safeRects.clear();
    auto mons = DmEnumMonitors(g_out.deviceName);
    for (size_t i = 0; i < mons.size(); i++) g_safeRects.push_back(mons[i].rect);

    g_glassesRectValid = false;
    if (g_out.IsValid() && g_out.hwnd) {
        HMONITOR hm = MonitorFromWindow(g_out.hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
        if (hm && GetMonitorInfoW(hm, &mi) &&
            (g_out.deviceName.empty() || _wcsicmp(mi.szDevice, g_out.deviceName.c_str()) == 0)) {
            g_glassesRect = mi.rcMonitor;
            g_glassesRectValid = (g_glassesRect.right > g_glassesRect.left && g_glassesRect.bottom > g_glassesRect.top);
        }
        if (!g_glassesRectValid && GetWindowRect(g_out.hwnd, &g_glassesRect)) {
            g_glassesRectValid = (g_glassesRect.right > g_glassesRect.left && g_glassesRect.bottom > g_glassesRect.top);
        }
    }
}
static POINT ClampToSafeMonitor(POINT pt) {
    if (g_safeRects.empty()) return pt;
    POINT best = pt;
    long long bestD2 = -1;
    for (size_t i = 0; i < g_safeRects.size(); i++) {
        const RECT& r = g_safeRects[i];
        LONG x0 = r.left + 2, x1 = r.right - 3;
        LONG y0 = r.top  + 2, y1 = r.bottom - 3;
        if (x1 < x0) { x0 = r.left; x1 = r.right - 1; }
        if (y1 < y0) { y0 = r.top;  y1 = r.bottom - 1; }
        LONG cx = (pt.x < x0) ? x0 : ((pt.x > x1) ? x1 : pt.x);
        LONG cy = (pt.y < y0) ? y0 : ((pt.y > y1) ? y1 : pt.y);
        long long dx = (long long)pt.x - cx;
        long long dy = (long long)pt.y - cy;
        long long d2 = dx * dx + dy * dy;
        if (bestD2 < 0 || d2 < bestD2) {
            bestD2 = d2;
            best.x = cx; best.y = cy;
        }
    }
    return best;
}
static LRESULT CALLBACK LowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && lParam) {
        const MSLLHOOKSTRUCT* ms = (const MSLLHOOKSTRUCT*)lParam;
        if ((ms->flags & LLMHF_INJECTED) == 0 &&
            (wParam == WM_MOUSEMOVE || wParam == WM_LBUTTONDOWN || wParam == WM_RBUTTONDOWN ||
             wParam == WM_MBUTTONDOWN || wParam == WM_MOUSEWHEEL || wParam == WM_MOUSEHWHEEL)) {
            g_lastPhysMouseAt = GetTickCount64();
        }
        if (!(ms->flags & LLMHF_INJECTED)) {
            if (wParam == WM_LBUTTONDOWN) {
                if (DragModsPressed()) {
                    g_llDragging = true;
                    g_llAnchor = ms->pt;
                    g_llDragTargetDev = GetCursorTargetDevice();
                    return 1;   // 吞掉左键按下，不触发实际点击
                }
            } else if (wParam == WM_LBUTTONUP) {
                if (g_llDragging) {
                    g_llDragging = false;
                    return 1;   // 吞掉左键抬起，不触发实际点击
                }
            } else if (wParam == WM_MOUSEWHEEL) {
                if (DragModsPressed()) {
                    short delta = (short)HIWORD(ms->mouseData);
                    if (delta != 0) {
                        g_llWheelTargetDev = GetCursorTargetDevice();
                        InterlockedExchangeAdd(&g_llWheelDelta, (LONG)delta);
                    }
                    return 1;   // 吞掉滚轮事件，仅用于缩放鼠标所在虚拟屏幕
                }
            } else if (wParam == WM_MOUSEMOVE) {
                if (g_llDragging) {
                    if (!DragModsPressed()) {
                        g_llDragging = false;
                    } else {
                        InterlockedExchangeAdd(&g_llDragDx, ms->pt.x - g_llAnchor.x);
                        InterlockedExchangeAdd(&g_llDragDy, ms->pt.y - g_llAnchor.y);
                        return 1;   // 冻结光标在原地不动
                    }
                }
                // 眼镜屏强硬鼠标隔离墙：任何试图进入眼镜扩展屏的光标直接拉回最近的安全非眼镜屏边界
                if (g_st.keepMouseOut && g_glassesRectValid) {
                    if (ms->pt.x >= g_glassesRect.left && ms->pt.x < g_glassesRect.right &&
                        ms->pt.y >= g_glassesRect.top  && ms->pt.y < g_glassesRect.bottom) {
                        POINT safe = ClampToSafeMonitor(ms->pt);
                        SetCursorPos(safe.x, safe.y);
                        return 1;
                    }
                }
            }
        }
    }
    return CallNextHookEx(g_mouseHook, nCode, wParam, lParam);
}
#define g_cap (g_caps[0])

static std::wstring BuildMonTopoSig(const std::vector<DmMonitorInfo>& mons) {
    std::wstring s;
    wchar_t b[128];
    for (size_t i = 0; i < mons.size(); i++) {
        swprintf(b, 128, L"%ls:%ux%u@%ld,%ld;", mons[i].device.c_str(),
                 mons[i].w, mons[i].h, mons[i].rect.left, mons[i].rect.top);
        s += b;
    }
    return s;
}

static std::vector<std::wstring> ParseSelectedMonitors(const wchar_t* raw) {
    std::vector<std::wstring> out;
    if (!raw || !raw[0]) return out;
    std::wstring cur;
    for (const wchar_t* p = raw; *p; p++) {
        if (*p == L'|' || *p == L',' || *p == L';') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else {
            cur += *p;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

static void ToastShow(const std::wstring& s, int ms = 1600);
static Quat g_headRot;
static Vec3 g_headPos;

static void SyncCaptureMonitors(bool forceRestart) {
    if (!g_gfx.dev || !g_gfx.ctx) return;
    auto mons = DmEnumMonitors(g_out.deviceName);
    g_monTopoSig = BuildMonTopoSig(mons);
    if (mons.empty()) {
        for (int i = 0; i < kMaxScreens; i++) g_caps[i].Stop();
        g_capCount = 0;
        return;
    }

    // 检测 Windows 显示器排布变化：位置变更时同步更新矩形并清除旧手动偏移，使 VR 排布实时跟随 Windows
    bool winLayoutChanged = false;
    for (size_t i = 0; i < mons.size(); i++) {
        std::wstring key = MonKeyUpper(mons[i].device);
        auto it = g_lastWinRects.find(key);
        if (it != g_lastWinRects.end()) {
            const RECT& pr = it->second;
            const RECT& nr = mons[i].rect;
            if (pr.left != nr.left || pr.top != nr.top || pr.right != nr.right || pr.bottom != nr.bottom) {
                winLayoutChanged = true;
            }
        }
        g_lastWinRects[key] = mons[i].rect;
    }
    if (winLayoutChanged) {
        g_monPan.clear();
        g_visMonPan.clear();
        DmLog("Windows 显示器排布变更，已同步更新 VR 多屏位置");
    }

    // 解析目标显示列表（优先 selectedMonitors 多选，空则兼容单屏 monitorDevice / monitorIndex）
    std::vector<std::wstring> wantDevs = ParseSelectedMonitors(g_st.selectedMonitors);
    if (wantDevs.empty() && g_st.monitorDevice[0]) {
        wantDevs.push_back(g_st.monitorDevice);
    }

    std::vector<int> targetIdx;
    if (!wantDevs.empty()) {
        // 按显示器列表顺序保留所有在线且被勾选的屏幕（最多 kMaxScreens 块）
        for (size_t i = 0; i < mons.size() && (int)targetIdx.size() < kMaxScreens; i++) {
            for (size_t j = 0; j < wantDevs.size(); j++) {
                if (_wcsicmp(mons[i].device.c_str(), wantDevs[j].c_str()) == 0) {
                    targetIdx.push_back((int)i);
                    break;
                }
            }
        }
    }
    if (targetIdx.empty()) {
        int fallback = (g_st.monitorIndex >= 0 && g_st.monitorIndex < (int)mons.size()) ? g_st.monitorIndex : 0;
        targetIdx.push_back(fallback);
    }

    // 若当前槽位与目标完全一致且无槽位需要重启，则仅刷新物理矩形（零闪烁，立即跟随 Windows 排布变化）
    bool same = (!forceRestart && g_capCount == (int)targetIdx.size());
    if (same) {
        for (int i = 0; i < g_capCount; i++) {
            const DmMonitorInfo& m = mons[targetIdx[i]];
            if (!g_caps[i].started || g_caps[i].needRestart ||
                _wcsicmp(g_caps[i].device.c_str(), m.device.c_str()) != 0 ||
                g_caps[i].monW != m.w || g_caps[i].monH != m.h) {
                same = false;
                break;
            }
        }
    }
    if (same) {
        for (int i = 0; i < g_capCount; i++) {
            g_caps[i].rect = mons[targetIdx[i]].rect;
        }
        RefreshGlassesRect();
        return;
    }

    for (int i = 0; i < kMaxScreens; i++) g_caps[i].Stop();
    g_capCount = 0;
    for (size_t i = 0; i < targetIdx.size() && g_capCount < kMaxScreens; i++) {
        int mi = targetIdx[i];
        std::string capErr;
        if (g_caps[g_capCount].Start(g_gfx.dev, g_gfx.ctx, mi, mons[mi].device, g_out.deviceName, &capErr)) {
            g_capCount++;
        } else {
            DmLog("多屏采集：启动 %S 失败：%s", mons[mi].device.c_str(), capErr.c_str());
        }
    }
    if (g_capCount < (int)targetIdx.size()) {
        // 某些新挂载的虚拟屏或切屏瞬间（hr=0x80070005）可能尚未就绪，400ms 后自动重试
        g_capRetryAt = GetTickCount64() + 400;
    } else {
        g_capRetryAt = 0;
    }
    if (g_capCount > 0) {
        g_st.monitorIndex = g_caps[0].index;
        wcsncpy(g_st.monitorDevice, g_caps[0].device.c_str(), 63);
        g_st.monitorDevice[63] = 0;
        DmLog("多屏采集已就绪：共 %d 块屏幕（目标 %d 块）", g_capCount, (int)targetIdx.size());
    } else if (!mons.empty()) {
        // 安全兜底：勾选的虚拟屏/副屏拔除或切屏瞬态失败时，自动回退采集第 1 块可用主屏，并继续重试
        std::string capErr;
        if (g_caps[0].Start(g_gfx.dev, g_gfx.ctx, 0, mons[0].device, g_out.deviceName, &capErr)) {
            g_capCount = 1;
            g_st.monitorIndex = g_caps[0].index;
            wcsncpy(g_st.monitorDevice, g_caps[0].device.c_str(), 63);
            g_st.monitorDevice[63] = 0;
            DmLog("多屏采集回退到可用主屏：%S", mons[0].device.c_str());
        } else {
            DmLog("多屏采集回退主屏也失败（将自动重试）：%s", capErr.c_str());
            g_capRetryAt = GetTickCount64() + 400;
        }
    }
    RefreshGlassesRect();
    // 保持主锚点屏幕稳定：单屏时记录当前屏为锚点；多屏时若锚点仍在当前列表中则保持不变，绝不挪动原有排布
    {
        bool anchorPresent = false;
        for (int i = 0; i < g_capCount && i < kMaxScreens; i++) {
            if (!g_anchorDev.empty() && _wcsicmp(g_caps[i].device.c_str(), g_anchorDev.c_str()) == 0) {
                anchorPresent = true; break;
            }
        }
        if (!anchorPresent && g_capCount > 0) {
            g_anchorDev = g_caps[0].device;
        }
        bool nowMulti = (g_capCount > 1);
        if (nowMulti && !g_multiModeActive) {
            g_multiModeActive = true;
            g_multiForceHover = true;
            // 无缝锁定当前已渲染位置，避免关闭头部跟随时画面跳变
            if (g_scene.shown.pos.x != 0.0f || g_scene.shown.pos.y != 0.0f || g_scene.shown.pos.z != 0.0f) {
                g_scene.hover = g_scene.shown;
                g_scene.hoverValid = true;
                g_scene.followingMotion = false;
            }
            if (g_st.followMode != 0) {
                ToastShow(L"多屏模式：已自动关闭头部跟随（锁定当前位置）");
            }
            DmLog("进入多屏模式（%d 屏）：自动关闭头部跟随（无缝悬停锁定）", g_capCount);
        } else if (!nowMulti && g_multiModeActive) {
            g_multiModeActive = false;
            g_multiForceHover = false;
            DmLog("退出多屏模式：恢复用户头部跟随设置（followMode=%d）", g_st.followMode);
        }
    }
}

// 始终保持头显屏位于所有安全屏最右侧底角外边缘，避免阻挡鼠标在任意普通/虚拟屏之间移动
static void DmPushGlassesToOuterEdge(bool force) {
    ULONGLONG now = GetTickCount64();
    if (!force && now - g_lastGlassesPushAt < 1500) return;
    struct DevInfo { std::wstring dev; DEVMODEW dm; bool isGlasses; };
    std::vector<DevInfo> all;
    DISPLAY_DEVICEW dd; ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &dd, 0); i++) {
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) { ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd); continue; }
        DEVMODEW dm; ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm)) { ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd); continue; }
        DevInfo info;
        info.dev = dd.DeviceName;
        info.dm = dm;
        info.isGlasses = (!g_out.deviceName.empty() && _wcsicmp(dd.DeviceName, g_out.deviceName.c_str()) == 0) ||
                         ((dm.dmPelsWidth == 3200 && dm.dmPelsHeight == 1600) || (dm.dmPelsWidth == 1600 && dm.dmPelsHeight == 3200));
        all.push_back(info);
        ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd);
    }
    int glassesIdx = -1, rightMostIdx = -1;
    LONG maxX = -1000000;
    for (size_t i = 0; i < all.size(); i++) {
        if (all[i].isGlasses) { glassesIdx = (int)i; continue; }
        LONG r = all[i].dm.dmPosition.x + (LONG)all[i].dm.dmPelsWidth;
        if (rightMostIdx < 0 || r > maxX) { maxX = r; rightMostIdx = (int)i; }
    }
    if (glassesIdx < 0 || rightMostIdx < 0) return;
    LONG gx = maxX;
    LONG gy = all[rightMostIdx].dm.dmPosition.y + (LONG)all[rightMostIdx].dm.dmPelsHeight - 16;
    if (labs(all[glassesIdx].dm.dmPosition.x - gx) <= 4 && labs(all[glassesIdx].dm.dmPosition.y - gy) <= 4) return;
    g_lastGlassesPushAt = now;
    all[glassesIdx].dm.dmPosition.x = gx;
    all[glassesIdx].dm.dmPosition.y = gy;
    all[glassesIdx].dm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT;
    ChangeDisplaySettingsExW(all[glassesIdx].dev.c_str(), &all[glassesIdx].dm, NULL, CDS_UPDATEREGISTRY | CDS_NORESET, NULL);
    ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL);
    if (g_out.IsValid()) g_out.SyncPosition(g_gfx.dev);
    RefreshGlassesRect();
    DmLog("已将头显屏移至最外边缘 (%ld, %ld)，避免影响鼠标移动", gx, gy);
}

static DmHud      g_hud;
static DmToast    g_toast;
static DmImu      g_imu;
static DmCam      g_cam;
static Dm6Dof     g_6dof;
static DmCf20        g_cf20;
static bool          g_rightIsCf20   = false;
static DmCtrlRawPose g_cf20Pose{};
static bool          g_cf20Active    = false;
static bool          g_useCf20Ray    = false;
static bool          g_prevCf20Any   = false;
static DmCtrlMesh    g_ctrlMesh;
static bool          g_cf20PrevTrig  = false;
static bool          g_cf20PrevPad   = false;
static bool          g_cf20PrevBack  = false;
static bool          g_cf20PrevVolUp = false;
static bool          g_cf20PrevVolDn = false;
static bool          g_cf20PrevHome  = false;
static bool          g_cf20VolUpNow  = false;
static bool          g_cf20VolDnNow  = false;
static DmHandTrack           g_handTrack;
static bool                  g_handTrackTried = false;
static DmHandSkeleton        g_handSkels[2];
static bool                  g_handSkelsValid = false;
static std::vector<uint8_t>  g_handCamBuf;
static uint32_t              g_handCamSeq = 0;
static DmPoseProvider        g_pose;
static DmHandInteractor      g_hand;
static DmHandInputDispatcher g_handDisp;
static bool       g_6dofBaseInit = false;
static float      g_6dofBaseYaw  = 0.0f;
static bool       g_6dofRecenterReq = false;
static uint32_t   g_prevCtrlBtns    = 0;
static bool       g_prevCtrlTrig    = false;
static bool       g_prevCtrlAny[2]  = { false, false };
static ULONGLONG  g_ctrlHomeDownAt  = 0;
static bool       g_ctrlHomeFired   = false;
static ULONGLONG  g_ctrlMenuDownAt  = 0;
static bool       g_ctrlMenuLongFired = false;
static int        g_grabActiveSlot  = -1;
static bool       g_grabOffValid    = false;
static float      g_grabOffX        = 0.0f;
static float      g_grabOffY        = 0.0f;
static float      g_grabDistRef     = 2.0f;
static Dm6DofState g_prev6DofState = DM_6DOF_STOPPED;
static DmScreenGeom g_frameGeoms[kMaxScreens];
static int        g_frameGeomCount = 0;
static DmRay      g_handRay;
static DmScreenHit g_handHit;
static int        g_handActiveCtrl = -1;
static int        g_prevBgMode   = 1;
static int        g_prevVenvMode = 1;
static ULONGLONG  g_camStartTick = 0;
static bool       g_camErrToasted = false;

static bool  g_quit = false;
static DmHmdPose g_hmdPose;
volatile LONG g_poseZeroReq = 0;
volatile LONG g_calReq = 0;   // 自动标定请求
static HANDLE g_parentProc = NULL;   // 启动本程序的客户端进程（用于随客户端退出）
static ULONGLONG g_rangeHintUntil = 0;   // 触发范围提示（拖动滑条后显示 2 秒）
static float     g_lastRangeDeg  = -1.0f;
static ULONGLONG g_suppressAutoZeroUntil = 0;   // 该时间点前不自动归零（改设置期间）
static Quat  g_headRawRot;       // IMU 原始无滤波朝向（供透视 3DoF ATW 零延迟配准）
static bool  g_headValid = false;

static std::wstring g_toastText;
static std::wstring g_toastShown;
static ULONGLONG    g_toastUntil = 0;
static bool g_settingsDirty = false;
static ULONGLONG g_lastSave = 0;
static ULONGLONG g_ignoreReloadUntil = 0;
static FILETIME g_iniStamp = {0, 0};

static ID3D11ShaderResourceView* g_panoSrv = NULL;
static std::wstring g_panoLoaded;

// 统计
static double g_renderFps = 0, g_capFps = 0;
static double g_frameMs = 0;
static bool   g_scanWarned = false;
static uint64_t g_frameCount = 0;
static ULONGLONG g_fpsT0 = 0;
static uint32_t g_fpsFrames = 0;
static uint32_t g_capFramesStat = 0;
static bool g_screenHidden = false;
static float g_savedOpacity = 1.0f;

static std::wstring Fmt(const wchar_t* f, ...) {
    wchar_t buf[1024];
    va_list ap; va_start(ap, f);
    vswprintf(buf, 1024, f, ap);
    va_end(ap);
    return std::wstring(buf);
}

static void ToastShow(const std::wstring& s, int ms) {
    g_toastText = s;
    g_toastUntil = GetTickCount64() + ms;
}

static void Announce(const wchar_t* name, float v, const wchar_t* unit) {
    ToastShow(Fmt(L"%ls：%.2f%ls", name, v, unit));
}

static void MarkDirty() { g_settingsDirty = true; }

static void SaveNow() {
    if (!g_settingsDirty) return;
    g_settingsDirty = false;
    g_lastSave = GetTickCount64();
    DmSettingsSave(&g_st);
    g_ignoreReloadUntil = g_lastSave + 900;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(DmIniPath().c_str(), GetFileExInfoStandard, &fa))
        g_iniStamp = fa.ftLastWriteTime;
}

static void ReloadPanorama();
static void SyncPassthroughCam();
static void Sync6DofBackend();

// ---------------------------------------------------------------- 动作
static void OpenSettingsWindow();
static void UiApplied();

static void UiApplied() {
    int failList[32], failCount = 0;
    g_hk.Install(g_st, failList, &failCount);
    Sync6DofBackend();
    SyncPassthroughCam();
    g_hand.SetMode((DmHandMode)g_st.handMode);
    if (g_st.handMode == 0) g_handDisp.ReleaseHeldButtons();
    DmLog("配置窗口：已应用并保存");
}
static void OpenSettingsWindow() { DmUiToggleSettings(&g_st, UiApplied); }

// 在屏幕平面上画一圈线框：半径 = tan(触发角) × 距离（= 该角度在屏幕平面上的落点）
static void DmBuildRangeRing(const DmPose& plane, float radius, float thick,
                             std::vector<DmVert>* out) {
    out->clear();
    const int N = 96;
    M4 R = M4FromQuat(plane.rot);
    Vec3 X = XformDir(R, Vec3(1, 0, 0));
    Vec3 Y = XformDir(R, Vec3(0, 1, 0));
    auto P = [&](float a, float rr) {
        return plane.pos + X * (cosf(a) * rr) + Y * (sinf(a) * rr);
    };
    for (int i = 0; i < N; i++) {
        float a0 = (float)i / N * 6.2831853f;
        float a1 = (float)(i + 1) / N * 6.2831853f;
        Vec3 in0 = P(a0, radius - thick), out0 = P(a0, radius + thick);
        Vec3 in1 = P(a1, radius - thick), out1 = P(a1, radius + thick);
        auto v = [](const Vec3& p) { DmVert d; d.x = p.x; d.y = p.y; d.z = p.z; d.u = 0; d.v = 0; return d; };
        DmVert a = v(in0), b = v(out0), c = v(in1), e = v(out1);
        out->push_back(a); out->push_back(b); out->push_back(c);
        out->push_back(c); out->push_back(b); out->push_back(e);
    }
}

static void FireAction(int a, bool fast) {
    DmLog("动作触发 a=%d fast=%d", a, (int)fast);
    const float panStep = fast ? g_st.panStepFast : g_st.panStep;
    switch (a) {
    case DM_A_RECENTER:
        g_6dofRecenterReq = true;
        g_cf20.Recenter(g_pose.Head().rot);
        g_scene.Recenter(Vec3(0, 0, 0), g_headRot);
        ToastShow(L"桌面已回中");
        break;
    case DM_A_PAN_UP: case DM_A_PAN_DOWN: case DM_A_PAN_LEFT: case DM_A_PAN_RIGHT: {
        // 步长随距离缩放：远处也看得见（原来固定 5cm，6 米处只有 0.5°，几乎看不出）
        float step = panStep * (g_st.distance > 0.1f ? g_st.distance * 0.5f : 1.0f);
        float dx = 0, dy = 0;
        if (a == DM_A_PAN_UP)    dy = -step;
        if (a == DM_A_PAN_DOWN)  dy =  step;
        if (a == DM_A_PAN_LEFT)  dx = -step;
        if (a == DM_A_PAN_RIGHT) dx =  step;
        if (g_capCount > 1) {
            std::wstring dev = GetCursorTargetDevice();
            if (!dev.empty()) {
                MonPan& mp = g_monPan[MonKeyUpper(dev)];
                mp.x += dx;
                mp.y = Clampf(mp.y - dy, -4.0f, 4.0f);
                MarkMonitorLayoutDirty();
                ToastShow(Fmt(L"单屏平移 %.2f / %.2f 米", mp.x, mp.y));
            }
        } else {
            g_scene.Pan(dx, dy, g_st);
            // 与面板按钮完全等价：写回配置并落盘
            g_st.panX = g_scene.panX; g_st.panY = g_scene.panY;
            DmSettingsSave(&g_st);
            ToastShow(Fmt(L"平移 %.2f / %.2f 米", g_scene.panX, g_scene.panY));
        }
        break;
    }
    case DM_A_ZOOM_IN:
        g_st.scale = Clampf(g_st.scale * g_st.zoomStep, 1.0f, 10.0f);
        Announce(L"缩放", g_st.scale, L"x"); MarkDirty(); break;
    case DM_A_ZOOM_OUT:
        g_st.scale = Clampf(g_st.scale / g_st.zoomStep, 1.0f, 10.0f);
        Announce(L"缩放", g_st.scale, L"x"); MarkDirty(); break;
    case DM_A_CURV_UP:
        g_st.curvature = Clampf(g_st.curvature + 5.0f, 0.0f, 100.0f);
        Announce(L"曲面", g_st.curvature, L"%"); MarkDirty(); break;
    case DM_A_CURV_DOWN:
        g_st.curvature = Clampf(g_st.curvature - 5.0f, 0.0f, 100.0f);
        Announce(L"曲面", g_st.curvature, L"%"); MarkDirty(); break;
    case DM_A_DIST_FAR: case DM_A_DIST_NEAR: {
        float dir = (a == DM_A_DIST_FAR) ? 1.0f : -1.0f;
        float stepD = fast ? 0.4f : 0.15f;
        g_st.distance = Clampf(g_st.distance + dir * stepD, 1.2f, 3.5f);
        MarkDirty();
        Announce(L"距离", g_st.distance, L"m");
        break;
    }
    case DM_A_S3D_CYCLE: {
        // 3D 合成遵循「指哪改哪」：优先作用于当前手柄/头瞄射线指向的屏幕，否则作用于鼠标所在屏幕
        std::wstring dev;
        if (g_st.handMode != 0 && g_handHit.hit && g_handHit.screenIdx >= 0 && g_handHit.screenIdx < g_capCount) {
            dev = g_caps[g_handHit.screenIdx].device;
        }
        if (dev.empty()) dev = GetCursorTargetDevice();
        int cur = GetMonS3d(dev);
        int m = (cur + 1) % 4;
        if (!dev.empty()) g_monS3d[MonKeyUpper(dev)] = m;
        g_st.sbsMode = m;
        const wchar_t* nm[4] = { L"关闭（2D）", L"左右（半宽）", L"左右（全宽）", L"上下" };
        if (g_capCount > 1 && !dev.empty()) {
            int slotNo = 1;
            for (int i = 0; i < g_capCount; i++) {
                if (_wcsicmp(g_caps[i].device.c_str(), dev.c_str()) == 0) { slotNo = i + 1; break; }
            }
            ToastShow(Fmt(L"屏幕%d 3D 模式：%ls", slotNo, nm[m]));
        } else {
            ToastShow(Fmt(L"3D 模式：%ls", nm[m]));
        }
        MarkDirty();
        break;
    }
    case DM_A_TOGGLE_HOVER:
        if (g_multiForceHover) {
            g_multiForceHover = false;
            g_st.followMode = 1;
        } else {
            g_st.followMode = g_st.followMode ? 0 : 1;
        }
        g_scene.ToggleMode(Vec3(0, 0, 0), g_headRot, g_st);
        ToastShow(g_st.followMode ? L"模式：跟随（只跟随平移）" : L"模式：悬停（世界锁定）");
        MarkDirty();
        break;
    case DM_A_TOGGLE_HUD:
        if (g_st.hudPanel || g_st.hudKeys) { g_st.hudPanel = 0; g_st.hudKeys = 0; ToastShow(L"HUD 已隐藏"); }
        else { g_st.hudPanel = 1; g_st.hudKeys = 1; ToastShow(L"HUD 已显示"); }
        MarkDirty();
        break;
    case DM_A_OPACITY_UP:
        if (g_screenHidden) { g_screenHidden = false; g_st.opacity = g_savedOpacity; }
        g_st.opacity = Clampf(g_st.opacity + g_st.opacityStep, 0.1f, 1.0f);
        Announce(L"透明度", g_st.opacity, L""); MarkDirty(); break;
    case DM_A_OPACITY_DOWN:
        g_st.opacity = Clampf(g_st.opacity - g_st.opacityStep, 0.1f, 1.0f);
        Announce(L"透明度", g_st.opacity, L""); MarkDirty(); break;
    case DM_A_TOGGLE_SCREEN:
        if (!g_screenHidden) { g_savedOpacity = g_st.opacity; g_screenHidden = true; ToastShow(L"桌面已隐藏"); }
        else { g_screenHidden = false; ToastShow(L"桌面已显示"); }
        break;
    case DM_A_BG_CYCLE:
        // 仅在「双目透视」与「上次使用的背景」之间来回切换
        if (g_st.bgMode != 3) {
            g_prevBgMode = g_st.bgMode;
            g_prevVenvMode = g_st.venvMode;
            g_st.lastBgMode = g_st.bgMode;
            g_st.lastVenvMode = g_st.venvMode;
            g_st.bgMode = 3;
            ToastShow(L"背景：摄像头透视（双目）");
        } else {
            int restoreBg = (g_prevBgMode != 3) ? g_prevBgMode
                          : ((g_st.lastBgMode != 3) ? g_st.lastBgMode : 1);
            int restoreVenv = (g_prevBgMode != 3) ? g_prevVenvMode : g_st.lastVenvMode;
            g_st.bgMode = restoreBg;
            g_st.venvMode = restoreVenv;
            if (restoreBg == 2) ToastShow(L"背景：纯黑背景");
            else if (restoreBg == 1) ToastShow(L"背景：程序化天空");
            else if (restoreVenv == 2) ToastShow(L"背景：全景图");
            else if (restoreVenv == 3) ToastShow(L"背景：天空盒");
            else ToastShow(L"背景：虚拟环境");
        }
        ReloadPanorama();
        SyncPassthroughCam();
        MarkDirty();
        SaveNow();
        break;
    case DM_A_ZERODOF:      // 窗口锁定跟随（3DOF 基底 + 窗口延迟跟头）
        g_st.followMode = g_st.followMode ? 0 : 1;
        ToastShow(Fmt(L"窗口跟随：%ls", g_st.followMode ? L"开（延迟锁定头部）" : L"关（停在原地）"));
        MarkDirty();
        break;
    case DM_A_LENS_MODE:
        g_st.lensMode = g_st.lensMode ? 0 : 1;
        ToastShow(Fmt(L"畸变：%ls", g_st.lensMode ? L"官方多项式" : L"关闭"));
        MarkDirty();
        break;
    case DM_A_LENS_IN:
        // 微调整体倍率（官方模型下 = 缩放，旧模型下 = k1）
        g_st.lensZoom = Clampf(g_st.lensZoom * 1.02f, 0.5f, 2.0f);
        ToastShow(Fmt(L"画面缩放 %.3f", g_st.lensZoom));
        MarkDirty();
        break;
    case DM_A_LENS_OUT:
        g_st.lensZoom = Clampf(g_st.lensZoom / 1.02f, 0.5f, 2.0f);
        ToastShow(Fmt(L"画面缩放 %.3f", g_st.lensZoom));
        MarkDirty();
        break;
    case DM_A_EYE_ROLL_CYCLE: {
        // 4 种组合，用来确定面板物理朝向（官方是单块面板，通常是两眼同向）
        int stage = 0;
        if (g_st.rollLeft < 0 && g_st.rollRight < 0) stage = 1;
        else if (g_st.rollLeft > 0 && g_st.rollRight > 0) stage = 2;
        else if (g_st.rollLeft < 0 && g_st.rollRight > 0) stage = 3;
        switch (stage) {
        case 0: g_st.rollLeft = 90;  g_st.rollRight = 90;  break;
        case 1: g_st.rollLeft = -90; g_st.rollRight = 90;  break;
        case 2: g_st.rollLeft = 90;  g_st.rollRight = -90; break;
        case 3: g_st.rollLeft = -90; g_st.rollRight = -90; break;
        }
        ToastShow(Fmt(L"两眼朝向：左 %.0f° 右 %.0f°", g_st.rollLeft, g_st.rollRight));
        MarkDirty();
        break;
    }
    case DM_A_IMU_SOURCE:
        g_st.imuSource = g_st.imuSource ? 0 : 1;
        if (g_st.imuSource == 1) { g_imu.Stop(); g_hmdPose.Start(); }
        else { g_hmdPose.Stop(); g_imu.Start(); }
        ToastShow(g_st.imuSource == 1 ? L"姿态源：官方 getRawPose" : L"姿态源：自研 3DoF（HID 陀螺）");
        MarkDirty();
        break;
    case DM_A_AUTOCAL: {
        extern volatile LONG g_calReq;
        g_calReq = 1;
        ToastShow(L"自动标定：6 秒内请左右转头");
        break;
    }
    case DM_A_MONITOR_CYCLE: {
        auto mons = DmEnumMonitors(g_out.deviceName);
        if (mons.empty()) {
            ToastShow(L"未检测到可投影的显示器");
            break;
        }
        int cur = -1;
        for (size_t i = 0; i < mons.size(); i++) {
            if (!g_cap.device.empty() && _wcsicmp(mons[i].device.c_str(), g_cap.device.c_str()) == 0) {
                cur = (int)i; break;
            }
        }
        if (cur < 0) cur = (g_st.monitorIndex >= 0 && g_st.monitorIndex < (int)mons.size()) ? g_st.monitorIndex : 0;
        if (mons.size() == 1) {
            ToastShow(Fmt(L"仅 1 块可用屏幕：%ux%u", mons[0].w, mons[0].h));
            break;
        }
        int next = (cur + 1) % (int)mons.size();
        g_st.monitorIndex = next;
        wcsncpy(g_st.monitorDevice, mons[next].device.c_str(), 63);
        g_st.monitorDevice[63] = 0;
        wcsncpy(g_st.selectedMonitors, mons[next].device.c_str(), 255);
        g_st.selectedMonitors[255] = 0;
        SyncCaptureMonitors(true);
        if (g_capCount > 0) {
            std::wstring label = mons[next].primary ? L"主屏" : (mons[next].name.empty() ? L"副屏" : mons[next].name);
            ToastShow(Fmt(L"屏幕 %d/%d（%ls）%ux%u", next + 1, (int)mons.size(), label.c_str(), mons[next].w, mons[next].h), 2200);
            MarkDirty();
            SaveNow();
        } else {
            ToastShow(L"切换屏幕失败，详见日志", 2200);
        }
        break;
    }
    case DM_A_TOGGLE_PASSTHROUGH:
        if (g_st.bgMode != 3) {
            g_prevBgMode = g_st.bgMode;
            g_prevVenvMode = g_st.venvMode;
            g_st.lastBgMode = g_st.bgMode;
            g_st.lastVenvMode = g_st.venvMode;
            g_st.bgMode = 3;
            SyncPassthroughCam();
            ToastShow(L"透视模式：开启（双目摄像头）", 2000);
        } else {
            int restoreBg = (g_prevBgMode != 3) ? g_prevBgMode
                          : ((g_st.lastBgMode != 3) ? g_st.lastBgMode : 1);
            int restoreVenv = (g_prevBgMode != 3) ? g_prevVenvMode : g_st.lastVenvMode;
            g_st.bgMode = restoreBg;
            g_st.venvMode = restoreVenv;
            SyncPassthroughCam();
            ReloadPanorama();
            ToastShow(L"透视模式：关闭", 1800);
        }
        MarkDirty();
        SaveNow();
        break;
    case DM_A_REZERO:
        g_imu.RequestRecalibrate();
        g_6dofRecenterReq = true;
        { extern volatile LONG g_poseZeroReq; g_poseZeroReq = 1; }
        ToastShow(L"头动归零：保持不动 0.8 秒");
        break;
    case DM_A_EXIT:
        ToastShow(L"退出桌面模式");
        g_quit = true;
        break;
    default:
        break;
    }
}

static void FireCtrlBindAction(int code) {
    switch (code) {
    case 1: FireAction(DM_A_S3D_CYCLE, false); break;
    case 2: FireAction(DM_A_BG_CYCLE, false); break;
    case 3: FireAction(DM_A_RECENTER, false); break;
    case 5: FireAction(DM_A_TOGGLE_SCREEN, false); break;
    case 6: FireAction(DM_A_TOGGLE_HOVER, false); break;
    case 8:
        keybd_event(VK_VOLUME_UP, 0, 0, 0);
        keybd_event(VK_VOLUME_UP, 0, KEYEVENTF_KEYUP, 0);
        break;
    case 9:
        keybd_event(VK_VOLUME_DOWN, 0, 0, 0);
        keybd_event(VK_VOLUME_DOWN, 0, KEYEVENTF_KEYUP, 0);
        break;
    default: break;
    }
}

static std::string WideToAsciiStr(const wchar_t* w) {
    std::string out;
    if (!w) return out;
    for (const wchar_t* p = w; *p; p++) {
        if (*p >= 32 && *p < 127) out.push_back((char)*p);
    }
    return out;
}

static bool ComputeRayCylHit(const DmRay& ray, const DmPose& cylPose,
                             float distM, float curvPct, float* outArc, float* outY) {
    if (!ray.valid) return false;
    M4 RT = Transpose(M4FromQuat(cylPose.rot));
    Vec3 oL = XformDir(RT, ray.origin - cylPose.pos);
    Vec3 dL = XformDir(RT, ray.dir);
    double ox = oL.x, oy = oL.y, oz = oL.z;
    double dx = dL.x, dy = dL.y, dz = dL.z;
    double d = (distM >= 0.5f) ? (double)distM : 2.0;
    double c = (curvPct < 0.0f) ? 0.0 : ((curvPct > 100.0f) ? 1.0 : (double)curvPct * 0.01);
    if (c <= 0.002) {
        if (fabs(dz) < 1e-6) return false;
        double t = -oz / dz;
        if (t <= 0.05 || t > 30.0) return false;
        *outArc = (float)(ox + dx * t);
        *outY   = (float)(oy + dy * t);
        return true;
    }
    double Rc = d / c;
    double ozc = oz - Rc;
    double A = dx * dx + dz * dz;
    double B = 2.0 * (ox * dx + ozc * dz);
    double C = ox * ox + ozc * ozc - Rc * Rc;
    double disc = B * B - 4.0 * A * C;
    if (A < 1e-10 || disc < 0.0) return false;
    double sq = sqrt(disc);
    double roots[2] = { (-B - sq) / (2.0 * A), (-B + sq) / (2.0 * A) };
    if (roots[0] > roots[1]) { double tmp = roots[0]; roots[0] = roots[1]; roots[1] = tmp; }
    for (int ri = 0; ri < 2; ri++) {
        double t = roots[ri];
        if (t <= 0.05 || t > 30.0) continue;
        double hx = ox + dx * t;
        double hy = oy + dy * t;
        double hz = oz + dz * t;
        double ang = atan2(hx, Rc - hz);
        *outArc = (float)(ang * Rc);
        *outY   = (float)hy;
        return true;
    }
    return false;
}

static std::wstring DmCf20ScanIniPath() {
    std::wstring ini = DmIniPath();
    size_t p = ini.find_last_of(L"\\/");
    std::wstring dir = (p == std::wstring::npos) ? L"." : ini.substr(0, p);
    return dir + L"\\cf20_scan.ini";
}

// ---------------------------------------------------------------- 全景图与透视摄像头 / 6DoF 后端协调
static void On6DofRawCameraFrame(const uint8_t* data, long len, void* user) {
    DmCam* cam = (DmCam*)user;
    if (cam) cam->PushExternalFrame(data, len);
}

static void SyncPassthroughCam() {
    // 3DoF 裸机（无 6DoF 套件双目摄像头）下：头瞄模式不启动摄像头/ONNX 手部追踪，直接用头瞄+键盘确认零开销工作
    const bool has6DofCam = g_6dof.OwnsCamera() || Dm6Dof::HasHardware();
    bool needHandTrack = (g_st.handMode == DM_HAND_HEAD_GAZE) && has6DofCam;
    bool needCam = (g_st.bgMode == 3) || needHandTrack;
    if (needCam) {
        if (g_6dof.OwnsCamera()) {
            // 6DoF 活跃或正在初始化：共享 VR6DOF.dll 的 BufferCB 帧流，避免 UVC 独占冲突
            g_6dof.SetFrameTapCallback(On6DofRawCameraFrame, &g_cam);
            if (!g_cam.started || !g_cam.IsExternalMode()) {
                g_camStartTick = GetTickCount64();
                g_camErrToasted = false;
                g_cam.StartExternal();
            }
        } else {
            // 6DoF 未启用或不可用：保留原有 DirectShow 直连 UVC 采集路径
            g_6dof.SetFrameTapCallback(NULL, NULL);
            if (!g_cam.started || g_cam.IsExternalMode()) {
                g_camStartTick = GetTickCount64();
                g_camErrToasted = false;
                g_cam.Start();
            }
        }
    } else {
        g_6dof.SetFrameTapCallback(NULL, NULL);
        if (g_cam.started) {
            g_cam.Stop();
            g_cam.ReleaseGpu();
        }
        g_camErrToasted = false;
    }
    // 光学手部追踪按需启停：头手交互（头瞄+手势）或裸手射线模式开启时加载 ONNX 模型，关闭时零 CPU/内存占用
    if (needHandTrack) {
        if (!g_handTrack.IsAvailable() && !g_handTrackTried) {
            g_handTrackTried = true;
            if (!g_handTrack.Start()) {
                ToastShow(L"手部追踪未就绪（缺少 models\\onnxruntime.dll 或手部模型）", 3600);
            }
        }
    } else {
        if (g_handTrack.IsAvailable()) {
            g_handTrack.Stop();
        }
        g_handTrackTried = false;
        g_handSkelsValid = false;
        g_handSkels[0].valid = false;
        g_handSkels[1].valid = false;
    }
}

static void Sync6DofBackend() {
    bool want6Dof = (g_st.imuEnabled != 0);
    if (want6Dof) {
        Dm6DofState st = g_6dof.State();
        if (st == DM_6DOF_STOPPED) {
            // 若此前 DmCam 正以直连模式持有 UVC，必须先释放再启动 VR6DOF.dll
            if (g_cam.started && !g_cam.IsExternalMode()) {
                g_cam.Stop();
            }
            g_6dofBaseInit = false;
            g_6dofRecenterReq = true;
            g_6dof.Start(true);
            g_pose.SetOwnsUvcCamera(g_6dof.OwnsCamera());
            g_prev6DofState = g_6dof.State();
            SyncPassthroughCam();
        }
    } else {
        if (g_6dof.State() != DM_6DOF_STOPPED) {
            g_6dof.Stop();
            g_pose.ClearControllers();
            g_pose.SetOwnsUvcCamera(false);
            g_6dofBaseInit = false;
            g_prev6DofState = DM_6DOF_STOPPED;
            SyncPassthroughCam();
        }
    }
}

static void ReloadPanorama() {
    if (g_st.bgMode == 2 || g_st.bgMode == 3) return;
    if (g_st.bgMode == 0 && g_st.venvMode == 3 && wcsstr(g_st.panoPath, L"black360") != NULL) return;
    std::wstring want;
    if (g_st.bgMode == 0 && g_st.venvMode == 3)
        want = L"C:/Program/HwPCVR Assistant/pcCastScreen/Texture/skybox1.dds";
    else if (g_st.bgMode == 0 && g_st.venvMode == 2 && g_st.panoPath[0])
        want = g_st.panoPath;
    if (want.empty() || want == g_panoLoaded) return;

    if (g_panoSrv) { g_gfx.ReleaseSrv(g_panoSrv); g_panoSrv = NULL; }
    std::string err;
    g_panoSrv = (g_st.venvMode == 3) ? g_gfx.TexFromDDS(want, &err)
                                     : g_gfx.TexFromFileWic(want, &err);
    if (!g_panoSrv) DmLog("全景图载入失败：%s", err.c_str());
    else DmLog("全景图已载入（%s）", g_st.venvMode == 3 ? "官方 skybox1.dds" : "自定义图片");
    g_panoLoaded = g_panoSrv ? want : L"";
}

// ---------------------------------------------------------------- 设置热重载
static void CheckSettingsFile() {
    if (GetTickCount64() < g_ignoreReloadUntil) return;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(DmIniPath().c_str(), GetFileExInfoStandard, &fa)) return;
    if (CompareFileTime(&fa.ftLastWriteTime, &g_iniStamp) == 0) return;
    g_iniStamp = fa.ftLastWriteTime;

    // 优先处理纯录制/截屏/蓝牙扫描命令并直接返回，绝不重载布局或覆盖原有排布
    {
        wchar_t quickCmd[64] = {0};
        GetPrivateProfileStringW(L"debug", L"cmd", L"", quickCmd, 64, DmIniPath().c_str());
        if (!_wcsicmp(quickCmd, L"cf20_scan")) {
            g_cf20.WriteScanReportIni(DmCf20ScanIniPath());
            WritePrivateProfileStringW(L"debug", L"cmd", L"", DmIniPath().c_str());
            g_ignoreReloadUntil = GetTickCount64() + 300;
            return;
        }
        if (!_wcsicmp(quickCmd, L"screenshot") || !_wcsicmp(quickCmd, L"rec_toggle") ||
            !_wcsicmp(quickCmd, L"rec_start")  || !_wcsicmp(quickCmd, L"rec_stop")) {
            wchar_t dirBuf[MAX_PATH] = {0};
            GetPrivateProfileStringW(L"capture", L"dir", L"", dirBuf, MAX_PATH, DmIniPath().c_str());
            g_rec.cfg.outDir     = dirBuf;
            g_rec.cfg.quality    = GetPrivateProfileIntW(L"capture", L"quality", 1, DmIniPath().c_str());
            g_rec.cfg.viewMode   = GetPrivateProfileIntW(L"capture", L"view", 0, DmIniPath().c_str());
            g_rec.cfg.aspectMode = GetPrivateProfileIntW(L"capture", L"aspect", 0, DmIniPath().c_str());
            g_rec.cfg.audioMode  = GetPrivateProfileIntW(L"capture", L"audio", 1, DmIniPath().c_str());
            if (!_wcsicmp(quickCmd, L"screenshot")) {
                g_screenshotReq = true;
            } else {
                bool wantStart = (!_wcsicmp(quickCmd, L"rec_start")) || (!_wcsicmp(quickCmd, L"rec_toggle") && !g_rec.recording);
                if (wantStart && !g_rec.recording) {
                    std::wstring err;
                    if (g_rec.StartRecording(g_gfx.eyeW ? g_gfx.eyeW : 1600, g_gfx.eyeH ? g_gfx.eyeH : 1600, DmExeDir(), &err)) {
                        DmWriteInt(L"capture", L"recording", 1, DmIniPath());
                        DmWriteStr(L"capture", L"last_file", g_rec.lastFile, DmIniPath());
                        ToastShow(L"● 眼镜视角录屏已开始", 2200);
                    } else {
                        DmWriteInt(L"capture", L"recording", 0, DmIniPath());
                        ToastShow(err.empty() ? L"录屏启动失败" : err, 2600);
                    }
                } else if (!wantStart && g_rec.recording) {
                    g_rec.StopRecording();
                    DmWriteInt(L"capture", L"recording", 0, DmIniPath());
                    DmWriteStr(L"capture", L"last_file", g_rec.lastFile, DmIniPath());
                    ToastShow(L"录屏已保存", 2400);
                }
            }
            WritePrivateProfileStringW(L"debug", L"cmd", L"", DmIniPath().c_str());
            g_ignoreReloadUntil = GetTickCount64() + 300;
            return;
        }
    }

    DmSettings ns;
    DmSettingsLoad(&ns);
    bool monChanged = (_wcsicmp(ns.selectedMonitors, g_st.selectedMonitors) != 0);
    if (!monChanged && !ns.selectedMonitors[0]) {
        if (ns.monitorDevice[0]) monChanged = (_wcsicmp(ns.monitorDevice, g_cap.device.c_str()) != 0);
        else monChanged = (ns.monitorIndex != g_cap.index);
    }
    bool hkChanged = (memcmp(ns.hk, g_st.hk, sizeof(g_st.hk)) != 0);
    bool panoChanged = (wcscmp(ns.panoPath, g_st.panoPath) != 0) || ns.venvMode != g_st.venvMode || ns.bgMode != g_st.bgMode;
    bool fovChanged = (ns.fovTanX != g_st.fovTanX) || (ns.ipdMm != g_st.ipdMm);
    bool modeChanged = (ns.followMode != g_st.followMode);
    bool s3dChanged  = (ns.sbsMode != g_st.sbsMode);
    bool imuChanged = (ns.imuMap != g_st.imuMap) || (ns.gyroScale != g_st.gyroScale) || (ns.accelScale != g_st.accelScale);
    bool dofChanged = (ns.dofMode != g_st.dofMode) || (ns.imuEnabled != g_st.imuEnabled);
    bool handChanged = (ns.handMode != g_st.handMode);
    g_st = ns;
    g_st.opacity = g_screenHidden ? g_savedOpacity : g_st.opacity;

    if (s3dChanged) {
        std::wstring dev = GetCursorTargetDevice();
        if (!dev.empty()) g_monS3d[MonKeyUpper(dev)] = g_st.sbsMode;
    }

    if (hkChanged) {
        int fail[32], nf = 0;
        g_hk.Install(g_st, fail, &nf);
    }
    if (monChanged && g_gfx.dev) {
        SyncCaptureMonitors(false);
    } else if (g_capCount > 0 && !g_cap.device.empty()) {
        g_st.monitorIndex = g_cap.index;
        wcsncpy(g_st.monitorDevice, g_cap.device.c_str(), 63);
        g_st.monitorDevice[63] = 0;
    }
    if (panoChanged) {
        if (g_st.bgMode != 3) {
            g_prevBgMode = g_st.bgMode; g_prevVenvMode = g_st.venvMode;
            g_st.lastBgMode = g_st.bgMode; g_st.lastVenvMode = g_st.venvMode;
        } else {
            g_prevBgMode = g_st.lastBgMode; g_prevVenvMode = g_st.lastVenvMode;
        }
        g_panoLoaded.clear();
        ReloadPanorama();
        SyncPassthroughCam();
    }
    if (imuChanged) { g_imu.gyroScale = g_st.gyroScale; g_imu.accelScale = g_st.accelScale; g_imu.mapMode = g_st.imuMap; }
    if (dofChanged) {
        if (g_st.imuEnabled) {
            if (g_st.imuSource == 1) { g_imu.Stop(); g_hmdPose.Start(); }
            else { g_hmdPose.Stop(); g_imu.Start(); }
        }
        Sync6DofBackend();
    }
    if (handChanged) {
        g_hand.SetMode((DmHandMode)g_st.handMode);
        if (g_st.handMode == 0) g_handDisp.ReleaseHeldButtons();
        SyncPassthroughCam();
    }
    g_cf20.SetTargetMac(WideToAsciiStr(g_st.cf20TargetMac));
    if (modeChanged) g_scene.ToggleMode(Vec3(0, 0, 0), g_headRot, g_st);
    // 仅改参数时不要动窗口位姿（否则每次改设置画面都会"跳一下"，看着像自动归零）
    g_suppressAutoZeroUntil = GetTickCount64() + 3000;
    (void)fovChanged;
    // 控制面板下发的一次性命令：执行后立即清空，避免重复触发
    {
        wchar_t cmd[64] = {0};
        GetPrivateProfileStringW(L"debug", L"cmd", L"", cmd, 64, DmIniPath().c_str());
        if (cmd[0]) {
            if (!_wcsicmp(cmd, L"rezero")) {
                extern volatile LONG g_poseZeroReq;
                g_poseZeroReq = 1;
                g_6dofRecenterReq = true;
                g_scene.Recenter(Vec3(0, 0, 0), Quat());
                ToastShow(L"定位已重置（桌面已回到正前方）");
                DmLog("面板命令：定位重置并回中");
            } else if (!_wcsicmp(cmd, L"screenshot")) {
                wchar_t dirBuf[MAX_PATH] = {0};
                GetPrivateProfileStringW(L"capture", L"dir", L"", dirBuf, MAX_PATH, DmIniPath().c_str());
                g_rec.cfg.outDir     = dirBuf;
                g_rec.cfg.quality    = GetPrivateProfileIntW(L"capture", L"quality", 1, DmIniPath().c_str());
                g_rec.cfg.viewMode   = GetPrivateProfileIntW(L"capture", L"view", 0, DmIniPath().c_str());
                g_rec.cfg.aspectMode = GetPrivateProfileIntW(L"capture", L"aspect", 0, DmIniPath().c_str());
                g_rec.cfg.audioMode  = GetPrivateProfileIntW(L"capture", L"audio", 1, DmIniPath().c_str());
                g_screenshotReq = true;
            } else if (!_wcsicmp(cmd, L"rec_toggle") || !_wcsicmp(cmd, L"rec_start") || !_wcsicmp(cmd, L"rec_stop")) {
                bool wantStart = (!_wcsicmp(cmd, L"rec_start")) || (!_wcsicmp(cmd, L"rec_toggle") && !g_rec.recording);
                if (wantStart && !g_rec.recording) {
                    wchar_t dirBuf[MAX_PATH] = {0};
                    GetPrivateProfileStringW(L"capture", L"dir", L"", dirBuf, MAX_PATH, DmIniPath().c_str());
                    g_rec.cfg.outDir     = dirBuf;
                    g_rec.cfg.quality    = GetPrivateProfileIntW(L"capture", L"quality", 1, DmIniPath().c_str());
                    g_rec.cfg.viewMode   = GetPrivateProfileIntW(L"capture", L"view", 0, DmIniPath().c_str());
                    g_rec.cfg.aspectMode = GetPrivateProfileIntW(L"capture", L"aspect", 0, DmIniPath().c_str());
                    g_rec.cfg.audioMode  = GetPrivateProfileIntW(L"capture", L"audio", 1, DmIniPath().c_str());
                    std::wstring err;
                    if (g_rec.StartRecording(g_gfx.eyeW ? g_gfx.eyeW : 1600, g_gfx.eyeH ? g_gfx.eyeH : 1600, DmExeDir(), &err)) {
                        DmWriteInt(L"capture", L"recording", 1, DmIniPath());
                        DmWriteStr(L"capture", L"last_file", g_rec.lastFile, DmIniPath());
                        ToastShow(L"● 眼镜视角录屏已开始", 2200);
                    } else {
                        DmWriteInt(L"capture", L"recording", 0, DmIniPath());
                        ToastShow(err.empty() ? L"录屏启动失败" : err, 2600);
                    }
                } else if (!wantStart && g_rec.recording) {
                    g_rec.StopRecording();
                    DmWriteInt(L"capture", L"recording", 0, DmIniPath());
                    DmWriteStr(L"capture", L"last_file", g_rec.lastFile, DmIniPath());
                    ToastShow(L"录屏已保存", 2400);
                }
            } else if (!_wcsicmp(cmd, L"pan_left"))  { FireAction(DM_A_PAN_LEFT, false); }
            else if (!_wcsicmp(cmd, L"pan_right")) { FireAction(DM_A_PAN_RIGHT, false); }
            else if (!_wcsicmp(cmd, L"pan_up"))    { FireAction(DM_A_PAN_UP, false); }
            else if (!_wcsicmp(cmd, L"pan_down"))  { FireAction(DM_A_PAN_DOWN, false); }
            else if (!_wcsicmp(cmd, L"recenter")) {
                g_6dofRecenterReq = true;
                g_scene.Recenter(Vec3(0, 0, 0), g_headRot);
                ToastShow(L"桌面已回中");
                DmLog("面板命令：桌面回中");
            }
            WritePrivateProfileStringW(L"debug", L"cmd", L"", DmIniPath().c_str());
            g_ignoreReloadUntil = GetTickCount64() + 300;
        }
    }
    ToastShow(L"设置已重新载入");
    DmLog("配置已重载：monitor=%d distance=%.2f scale=%.2f curv=%.2f opacity=%.2f follow=%d",
          g_st.monitorIndex, g_st.distance, g_st.scale, g_st.curvature, g_st.opacity, g_st.followMode);
}

// ---------------------------------------------------------------- 系统指标（HUD 用，1 秒采一次）
static float  g_mCpuPct = 0.0f, g_mCpuTemp = -1.0f;
static float  g_mGpuPct = -1.0f, g_mGpuTemp = -1.0f;
static float  g_mMemPct = 0.0f;
static double g_mMemUsedGB = 0, g_mMemTotalGB = 0;
static float  g_mDiskPct = 0.0f;
static double g_mDiskFreeGB = 0;
static wchar_t g_mDiskDrv = 0;      // 占用率最高的那块盘
static ULONGLONG g_mLastTick = 0;

// --- NVML（System32\nvml.dll）动态加载：GPU 占用 / 温度，不进导入表 ---
typedef struct { unsigned gpu; unsigned memory; } DmNvmlUtil;
typedef int (*PFN_nvmlInit)(void);
typedef int (*PFN_nvmlHandle)(unsigned, void**);
typedef int (*PFN_nvmlUtil)(void*, DmNvmlUtil*);
typedef int (*PFN_nvmlTemp)(void*, int, unsigned*);
static bool  g_nvmlTried = false, g_nvmlOk = false;
static void* g_nvmlDev = NULL;
static PFN_nvmlUtil g_nvmlUtilFn = NULL;
static PFN_nvmlTemp g_nvmlTempFn = NULL;
static bool DmNvmlInit() {
    if (g_nvmlTried) return g_nvmlOk;
    g_nvmlTried = true;
    HMODULE h = LoadLibraryW(L"nvml.dll");
    if (!h) return false;
    PFN_nvmlInit init = (PFN_nvmlInit)GetProcAddress(h, "nvmlInit_v2");
    PFN_nvmlHandle getH = (PFN_nvmlHandle)GetProcAddress(h, "nvmlDeviceGetHandleByIndex_v2");
    g_nvmlUtilFn = (PFN_nvmlUtil)GetProcAddress(h, "nvmlDeviceGetUtilizationRates");
    g_nvmlTempFn = (PFN_nvmlTemp)GetProcAddress(h, "nvmlDeviceGetTemperature");
    if (!init || !getH || !g_nvmlUtilFn || !g_nvmlTempFn) return false;
    if (init() != 0) return false;
    if (getH(0, &g_nvmlDev) != 0) return false;
    g_nvmlOk = true;
    return true;
}

// --- CPU 温度：WMI 两个来源都试（台机常有第二个）---
//   ① root\WMI  MSAcpi_ThermalZoneTemperature.CurrentTemperature         (0.1K)
//   ② root\cimv2 Win32_PerfFormattedData_Counters_ThermalZoneInformation
//      .HighPrecisionTemperature                                          (0.1K)
static bool g_wmiReady = false, g_wmiOk = false;
static IWbemServices* g_wmiSvc = NULL;

static bool DmWmiInit() {
    if (g_wmiReady) return g_wmiOk;
    g_wmiReady = true;
    IWbemLocator* loc = NULL;
    if (SUCCEEDED(CoCreateInstance(CLSID_WbemLocator, 0, CLSCTX_INPROC_SERVER,
                                   IID_IWbemLocator, (LPVOID*)&loc)) && loc) {
        BSTR ns = SysAllocString(L"ROOT\\WMI");
        if (SUCCEEDED(loc->ConnectServer(ns, NULL, NULL, 0, 0, 0, 0, &g_wmiSvc))) {
            CoSetProxyBlanket(g_wmiSvc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL,
                              RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
            g_wmiOk = true;
        }
        SysFreeString(ns);
        loc->Release();
    }
    return g_wmiOk;
}

// 在指定命名空间下查一条记录的一个整型属性；成功返回 true
static bool DmWmiQueryInt(const wchar_t* ns, const wchar_t* query, const wchar_t* prop, int* out) {
    IWbemLocator* loc = NULL;
    IWbemServices* svc = NULL;
    bool ok = false;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, 0, CLSCTX_INPROC_SERVER,
                                IID_IWbemLocator, (LPVOID*)&loc)) || !loc) return false;
    BSTR bns = SysAllocString(ns);
    if (SUCCEEDED(loc->ConnectServer(bns, NULL, NULL, 0, 0, 0, 0, &svc))) {
        CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL,
                          RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
        IEnumWbemClassObject* en = NULL;
        BSTR lang = SysAllocString(L"WQL");
        BSTR q = SysAllocString(query);
        if (SUCCEEDED(svc->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &en))) {
            IWbemClassObject* obj = NULL; ULONG ret = 0;
            if (en->Next(WBEM_INFINITE, 1, &obj, &ret) == S_OK && obj) {
                VARIANT v; VariantInit(&v);
                if (SUCCEEDED(obj->Get(prop, 0, &v, NULL, NULL)) &&
                    (v.vt == VT_I4 || v.vt == VT_UI4 || v.vt == VT_UI2 || v.vt == VT_I2)) {
                    *out = (v.vt == VT_I4) ? v.lVal : (int)v.ulVal;
                    ok = true;
                }
                VariantClear(&v);
                obj->Release();
            }
            en->Release();
        }
        SysFreeString(lang); SysFreeString(q);
        svc->Release();
    }
    SysFreeString(bns);
    loc->Release();
    return ok;
}

// 返回 CPU 温度（°C），取不到返回 -1
static float DmCpuTempWmi() {
    static float cached = -1.0f;
    int val = 0;
    if (DmWmiQueryInt(L"ROOT\\WMI",
                      L"SELECT CurrentTemperature FROM MSAcpi_ThermalZoneTemperature",
                      L"CurrentTemperature", &val))
        cached = (float)((double)val / 10.0 - 273.15);
    else if (DmWmiQueryInt(L"ROOT\\CIMV2",
                           L"SELECT HighPrecisionTemperature FROM Win32_PerfFormattedData_Counters_ThermalZoneInformation",
                           L"HighPrecisionTemperature", &val))
        cached = (float)((double)val / 10.0 - 273.15);
    return cached;
}

// --- 磁盘读写占用率：PDH \LogicalDisk(*)\% Disk Time，取占用最高的盘 ---
static PDH_HQUERY g_pdhQ = NULL;
static PDH_HCOUNTER g_pdhC = NULL;
static bool g_pdhOk = false, g_pdhPrimed = false;

static void DmSampleDiskIO() {
    if (!g_pdhOk) {
        if (PdhOpenQueryW(NULL, 0, &g_pdhQ) != ERROR_SUCCESS) return;
        if (PdhAddEnglishCounterW(g_pdhQ, L"\\LogicalDisk(*)\\% Disk Time", 0, &g_pdhC) != ERROR_SUCCESS) {
            PdhCloseQuery(g_pdhQ); g_pdhQ = NULL; return;
        }
        PdhCollectQueryData(g_pdhQ);      // 第一次只是打点，下次才有增量
        g_pdhOk = true; g_pdhPrimed = true;
        return;
    }
    if (!g_pdhPrimed) { PdhCollectQueryData(g_pdhQ); g_pdhPrimed = true; return; }
    if (PdhCollectQueryData(g_pdhQ) != ERROR_SUCCESS) return;
    DWORD sz = 0, cnt = 0;
    if (PdhGetFormattedCounterArrayW(g_pdhC, PDH_FMT_DOUBLE, &sz, &cnt, NULL) != PDH_MORE_DATA || sz == 0) return;
    std::vector<BYTE> buf(sz);
    PPDH_FMT_COUNTERVALUE_ITEM_W items = (PPDH_FMT_COUNTERVALUE_ITEM_W)buf.data();
    if (PdhGetFormattedCounterArrayW(g_pdhC, PDH_FMT_DOUBLE, &sz, &cnt, items) != ERROR_SUCCESS) return;
    double best = -1.0; wchar_t bestDrv = 0;
    for (DWORD i = 0; i < cnt; i++) {
        const wchar_t* nm = items[i].szName;
        if (!nm || wcslen(nm) < 2 || nm[1] != L':') continue;      // 只要盘符（跳过 _total / harddiskvolumeN）
        if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) continue;
        double v = items[i].FmtValue.doubleValue;
        if (v < 0.0) continue;
        if (v > best) { best = v; bestDrv = nm[0]; }
    }
    if (best >= 0.0) {
        g_mDiskPct = (float)(best > 100.0 ? 100.0 : best);
        g_mDiskDrv = bestDrv;
    }
}

static void DmSampleMetrics() {
    ULONGLONG now = GetTickCount64();
    if (now - g_mLastTick < 1000) return;
    g_mLastTick = now;
    // CPU 占用
    static ULONGLONG li = 0, lk = 0, lu = 0; static bool first = true;
    FILETIME fi, fk, fu;
    if (GetSystemTimes(&fi, &fk, &fu)) {
        ULONGLONG i = ((ULONGLONG)fi.dwHighDateTime << 32) | fi.dwLowDateTime;
        ULONGLONG k = ((ULONGLONG)fk.dwHighDateTime << 32) | fk.dwLowDateTime;
        ULONGLONG u = ((ULONGLONG)fu.dwHighDateTime << 32) | fu.dwLowDateTime;
        if (!first) {
            ULONGLONG di = i - li, total = (k - lk) + (u - lu);   // 内核时间含空闲
            if (total > 0) g_mCpuPct = (float)(100.0 * (double)(total - di) / (double)total);
        }
        li = i; lk = k; lu = u; first = false;
    }
    // CPU 温度（WMI 有开销，5 秒一次；连续失败 2 次后自动停用，避免反复阻塞）
    static ULONGLONG tCpu = 0;
    static int wmiFailCount = 0;
    if (wmiFailCount < 2 && now - tCpu > 5000) {
        tCpu = now;
        float t = DmCpuTempWmi();
        if (t > 0.0f) { g_mCpuTemp = t; wmiFailCount = 0; }
        else          { wmiFailCount++; }
    }
    // GPU 占用 / 温度
    if (DmNvmlInit()) {
        DmNvmlUtil ut; ZeroMemory(&ut, sizeof(ut));
        if (g_nvmlUtilFn(g_nvmlDev, &ut) == 0) g_mGpuPct = (float)ut.gpu;
        unsigned t = 0;
        if (g_nvmlTempFn(g_nvmlDev, 0, &t) == 0) g_mGpuTemp = (float)t;   // 0 = NVML_TEMPERATURE_GPU
    }
    // 内存
    MEMORYSTATUSEX ms; ZeroMemory(&ms, sizeof(ms)); ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        g_mMemPct = (float)ms.dwMemoryLoad;
        g_mMemTotalGB = (double)ms.ullTotalPhys / (1024.0 * 1024 * 1024);
        g_mMemUsedGB = (double)(ms.ullTotalPhys - ms.ullAvailPhys) / (1024.0 * 1024 * 1024);
    }
    // 磁盘：读写占用率（不是空间）—— 取所有逻辑盘里 I/O 占用最高的那块
    DmSampleDiskIO();
}

// 导出高性能 GPU 提示符号（Optimus / AMD PowerXpress 混合显卡笔记本优先选独显）
extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int   AmdPowerXpressRequestHighPerformance = 1;
}

// 后台低优先级监控线程：把 WMI/PDH/NVML 与 vrserver.exe 进程快照彻底移出 90Hz 渲染线程
static CRITICAL_SECTION g_bgMonCs;
static bool             g_bgMonCsInited = false;
static HANDLE           g_bgMonThread   = NULL;
static HANDLE           g_bgMonStopEvt  = NULL;
static volatile LONG    g_bgVrAlive     = 0;
static float            g_snapCpuPct = 0.0f, g_snapCpuTemp = -1.0f;
static float            g_snapGpuPct = -1.0f, g_snapGpuTemp = -1.0f;
static float            g_snapMemPct = 0.0f, g_snapDiskPct = 0.0f;
static double           g_snapMemUsedGB = 0.0, g_snapMemTotalGB = 0.0;
static wchar_t          g_snapDiskDrv = 0;

static DWORD WINAPI DmBgMonitorProc(LPVOID) {
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    while (WaitForSingleObject(g_bgMonStopEvt, 0) != WAIT_OBJECT_0) {
        if (g_st.hudPanel != 0) {
            DmSampleMetrics();
            EnterCriticalSection(&g_bgMonCs);
            g_snapCpuPct     = g_mCpuPct;
            g_snapCpuTemp    = g_mCpuTemp;
            g_snapGpuPct     = g_mGpuPct;
            g_snapGpuTemp    = g_mGpuTemp;
            g_snapMemPct     = g_mMemPct;
            g_snapMemUsedGB  = g_mMemUsedGB;
            g_snapMemTotalGB = g_mMemTotalGB;
            g_snapDiskPct    = g_mDiskPct;
            g_snapDiskDrv    = g_mDiskDrv;
            LeaveCriticalSection(&g_bgMonCs);
        }
        bool vr = false;
        HANDLE hs = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (hs != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe; ZeroMemory(&pe, sizeof(pe)); pe.dwSize = sizeof(pe);
            if (Process32FirstW(hs, &pe)) do {
                if (!_wcsicmp(pe.szExeFile, L"vrserver.exe") || !_wcsicmp(pe.szExeFile, L"vrmonitor.exe")) vr = true;
            } while (!vr && Process32NextW(hs, &pe));
            CloseHandle(hs);
        }
        InterlockedExchange(&g_bgVrAlive, vr ? 1 : 0);
        if (WaitForSingleObject(g_bgMonStopEvt, 1000) == WAIT_OBJECT_0) break;
    }
    CoUninitialize();
    return 0;
}

static void StartBgMonitorThread() {
    if (!g_bgMonCsInited) { InitializeCriticalSection(&g_bgMonCs); g_bgMonCsInited = true; }
    if (!g_bgMonStopEvt)  g_bgMonStopEvt = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_bgMonThread && g_bgMonStopEvt) {
        ResetEvent(g_bgMonStopEvt);
        g_bgMonThread = CreateThread(NULL, 0, DmBgMonitorProc, NULL, 0, NULL);
    }
}

static void StopBgMonitorThread() {
    if (g_bgMonStopEvt) SetEvent(g_bgMonStopEvt);
    if (g_bgMonThread) {
        WaitForSingleObject(g_bgMonThread, 1500);
        CloseHandle(g_bgMonThread);
        g_bgMonThread = NULL;
    }
    if (g_bgMonStopEvt) { CloseHandle(g_bgMonStopEvt); g_bgMonStopEvt = NULL; }
    if (g_bgMonCsInited) { DeleteCriticalSection(&g_bgMonCs); g_bgMonCsInited = false; }
}

static std::wstring DmTempStr(float t) {
    if (t <= 0.0f) return L"—";
    return Fmt(L"%.0f°C", t);
}

// ---------------------------------------------------------------- HUD 内容
static void BuildHudData(DmHudData* d) {
    d->showPanel = g_st.hudPanel != 0;
    d->showKeys = 0;    // 只保留状态信息，不再显示快捷键列
    d->panel.clear();
    d->keys.clear();
    if (g_bgMonCsInited) {
        EnterCriticalSection(&g_bgMonCs);
        g_mCpuPct     = g_snapCpuPct;
        g_mCpuTemp    = g_snapCpuTemp;
        g_mGpuPct     = g_snapGpuPct;
        g_mGpuTemp    = g_snapGpuTemp;
        g_mMemPct     = g_snapMemPct;
        g_mMemUsedGB  = g_snapMemUsedGB;
        g_mMemTotalGB = g_snapMemTotalGB;
        g_mDiskPct    = g_snapDiskPct;
        g_mDiskDrv    = g_snapDiskDrv;
        LeaveCriticalSection(&g_bgMonCs);
    }

    const wchar_t* s3d = (g_st.sbsMode == 0) ? L"2D"
                       : (g_st.sbsMode == 1) ? L"SBS 半宽"
                       : (g_st.sbsMode == 2) ? L"SBS 全宽" : L"上下 3D";
    d->panel.push_back(Fmt(L"FPS %.0f", g_renderFps));
    d->panel.push_back(Fmt(L"CPU %.0f%%    温度 %ls", g_mCpuPct, DmTempStr(g_mCpuTemp).c_str()));
    d->panel.push_back(Fmt(L"GPU %.0f%%    温度 %ls", g_mGpuPct < 0 ? 0.0f : g_mGpuPct, DmTempStr(g_mGpuTemp).c_str()));
    d->panel.push_back(Fmt(L"内存 %.0f%%    %.1f / %.1f GB", g_mMemPct, g_mMemUsedGB, g_mMemTotalGB));
    d->panel.push_back(Fmt(L"磁盘 %.0f%%    %lc:", g_mDiskPct, g_mDiskDrv ? g_mDiskDrv : L'-'));
    d->panel.push_back(Fmt(L"渲染延迟 %.1f ms", g_frameMs));
    uint32_t hudCapW = g_cap.w ? g_cap.w : g_cap.monW;
    uint32_t hudCapH = g_cap.h ? g_cap.h : g_cap.monH;
    int hudMonIdx = (g_cap.index >= 0) ? (g_cap.index + 1) : 1;
    int hudMonCnt = (g_cap.monitorCount > 0) ? g_cap.monitorCount : 1;
    const wchar_t* dofStr = (g_pose.ActiveTier() == DM_POSE_6DOF_VR6DOF && g_pose.Head().posValid) ? L"6DoF"
                          : (g_headValid ? L"3DoF" : L"0DoF");
    if (g_st.bgMode == 3) {
        std::wstring pt = g_cam.HasFrame() ? Fmt(L"透视 %.0ffps", g_cam.camFps) : L"透视 连接中";
        d->panel.push_back(Fmt(L"%ls    3D：%ls    屏 %d/%d    %ls", dofStr, s3d, hudMonIdx, hudMonCnt, pt.c_str()));
    } else {
        d->panel.push_back(Fmt(L"%ls    3D：%ls    屏 %d/%d (%ux%u)", dofStr, s3d, hudMonIdx, hudMonCnt, hudCapW, hudCapH));
    }
    d->toast = L"";
}

// ---------------------------------------------------------------- 渲染
static void DumpRTToBmp(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, const wchar_t* path) {
    if (!tex) return;
    D3D11_TEXTURE2D_DESC td;
    tex->GetDesc(&td);
    D3D11_TEXTURE2D_DESC sd = td;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ID3D11Texture2D* staging = NULL;
    if (FAILED(dev->CreateTexture2D(&sd, NULL, &staging))) return;
    ctx->CopyResource(staging, tex);
    D3D11_MAPPED_SUBRESOURCE ms;
    if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &ms))) {
        FILE* f = _wfopen(path, L"wb");
        if (f) {
            BITMAPFILEHEADER fh; ZeroMemory(&fh, sizeof(fh));
            BITMAPINFOHEADER ih; ZeroMemory(&ih, sizeof(ih));
            uint32_t rowBytes = td.Width * 3;
            uint32_t pad = (4 - (rowBytes % 4)) % 4;
            ih.biSize = sizeof(ih);
            ih.biWidth = td.Width;
            ih.biHeight = -(int)td.Height;
            ih.biPlanes = 1;
            ih.biBitCount = 24;
            ih.biCompression = BI_RGB;
            ih.biSizeImage = (rowBytes + pad) * td.Height;
            fh.bfType = 0x4D42;
            fh.bfOffBits = sizeof(fh) + sizeof(ih);
            fh.bfSize = fh.bfOffBits + ih.biSizeImage;
            fwrite(&fh, 1, sizeof(fh), f);
            fwrite(&ih, 1, sizeof(ih), f);
            std::vector<uint8_t> row(rowBytes + pad);
            for (uint32_t y = 0; y < td.Height; y++) {
                const uint8_t* src = (const uint8_t*)ms.pData + (size_t)y * ms.RowPitch;
                for (uint32_t x = 0; x < td.Width; x++) {
                    row[x * 3 + 0] = src[x * 4 + 0];
                    row[x * 3 + 1] = src[x * 4 + 1];
                    row[x * 3 + 2] = src[x * 4 + 2];
                }
                memset(&row[rowBytes], 0, pad);
                fwrite(row.data(), 1, rowBytes + pad, f);
            }
            fclose(f);
            DmLog("已导出帧画面 %S", path);
        }
        ctx->Unmap(staging, 0);
    }
    staging->Release();
}

// 行向量约定的投影矩阵
static M4 MakeProjRow(float tanX, float tanY, float zn, float zf) {
    M4 m;
    m.m[0][0] = 1.0f / tanX;
    m.m[1][1] = 1.0f / tanY;
    m.m[2][2] = -(zf + zn) / (zf - zn);
    m.m[3][2] = -2.0f * zf * zn / (zf - zn);
    m.m[2][3] = -1.0f;
    return m;
}

static void RenderFrame(double dt) {
    // 面板/窗口分辨率：跟随实际显示（眼镜屏）分辨率；无头模式回退 3200x1600
    uint32_t panelW = g_out.IsValid() ? g_out.w : 3200u;
    uint32_t panelH = g_out.IsValid() ? g_out.h : 1600u;
    if (panelW < 16 || panelH < 16) { panelW = 3200; panelH = 1600; }
    const uint32_t perEyeW = panelW / 2, perEyeH = panelH;
    if (!g_gfx.EnsureTarget(perEyeW * 2, perEyeH, g_st.srgb != 0)) return;
    // 渲染分辨率 = 每眼面板分辨率 × 倍数（默认 1.5×）：眼睛离屏按这个尺寸渲染，
    //   再由畸变贴图采样缩到面板分辨率，等效 SSAA。显示分辨率变了会自动跟着变。
    float ssF = g_st.superres;
    if (ssF < 1.0f) ssF = 1.0f;
    if (ssF > 3.0f) ssF = 3.0f;
    uint32_t eyeW = (uint32_t)(perEyeW * ssF + 0.5f);
    uint32_t eyeH = (uint32_t)(perEyeH * ssF + 0.5f);
    if (!g_gfx.EnsureEyeTarget(eyeW, eyeH)) return;
    if (g_frameCount == 0)
        DmLog("渲染分辨率：面板 %ux%u，每眼渲染 %ux%u（%.2f×，超采样后缩到面板）",
              panelW, panelH, eyeW, eyeH, ssF);

    // 构建所有已勾选屏幕的统一平面/共享同心弧面网格（主锚点固定在 0 位，所有窗口共面且齐平，支持单屏独立拖动和滚轮缩放）
    const DmSettings& rSt = g_visInit ? g_visSt : g_st;
    DmPose shown = g_scene.shown;
    int drawSlots[kMaxScreens];
    int slotS3d[kMaxScreens];
    float slotAspect[kMaxScreens];
    float slotHalfW[kMaxScreens];
    float slotHalfH[kMaxScreens];
    float slotDistOff[kMaxScreens] = { 0 };
    DmSettings slotSts[kMaxScreens];
    std::vector<DmVert> slotMeshes[kMaxScreens];
    int drawCount = 0;
    const float kScreenGapM = 0.06f;
    for (int s = 0; s < g_capCount && s < kMaxScreens; s++) {
        uint32_t cw = g_caps[s].w ? g_caps[s].w : g_caps[s].monW;
        uint32_t ch = g_caps[s].h ? g_caps[s].h : g_caps[s].monH;
        float asp = (cw && ch) ? (float)cw / (float)ch : (16.0f / 9.0f);
        float sa = (rSt.screenAspect > 0.05f) ? rSt.screenAspect : asp;
        int s3d = GetMonS3d(g_caps[s].device);
        if (s3d == 2) sa *= 0.5f;
        DmSettings sSt = rSt;
        std::wstring sKey = MonKeyUpper(g_caps[s].device);
        auto scIt = g_visMonScale.find(sKey);
        if (scIt != g_visMonScale.end() && scIt->second > 0.05f) {
            sSt.scale = Clampf(rSt.scale * scIt->second, 0.35f, 6.0f);
        }
        float dOff = 0.0f;
        auto distIt = g_visMonDist.find(sKey);
        if (distIt != g_visMonDist.end()) {
            float minOff = -(rSt.distance - 0.65f);
            if (minOff > -0.15f) minOff = -0.15f;
            dOff = Clampf(distIt->second, minOff, 2.8f);
        }
        float hw = 0, hh = 0;
        DmComputeScreenHalfSize(sSt, sa, &hw, &hh);
        drawSlots[drawCount] = s;
        slotS3d[drawCount] = s3d;
        slotAspect[drawCount] = sa;
        slotHalfW[drawCount] = hw;
        slotHalfH[drawCount] = hh;
        slotDistOff[drawCount] = dOff;
        slotSts[drawCount] = sSt;
        drawCount++;
    }
    if (drawCount == 0) {
        drawSlots[0] = 0;
        slotS3d[0] = 0;
        slotAspect[0] = 16.0f / 9.0f;
        slotSts[0] = rSt;
        DmComputeScreenHalfSize(rSt, slotAspect[0], &slotHalfW[0], &slotHalfH[0]);
    }
    int actualMeshes = (drawCount > 0) ? drawCount : 1;
    // 寻找主锚点屏幕（固定在弧面 0 位，新增/关闭其他屏幕时原有屏幕位置保持不变）
    int anchorIdx = 0;
    if (drawCount > 1 && !g_anchorDev.empty()) {
        for (int i = 0; i < drawCount; i++) {
            if (_wcsicmp(g_caps[drawSlots[i]].device.c_str(), g_anchorDev.c_str()) == 0) {
                anchorIdx = i; break;
            }
        }
    }
    // 严格按 Windows 显示器实际排布位置实时映射多屏坐标（主锚点在 0 位）
    float slotCenterArc[kMaxScreens] = { 0 };
    float slotCenterY[kMaxScreens]   = { 0 };
    slotCenterArc[anchorIdx] = 0.0f;
    slotCenterY[anchorIdx]   = 0.0f;
    if (drawCount > 1) {
        const RECT ancR = g_caps[drawSlots[anchorIdx]].rect;
        float ancWpx = (float)((ancR.right > ancR.left) ? (ancR.right - ancR.left) : 1920);
        float ancHpx = (float)((ancR.bottom > ancR.top) ? (ancR.bottom - ancR.top) : 1080);
        float ancCx  = (ancR.left + ancR.right) * 0.5f;
        float ancCy  = (ancR.top + ancR.bottom) * 0.5f;
        float pxToMX = (2.0f * slotHalfW[anchorIdx]) / ancWpx;
        float pxToMY = (2.0f * slotHalfH[anchorIdx]) / ancHpx;

        std::vector<int> leftList, rightList, topList, botList;
        for (int i = 0; i < drawCount; i++) {
            if (i == anchorIdx) continue;
            const RECT& r = g_caps[drawSlots[i]].rect;
            if (r.right <= ancR.left + 64)       leftList.push_back(i);
            else if (r.left >= ancR.right - 64)  rightList.push_back(i);
            else if (r.bottom <= ancR.top + 64)  topList.push_back(i);
            else if (r.top >= ancR.bottom - 64)  botList.push_back(i);
            else {
                float cx = (r.left + r.right) * 0.5f;
                if (cx < ancCx) leftList.push_back(i);
                else            rightList.push_back(i);
            }
        }
        std::sort(leftList.begin(), leftList.end(), [&](int a, int b) {
            return g_caps[drawSlots[a]].rect.right > g_caps[drawSlots[b]].rect.right;
        });
        std::sort(rightList.begin(), rightList.end(), [&](int a, int b) {
            return g_caps[drawSlots[a]].rect.left < g_caps[drawSlots[b]].rect.left;
        });
        std::sort(topList.begin(), topList.end(), [&](int a, int b) {
            return g_caps[drawSlots[a]].rect.bottom > g_caps[drawSlots[b]].rect.bottom;
        });
        std::sort(botList.begin(), botList.end(), [&](int a, int b) {
            return g_caps[drawSlots[a]].rect.top < g_caps[drawSlots[b]].rect.top;
        });

        float leftEdge = -slotHalfW[anchorIdx];
        for (int i : leftList) {
            slotCenterArc[i] = leftEdge - kScreenGapM - slotHalfW[i];
            leftEdge = slotCenterArc[i] - slotHalfW[i];
            const RECT& r = g_caps[drawSlots[i]].rect;
            float dyPx = ancCy - (r.top + r.bottom) * 0.5f;
            slotCenterY[i] = (fabsf(dyPx) < 40.0f) ? 0.0f : Clampf(dyPx * pxToMY, -1.6f, 1.6f);
        }
        float rightEdge = slotHalfW[anchorIdx];
        for (int i : rightList) {
            slotCenterArc[i] = rightEdge + kScreenGapM + slotHalfW[i];
            rightEdge = slotCenterArc[i] + slotHalfW[i];
            const RECT& r = g_caps[drawSlots[i]].rect;
            float dyPx = ancCy - (r.top + r.bottom) * 0.5f;
            slotCenterY[i] = (fabsf(dyPx) < 40.0f) ? 0.0f : Clampf(dyPx * pxToMY, -1.6f, 1.6f);
        }
        float topEdge = slotHalfH[anchorIdx];
        for (int i : topList) {
            slotCenterY[i] = topEdge + kScreenGapM + slotHalfH[i];
            topEdge = slotCenterY[i] + slotHalfH[i];
            const RECT& r = g_caps[drawSlots[i]].rect;
            float dxPx = (r.left + r.right) * 0.5f - ancCx;
            slotCenterArc[i] = (fabsf(dxPx) < 40.0f) ? 0.0f : Clampf(dxPx * pxToMX, -2.5f, 2.5f);
        }
        float botEdge = -slotHalfH[anchorIdx];
        for (int i : botList) {
            slotCenterY[i] = botEdge - kScreenGapM - slotHalfH[i];
            botEdge = slotCenterY[i] - slotHalfH[i];
            const RECT& r = g_caps[drawSlots[i]].rect;
            float dxPx = (r.left + r.right) * 0.5f - ancCx;
            slotCenterArc[i] = (fabsf(dxPx) < 40.0f) ? 0.0f : Clampf(dxPx * pxToMX, -2.5f, 2.5f);
        }
    }
    g_lastAnchorIdx = anchorIdx;
    for (int i = 0; i < actualMeshes && i < kMaxScreens; i++) {
        g_lastSlotArc[i] = slotCenterArc[i];
        g_lastSlotY[i]   = slotCenterY[i];
        g_lastSlotHW[i]  = slotHalfW[i];
        g_lastSlotHH[i]  = slotHalfH[i];
    }

    // 所有窗口共享同一同心圆柱弧面（相同圆柱轴与曲率半径 Rc），
    // 避免标准球面在非零俯仰角或曲率<100% 时出现的经线收敛与窗口边缘错位/倾斜。
    float dRef = (rSt.distance > 0.3f) ? rSt.distance : 2.0f;
    float sy = 0.0f, sp = 0.0f, sr = 0.0f;
    DmHeadYawPitchRoll(shown.rot, &sy, &sp, &sr);
    DmPose cylPose = shown;
    cylPose.rot = QuatFromYawPitchRoll(sy, sp, 0.0f);

    float maxAbsArc = slotHalfW[anchorIdx];
    for (int i = 0; i < actualMeshes; i++) {
        float arcArg = slotCenterArc[i];
        if (i < drawCount) {
            auto it = g_visMonPan.find(MonKeyUpper(g_caps[drawSlots[i]].device));
            if (it != g_visMonPan.end()) arcArg += it->second.x;
        }
        float aL = fabsf(arcArg - slotHalfW[i]);
        float aR = fabsf(arcArg + slotHalfW[i]);
        if (aL > maxAbsArc) maxAbsArc = aL;
        if (aR > maxAbsArc) maxAbsArc = aR;
    }
    g_frameGeomCount = 0;
    const M4 R_cyl = M4FromQuat(cylPose.rot);
    const float cPctRef = Clampf(rSt.curvature, 0.0f, 100.0f) * 0.01f;
    for (int i = 0; i < actualMeshes; i++) {
        float arcArg = slotCenterArc[i];
        float yOff   = slotCenterY[i];
        if (i < drawCount) {
            std::wstring key = MonKeyUpper(g_caps[drawSlots[i]].device);
            auto it = g_visMonPan.find(key);
            if (it != g_visMonPan.end()) {
                arcArg += it->second.x;
                yOff   += it->second.y;
            }
        }
        // 单屏独立距离偏移：保持曲率半径不变，沿该屏面向用户的径向深度平移（>0 推远，<0 拉近）
        DmPose slotPose = cylPose;
        if (fabsf(slotDistOff[i]) > 1e-5f) {
            float theta = (cPctRef > 0.002f && dRef > 0.3f) ? (arcArg * cPctRef / dRef) : 0.0f;
            Vec3 localDepthDir(sinf(theta), 0.0f, -cosf(theta));
            slotPose.pos = cylPose.pos + XformDir(R_cyl, localDepthDir * slotDistOff[i]);
        }
        // 仅主屏上下方的屏幕向中心俯仰倾斜，左右水平屏幕保持完全竖直对齐
        bool isVertSlot = (fabsf(yOff) > slotHalfH[anchorIdx] * 0.65f);
        DmBuildScreenMesh(slotSts[i], slotPose, slotAspect[i], &slotMeshes[i], arcArg, maxAbsArc, yOff, isVertSlot);
        if (i < drawCount && g_frameGeomCount < kMaxScreens) {
            DmScreenGeom& gm = g_frameGeoms[g_frameGeomCount++];
            gm.capSlot         = drawSlots[i];
            gm.st              = slotSts[i];
            gm.cylPose         = slotPose;
            gm.aspect          = slotAspect[i];
            gm.arcOffsetMeters = arcArg;
            gm.totalHalfW      = maxAbsArc;
            gm.yOffsetMeters   = yOff;
            gm.tiltVert        = isVertSlot;
            gm.winRect         = g_caps[drawSlots[i]].rect;
        }
    }
    // 头手交互：射线-曲面/倾斜屏求交 + SendInput 键鼠派发 + Grip 空间抓屏（等价 Ctrl+Alt）
    if (g_st.handMode != 0 && !g_screenHidden && g_frameGeomCount > 0) {
        g_hand.SetMode((DmHandMode)g_st.handMode);
        DmCtrlRawPose ctrls[2] = { g_pose.Controller(0), g_pose.Controller(1) };
        bool useOptHand = (g_st.handMode == DM_HAND_HEAD_GAZE);
        if (useOptHand) {
            if (g_handTrack.IsAvailable() && g_cam.started) {
                if (g_handCamBuf.size() != (size_t)DmCam::kTexW * DmCam::kTexH) {
                    g_handCamBuf.resize((size_t)DmCam::kTexW * DmCam::kTexH);
                }
                if (g_cam.CopyLatestStereoGray(g_handCamBuf.data(), &g_handCamSeq, NULL)) {
                    g_handTrack.SubmitStereoFrame(g_handCamBuf.data(), g_cam.calib,
                                                  g_pose.Head().rot, g_pose.Head().pos);
                }
                g_handSkelsValid = g_handTrack.GetHands(g_handSkels, g_pose.Head().rot, g_pose.Head().pos);
            } else {
                g_handSkelsValid = false;
                g_handSkels[0].valid = false;
                g_handSkels[1].valid = false;
            }
        } else {
            g_handSkelsValid = false;
        }
        // 手柄射线选择：6DoF 手柄模式与 3DoF (CF20) 手柄模式完全独立
        bool usingCf20 = (g_st.handMode == DM_HAND_CF20);
        if (g_st.handMode == DM_HAND_CONTROLLER) {
            // 仅 6DoF 左右手柄：哪只 6DoF 手柄按下按键，射线切换到该手柄
            g_useCf20Ray = false;
            g_prevCf20Any = false;
            for (int hi = 0; hi < 2; hi++) {
                bool anyNow = ctrls[hi].connected &&
                              (ctrls[hi].trigger > 0.35f || ctrls[hi].grip > 0.45f || ctrls[hi].buttons != 0u);
                if (anyNow && !g_prevCtrlAny[hi]) {
                    g_hand.SetDominantHand(hi);
                }
                g_prevCtrlAny[hi] = anyNow;
            }
        } else if (g_st.handMode == DM_HAND_CF20) {
            // 仅 3DoF 蓝牙手柄 (CF20)
            g_useCf20Ray = true;
            g_hand.SetDominantHand(1);
            ctrls[0] = DmCtrlRawPose{};
            ctrls[1] = g_cf20Active ? g_cf20Pose : DmCtrlRawPose{};
            g_prevCtrlAny[0] = false;
            g_prevCtrlAny[1] = false;
        }
        g_handRay = g_hand.BuildRay(g_pose.Head(), ctrls, &g_handActiveCtrl);
        g_handHit = DmRaycastScreens(g_handRay, g_frameGeoms, g_frameGeomCount);
        DmCtrlRawPose activeCtrl = (g_handActiveCtrl >= 0) ? ctrls[g_handActiveCtrl & 1] : ctrls[g_hand.DominantHand() & 1];
        bool extConfirm = false, extRight = false;
        if (g_st.handMode == DM_HAND_HEAD_GAZE) {
            // 头手交互：头部瞄准定位 + 手部捏合手势触发点击/拖拽/右键（同时保留 Ctrl+Alt+Space/Enter 键盘兜底）
            bool handPinch = (g_handSkels[0].valid && g_handSkels[0].pinching) ||
                             (g_handSkels[1].valid && g_handSkels[1].pinching);
            bool handMid   = (g_handSkels[0].valid && g_handSkels[0].middlePinching) ||
                             (g_handSkels[1].valid && g_handSkels[1].middlePinching);
            bool mods = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) && ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0);
            extConfirm = handPinch || (mods && ((GetAsyncKeyState(VK_SPACE) & 0x8000) != 0));
            extRight   = handMid   || (mods && ((GetAsyncKeyState(VK_RETURN) & 0x8000) != 0));
        } else if (usingCf20 && activeCtrl.connected) {
            // 3DoF CF20 手柄自定义按键映射（所有按键均可绑定左键=7/右键=4或系统动作）
            bool trigNow = (activeCtrl.trigger > 0.65f || (activeCtrl.buttons & DM_BTN_TRIGGER) != 0);
            auto checkCf20 = [&](int bindAct, bool pressed) {
                if (!pressed) return;
                if (bindAct == 7) extConfirm = true;
                else if (bindAct == 4) extRight = true;
            };
            checkCf20(g_st.cf20Trigger,  trigNow);
            checkCf20(g_st.cf20PadClick, (activeCtrl.buttons & DM_BTN_PRIMARY)   != 0);
            checkCf20(g_st.cf20Back,     (activeCtrl.buttons & DM_BTN_SECONDARY) != 0);
            checkCf20(g_st.cf20Home,     (activeCtrl.buttons & DM_BTN_RECENTER)  != 0);
            checkCf20(g_st.cf20VolUp,    g_cf20VolUpNow);
            checkCf20(g_st.cf20VolDown,  g_cf20VolDnNow);
        } else if (g_st.handMode == DM_HAND_CONTROLLER && activeCtrl.connected) {
            bool trigNow = (activeCtrl.trigger > 0.65f || (activeCtrl.buttons & DM_BTN_TRIGGER) != 0);
            auto checkBind = [&](int bindAct, bool pressed) {
                if (!pressed) return;
                if (bindAct == 7) extConfirm = true;
                else if (bindAct == 4) extRight = true;
            };
            checkBind(g_st.ctrlTrigger,    trigNow);
            checkBind(g_st.ctrlSecondary,  (activeCtrl.buttons & DM_BTN_SECONDARY) != 0);
            checkBind(g_st.ctrlPrimary,    (activeCtrl.buttons & DM_BTN_PRIMARY)   != 0);
            checkBind(g_st.ctrlStickClick, (activeCtrl.buttons & DM_BTN_JOY_CLICK) != 0);
            checkBind(g_st.ctrlMenuClick,  (activeCtrl.buttons & DM_BTN_MENU)      != 0);
        }
        DmHandAction act = g_hand.Update(g_pose.Head(), activeCtrl, g_handHit,
                                         (float)((dt > 0.0005 && dt < 0.1) ? dt : 0.011),
                                         extConfirm, extRight);
        ULONGLONG nowHand = GetTickCount64();
        bool pcMouseActive = (g_lastPhysMouseAt > 0 && nowHand - g_lastPhysMouseAt < 2500);
        if (g_st.handMode == DM_HAND_HEAD_GAZE) {
            bool wasHidden = pcMouseActive || (nowHand - g_gazeLastMoveAt >= 1500);
            if (g_handHit.hit) {
                float du = g_handHit.u - g_gazeLastU;
                float dv = g_handHit.v - g_gazeLastV;
                float moveDist = sqrtf(du * du + dv * dv);
                if (pcMouseActive) {
                    // PC 鼠标活跃时持续锚定当前注视点，避免松开鼠标后微小晃动立刻唤醒头瞄
                    g_gazeLastScreen = g_handHit.screenIdx;
                    g_gazeLastU = g_handHit.u;
                    g_gazeLastV = g_handHit.v;
                } else {
                    // 隐藏后再显示需要明显更大的转头幅度（约 6.5% 屏幕跨度），显示中保持灵敏防抖（0.5%）
                    float wakeThresh = wasHidden ? 0.065f : 0.005f;
                    if (g_handHit.screenIdx != g_gazeLastScreen || moveDist > wakeThresh || extConfirm || extRight) {
                        g_gazeLastScreen = g_handHit.screenIdx;
                        g_gazeLastU = g_handHit.u;
                        g_gazeLastV = g_handHit.v;
                        g_gazeLastMoveAt = nowHand;
                    }
                }
            }
            bool gazeVisible = g_handHit.hit && !pcMouseActive && (nowHand - g_gazeLastMoveAt < 1500);
            float targetA = gazeVisible ? 1.0f : 0.0f;
            float stepA = (float)((dt > 0.0005 && dt < 0.1) ? dt : 0.011) * (gazeVisible ? 10.0f : 4.0f);
            if (g_gazeReticleAlpha < targetA) { g_gazeReticleAlpha += stepA; if (g_gazeReticleAlpha > targetA) g_gazeReticleAlpha = targetA; }
            else { g_gazeReticleAlpha -= stepA; if (g_gazeReticleAlpha < targetA) g_gazeReticleAlpha = targetA; }
        } else {
            g_gazeReticleAlpha = 1.0f;
        }
        // PC physical mouse takes priority over headset cursor control
        if (pcMouseActive) {
            act.moveCursor = false;
        } else if (g_st.handMode == DM_HAND_HEAD_GAZE && (nowHand - g_gazeLastMoveAt >= 1500) && !extConfirm && !extRight) {
            act.moveCursor = false;
        }
        g_handDisp.Dispatch(act, g_frameGeoms, g_frameGeomCount, g_glassesRect, g_glassesRectValid);
        if (act.grabActive && g_st.ctrlGripMod != 0) {
            // 严格遵循「指哪改哪」：仅当射线确实指向某块屏幕时才允许修改该屏，绝不影响其他窗口
            int gSlot = (act.grabScreen >= 0 && act.grabScreen < g_capCount) ? act.grabScreen : -1;
            if (gSlot >= 0 && !g_caps[gSlot].device.empty()) {
                float dtf = (float)((dt > 0.0005 && dt < 0.1) ? dt : 0.011);
                std::wstring key = MonKeyUpper(g_caps[gSlot].device);
                DmPose slotDragPose = cylPose;
                for (int gi = 0; gi < g_frameGeomCount; gi++) {
                    if (g_frameGeoms[gi].capSlot == gSlot) {
                        slotDragPose = g_frameGeoms[gi].cylPose;
                        break;
                    }
                }

                // 1:1 跟随射线直接移动窗口（把当前射线投射到该屏当前深度对应的圆柱/平面）
                float rayArc = 0.0f, rayY = 0.0f;
                if (g_grabActiveSlot != gSlot || !g_grabOffValid) {
                    g_grabActiveSlot = gSlot;
                    g_grabDistRef    = rSt.distance;
                    if (ComputeRayCylHit(g_handRay, slotDragPose, g_grabDistRef, rSt.curvature, &rayArc, &rayY)) {
                        MonPan curMp = g_monPan[key];
                        g_grabOffX = curMp.x - rayArc;
                        g_grabOffY = curMp.y - rayY;
                        g_grabOffValid = true;
                    }
                } else if (ComputeRayCylHit(g_handRay, slotDragPose, g_grabDistRef, rSt.curvature, &rayArc, &rayY)) {
                    MonPan& mp = g_monPan[key];
                    mp.x = Clampf(rayArc + g_grabOffX, -6.0f, 6.0f);
                    mp.y = Clampf(rayY   + g_grabOffY, -4.0f, 4.0f);
                    g_visMonPan[key] = mp;
                    MarkMonitorLayoutDirty();
                }

                // 握持键（等价 Ctrl+Alt）下：摇杆前后推仅改变当前指向屏幕的真实前后距离，左右推仅改变该屏大小
                if (fabsf(act.grabJoyY) > 0.12f) {
                    float curOff = 0.0f;
                    auto itD = g_monDist.find(key);
                    if (itD != g_monDist.end()) curOff = itD->second;
                    float minOff = -(rSt.distance - 0.65f);
                    if (minOff > -0.15f) minOff = -0.15f;
                    float nextOff = Clampf(curOff + act.grabJoyY * dtf * 1.40f, minOff, 2.8f);
                    g_monDist[key] = nextOff;
                    g_visMonDist[key] = nextOff;
                    MarkMonitorLayoutDirty();
                }
                if (fabsf(act.grabJoyX) > 0.12f) {
                    float curSc = 1.0f;
                    auto itS = g_monScale.find(key);
                    if (itS != g_monScale.end() && itS->second > 0.05f) curSc = itS->second;
                    float nextSc = Clampf(curSc + act.grabJoyX * dtf * 0.70f, 0.55f, 1.65f);
                    g_monScale[key] = nextSc;
                    g_visMonScale[key] = nextSc;
                    MarkMonitorLayoutDirty();
                }
            }
        } else {
            g_grabActiveSlot = -1;
            g_grabOffValid   = false;
        }
    } else {
        g_handRay.valid = false;
        g_handHit.hit = false;
        g_handActiveCtrl = -1;
        g_handDisp.ReleaseHeldButtons();
    }
    std::vector<DmVert>& screenMesh = slotMeshes[anchorIdx];
    // 跟随触发范围提示环：始终以当前视角中心（g_headRot）为原点绘制
    std::vector<DmVert> rangeRing;
    const bool rangeHintOn = (GetTickCount64() < g_rangeHintUntil);
    if (rangeHintOn) {
        float hy = 0.0f, hp = 0.0f, hr = 0.0f;
        DmHeadYawPitchRoll(g_headRot, &hy, &hp, &hr);
        Quat qView = QuatFromYawPitchRoll(hy, hp, 0.0f);
        M4 Rv = M4FromQuat(qView);
        DmPose viewPlane;
        viewPlane.rot = qView;
        viewPlane.pos = g_headPos + XformDir(Rv, Vec3(0, 0, -dRef));
        float rad = dRef * tanf(Rad(g_st.followRangeDeg > 0.5f ? g_st.followRangeDeg : 0.5f));
        DmBuildRangeRing(viewPlane, rad, rad * 0.012f + 0.004f, &rangeRing);
    }

    // 监控悬窗（下方）与状态显示（上方）：均固定在视角正中心的仰俯轴上（yaw=0），
    // 紧贴默认窗口上下边缘【外侧】放置（绝不遮挡桌面窗口），半透明显示。
    float uiDist = (dRef > 0.6f) ? (dRef - 0.06f) : (dRef * 0.92f);
    float defHalfW = 0.0f, defHalfH = 0.0f;
    DmComputeScreenHalfSize(rSt, slotAspect[anchorIdx], &defHalfW, &defHalfH);
    float winHalfPitch = atan2f(defHalfH, dRef);

    DmPose hudPose;
    float hudW = uiDist * 0.54f;
    float hudH = hudW * (float)g_hud.h / (float)g_hud.w;
    {
        float hudHalfAng = atan2f(hudH * 0.5f, uiDist);
        float hudPitch = Clampf(sp - winHalfPitch - hudHalfAng - Rad(1.5f), -Rad(70.0f), Rad(70.0f));
        Quat qh = QuatFromYawPitchRoll(sy, hudPitch, 0.0f);
        M4 Rh = M4FromQuat(qh);
        hudPose.rot = qh;
        hudPose.pos = XformDir(Rh, Vec3(0, 0, -uiDist));
    }
    std::vector<DmVert> hudQuad;
    DmBuildFlatQuad(hudPose, hudW, hudH, &hudQuad);

    bool toastVisible = GetTickCount64() < g_toastUntil;
    std::vector<DmVert> toastQuad;
    if (toastVisible && g_toast.srv) {
        DmPose tp;
        float tw = uiDist * 0.36f;
        float th = tw * (float)g_toast.h / (float)g_toast.w;
        float toastHalfAng = atan2f(th * 0.5f, uiDist);
        float toastPitch = Clampf(sp + winHalfPitch + toastHalfAng + Rad(1.5f), -Rad(70.0f), Rad(70.0f));
        Quat qt = QuatFromYawPitchRoll(sy, toastPitch, 0.0f);
        M4 Rt = M4FromQuat(qt);
        tp.rot = qt;
        tp.pos = XformDir(Rt, Vec3(0, 0, -uiDist));
        DmBuildFlatQuad(tp, tw, th, &toastQuad);
    }

    float ipd = g_st.ipdMm * 0.001f;
    float tanX = g_st.fovTanX > 0.05f ? g_st.fovTanX : 1.0f;
    float tanY = g_st.fovTanY > 0.05f ? g_st.fovTanY : 1.0f;
    M4 proj = MakeProjRow(tanX, tanY, 0.01f, 1000.0f);   // 官方日志：near 0.01 / far 1000

    // 3DOF 基底：相机始终跟随头部旋转（背景固定在空间中）
    for (int e = 0; e < 2; e++) {
        float eyeX = (e == 0 ? -0.5f : 0.5f) * ipd * (g_st.swapEyes ? -1.0f : 1.0f);
        M4 rot = M4FromQuat(g_headRot);
        Vec3 eyePos = g_headPos + XformDir(rot, Vec3(eyeX, 0, 0));
        M4 eyeAbs = rot;                       // 行向量：旋转在前三行
        eyeAbs.m[3][0] = eyePos.x;
        eyeAbs.m[3][1] = eyePos.y;
        eyeAbs.m[3][2] = eyePos.z;
        // ★ 面板物理布局：左眼那块 1600x1600 转了 90°(CW)、右眼转了 90°(CCW)，
        //   所以每只眼的画面要先反向转回去。滚转要作用在【整幅画面】上：
        //   视图矩阵（桌面/HUD）和背景射线向量都得用同一份"带滚转的朝向"，
        //   否则背景不跟着转，只有桌面被拧过去。
        float rollDeg = (e == 0) ? g_st.rollLeft : g_st.rollRight;
        M4 rotE = rot;
        if (fabsf(rollDeg) > 0.01f) {
            float hh = Rad(rollDeg) * 0.5f;
            Quat qr(cosf(hh), 0.0f, 0.0f, sinf(hh));   // 绕 +Z（视轴）
            rotE = Mul(rot, M4FromQuat(qr));
        }
        M4 eyeAbsE = rotE;
        eyeAbsE.m[3][0] = eyePos.x;
        eyeAbsE.m[3][1] = eyePos.y;
        eyeAbsE.m[3][2] = eyePos.z;
        M4 view = InverseRigid(eyeAbsE);

        g_gfx.BeginEyeOffscreen(view, proj);

        // 几何自检：把桌面四角投影到 NDC，确认是否居中/多大
        if (g_frameCount == 30 && !screenMesh.empty()) {
            M4 vp = Mul(view, proj);
            float mnx = 1e9f, mxx = -1e9f, mny = 1e9f, mxy = -1e9f;
            for (size_t k = 0; k < screenMesh.size(); k++) {
                const DmVert& v = screenMesh[k];
                float px = v.x * vp.m[0][0] + v.y * vp.m[1][0] + v.z * vp.m[2][0] + vp.m[3][0];
                float py = v.x * vp.m[0][1] + v.y * vp.m[1][1] + v.z * vp.m[2][1] + vp.m[3][1];
                float pw = v.x * vp.m[0][3] + v.y * vp.m[1][3] + v.z * vp.m[2][3] + vp.m[3][3];
                if (fabsf(pw) < 1e-6f) continue;
                float nx = px / pw, ny = py / pw;
                if (nx < mnx) mnx = nx; if (nx > mxx) mxx = nx;
                if (ny < mny) mny = ny; if (ny > mxy) mxy = ny;
            }
            char gbuf[256];
            sprintf(gbuf, "几何自检 eye%d: NDC x=%.3f..%.3f y=%.3f..%.3f 中心=(%.3f,%.3f) scale=%.3f dist=%.2f",
                    e, mnx, mxx, mny, mxy, (mnx+mxx)*0.5f, (mny+mxy)*0.5f, g_st.scale, g_st.distance);
            DmLog(gbuf);
        }

        Vec3 right = XformDir(rotE, Vec3(1, 0, 0));
        Vec3 up    = XformDir(rotE, Vec3(0, 1, 0));
        Vec3 fwd   = XformDir(rotE, Vec3(0, 0, -1));
        if (g_st.bgMode == 3) {
            if (g_cam.HasFrame()) {
                DmPassParams pp{};
                g_cam.calib.atwCapMs = g_st.passthroughCapMs;
                g_cam.calib.atwPredMs = g_st.passthroughPredMs;
                g_cam.calib.comYpr[1] = 8.4f;    // 对齐 6DoF 3D 世界空间与双目透视（由 15.0° 实拍校准下调 6.6° 消除竖直错位）
                M4 rotRaw = (g_headValid && g_st.imuEnabled != 0) ? M4FromQuat(g_headRawRot) : rot;
                g_cam.ComputeAtwMatrix(rotRaw, g_headValid && g_st.imuEnabled != 0, pp.atw);
                int camIdx = e ^ (g_cam.calib.swapEyes ? 1 : 0) ^ (g_st.swapEyes ? 1 : 0);
                float rCam[3][3];
                if (g_cam.calib.useBouguet) {
                    memcpy(rCam, g_cam.calib.rectMat[camIdx], sizeof(rCam));
                } else {
                    DmCam::MakeYPRMat(g_cam.calib.rectYpr[camIdx][0], g_cam.calib.rectYpr[camIdx][1],
                                      g_cam.calib.rectYpr[camIdx][2], rCam);
                }
                if (fabsf(g_cam.calib.comYpr[0]) > 0.001f || fabsf(g_cam.calib.comYpr[1]) > 0.001f ||
                    fabsf(g_cam.calib.comYpr[2]) > 0.001f) {
                    float rCom[3][3];
                    DmCam::MakeYPRMat(g_cam.calib.comYpr[0], g_cam.calib.comYpr[1], g_cam.calib.comYpr[2], rCom);
                    DmCam::MatMul3(rCam, rCom, pp.camR);
                } else {
                    memcpy(pp.camR, rCam, sizeof(pp.camR));
                }
                memcpy(pp.intr, g_cam.calib.intr[camIdx], sizeof(pp.intr));
                memcpy(pp.dist, g_cam.calib.dist[camIdx], sizeof(pp.dist));
                float ptScale = (g_st.passthroughScale > 0.2f) ? g_st.passthroughScale : 1.0f;
                pp.tanX = tanX / ptScale;
                pp.tanY = tanY / ptScale;
                float ipdMm = (g_cam.calib.ipdMm > 40.0f && g_cam.calib.ipdMm < 85.0f)
                              ? g_cam.calib.ipdMm
                              : ((g_st.ipdMm > 40.0f && g_st.ipdMm < 85.0f) ? g_st.ipdMm : 63.0f);
                float xcam = (camIdx == 0) ? -g_cam.calib.realBaseMm * 0.5f : g_cam.calib.realBaseMm * 0.5f;
                float xeye = (camIdx == 0) ? -ipdMm * 0.5f : ipdMm * 0.5f;
                float z0 = (g_st.passthroughDistMm > 200.0f) ? g_st.passthroughDistMm
                           : ((g_cam.calib.syncDistMm > 200.0f) ? g_cam.calib.syncDistMm : 1300.0f);
                pp.dx = (xeye - xcam) / z0;
                pp.gain = g_cam.agcGain * g_st.bgBrightness;
                pp.eyeOffsetU = (camIdx == 0) ? 0.0f : 0.5f;
                pp.mirrorX = ((g_st.passthroughMirror != 0) ^ (g_cam.calib.mirrorX != 0)) ? 1.0f : 0.0f;
                pp.gamma = g_cam.calib.gamma;
                g_gfx.DrawPassthrough(g_cam.srv, pp);
            } else {
                g_gfx.DrawBackground(9, 1.0f, right, up, fwd, tanX, tanY, NULL);
            }
        } else {
            bool isBlackBg = (g_st.bgMode == 2) ||
                             (g_st.bgMode == 0 && g_st.venvMode == 3 && wcsstr(g_st.panoPath, L"black360") != NULL);
            int bgMode = isBlackBg ? 9 : ((g_st.bgMode == 1) ? 1 : g_st.venvMode);   // 2=黑底 → 9 纯黑
            if (bgMode == 3) bgMode = 2;                      // 官方天空盒走全景采样
            if (bgMode == 2) {
                // 自定义全景：按类型/眼别选择采样方式
                int k = g_st.panoKind;
                if (k == 1) bgMode = 4;
                else if (k == 2) bgMode = (e == 0) ? 5 : 6;
                else if (k == 3) bgMode = (e == 0) ? 7 : 8;
            }
            bool needPano = (bgMode == 2 || (bgMode >= 3 && bgMode <= 8));
            ID3D11ShaderResourceView* pano = needPano ? g_panoSrv : NULL;
            if (needPano && !pano) bgMode = 1;
            if (bgMode >= 0)
                g_gfx.DrawBackground(bgMode, g_st.bgBrightness, right, up, fwd, tanX, tanY, pano);
        }

        if (!g_screenHidden && g_st.opacity > 0.001f) {
            bool rightEye = (e == 1) ^ (g_st.swapEyes != 0);
            for (int di = 0; di < drawCount; di++) {
                DmCapture& sc = g_caps[drawSlots[di]];
                if (!sc.srv || slotMeshes[di].empty()) continue;
                int s3d = slotS3d[di];
                float u0 = 0, u1 = 1, v0 = 0, v1 = 1;
                switch (s3d) {
                case 0: break;
                case 1:
                case 2:
                    if (rightEye) { u0 = 0.5f; u1 = 1.0f; } else { u0 = 0.0f; u1 = 0.5f; }
                    break;
                case 3:
                    if (rightEye) { v0 = 0.5f; v1 = 1.0f; } else { v0 = 0.0f; v1 = 0.5f; }
                    break;
                }
                if (s3d != 0 && g_st.parallax != 0.0f) {
                    float shift = g_st.parallax * (rightEye ? -1.0f : 1.0f);
                    u0 += shift; u1 += shift;
                }
                if (sc.curVisible && sc.curSrv && s3d == 0 && sc.w > 0 && sc.h > 0) {
                    float pw = (float)sc.curW / (float)sc.w;
                    float ph = (float)sc.curH / (float)sc.h;
                    float cu0 = sc.curU - (float)sc.curHotX / (float)sc.w;
                    float cv0 = sc.curV - (float)sc.curHotY / (float)sc.h;
                    g_gfx.SetCursorTexture(sc.curSrv);
                    g_gfx.SetCursorRect(cu0, cv0, cu0 + pw, cv0 + ph);
                } else {
                    g_gfx.SetCursorTexture(NULL);
                    g_gfx.SetCursorRect(0, 0, 0, 0);
                }
                g_gfx.SetUv(u0, v0, u1, v1);
                g_gfx.SetSurfaceMode(true, sc.texFmt == DXGI_FORMAT_R16G16B16A16_FLOAT, g_st.sharpness);
                g_gfx.DrawQuad(slotMeshes[di].data(), (int)slotMeshes[di].size(), sc.srv,
                               g_screenHidden ? 0.0f : rSt.opacity, false);
                g_gfx.SetSurfaceMode(false, false, 0.0f);
                g_gfx.SetCursorTexture(NULL);
                g_gfx.SetCursorRect(0, 0, 0, 0);
            }
            if (rangeHintOn && !rangeRing.empty() && g_cap.srv) {
                g_gfx.SetUv(-1.0f, -1.0f, -1.0f, -1.0f);     // 纯色
                g_gfx.DrawQuad(rangeRing.data(), (int)rangeRing.size(), g_cap.srv, 0.85f, false);
            }
        }

        // 绘制 6DoF 手柄 3D 模型 / 3DoF CF20 小长条（按各自独立模式渲染）
        if (!g_screenHidden) {
            if (g_st.handMode == DM_HAND_CONTROLLER) {
                for (int hi = 0; hi < 2; hi++) {
                    DmCtrlRawPose cp = g_pose.Controller(hi);
                    if (!cp.connected || !cp.posValid) continue;
                    g_ctrlMesh.DrawController(&g_gfx, hi, false, cp.pos, cp.rot, 0.96f);
                }
            } else if (g_st.handMode == DM_HAND_CF20) {
                if (g_cf20Active && g_cf20Pose.connected && g_cf20Pose.posValid) {
                    g_ctrlMesh.DrawController(&g_gfx, 1, true, g_cf20Pose.pos, g_cf20Pose.rot, 0.96f);
                }
            }
        }

        // 头手交互：绘制 3D 激光射线与命中准星（在屏幕上方渲染，无深度冲突）
        if (g_st.handMode != 0 && g_handRay.valid && !g_screenHidden) {
            DmInteractState ist = g_hand.State();
            float lr = 0.35f, lg = 0.82f, lb = 1.00f, la = 0.82f;
            if (ist == DM_IS_GRABBING) {
                lr = 1.00f; lg = 0.72f; lb = 0.20f; la = 0.92f;
            } else if (ist == DM_IS_PRESSED || ist == DM_IS_DRAGGING) {
                lr = 0.25f; lg = 0.95f; lb = 0.55f; la = 0.95f;
            } else if (!g_handHit.hit) {
                lr = 0.35f; lg = 0.65f; lb = 0.95f; la = 0.38f;
            }
            if (g_st.handMode == DM_HAND_CONTROLLER || g_st.handMode == DM_HAND_CF20) {
                Vec3 beamEnd = g_handHit.hit ? g_handHit.worldPos : (g_handRay.origin + g_handRay.dir * 2.5f);
                std::vector<DmVert> beamVerts;
                DmBuildLaserBeam(g_handRay.origin, beamEnd, eyePos, 0.0022f, 0.0014f, &beamVerts);
                if (!beamVerts.empty()) {
                    g_gfx.DrawSolid(beamVerts.data(), (int)beamVerts.size(), lr, lg, lb, la);
                }
            }
            float retVis = (g_st.handMode == DM_HAND_HEAD_GAZE) ? g_gazeReticleAlpha : 1.0f;
            if (g_handHit.hit && retVis > 0.02f) {
                if (g_st.handMode == DM_HAND_HEAD_GAZE) {
                    // 头瞄指针：低干扰半透明小白点 + 柔和浅阴影（尽量不遮挡阅读与视频画面；捏合点击时微亮反馈）
                    float dotR = Clampf(g_handHit.dist * 0.0046f, 0.0046f, 0.015f);
                    bool pressing = (ist == DM_IS_PRESSED || ist == DM_IS_DRAGGING);
                    std::vector<DmVert> shOuter, shInner, dotV;
                    DmBuildDotWithShadow(g_handHit.worldPos, g_handHit.worldNormal, dotR,
                                         &shOuter, &shInner, &dotV);
                    if (!shOuter.empty())
                        g_gfx.DrawSolid(shOuter.data(), (int)shOuter.size(), 0.0f, 0.0f, 0.0f, (pressing ? 0.16f : 0.09f) * retVis);
                    if (!shInner.empty())
                        g_gfx.DrawSolid(shInner.data(), (int)shInner.size(), 0.0f, 0.0f, 0.0f, (pressing ? 0.36f : 0.22f) * retVis);
                    if (!dotV.empty()) {
                        float dr = pressing ? 0.72f : 1.0f;
                        float dg = 1.0f;
                        float db = pressing ? 0.85f : 1.0f;
                        float da = pressing ? 0.78f : 0.46f;
                        g_gfx.DrawSolid(dotV.data(), (int)dotV.size(), dr, dg, db, da * retVis);
                    }
                } else {
                    float retR = Clampf(g_handHit.dist * 0.0090f, 0.0085f, 0.034f);
                    std::vector<DmVert> retRing, retDot;
                    DmBuildReticle(g_handHit.worldPos, g_handHit.worldNormal, retR * 0.54f, retR, &retRing, &retDot);
                    if (!retRing.empty()) {
                        g_gfx.DrawSolid(retRing.data(), (int)retRing.size(), lr, lg, lb, 0.98f * retVis);
                    }
                    if (!retDot.empty()) {
                        g_gfx.DrawSolid(retDot.data(), (int)retDot.size(), 1.0f, 1.0f, 1.0f, 1.00f * retVis);
                    }
                }
            }
        }
        // 光学手部追踪：在「头手交互」模式下实时绘制双手 21 关节 3D 骨架
        if (g_st.handMode == DM_HAND_HEAD_GAZE && g_handSkelsValid) {
            for (int hi = 0; hi < 2; hi++) {
                if (!g_handSkels[hi].valid) continue;
                std::vector<DmVert> skBones, skJoints, skTips;
                DmBuildHandSkeleton(g_handSkels[hi].joints, eyePos, &skBones, &skJoints, &skTips);
                bool pinching = g_handSkels[hi].pinching;
                if (!skBones.empty()) {
                    g_gfx.DrawSolid(skBones.data(), (int)skBones.size(),
                                    pinching ? 0.28f : 0.32f,
                                    pinching ? 0.96f : 0.84f,
                                    pinching ? 0.62f : 1.00f, 0.88f);
                }
                if (!skJoints.empty()) {
                    g_gfx.DrawSolid(skJoints.data(), (int)skJoints.size(), 0.94f, 0.98f, 1.00f, 0.95f);
                }
                if (!skTips.empty()) {
                    g_gfx.DrawSolid(skTips.data(), (int)skTips.size(),
                                    pinching ? 0.20f : 0.55f,
                                    pinching ? 1.00f : 0.92f,
                                    pinching ? 0.52f : 1.00f, 0.98f);
                }
            }
        }

        if (g_hud.srv && (g_st.hudPanel || g_st.hudKeys)) {
            g_gfx.SetUv(0, 0, 1, 1);
            g_gfx.DrawQuad(hudQuad.data(), (int)hudQuad.size(), g_hud.srv, 0.62f, false);
        }
        if (toastVisible && g_toast.srv && toastQuad.size()) {
            float remain = (float)(g_toastUntil - GetTickCount64()) / 1500.0f;
            float a = Clampf(remain * 1.6f, 0.0f, 1.0f);
            g_gfx.SetUv(0, 0, 1, 1);
            g_gfx.DrawQuad(toastQuad.data(), (int)toastQuad.size(), g_toast.srv, a * 0.68f, false);
        }
        g_gfx.EndEye();
        // 眼镜第一视角截屏 / 录屏采集（同时支持单视角左眼与双视角左右双眼）
        if (g_gfx.eyeTex) {
            std::wstring saved;
            bool shotDone = false;
            g_rec.OnEyeRendered(e, g_gfx.dev, g_gfx.ctx, g_gfx.eyeTex, DmExeDir(),
                                &g_screenshotReq, &saved, &shotDone);
            if (shotDone) {
                DmWriteStr(L"capture", L"last_file", saved, DmIniPath());
                ToastShow(L"眼镜视角截屏已保存", 2200);
            }
        }
        // 畸变校正：把这只眼的画面按径向多项式重采样后贴到面板对应半边
        g_gfx.BlitEyeToRT(e == 0 ? 0 : perEyeW, perEyeW, perEyeH, g_st.lensK, g_st.lensD, g_st.lensScale,
                          g_st.lensMode, g_st.lensZoom,
                          (float)g_st.eyeMirrorX[e], (float)g_st.eyeMirrorY[e],
                          g_st.eyeDx[e] / (float)perEyeW, g_st.eyeDy[e] / (float)perEyeH,
                          Rad(g_st.eyeRot[e]) + (g_st.flip180 ? Rad(180.0f) : 0.0f));
    }
    // 校准图案：每只眼的四角彩块 + 中心十字（判断镜片实际覆盖面板的哪一块）
    if (g_st.alignOverlay) {
        const float W = (float)perEyeW, H = (float)perEyeH;
        for (int e = 0; e < 2; e++) {
            float x0 = (e == 0) ? 0.0f : W;
            g_gfx.FillRectPanel(x0, 0, W, 6, 1, 1, 1);            // 上边
            g_gfx.FillRectPanel(x0, H - 6, W, 6, 1, 1, 1);        // 下边
            g_gfx.FillRectPanel(x0, 0, 6, H, 1, 1, 1);            // 左边
            g_gfx.FillRectPanel(x0 + W - 6, 0, 6, H, 1, 1, 1);    // 右边
            g_gfx.FillRectPanel(x0 + W * 0.5f - 80, H * 0.5f - 5, 160, 10, 1, 1, 1);  // 中心十字
            g_gfx.FillRectPanel(x0 + W * 0.5f - 5, H * 0.5f - 80, 10, 160, 1, 1, 1);
            float b = 90;
            g_gfx.FillRectPanel(x0 + 12, 12, b, b, 1, 0, 0);                    // 左上 红
            g_gfx.FillRectPanel(x0 + W - 12 - b, 12, b, b, 0, 1, 0);            // 右上 绿
            g_gfx.FillRectPanel(x0 + 12, H - 12 - b, b, b, 0, 0, 1);            // 左下 蓝
            g_gfx.FillRectPanel(x0 + W - 12 - b, H - 12 - b, b, b, 1, 1, 0);    // 右下 黄
        }
    }
    if (g_out.IsValid()) g_out.Present(g_gfx.ctx, g_gfx.rtTex, g_st.vsync != 0);
    else Sleep(11);                 // 无头模式限一下速，别把 CPU 吃满
    g_frameCount++;
    g_fpsFrames++;
}

// 结束 SteamVR 进程（桌面模式期间防止它被自动拉起抢走面板）。返回成功结束的个数。
static int DmKillVrProcesses() {
    const wchar_t* names[] = { L"vrserver.exe", L"vrmonitor.exe", L"vrcompositor.exe",
                               L"vrdashboard.exe", L"vrstartup.exe" };
    int killed = 0;
    HANDLE hs = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hs == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe; ZeroMemory(&pe, sizeof(pe)); pe.dwSize = sizeof(pe);
    if (Process32FirstW(hs, &pe)) do {
        for (int i = 0; i < 5; i++) {
            if (!_wcsicmp(pe.szExeFile, names[i])) {
                HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (hp) { if (TerminateProcess(hp, 0)) killed++; CloseHandle(hp); }
            }
        }
    } while (Process32NextW(hs, &pe));
    CloseHandle(hs);
    return killed;
}

// ---------------------------------------------------------------- 主循环
static int RunDesktopMode() {
    timeBeginPeriod(1);
    DmLogInit();
    DmLog("=== 桌面模式启动（独立渲染，不经过 SteamVR）===");
    if (GetFileAttributesW(DmIniPath().c_str()) == INVALID_FILE_ATTRIBUTES) {
        DmSettings def;
        DmSettingsDefault(&def);
        DmSettingsSave(&def);
        DmLog("已生成默认配置 desktop_mode.ini");
    }
    DmSettingsLoad(&g_st);
    LoadMonitorLayout();
    g_settingsDirty = false;
    // 每次重开桌面模式都从 2D 开始（上次的 SBS 模式不带过来）
    if (g_st.sbsMode != 0) {
        g_st.sbsMode = 0;
        DmSettingsSave(&g_st);
        DmLog("启动：3D 模式已重置为 2D");
    }
    if (g_st.verboseLog) DmLogSetVerbose(true);
    DmLog("面板朝向：相机滚转 左%.0f°/右%.0f°，贴屏旋转 左%.0f°/右%.0f° 翻转180=%d | 跟随 move_rate=%.0f°/s settle=%.2fs tau=%.2fs | imu=%d src=%d", g_st.rollLeft, g_st.rollRight, g_st.eyeRot[0], g_st.eyeRot[1], g_st.flip180, g_st.moveRateDeg, g_st.settleSec, g_st.tau, g_st.imuEnabled, g_st.imuSource);
    DmLog("配置：distance=%.2f scale=%.2f curv=%.2f opacity=%.2f follow=%d monitor=%d sbs=%d lens=%d 0dof=%d",
          g_st.distance, g_st.scale, g_st.curvature, g_st.opacity, g_st.followMode, g_st.monitorIndex,
          g_st.sbsMode, g_st.lensMode, g_st.zeroDof);
    {
        float hw = g_st.distance * tanf(Rad(g_st.fovBaseDeg * 0.5f)) * g_st.scale;
        float ang = 2.0f * atanf(hw / (g_st.distance > 0.01f ? g_st.distance : 0.01f)) * 57.2958f;
        DmLog("几何：距离=%.3f 大小=%.2f 半宽=%.4f 角宽=%.2f°", g_st.distance, g_st.scale, hw, ang);
    }

    std::string err;
    if (!g_gfx.Create("", &err)) {
        DmLog("图形初始化失败：%s", err.c_str());
        MessageBoxW(NULL, L"图形初始化失败", L"桌面模式", MB_ICONERROR);
        return 1;
    }
    if (g_st.outputEnabled) {
        // 屏幕的插拔由客户端统一负责（DisplayPlugIn/Unplug 只调一次，避免重复造屏）。
        // 这里只负责等屏出现；等不到就报错退出，不再自己调 dll 或改显示拓扑。
        // 显示切换交给 dm_output.cpp 的 EnableGlassesDisplay（精确枚举 + 重试）
        bool ok = false;
        for (int attempt = 0; attempt < 24 && !ok; attempt++) {
            if (g_out.Create(g_gfx.dev, -1, &err, g_st.exclusive != 0)) { ok = true; break; }   // -1 = 自动找眼镜那块 3200x1600 屏
            if (attempt == 0) DmLog("等待眼镜显示器回到扩展模式…（VR 退出后需要几秒）");
            Sleep(500);
        }
        if (!ok) {
            DmLog("输出窗口创建失败：%s", err.c_str());
            MessageBoxW(NULL, L"找不到眼镜显示器（需要先把它设为扩展屏）", L"桌面模式", MB_ICONERROR);
            return 1;
        }
    } else {
        DmLog("无头模式：不建输出窗口，只渲染到内存（用于调试/截图）");
    }
    g_hud.Ensure(g_gfx.dev);
    SyncCaptureMonitors(true);
    if (g_capCount == 0) {
        DmLog("屏幕采集启动失败：未找到可用显示器");
    } else if (g_capCount == 1 && g_st.sbsMode != 0) {
        g_monS3d[MonKeyUpper(g_caps[0].device)] = g_st.sbsMode;
    }
    DmPushGlassesToOuterEdge(true);
    RefreshGlassesRect();
    DmWriteInt(L"capture", L"recording", 0, DmIniPath());
    g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, LowLevelMouseProc, GetModuleHandleW(NULL), 0);
    if (!g_mouseHook) DmLog("警告：WH_MOUSE_LL 低级鼠标钩子安装失败 err=%lu", (unsigned long)GetLastError());
    {
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExW(DmIniPath().c_str(), GetFileExInfoStandard, &fa))
            g_iniStamp = fa.ftLastWriteTime;
    }
    int fail[32], nf = 0;
    int nfail = g_hk.Install(g_st, fail, &nf);
    if (nfail) ToastShow(Fmt(L"%d 个热键被占用，见监控面板", nfail), 4000);
    if (g_st.bgMode != 3) {
        g_prevBgMode = g_st.bgMode; g_prevVenvMode = g_st.venvMode;
        g_st.lastBgMode = g_st.bgMode; g_st.lastVenvMode = g_st.venvMode;
    } else {
        g_prevBgMode = g_st.lastBgMode; g_prevVenvMode = g_st.lastVenvMode;
    }
    ReloadPanorama();
    g_ctrlMesh.Init(&g_gfx, DmExeDir());
    g_hand.SetMode((DmHandMode)g_st.handMode);
    // 启动华为 CF20 3DoF 蓝牙手柄后台自动发现（支持目标 MAC 绑定直连）
    g_cf20.SetTargetMac(WideToAsciiStr(g_st.cf20TargetMac));
    g_cf20.Start();
    // 保持 Sync6DofBackend() 在 g_hmdPose.Start() 之前，先预装 BufferCB 分流与 GuardedVr6Init 串行守卫
    Sync6DofBackend();
    SyncPassthroughCam();

    g_imu.gyroScale = g_st.gyroScale;
    g_imu.accelScale = g_st.accelScale;
    g_imu.mapMode = g_st.imuMap;
    if (g_st.imuEnabled && g_st.imuSource == 1) g_hmdPose.Start();
    if (g_st.imuEnabled && g_st.imuSource == 0) {
        g_imu.Start();   // HID 自研解析（备用）
        // 仅在使用自研 HID IMU 时等待首帧（避免默认 imuSource==1 或 3DoF 裸机启动白等 2.3 秒）
        for (int i = 0; i < 200 && !g_imu.Connected(); i++) Sleep(10);
        Sleep(150);
        float w, x, y, z;
        g_imu.GetQuat(&w, &x, &y, &z);
        g_headRot = Quat(w, x, y, z);
        g_headValid = g_imu.Connected();
        if (g_headValid) {
            float hy, hp, hr;
            DmHeadYawPitchRoll(g_headRot, &hy, &hp, &hr);
            DmLog("IMU 首帧：q=(%.3f %.3f %.3f %.3f) yaw=%.1f pitch=%.1f roll=%.1f",
                  w, x, y, z, hy * 57.2958f, hp * 57.2958f, hr * 57.2958f);
        }
    }
    DmUiRegisterHotkey();
    g_scene.ResetToHead(g_headPos, g_headRot);
    StartBgMonitorThread();

    ULONGLONG tPrev = GetTickCount64();
    LARGE_INTEGER qDtFreq{}, qDtPrev{};
    QueryPerformanceFrequency(&qDtFreq);
    QueryPerformanceCounter(&qDtPrev);
    ULONGLONG tHud = 0, tStat = 0, tSettings = 0;
    g_fpsT0 = tPrev;

    while (!g_quit) {
        MSG msg;
        int pump = 0;
        while (pump++ < 64 && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_HOTKEY) {
                // 只用日志：动作统一由 Tick() 里的按键轮询触发，
                // 否则同一次按键会被 WM_HOTKEY 和轮询各触发一次（3D 模式会一次跳两档）
                DmLogV("WM_HOTKEY id=0x%X（忽略，动作由轮询触发）", (unsigned)msg.wParam);
                if (DmUiIsOurHotkey((int)msg.wParam)) OpenSettingsWindow();
            } else if (msg.message == WM_QUIT) {
                g_quit = true;
            } else {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (g_quit) break;
        // 客户端退出后自动关闭（启动时传入 --parent <pid>）
        if (g_parentProc) {
            if (WaitForSingleObject(g_parentProc, 0) == WAIT_OBJECT_0) {
                DmLog("客户端已退出，桌面模式随之关闭");
                break;
            }
        }

        ULONGLONG now = GetTickCount64();
        LARGE_INTEGER qDtNow{};
        QueryPerformanceCounter(&qDtNow);
        double dt = (qDtFreq.QuadPart > 0)
                  ? (double)(qDtNow.QuadPart - qDtPrev.QuadPart) / (double)qDtFreq.QuadPart
                  : (now - tPrev) / 1000.0;
        qDtPrev = qDtNow;
        if (dt < 0.0005) dt = 0.0005;
        if (dt > 0.05)   dt = 0.05;
        tPrev = now;

        g_hk.Tick(now, FireAction);
        // SteamVR 进程检测已移至后台监控线程，主渲染线程仅零开销读原子标志
        {
            static ULONGLONG tCheck = 0;
            static ULONGLONG tStartW = GetTickCount64();
            static int vrHits = 0;
            if (now - tCheck > 1000) {
                tCheck = now;
                bool vr = (InterlockedCompareExchange(&g_bgVrAlive, 0, 0) != 0);
                if (now - tStartW > 20000 && vr) {
                    vrHits++;
                    if (vrHits >= 3) {
                        int killed = DmKillVrProcesses();
                        DmLog("检测到 SteamVR 运行：已尝试结束 %d 个进程%s", killed,
                              killed > 0 ? "，继续渲染" : "（权限不足），让出屏幕并退出");
                        if (killed <= 0) g_quit = true;
                        vrHits = 0;
                    }
                } else {
                    vrHits = 0;
                }
            }
        }
        // 触发范围变了 → 在画面上显示 2 秒的范围圈
        if (g_lastRangeDeg != g_st.followRangeDeg) {
            g_lastRangeDeg = g_st.followRangeDeg;
            g_rangeHintUntil = now + 2000;
        }

        // 头姿（IMU）
        if (g_st.imuEnabled && g_imu.state == 3) {
            g_st.imuEnabled = 0;
            g_imu.Stop();
            ToastShow(L"IMU 数据不可用（陀螺仪噪声/零偏异常），已自动关闭头动");
            DmLog("IMU 数据自检未通过，已自动关闭头动（state=3）");
            MarkDirty();
        }
        if (!g_st.imuEnabled) {
            g_headRot = g_headRawRot = Quat();
            g_headValid = false;
        } else if (g_st.imuSource == 1) {
            // 官方 Hmd.dll::getRawPose 返回的是原始 9 轴数据：
            //   acc m/s² / gyro rad/s / mag µT（依据 K1=1/9.8、K2=π/180 与 imulog 格式）
            // 自己做 Mahony MARG 融合得到姿态四元数，而不是把加速度当角度用。
            static DmFusion fus = {0};
            static bool fusReady = false;
            static float baseYaw = 0.0f;
            static bool baseInit = false;
            float acc[3], gyro[3], mag[3], ts = 0, st = 0;
            if (g_hmdPose.ReadRaw(acc, gyro, mag, &ts, &st)) {
                if (!fusReady) { fus.Init(); fusReady = true; }
                // 灵敏度：角速度低于门限视为静止抖动 → 角速度归零，不积分不漂
                fus.gyroGate = Rad(g_st.gyroGateDeg > 0.0f ? g_st.gyroGateDeg : 0.0f);

                fus.Update(acc, gyro, mag, (float)dt);
                Quat q(fus.qw, fus.qx, fus.qy, fus.qz);

                // 大幅点头 / 拿起检测：保留原双向俯仰角速度峰值检测逻辑，仅文案更新为「大幅点头」
                if (g_st.autoRezero && GetTickCount64() > g_suppressAutoZeroUntil) {
                    const float kDevTrig    = 6.0f;     // m/s²（拿起/剧烈动作）
                    const float kGyroTrig   = 400.0f;   // °/s
                    const float kNodPeakDeg = 100.0f;   // 大幅点头：同一次动作内俯仰正负角速度峰值均需超过该值
                    const float kActDev     = 1.0f;     // 判定"动作窗口还没停"的低门槛
                    const float kActGyro    = 20.0f;
                    const ULONGLONG kQuietMs = 450;     // 动作停下后静止多久归零
                    float an = sqrtf(acc[0] * acc[0] + acc[1] * acc[1] + acc[2] * acc[2]);
                    float dev = fabsf(an - 9.8f);
                    float pitchDegS = gyro[0] * 57.29578f;   // Hmd.dll 原始 gyro[0] = 俯仰轴（点头）
                    float yawDegS   = gyro[1] * 57.29578f;   // gyro[1] = 偏航轴（摇头）
                    float gmag = sqrtf(gyro[0] * gyro[0] + gyro[1] * gyro[1] + gyro[2] * gyro[2]) * 57.29578f;
                    static float peakDev = 0.0f, peakGyro = 0.0f;
                    static float peakPitchPos = 0.0f, peakPitchNeg = 0.0f, peakYawAbs = 0.0f;
                    static bool  active = false;
                    static ULONGLONG tLastMotion = 0;
                    ULONGLONG nowH = GetTickCount64();
                    bool moving = (dev > kActDev) || (gmag > kActGyro);
                    if (moving) {
                        active = true;
                        tLastMotion = nowH;
                        if (dev > peakDev) peakDev = dev;
                        if (gmag > peakGyro) peakGyro = gmag;
                        if (pitchDegS > peakPitchPos) peakPitchPos = pitchDegS;
                        if (-pitchDegS > peakPitchNeg) peakPitchNeg = -pitchDegS;
                        if (fabsf(yawDegS) > peakYawAbs) peakYawAbs = fabsf(yawDegS);
                    } else if (active && nowH - tLastMotion > kQuietMs) {
                        active = false;
                        bool bigPickup = (peakDev > kDevTrig) || (peakGyro > kGyroTrig);
                        bool nod = (peakPitchPos >= kNodPeakDeg && peakPitchNeg >= kNodPeakDeg) &&
                                   (peakPitchPos >= peakYawAbs * 0.75f || peakPitchNeg >= peakYawAbs * 0.75f);
                        float pd = peakDev, pg = peakGyro, pp = peakPitchPos, pn = peakPitchNeg;
                        peakDev = peakGyro = peakPitchPos = peakPitchNeg = peakYawAbs = 0.0f;
                        if (nod || bigPickup) {
                            extern volatile LONG g_poseZeroReq;
                            g_poseZeroReq = 1;
                            DmLog("检测到%s（峰值 偏离%.2f m/s² / 角速度%.0f°/s / 俯仰+%.0f -%.0f°/s）后静止：已自动姿态归零",
                                  nod ? "快速点头重置定位" : "拿起/剧烈动作", pd, pg, pp, pn);
                            ToastShow(nod ? L"快速点头重置定位" : L"已自动归零（当前朝向=正前方）");
                        } else {
                            DmLogV("动作幅度不够（峰值 偏离%.2f m/s² / 角速度%.0f°/s / 俯仰+%.0f -%.0f°/s）：不归零",
                                   pd, pg, pp, pn);
                        }
                    }
                }

                // 起始姿态归零：仅归零水平偏航（baseYaw），绝不把初始俯仰/横滚焊进基准坐标系，
                // 从而保证物理重力 +Y 始终竖直，左右转头时桌面绝对不会越转越斜。
                extern volatile LONG g_poseZeroReq;
                bool didZeroNow = false;
                if (g_poseZeroReq) {
                    float by, bp, br;
                    DmHeadYawPitchRoll(q, &by, &bp, &br);
                    baseYaw = by; baseInit = true; g_poseZeroReq = 0;
                    g_oeResetReq = true;
                    didZeroNow = true;
                }
                else if (!baseInit || fus.frames < 45) {
                    float by, bp, br;
                    DmHeadYawPitchRoll(q, &by, &bp, &br);
                    baseYaw = by;
                    if (fus.frames >= 45) {
                        baseInit = true;
                        didZeroNow = true;   // 首次完成姿态收敛时同步把窗口与跟随原点对齐到当前视角中心
                    }
                }
                if (baseInit) {
                    Quat qYawInv = QuatFromYawPitchRoll(-baseYaw, 0.0f, 0.0f);
                    Quat rel = QNorm(QMul(qYawInv, q));               // 仅消除初始水平偏航，保持重力竖直
                    // 按轴取反：面板里可单独开关（这台机器的光学/面板朝向导致 pitch/roll 与 yaw 符号不同）
                    {
                        float hy, hp, hr;
                        DmHeadYawPitchRoll(rel, &hy, &hp, &hr);
                        if (g_st.swapPitchRoll) { float t = hp; hp = hr; hr = t; }   // 轴对调：pitch ↔ roll
                        if (g_st.invertPose) {
                            if (g_st.invertYaw)   hy = -hy;
                            if (g_st.invertPitch) hp = -hp;
                            if (g_st.invertRoll)  hr = -hr;
                        }
                        g_headRawRot = QuatFromYawPitchRoll(hy, hp, hr);
                        if (didZeroNow) {
                            g_headRot = g_headRawRot;
                            g_6dofRecenterReq = true;
                            g_scene.Recenter(Vec3(0, 0, 0), g_headRot);
                        }
                        // ---- 3DoF 防抖：阈值内（接近静止）滤波，阈值外（在转头）直接透传 ----
                        // 之前的自适应滤波在中等转速也有残留延迟；改成"只在静止时压抖动"：
                        //   |角速度| < oe_still_speed  → 启用 1€ 低通（截止频率低，抖动压得狠）
                        //   |角速度| > oe_still_speed×1.6 → 关闭滤波，原始姿态直通（零延迟）
                        // 用 1.6 倍迟滞避免在阈值附近来回切；切回滤波时把原始值喂进滤波器保持状态连续。
                        if (g_st.oeEnabled) {
                            static DmOneEuro oeY(90, 1.0, 0.05), oeP(90, 1.0, 0.05), oeR(90, 1.0, 0.05);
                            static bool oeReady = false;
                            static int  oeKey = -1;
                            static bool oeStill = true;
                            static bool oeUnwrapInit = false;
                            static double oePrevRawY = 0.0, oeUnwrapY = 0.0;
                            static double oePrevRawR = 0.0, oeUnwrapR = 0.0;
                            int key = (int)(g_st.oeMinCutoff * 1000.0f) * 100000
                                    + (int)(g_st.oeMoveCutoff * 1000.0f) * 10
                                    + (int)(g_st.oeStillSpeed * 10.0f);
                            double fq = 1.0 / ((dt > 1e-4) ? dt : 0.011);
                            if (!oeReady || key != oeKey) {
                                oeReady = true; oeKey = key;
                                DmLog("防抖：静止截止=%.2fHz 转动截止=%.2fHz 静止阈值=%.1f°/s（迟滞 1.5×）",
                                      g_st.oeMinCutoff, g_st.oeMoveCutoff, g_st.oeStillSpeed);
                            }
                            if (g_oeResetReq) {
                                oeY.reset(); oeP.reset(); oeR.reset();
                                oeUnwrapInit = false;
                                g_oeResetReq = false;
                                oeStill = true;
                            }
                            oeY.setFrequency(fq); oeP.setFrequency(fq); oeR.setFrequency(fq);
                            // 实测（头显戴好静止 60 秒）：角速度模长 均值 0.62、p99 2.15、最大 4.07 °/s
                            float spd = sqrtf(gyro[0] * gyro[0] + gyro[1] * gyro[1] + gyro[2] * gyro[2]) * 57.29578f;
                            float thrOn  = g_st.oeStillSpeed > 0.1f ? g_st.oeStillSpeed : 4.0f;
                            float thrOff = thrOn * 1.5f;
                            if (oeStill) { if (spd > thrOff) oeStill = false; }
                            else         { if (spd < thrOn)  oeStill = true;  }
                            // 静止 → 重滤波（1Hz，抖动压狠）；转动 → 轻滤波（15Hz，τ≈10ms），
                            // 只抹掉 IMU 离散更新造成的"一格一格"卡顿，不产生可感知延迟。
                            double mc = oeStill ? g_st.oeMinCutoff : g_st.oeMoveCutoff;
                            oeY.setParams(fq, mc, 0.0, 1.0);
                            oeP.setParams(fq, mc, 0.0, 1.0);
                            oeR.setParams(fq, mc, 0.0, 1.0);
                            const double kRad2Deg = 57.29577951308232, kDeg2Rad = 0.017453292519943295;
                            auto wrapDeg180 = [](double d) {
                                while (d > 180.0) d -= 360.0;
                                while (d < -180.0) d += 360.0;
                                return d;
                            };
                            double rawYDeg = hy * kRad2Deg;
                            double rawPDeg = hp * kRad2Deg;
                            double rawRDeg = hr * kRad2Deg;
                            if (!oeUnwrapInit) {
                                oeUnwrapInit = true;
                                oePrevRawY = oeUnwrapY = rawYDeg;
                                oePrevRawR = oeUnwrapR = rawRDeg;
                            } else {
                                oeUnwrapY += wrapDeg180(rawYDeg - oePrevRawY);
                                oePrevRawY = rawYDeg;
                                oeUnwrapR += wrapDeg180(rawRDeg - oePrevRawR);
                                oePrevRawR = rawRDeg;
                            }
                            hy = WrapPi((float)(oeY.filter(oeUnwrapY) * kDeg2Rad));
                            hp = (float)(oeP.filter(rawPDeg) * kDeg2Rad);
                            hr = WrapPi((float)(oeR.filter(oeUnwrapR) * kDeg2Rad));
                        }

                        // 静止抖动抑制：连续死区（不是"冻结"）
                        //   输出 = sign(x)·max(0, |x| - db)  → 小抖动被削掉，但输出始终连续，
                        //   不会出现"停住-突然跳"的卡顿（之前用 hold 导致特别卡）。
                        {
                            float db = Rad(g_st.poseDeadband > 0.0f ? g_st.poseDeadband : 0.0f);
                            if (db > 0.0001f) {
                                hy = (fabsf(hy) <= db) ? 0.0f : (hy - (hy > 0 ? db : -db));
                                hp = (fabsf(hp) <= db) ? 0.0f : (hp - (hp > 0 ? db : -db));
                                hr = (fabsf(hr) <= db) ? 0.0f : (hr - (hr > 0 ? db : -db));
                            }
                        }
                        g_headRot = QuatFromYawPitchRoll(hy, hp, hr);
                    }
                } else {
                    g_headRot = g_headRawRot = Quat();
                }

                {   // 详细融合姿态仅在 verbose 模式输出（避免每秒刷屏导致日志膨胀）
                    static ULONGLONG tL = 0;
                    ULONGLONG nowF = GetTickCount64();
                    if (nowF - tL > 1000) {
                        tL = nowF;
                        float yw, pt, rl;
                        fus.EulerDeg(&yw, &pt, &rl);
                        DmLogV("融合姿态 yaw=%.1f pitch=%.1f roll=%.1f | acc=(%.2f %.2f %.2f) gyro=(%.3f %.3f %.3f) mag=(%.1f %.1f %.1f)",
                               yw, pt, rl, acc[0], acc[1], acc[2], gyro[0], gyro[1], gyro[2], mag[0], mag[1], mag[2]);
                    }
                }
                g_headValid = true;
            } else {
                g_headValid = false;
            }

        } else if (g_imu.Connected()) {
            float w, x, y, z;
            g_imu.GetQuat(&w, &x, &y, &z);
            Quat q = QNorm(Quat(w, x, y, z));
            if (g_st.imuYawOffset != 0 || g_st.imuPitchOffset != 0 || g_st.imuRollOffset != 0) {
                Quat qo = QuatFromYawPitchRoll(Rad(g_st.imuYawOffset), Rad(g_st.imuPitchOffset), Rad(g_st.imuRollOffset));
                q = QMul(q, qo);
            }
            g_headRot = g_headRawRot = q;
            g_headValid = true;
        } else {
            g_headValid = false;
        }

        // 方案 A：VR6DOF.dll 6DoF 头显+双手手柄融合与无缝 3DoF 回退
        {
            Dm6DofState cur6State = g_6dof.State();
            if (cur6State != g_prev6DofState) {
                g_prev6DofState = cur6State;
                g_pose.SetOwnsUvcCamera(g_6dof.OwnsCamera());
                if (cur6State == DM_6DOF_RUNNING) {
                    SyncPassthroughCam();
                    ToastShow(L"6DoF 追踪已就绪", 1800);
                } else if (cur6State == DM_6DOF_FAILED) {
                    g_pose.ClearControllers();
                    SyncPassthroughCam();
                    DmLog("6DoF 初始化/运行失败，已自动无缝回退 3DoF");
                }
            }
            if (g_6dof.OwnsCamera() != g_pose.OwnsUvcCamera()) {
                g_pose.SetOwnsUvcCamera(g_6dof.OwnsCamera());
                SyncPassthroughCam();
            }

            LARGE_INTEGER qNow6{};
            QueryPerformanceCounter(&qNow6);
            uint64_t qpcTs = (uint64_t)qNow6.QuadPart;
            Quat rot3Dof = g_headRot;
            Quat rawRot3Dof = g_headRawRot;
            bool valid3Dof = g_headValid;

            if (!g_st.imuEnabled) {
                g_pose.UpdateFrom3Dof(Quat(), qpcTs, false, DM_POSE_NONE);
                g_pose.ClearControllers();
                g_headPos = Vec3(0, 0, 0);
            } else if (cur6State == DM_6DOF_RUNNING) {
                Dm6DofSample s6;
                if (g_6dof.Poll(&s6)) {
                    // 首次收敛或用户请求回中时，以当前头姿水平偏航 + 空间位置作为 (0,0,0) 基准
                    if (s6.headRotOk && (!g_6dofBaseInit || g_6dofRecenterReq)) {
                        float by = 0.0f, bp = 0.0f, br = 0.0f;
                        DmHeadYawPitchRoll(s6.headRot, &by, &bp, &br);
                        g_6dofBaseYaw = by;
                        g_6dofBaseInit = true;
                        g_6dofRecenterReq = false;
                        Quat qY = QuatFromYawPitchRoll(-g_6dofBaseYaw, 0.0f, 0.0f);
                        Vec3 originRot = XformDir(M4FromQuat(qY), s6.headPos);
                        g_pose.RecenterPos(originRot);
                    }

                    Quat qY = QuatFromYawPitchRoll(-g_6dofBaseYaw, 0.0f, 0.0f);
                    M4 rY = M4FromQuat(qY);

                    // 将头显与双手手柄转换到同一回中后的坐姿坐标系，确保手柄激光与视角严格对齐
                    for (int h = 0; h < 2; h++) {
                        DmCtrlRawPose cp = s6.ctrl[h];
                        if (cp.connected && cp.posValid) {
                            cp.rot = QNorm(QMul(qY, cp.rot));
                            cp.pos = (XformDir(rY, cp.pos) - g_pose.OriginPos()) * g_pose.Config().posScale;
                        }
                        g_pose.UpdateController(h, cp);
                    }

                    // 6DoF 手柄自定义按键映射 + 按键自动切换到 6DoF 手柄模式（未显式关闭交互时生效）
                    {
                        uint32_t btns = 0;
                        bool anyTrig = false;
                        for (int hi = 0; hi < 2; hi++) {
                            if (!s6.ctrl[hi].connected) continue;
                            btns |= s6.ctrl[hi].buttons;
                            if (s6.ctrl[hi].trigger > 0.65f || (s6.ctrl[hi].buttons & DM_BTN_TRIGGER) != 0)
                                anyTrig = true;
                        }
                        uint32_t rising = btns & ~g_prevCtrlBtns;
                        bool trigRise = anyTrig && !g_prevCtrlTrig;
                        if (g_st.handMode != DM_HAND_DISABLED && g_st.handMode != DM_HAND_CONTROLLER &&
                            (rising != 0 || trigRise)) {
                            g_st.handMode = DM_HAND_CONTROLLER;
                            g_hand.SetMode(DM_HAND_CONTROLLER);
                            g_handDisp.ReleaseHeldButtons();
                            SyncPassthroughCam();
                            MarkDirty();
                            SaveNow();
                            ToastShow(L"已自动切换：6DoF 手柄");
                        }
                        if (g_st.handMode == DM_HAND_CONTROLLER) {
                            if (trigRise && g_st.ctrlTrigger != 4 && g_st.ctrlTrigger != 7)
                                FireCtrlBindAction(g_st.ctrlTrigger);

                            if ((rising & DM_BTN_JOY_CLICK) != 0 && g_st.ctrlStickClick != 4 && g_st.ctrlStickClick != 7)
                                FireCtrlBindAction(g_st.ctrlStickClick);
                            if ((rising & DM_BTN_SECONDARY) != 0 && g_st.ctrlSecondary != 4 && g_st.ctrlSecondary != 7)
                                FireCtrlBindAction(g_st.ctrlSecondary);
                            if ((rising & DM_BTN_PRIMARY) != 0 && g_st.ctrlPrimary != 4 && g_st.ctrlPrimary != 7)
                                FireCtrlBindAction(g_st.ctrlPrimary);

                            // 左右菜单键：长按 0.75s 重置定位，短按松开触发菜单动作（默认更换透视与背景）
                            if ((btns & DM_BTN_MENU) != 0) {
                                if (g_ctrlMenuDownAt == 0) {
                                    g_ctrlMenuDownAt = now;
                                    g_ctrlMenuLongFired = false;
                                } else if (!g_ctrlMenuLongFired && (now - g_ctrlMenuDownAt >= 750)) {
                                    g_ctrlMenuLongFired = true;
                                    FireCtrlBindAction(g_st.ctrlHomeLong);
                                }
                            } else {
                                if (g_ctrlMenuDownAt != 0 && !g_ctrlMenuLongFired &&
                                    g_st.ctrlMenuClick != 4 && g_st.ctrlMenuClick != 7) {
                                    FireCtrlBindAction(g_st.ctrlMenuClick);
                                }
                                g_ctrlMenuDownAt = 0;
                                g_ctrlMenuLongFired = false;
                            }

                            // Home 键长按 0.75s 同样触发重置定位
                            if ((btns & DM_BTN_RECENTER) != 0) {
                                if (g_ctrlHomeDownAt == 0) {
                                    g_ctrlHomeDownAt = now;
                                    g_ctrlHomeFired = false;
                                } else if (!g_ctrlHomeFired && (now - g_ctrlHomeDownAt >= 750)) {
                                    g_ctrlHomeFired = true;
                                    FireCtrlBindAction(g_st.ctrlHomeLong);
                                }
                            } else {
                                g_ctrlHomeDownAt = 0;
                                g_ctrlHomeFired = false;
                            }
                        } else {
                            g_ctrlMenuDownAt = 0;
                            g_ctrlMenuLongFired = false;
                            g_ctrlHomeDownAt = 0;
                            g_ctrlHomeFired = false;
                        }
                        g_prevCtrlTrig = anyTrig;
                        g_prevCtrlBtns = btns;
                    }

                    if (s6.headRotOk) {
                        Quat hRot = QNorm(QMul(qY, s6.headRot));
                        Vec3 hPosRot = XformDir(rY, s6.headPos);
                        g_pose.UpdateFrom6Dof(hPosRot, hRot, qpcTs, true, s6.headPosOk, s6.relocalizing, (float)dt);
                        g_headRot    = g_pose.Head().rot;
                        g_headRawRot = hRot;
                        g_headPos    = g_pose.Head().pos;
                        g_headValid  = true;
                    } else {
                        // 6DoF 暂时失锁：平滑阻尼衰减 head.pos 并无缝沿用 3DoF 旋转
                        g_pose.UpdateFrom6Dof(Vec3(), rot3Dof, qpcTs, valid3Dof, false, s6.relocalizing, (float)dt);
                        g_headRot    = rot3Dof;
                        g_headRawRot = rawRot3Dof;
                        g_headPos    = g_pose.Head().pos;
                        g_headValid  = valid3Dof;
                    }
                } else {
                    g_pose.UpdateFrom6Dof(Vec3(), rot3Dof, qpcTs, valid3Dof, false, true, (float)dt);
                    g_headRot    = rot3Dof;
                    g_headRawRot = rawRot3Dof;
                    g_headPos    = g_pose.Head().pos;
                    g_headValid  = valid3Dof;
                }
            } else {
                // 3DoF 模式或 6DoF 尚未就绪/失败：若刚从 6DoF 切换则平滑阻尼回 (0,0,0)
                g_pose.UpdateFrom6Dof(Vec3(), rot3Dof, qpcTs, valid3Dof, false, false, (float)dt);
                g_headPos = g_pose.Head().pos;
            }

            // 华为 CF20 3DoF 蓝牙手柄：交互未关闭时后台轮询，按下任意键自动切入 3DoF 手柄模式并执行自定义映射
            {
                DmCtrlRawPose cfCtrl;
                bool cfVolUp = false, cfVolDn = false;
                g_rightIsCf20 = false;
                if (g_st.handMode != DM_HAND_DISABLED && g_cf20.Poll(g_pose.Head(), &cfCtrl, &cfVolUp, &cfVolDn)) {
                    g_cf20Pose   = cfCtrl;
                    g_cf20Active = (g_st.handMode == DM_HAND_CF20);
                    bool cfTrig = (cfCtrl.trigger > 0.65f) || ((cfCtrl.buttons & DM_BTN_TRIGGER) != 0);
                    bool cfPad  = ((cfCtrl.buttons & DM_BTN_PRIMARY) != 0);
                    bool cfBack = ((cfCtrl.buttons & DM_BTN_SECONDARY) != 0);
                    bool cfHome = ((cfCtrl.buttons & DM_BTN_RECENTER) != 0);
                    bool cfTrigRise  = cfTrig  && !g_cf20PrevTrig;
                    bool cfPadRise   = cfPad   && !g_cf20PrevPad;
                    bool cfBackRise  = cfBack  && !g_cf20PrevBack;
                    bool cfHomeRise  = cfHome  && !g_cf20PrevHome;
                    bool cfVolUpRise = cfVolUp && !g_cf20PrevVolUp;
                    bool cfVolDnRise = cfVolDn && !g_cf20PrevVolDn;
                    g_cf20VolUpNow = cfVolUp;
                    g_cf20VolDnNow = cfVolDn;
                    if (g_st.handMode != DM_HAND_CF20 &&
                        (cfTrigRise || cfPadRise || cfBackRise || cfHomeRise || cfVolUpRise || cfVolDnRise)) {
                        g_st.handMode = DM_HAND_CF20;
                        g_hand.SetMode(DM_HAND_CF20);
                        g_handDisp.ReleaseHeldButtons();
                        SyncPassthroughCam();
                        MarkDirty();
                        SaveNow();
                        g_cf20Active = true;
                        ToastShow(L"已自动切换：3DoF 手柄 (CF20)");
                    }
                    if (g_st.handMode == DM_HAND_CF20) {
                        auto fireCf20 = [&](int bindAct, bool rise) {
                            if (rise && bindAct != 0 && bindAct != 4 && bindAct != 7)
                                FireCtrlBindAction(bindAct);
                        };
                        fireCf20(g_st.cf20Trigger,  cfTrigRise);
                        fireCf20(g_st.cf20PadClick, cfPadRise);
                        fireCf20(g_st.cf20Back,     cfBackRise);
                        fireCf20(g_st.cf20Home,     cfHomeRise);
                        fireCf20(g_st.cf20VolUp,    cfVolUpRise);
                        fireCf20(g_st.cf20VolDown,  cfVolDnRise);
                    }
                    g_cf20PrevTrig  = cfTrig;
                    g_cf20PrevPad   = cfPad;
                    g_cf20PrevBack  = cfBack;
                    g_cf20PrevHome  = cfHome;
                    g_cf20PrevVolUp = cfVolUp;
                    g_cf20PrevVolDn = cfVolDn;
                } else {
                    g_cf20Active    = false;
                    g_cf20Pose      = DmCtrlRawPose{};
                    g_cf20PrevTrig  = false;
                    g_cf20PrevPad   = false;
                    g_cf20PrevBack  = false;
                    g_cf20PrevHome  = false;
                    g_cf20PrevVolUp = false;
                    g_cf20PrevVolDn = false;
                    g_cf20VolUpNow  = false;
                    g_cf20VolDnNow  = false;
                }
            }
            // 每 500ms 将 3DoF/6DoF 手柄在线状态与真实电量写入共享内存，供客户端首页显示
            static ULONGLONG s_lastCtrlTelMs = 0;
            ULONGLONG telNow = GetTickCount64();
            if (telNow - s_lastCtrlTelMs >= 500ULL) {
                s_lastCtrlTelMs = telNow;
                HwVrCtrlTelemetry tel{};
                tel.source     = 2;
                tel.is6DofMode = g_6dof.IsRunning() ? 1 : 0;
                tel.cf20Conn   = g_cf20.IsConnected() ? 1 : 0;
                tel.cf20Bat    = tel.cf20Conn ? g_cf20.Battery() : 0;
                std::string mac = g_cf20.ConnectedMac();
                if (!mac.empty()) strncpy(tel.cf20Mac, mac.c_str(), sizeof(tel.cf20Mac) - 1);
                if (g_6dof.IsRunning()) {
                    Dm6DofSample s6;
                    if (g_6dof.Poll(&s6)) {
                        tel.left6Conn  = s6.ctrl[0].connected ? 1 : 0;
                        tel.left6Bat   = s6.ctrl[0].connected ? s6.ctrl[0].battery : 0;
                        tel.right6Conn = s6.ctrl[1].connected ? 1 : 0;
                        tel.right6Bat  = s6.ctrl[1].connected ? s6.ctrl[1].battery : 0;
                    }
                }
                HwVrCtrlTelemetryWrite(tel);
            }
        }

        bool anyNeedRestart = false;
        for (int ci = 0; ci < g_capCount && ci < kMaxScreens; ci++) {
            if (g_caps[ci].started && g_caps[ci].Acquire()) {
                if (ci == 0) g_capFramesStat++;
            }
            if (g_caps[ci].needRestart) anyNeedRestart = true;
            g_caps[ci].UpdateCursor(g_gfx.dev);
        }
        bool dispChanged = (InterlockedExchange(&g_dmDisplayChanged, 0) != 0);
        if (dispChanged || anyNeedRestart || (g_capRetryAt > 0 && now >= g_capRetryAt) || g_capCount == 0 || (now - g_lastTopoCheck > 5000)) {
            bool dueRetry = (g_capRetryAt > 0 && now >= g_capRetryAt);
            if (dueRetry) g_capRetryAt = 0;
            g_lastTopoCheck = now;
            if (g_out.IsValid() && (dispChanged || anyNeedRestart || dueRetry || g_capCount == 0)) {
                g_out.SyncPosition(g_gfx.dev);
                RefreshGlassesRect();
            }
            auto curMons = DmEnumMonitors(g_out.deviceName);
            std::wstring sig = BuildMonTopoSig(curMons);
            if (dispChanged || anyNeedRestart || dueRetry || sig != g_monTopoSig || g_capCount == 0) {
                if (g_out.IsValid() && !(dispChanged || anyNeedRestart || dueRetry || g_capCount == 0)) {
                    g_out.SyncPosition(g_gfx.dev);
                    RefreshGlassesRect();
                }
                DmLog("检测到显示器拓扑变化或采集需恢复，同步更新多屏采集/排布");
                DmPushGlassesToOuterEdge(false);
                SyncCaptureMonitors(anyNeedRestart || dueRetry);
            }
        }

        // 消费低级鼠标钩子捕获的任意位置拖动位移：遵循鼠标所在屏幕，水平支持 360° 无限环绕中心点拖动
        {
            LONG dx = InterlockedExchange(&g_llDragDx, 0);
            LONG dy = InterlockedExchange(&g_llDragDy, 0);
            if (dx != 0 || dy != 0) {
                std::wstring targetDev = !g_llDragTargetDev.empty() ? g_llDragTargetDev : GetCursorTargetDevice();
                if (!targetDev.empty()) {
                    std::wstring key = MonKeyUpper(targetDev);
                    float refW = 1920.0f, refH = 1080.0f;
                    for (int i = 0; i < g_capCount && i < kMaxScreens; i++) {
                        if (_wcsicmp(g_caps[i].device.c_str(), targetDev.c_str()) == 0) {
                            if (g_caps[i].monW > 0) refW = (float)g_caps[i].monW;
                            if (g_caps[i].monH > 0) refH = (float)g_caps[i].monH;
                            break;
                        }
                    }
                    float dScale = (g_st.distance > 0.5f) ? g_st.distance : 2.0f;
                    MonPan& mp = g_monPan[key];
                    mp.x += (float)dx * (1.5f * dScale / refW);
                    mp.y = Clampf(mp.y - (float)dy * (1.0f * dScale / refH), -4.0f, 4.0f);
                    MarkMonitorLayoutDirty();
                }
            }
            // 消费 Ctrl+Alt + 滚轮缩放：遵循鼠标所在屏幕，仅独立调整该屏幕大小
            LONG wDelta = InterlockedExchange(&g_llWheelDelta, 0);
            if (wDelta != 0) {
                std::wstring targetDev = !g_llWheelTargetDev.empty() ? g_llWheelTargetDev : GetCursorTargetDevice();
                if (!targetDev.empty()) {
                    std::wstring key = MonKeyUpper(targetDev);
                    float cur = 1.0f;
                    auto itS = g_monScale.find(key);
                    if (itS != g_monScale.end() && itS->second > 0.05f) cur = itS->second;
                    float notches = (float)wDelta / (float)WHEEL_DELTA;
                    float next = Clampf(cur * powf(1.06f, notches), 0.35f, 3.0f);
                    g_monScale[key] = next;
                    if (g_visMonScale.find(key) == g_visMonScale.end()) g_visMonScale[key] = cur;
                    MarkMonitorLayoutDirty();
                    wchar_t tb[64]; swprintf(tb, 64, L"当前屏幕缩放：%.2f×", next);
                    ToastShow(tb, 900);
                }
            }
            // 90Hz 流式插值每块屏幕的独立拖动偏移与独立缩放倍率
            float aPan = 1.0f - expf(-(float)((dt > 0.0005 && dt < 0.1) ? dt : 0.011) / 0.045f);
            for (auto& kv : g_monPan) {
                MonPan& vp = g_visMonPan[kv.first];
                vp.x += (kv.second.x - vp.x) * aPan;
                vp.y += (kv.second.y - vp.y) * aPan;
                if (fabsf(vp.x - kv.second.x) < 0.0005f) vp.x = kv.second.x;
                if (fabsf(vp.y - kv.second.y) < 0.0005f) vp.y = kv.second.y;
            }
            for (auto& kv : g_monScale) {
                auto vit = g_visMonScale.find(kv.first);
                if (vit == g_visMonScale.end()) { g_visMonScale[kv.first] = kv.second; continue; }
                vit->second += (kv.second - vit->second) * aPan;
                if (fabsf(vit->second - kv.second) < 0.0005f) vit->second = kv.second;
            }
            for (auto& kv : g_monDist) {
                auto vit = g_visMonDist.find(kv.first);
                if (vit == g_visMonDist.end()) { g_visMonDist[kv.first] = kv.second; continue; }
                vit->second += (kv.second - vit->second) * aPan;
                if (fabsf(vit->second - kv.second) < 0.0005f) vit->second = kv.second;
            }
        }
        if (g_st.bgMode == 3) {
            g_cam.RecordPose(g_headRawRot, g_headValid && g_st.imuEnabled != 0);
            g_cam.UploadToGpu(g_gfx.dev, g_gfx.ctx);
            if (!g_cam.HasFrame() && !g_camErrToasted && g_camStartTick > 0 && now - g_camStartTick > 2200) {
                g_camErrToasted = true;
                std::wstring msg = L"未检测到 6DoF 透视摄像头（请检查套件 USB 连接）";
                if (!g_cam.lastErr.empty()) {
                    int wl = MultiByteToWideChar(CP_UTF8, 0, g_cam.lastErr.c_str(), (int)g_cam.lastErr.size(), NULL, 0);
                    if (wl > 0) {
                        std::wstring w(wl, 0);
                        MultiByteToWideChar(CP_UTF8, 0, g_cam.lastErr.c_str(), (int)g_cam.lastErr.size(), &w[0], wl);
                        msg = L"透视失败：" + w;
                    }
                }
                ToastShow(msg, 3800);
            }
        }

        // 调试：给头姿叠加模拟角度，用于验证背景是否随头部旋转（3DOF）
        if (g_st.simYaw != 0.0f || g_st.simPitch != 0.0f) {
            static ULONGLONG tSim = 0;
            ULONGLONG nowSim = GetTickCount64();
            if (nowSim - tSim > 1000) {
                tSim = nowSim;
                float sy, sp, sr;
                DmHeadYawPitchRoll(g_headRot, &sy, &sp, &sr);
                char sb[160];
                sprintf(sb, "模拟注入 sim_yaw=%.1f sim_pitch=%.1f → 姿态 yaw=%.1f pitch=%.1f",
                        g_st.simYaw, g_st.simPitch, sy * 57.2958f, sp * 57.2958f);
                DmLog(sb);
            }
            Quat qs = QuatFromYawPitchRoll(Rad(g_st.simYaw), Rad(g_st.simPitch), 0.0f);
            g_headRot = QMul(qs, g_headRot);
        }
        // 流式平滑插值（90Hz 追随 distance / scale / curvature / opacity，拖动滑条无阶梯感）
        if (!g_visInit) {
            g_visSt = g_st;
            g_visInit = true;
        } else {
            float a = 1.0f - expf(-(float)((dt > 0.0005 && dt < 0.1) ? dt : 0.011) / 0.055f);
            float prevD = g_visSt.distance, prevS = g_visSt.scale, prevC = g_visSt.curvature, prevO = g_visSt.opacity;
            float prevPX = g_visSt.panX, prevPY = g_visSt.panY;
            g_visSt = g_st;
            g_visSt.distance  = prevD + (g_st.distance  - prevD) * a;
            g_visSt.scale     = prevS + (g_st.scale     - prevS) * a;
            g_visSt.curvature = prevC + (g_st.curvature - prevC) * a;
            g_visSt.opacity   = prevO + (g_st.opacity   - prevO) * a;
            g_visSt.panX      = prevPX + (g_st.panX     - prevPX) * a;
            g_visSt.panY      = prevPY + (g_st.panY     - prevPY) * a;
            if (fabsf(g_visSt.distance  - g_st.distance)  < 0.0005f) g_visSt.distance  = g_st.distance;
            if (fabsf(g_visSt.scale     - g_st.scale)     < 0.0005f) g_visSt.scale     = g_st.scale;
            if (fabsf(g_visSt.curvature - g_st.curvature) < 0.05f)   g_visSt.curvature = g_st.curvature;
            if (fabsf(g_visSt.opacity   - g_st.opacity)   < 0.001f)  g_visSt.opacity   = g_st.opacity;
            if (fabsf(g_visSt.panX      - g_st.panX)      < 0.0005f) g_visSt.panX      = g_st.panX;
            if (fabsf(g_visSt.panY      - g_st.panY)      < 0.0005f) g_visSt.panY      = g_st.panY;
        }
        DmSettings sceneSt = g_visSt;
        if (g_multiForceHover) sceneSt.followMode = 0;
        // 屏幕锚定在回中原点 (0,0,0)，6DoF 坐姿头部平移仅作用于每眼视图矩阵，使虚拟屏在 3D 空间稳如磐石
        g_scene.Update((float)dt, Vec3(0, 0, 0), g_headRot, sceneSt, false);

        if (now - tHud > 1000 || (g_toastText != g_toastShown && now < g_toastUntil)) {
            tHud = now;
            if (g_st.hudPanel) {
                // 横向/竖向两种纹理尺寸（换方向时重建纹理）
                bool vert = (g_st.hudPos == 1 || g_st.hudPos == 2);
                uint32_t wantW = vert ? 620u : 1400u;
                uint32_t wantH = vert ? 900u : 520u;
                if (g_hud.w != wantW || g_hud.h != wantH) {
                    g_hud.Destroy();
                    g_hud.w = wantW; g_hud.h = wantH;
                }
                DmHudData d;
                BuildHudData(&d);
                g_hud.Rebuild(g_gfx.dev, g_gfx.ctx, d, g_st.hudFontPx);
            }
            if (!g_toastText.empty() && g_toastText != g_toastShown) {
                g_toast.Rebuild(g_gfx.dev, g_gfx.ctx, g_toastText, g_st.hudFontPx);   // 与监控面板字号统一
                g_toastShown = g_toastText;
            }
        }

        if (now - tStat > 500) {
            double secs = (now - g_fpsT0) / 1000.0;
            g_renderFps = g_fpsFrames / (secs > 0.001 ? secs : 1.0);
            g_capFps = g_capFramesStat / (secs > 0.001 ? secs : 1.0);
            g_frameMs = g_fpsFrames > 0 ? (secs * 1000.0 / g_fpsFrames) : 0.0;
            g_fpsT0 = now; g_fpsFrames = 0; g_capFramesStat = 0;
            tStat = now;
            if (g_st.verboseLog)
                DmLogV("fps=%.1f cap=%.1f frame=%.2fms imu=%d yaw=%.1f", g_renderFps, g_capFps, g_frameMs,
                       g_headValid ? 1 : 0, [&]{ float a,b,c; DmHeadYawPitchRoll(g_headRot,&a,&b,&c); return a*57.2958f; }());

            // 出图健康检查：缓存刷新率，避免每 500ms 在渲染线程调用 EnumDisplaySettingsW 引起微卡顿
            if (g_st.vsync != 0 && g_out.IsValid()) {
                static uint32_t cachedHz = 0;
                if (cachedHz == 0) {
                    cachedHz = 90;
                    DEVMODEW dm; ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
                    if (!g_out.deviceName.empty() && EnumDisplaySettingsW(g_out.deviceName.c_str(), ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
                        cachedHz = dm.dmDisplayFrequency;
                }
                if (g_renderFps > cachedHz * 1.5 && !g_scanWarned) {
                    g_scanWarned = true;
                    DmLog("★ 警告：输出端没有按垂直同步供帧（fps=%.0f >> %uHz），这块屏很可能没有真正在出画面"
                          "（面板待机 / 被 VR 运行时留在 direct mode）。先看重启后 Windows 桌面能不能显示在这块屏上。",
                          g_renderFps, cachedHz);
                } else if (g_renderFps <= cachedHz * 1.5) {
                    g_scanWarned = false;
                }
            }
        }

        // 鼠标约束兜底：无论眼镜屏排布在上下左右哪一侧，只要落入眼镜屏就立即拉回最近的非眼镜屏安全边界
        if (g_st.keepMouseOut && g_out.IsValid()) {
            static ULONGLONG tMouse = 0;
            if (now - tMouse > 25) {
                tMouse = now;
                POINT pt;
                if (GetCursorPos(&pt) && g_glassesRectValid &&
                    pt.x >= g_glassesRect.left && pt.x < g_glassesRect.right &&
                    pt.y >= g_glassesRect.top  && pt.y < g_glassesRect.bottom) {
                    POINT safe = ClampToSafeMonitor(pt);
                    SetCursorPos(safe.x, safe.y);
                }
            }
        }

        if (now - tSettings > 300) { tSettings = now; CheckSettingsFile(); }
        if (g_settingsDirty && now - g_lastSave > 1200) SaveNow();
        if (g_monLayoutDirtyAt > 0 && now >= g_monLayoutDirtyAt) SaveMonitorLayout();

        LARGE_INTEGER qFrame0{}, qFrame1{}, qFreq{};
        QueryPerformanceFrequency(&qFreq);
        QueryPerformanceCounter(&qFrame0);
        RenderFrame(dt);
        QueryPerformanceCounter(&qFrame1);

        // 仅当 VSync 连续 5 帧以上未生效（单帧耗时 < 2.0ms，面板待机/未消费帧）时启用 QPC 精准限速，
        // 避免正常 90Hz VSync 下再叠一次 Sleep() 导致掉帧/卡顿。
        if (g_st.vsync != 0 && g_out.IsValid() && qFreq.QuadPart > 0) {
            static int fastFrames = 0;
            double frameMs = (double)(qFrame1.QuadPart - qFrame0.QuadPart) * 1000.0 / (double)qFreq.QuadPart;
            if (frameMs < 2.0) {
                if (++fastFrames >= 5) {
                    double targetMs = 11.0;
                    double rem = targetMs - frameMs;
                    if (rem > 1.5) Sleep((DWORD)(rem - 1.0));
                }
            } else {
                fastFrames = 0;
            }
        }
        if (g_st.dumpFrame > 0 && (int)g_frameCount == g_st.dumpFrame) {
            DumpRTToBmp(g_gfx.dev, g_gfx.ctx, g_gfx.rtTex, (DmExeDir() + L"\\frame_dump.bmp").c_str());
            DumpRTToBmp(g_gfx.dev, g_gfx.ctx, g_cap.tex, (DmExeDir() + L"\\capture_dump.bmp").c_str());
            DumpRTToBmp(g_gfx.dev, g_gfx.ctx, g_hud.tex, (DmExeDir() + L"\\hud_dump.bmp").c_str());
        }
    }

    SaveNow();
    SaveMonitorLayout();
    StopBgMonitorThread();
    g_rec.Destroy();
    DmWriteInt(L"capture", L"recording", 0, DmIniPath());
    if (g_mouseHook) { UnhookWindowsHookEx(g_mouseHook); g_mouseHook = NULL; }
    g_hk.Uninstall();
    g_handDisp.ReleaseHeldButtons();
    g_handTrack.Stop();
    g_cf20.Stop();
    g_6dof.Stop();
    g_cam.Stop();
    g_cam.ReleaseGpu();
    g_imu.Stop();
    for (int i = 0; i < kMaxScreens; i++) g_caps[i].Stop();
    g_hud.Destroy();
    g_toast.Destroy();
    g_ctrlMesh.Destroy(&g_gfx);
    if (g_panoSrv) g_gfx.ReleaseSrv(g_panoSrv);
    g_out.Destroy();
    g_gfx.Destroy();
    DmLog("=== 桌面模式退出 ===");
    timeEndPeriod(1);
    return 0;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR cmdline, int) {
    // 解析 --parent <pid>：由客户端拉起时，客户端退出后本程序自动退出
    {
        std::wstring cl = GetCommandLineW();
        size_t p = cl.find(L"--parent");
        if (p != std::wstring::npos) {
            int pid = _wtoi(cl.c_str() + p + 8);
            if (pid > 0) g_parentProc = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
        }
    }
    // ★ 必须在任何窗口/显示器查询之前设置：不然眼镜屏（150% 缩放）会被 Windows
    //   缩成 2133x1067 的逻辑尺寸，交换链和客户区对不上，画面出不来。
    {
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        typedef BOOL (WINAPI* PFN_SetCtx)(HANDLE);
        PFN_SetCtx setCtx = u32 ? (PFN_SetCtx)GetProcAddress(u32, "SetProcessDpiAwarenessContext") : NULL;
        if (!setCtx || !setCtx((HANDLE)-4 /* PER_MONITOR_AWARE_V2 */)) SetProcessDPIAware();
    }
    HANDLE once = CreateMutexW(NULL, TRUE, L"HwVRDesktop_SingleInstance");
    if (once && GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(NULL, L"桌面模式已经在运行了。\n（如果屏上是黑的，先把旧的那个关掉：任务管理器结束 HwVRDesktop.exe）",
                    L"桌面模式", MB_ICONINFORMATION);
        return 0;
    }
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    int rc = RunDesktopMode();
    CoUninitialize();
    return rc;
}
