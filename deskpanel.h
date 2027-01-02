// deskpanel.h —— 桌面投屏页面（内嵌于主客户端「桌面投屏」导航页，实时写入 desktop_mode.ini 热重载）
// 功能分层：
//   1. 投屏屏幕（直接罗列当前所有可用显示器，勾选即显示，支持最多 4 屏同时弧面投影 + 新建/移除虚拟屏）
//   2. 画面与空间参数（合理范围：距离 1.2~3.5m / 大小 0.65~1.45× / 曲面 0~100% / 透明度 / 超分 / 锐化；不含俯仰角）
//   3. 背景、3D 与头部跟随（渐变天空 / 官方全景 / 纯黑 / 双目透视 / 导入图片二级格式菜单 + 跟随/悬停 + 定位重置 + 快捷键）
#pragma once
#include <algorithm>
#include <vector>
#include <string>

#define IDC_DP_SHOW         1201
#define IDC_DP_BG           1202
#define IDC_DP_S3D          1203
#define IDC_DP_FOLLOW       1204
#define IDC_DP_DOFMODE      1205
#define IDC_DP_HANDMODE     1206
#define IDC_DP_BGPICK       1207
#define IDC_DP_DRAGMOD      1208

#define IDC_DP_HUD          1216
#define IDC_DP_AUTOREZERO   1217
#define IDC_DP_SPATIAL_CUR  1218
#define IDC_DP_MONREF       1219
#define IDC_DP_VD_ADD       1220
#define IDC_DP_VD_DEL       1221
#define IDC_DP_WIN_DISP     1222

#define IDC_DP_HKEDIT       1234
#define IDC_DP_CTRLBIND     1235
#define IDC_DP_CF20PAIR     1236
#define IDC_DP_ZERO         1232

#define IDC_DP_PROF_LBL     1240
#define IDC_DP_PROF_COMBO   1241
#define IDC_DP_PROF_ADD     1242
#define IDC_DP_PROF_REN     1243
#define IDC_DP_PROF_BIND    1244
#define IDC_DP_PROF_DEL     1245

#define IDC_DP_MON_CHK_BASE 1260   // 最多 4 块屏幕的复选框 (1260..1263)
#define IDC_DP_SL_BASE      1300
#define IDC_DP_VAL_BASE     1340
#define IDC_DP_SLLBL_BASE   1400
#define IDC_DP_STATIC_BASE  1450

static void OpenHotkeyEditor(HWND owner);
static void DpShowCtrlBindDialog(HWND owner);
static void DpShowCf20BindDialog(HWND owner);
static void DpShowCf20PairDialog(HWND owner);
static void DpPushGlassesToOuterEdge();
static void DpBeginRestoreVirtualDisplays();
static void DpShutdownVirtualDisplays();
static bool DpShowAddVirtualDialog(HWND owner, int* outW, int* outH);
static void DpShowRemoveVirtualDialog(HWND owner);
static void DpSyncActiveProfileSnapshot();
static void DpSyncGlobalCf20FromActiveIni();
static void DpReloadAllControls(HWND h);
static void DpSyncHandModeButtons(HWND h);
static bool DpSwitchProfile(HWND h, int targetId, bool isAuto, bool saveCurrent = true);
static void DpCheckDeviceAutoSwitch(HWND h, bool forceCheck);

struct DpVirtualDisp {
    int serial = 0;
    std::wstring device;
    int w = 1920, h = 1080;
    LONG posX = 0, posY = 0;
    bool hasPos = false;
    bool checked = true;
};

static const int kDpMaxMonChecks = 4;
static std::wstring g_dpIni;
static bool g_dpLoading = false;
static bool g_dpPending = false;
static ULONGLONG g_dpLastWrite = 0;
static ULONGLONG g_dpVdRefreshAt = 0;
static int g_dpVdRetriesLeft = 0;
static std::vector<std::wstring> g_dpVdBeforeDevs;
static std::vector<DpVirtualDisp> g_dpVirtDisps;
static DpVirtualDisp g_dpPendingVd;
static bool g_dpHasPendingVd = false;
static std::vector<DpVirtualDisp> g_dpRestoreQueue;
static bool g_dpRestoringVd = false;
static bool g_dpVdShutdownDone = false;
static ULONGLONG g_dpLastMemSync = 0;
static bool g_dpPageVisible = false;
static bool g_dpRecOn = false;
static std::wstring g_dpLastCapFile;
static std::vector<HWND> g_dpCtrls;
static HWND g_dpBgCombo = NULL;
static HWND g_dpProfCombo = NULL;
static HWND g_dpMonChecks[kDpMaxMonChecks] = {0};
static HWND g_dpMonEmptyLbl = NULL;

static std::wstring DpIniPath() {
    std::wstring beside = ExeDir() + L"\\desktop-mode\\desktop_mode.ini";
    HANDLE h = CreateFileW(beside.c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return beside; }
    wchar_t lad[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", lad, MAX_PATH) > 0) {
        std::wstring d = std::wstring(lad) + L"\\HwVRGlassLite";
        CreateDirectoryW(d.c_str(), NULL);
        return d + L"\\desktop_mode.ini";
    }
    return beside;
}

static int DpInt(const wchar_t* sec, const wchar_t* key, int def) {
    return (int)GetPrivateProfileIntW(sec, key, def, g_dpIni.c_str());
}
static double DpFloat(const wchar_t* sec, const wchar_t* key, double def) {
    wchar_t d[32], b[64] = {0};
    swprintf(d, 32, L"%.4f", def);
    GetPrivateProfileStringW(sec, key, d, b, 64, g_dpIni.c_str());
    return _wtof(b);
}
static void DpSetInt(const wchar_t* sec, const wchar_t* key, int v) {
    wchar_t b[32]; swprintf(b, 32, L"%d", v);
    WritePrivateProfileStringW(sec, key, b, g_dpIni.c_str());
}
static void DpSetFloat(const wchar_t* sec, const wchar_t* key, double v) {
    wchar_t b[32]; swprintf(b, 32, L"%.4f", v);
    WritePrivateProfileStringW(sec, key, b, g_dpIni.c_str());
}

// ---------------- 滑条定义（规范化合理范围，不含透视俯仰角） ----------------
struct DpSliderDef {
    const wchar_t* label;
    const wchar_t* unit;
    const wchar_t* sec;
    const wchar_t* key;
    double lo, hi;
    double def;
    double iniMul;   // 显示值 * iniMul = 写入 ini 的值
    int    div;      // 滑条刻度精度（每 1.0 对应的步数）
    int    decimals; // 文本显示小数位
};

// 索引 0..5 在「画面与空间参数」卡片；索引 6..7 在「环境与交互」跟随区
static const DpSliderDef kDpSliders[] = {
    { L"距离",         L"m",  L"display", L"distance",     1.2,   3.5,   2.0,   1.0,  20, 1 },
    { L"大小",         L"×",  L"display", L"scale",        0.65,  1.45,  1.0,   1.0, 100, 2 },
    { L"曲面",         L"%",  L"display", L"curvature",    0.0, 100.0,  35.0,   1.0,   1, 0 },
    { L"不透明度",     L"%",  L"display", L"opacity",     10.0, 100.0, 100.0,  0.01,   1, 0 },
    { L"画面超分",     L"×",  L"display", L"superres",     1.0,   3.0,   1.5,   1.0,  10, 1 },
    { L"画面锐化",     L"%",  L"display", L"sharpness",    0.0, 100.0,  35.0,  0.01,   1, 0 },
    { L"跟随范围",     L"°",  L"mode",    L"follow_range", 0.0,  45.0,  20.0,   1.0,   1, 0 },
    { L"跟随延迟",     L"s",  L"mode",    L"settle",       0.0,   3.0,   1.0,   1.0,  10, 1 },
};
static const int kDpSliderCount = (int)(sizeof(kDpSliders) / sizeof(kDpSliders[0]));

// ---------------- 精简后的常用快捷键动作表（供 hotkeyedit.h 复用） ----------------
struct DpAction { const wchar_t* key; const wchar_t* cn; const wchar_t* def; };
static const DpAction kDpActions[] = {
    { L"recenter",           L"桌面回中",          L"ctrl+alt+home" },
    { L"drag_mod",           L"任意位置拖动窗口键", L"ctrl+alt" },
    { L"rezero",             L"定位重置",          L"ctrl+alt+z" },
    { L"toggle_hover",       L"跟随/悬停切换",     L"ctrl+alt+f" },
    { L"toggle_passthrough", L"双目透视开关",      L"ctrl+alt+p" },
    { L"toggle_screen",      L"显示/隐藏桌面",     L"ctrl+alt+d" },
    { L"zoom_in",            L"桌面放大",          L"ctrl+alt+=" },
    { L"zoom_out",           L"桌面缩小",          L"ctrl+alt+-" },
    { L"dist_far",           L"桌面变远",          L"ctrl+alt+]" },
    { L"dist_near",          L"桌面变近",          L"ctrl+alt+[" },
    { L"s3d_cycle",          L"3D 模式切换",       L"ctrl+alt+3" },
    { L"exit",               L"退出桌面模式",      L"ctrl+alt+q" },
};
static const int kDpActionCount = (int)(sizeof(kDpActions) / sizeof(kDpActions[0]));

static void DpEffectiveHotkey(int i, wchar_t* out, int n, bool* isCustom) {
    wchar_t b[128] = {0};
    GetPrivateProfileStringW(L"hotkeys", kDpActions[i].key, L"", b, 128, g_dpIni.c_str());
    if (b[0]) { wcsncpy(out, b, n - 1); out[n - 1] = 0; if (isCustom) *isCustom = true; }
    else      { wcsncpy(out, kDpActions[i].def, n - 1); out[n - 1] = 0; if (isCustom) *isCustom = false; }
}

static void DpHotkeySummary(std::wstring* out) {
    int custom = 0;
    for (int i = 0; i < kDpActionCount; i++) {
        bool isCustom = false;
        wchar_t b[128];
        DpEffectiveHotkey(i, b, 128, &isCustom);
        if (isCustom) custom++;
    }
    wchar_t n[128];
    if (custom == 0) swprintf(n, 128, L"已启用 %d 项默认快捷键", kDpActionCount);
    else             swprintf(n, 128, L"已自定义 %d / %d 项快捷键", custom, kDpActionCount);
    *out = n;
}

static double DpSliderValue(HWND h, int i) {
    int pos = (int)SendDlgItemMessageW(h, IDC_DP_SL_BASE + i, TBM_GETPOS, 0, 0);
    const DpSliderDef& d = kDpSliders[i];
    return d.lo + (double)pos / (double)d.div;
}

static void DpRefreshValueLabels(HWND h) {
    wchar_t b[48];
    for (int i = 0; i < kDpSliderCount; i++) {
        const DpSliderDef& d = kDpSliders[i];
        double v = DpSliderValue(h, i);
        if (d.decimals == 0)      swprintf(b, 48, L"%.0f%ls", v, d.unit);
        else if (d.decimals == 1) swprintf(b, 48, L"%.1f%ls", v, d.unit);
        else                      swprintf(b, 48, L"%.2f%ls", v, d.unit);
        SetDlgItemTextW(h, IDC_DP_VAL_BASE + i, b);
    }
}

static void DpWriteAllSliders(HWND h) {
    for (int i = 0; i < kDpSliderCount; i++) {
        const DpSliderDef& d = kDpSliders[i];
        double v = DpSliderValue(h, i);
        if (v < d.lo) v = d.lo;
        if (v > d.hi) v = d.hi;
        DpSetFloat(d.sec, d.key, v * d.iniMul);
    }
    DpSyncActiveProfileSnapshot();
}

static void DpRefreshFollowSliders(HWND h) {
    if (!g_dpPageVisible) return;
    int follow = (int)SendDlgItemMessageW(h, IDC_DP_FOLLOW, CB_GETCURSEL, 0, 0);
    int cmd = (follow == 0) ? SW_SHOW : SW_HIDE;
    for (int i = 6; i <= 7 && i < kDpSliderCount; i++) {
        HWND a = GetDlgItem(h, IDC_DP_SL_BASE + i);
        HWND b = GetDlgItem(h, IDC_DP_VAL_BASE + i);
        HWND c = GetDlgItem(h, IDC_DP_SLLBL_BASE + i);
        if (a) ShowWindow(a, cmd);
        if (b) ShowWindow(b, cmd);
        if (c) ShowWindow(c, cmd);
    }
}

// ---------------- 背景图片列表 ----------------
static std::vector<std::wstring> DpPanoList() {
    wchar_t buf[8192] = {0};
    GetPrivateProfileStringW(L"background", L"pano_list", L"", buf, 8192, g_dpIni.c_str());
    std::vector<std::wstring> out;
    std::wstring cur;
    for (const wchar_t* p = buf; *p; p++) {
        if (*p == L'|') { if (!cur.empty()) out.push_back(cur); cur.clear(); }
        else cur += *p;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}
static void DpSetPanoList(const std::vector<std::wstring>& v) {
    std::wstring s;
    for (size_t i = 0; i < v.size(); i++) { if (i) s += L"|"; s += v[i]; }
    WritePrivateProfileStringW(L"background", L"pano_list", s.c_str(), g_dpIni.c_str());
}
static std::wstring DpBaseName(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    return (p == std::wstring::npos) ? path : path.substr(p + 1);
}

// ---------------- 多屏枚举（过滤眼镜屏，按主屏优先+物理位置排序） ----------------
struct DpMonitorInfo {
    std::wstring device;
    std::wstring name;
    RECT rect;
    bool primary;
    int w, h;
};
static std::vector<DpMonitorInfo> g_dpMonitors;

static bool DpHasGlassesToken(const std::wstring& s) {
    if (s.empty()) return false;
    std::wstring u = s;
    for (size_t i = 0; i < u.size(); i++) u[i] = (wchar_t)towupper(u[i]);
    return u.find(L"HUAWEI") != std::wstring::npos
        || u.find(L"HWV") != std::wstring::npos
        || u.find(L"AV03") != std::wstring::npos
        || arglasses::IsArMonitorId(u);
}

static void DpQueryEdidInfo(const std::wstring& gdiDev, std::wstring* friendlyOut, std::wstring* pathOut) {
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

static BOOL CALLBACK DpMonEnumProc(HMONITOR hm, HDC, LPRECT, LPARAM lp) {
    auto* out = (std::vector<DpMonitorInfo>*)lp;
    MONITORINFOEXW mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hm, &mi)) return TRUE;

    std::wstring devName = mi.szDevice;
    int physW = mi.rcMonitor.right - mi.rcMonitor.left;
    int physH = mi.rcMonitor.bottom - mi.rcMonitor.top;
    DEVMODEW dm; ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth > 0 && dm.dmPelsHeight > 0) {
        physW = (int)dm.dmPelsWidth;
        physH = (int)dm.dmPelsHeight;
    }
    if ((physW == 3200 && physH == 1600) || (physW == 1600 && physH == 3200) ||
        (physW == 3840 && (physH == 1080 || physH == 1200) && arglasses::IsConnected()))
        return TRUE;

    std::wstring devStr, devId;
    DISPLAY_DEVICEW dd; ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0)) {
        devStr = dd.DeviceString;
        devId = dd.DeviceID;
    }
    std::wstring edidName, edidPath;
    DpQueryEdidInfo(devName, &edidName, &edidPath);
    if (DpHasGlassesToken(devName) || DpHasGlassesToken(devStr) || DpHasGlassesToken(devId) ||
        DpHasGlassesToken(edidName) || DpHasGlassesToken(edidPath))
        return TRUE;

    DpMonitorInfo m;
    m.device = devName;
    m.name = !edidName.empty() ? edidName : devStr;
    m.rect = mi.rcMonitor;
    m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    m.w = physW;
    m.h = physH;
    out->push_back(m);
    return TRUE;
}

static std::vector<std::wstring> DpReadSelectedMonitors() {
    wchar_t buf[512] = {0};
    GetPrivateProfileStringW(L"display", L"monitors", L"", buf, 512, g_dpIni.c_str());
    std::vector<std::wstring> out;
    std::wstring cur;
    for (const wchar_t* p = buf; *p; p++) {
        if (*p == L'|' || *p == L',' || *p == L';') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else cur += *p;
    }
    if (!cur.empty()) out.push_back(cur);
    if (out.empty()) {
        wchar_t single[64] = {0};
        GetPrivateProfileStringW(L"display", L"monitor_device", L"", single, 64, g_dpIni.c_str());
        if (single[0]) out.push_back(single);
    }
    return out;
}

static void DpSaveSelectedMonitors(HWND h, int toggledId) {
    std::wstring joined;
    int firstIdx = -1;
    std::wstring firstDev;
    int checkedCount = 0;
    for (size_t i = 0; i < g_dpMonitors.size() && i < (size_t)kDpMaxMonChecks; i++) {
        if (!g_dpMonChecks[i]) continue;
        if (SendMessageW(g_dpMonChecks[i], BM_GETCHECK, 0, 0) == BST_CHECKED) {
            if (!joined.empty()) joined += L"|";
            joined += g_dpMonitors[i].device;
            if (firstIdx < 0) { firstIdx = (int)i; firstDev = g_dpMonitors[i].device; }
            checkedCount++;
        }
    }
    // 至少保留一块屏幕被勾选
    if (checkedCount == 0 && toggledId >= IDC_DP_MON_CHK_BASE && toggledId < IDC_DP_MON_CHK_BASE + kDpMaxMonChecks) {
        int idx = toggledId - IDC_DP_MON_CHK_BASE;
        if (idx >= 0 && idx < (int)g_dpMonitors.size() && g_dpMonChecks[idx]) {
            SendMessageW(g_dpMonChecks[idx], BM_SETCHECK, BST_CHECKED, 0);
            joined = g_dpMonitors[idx].device;
            firstIdx = idx;
            firstDev = g_dpMonitors[idx].device;
        }
    }
    if (firstIdx >= 0) {
        DpSetInt(L"display", L"monitor", firstIdx);
        WritePrivateProfileStringW(L"display", L"monitor_device", firstDev.c_str(), g_dpIni.c_str());
    }
    WritePrivateProfileStringW(L"display", L"monitors", joined.c_str(), g_dpIni.c_str());
    DpSyncActiveProfileSnapshot();
    (void)h;
}

static void DpRefreshMonitorChecks(HWND h) {
    g_dpMonitors.clear();
    EnumDisplayMonitors(NULL, NULL, DpMonEnumProc, (LPARAM)&g_dpMonitors);
    std::sort(g_dpMonitors.begin(), g_dpMonitors.end(), [](const DpMonitorInfo& a, const DpMonitorInfo& b) {
        if (a.primary != b.primary) return a.primary;
        if (a.rect.left != b.rect.left) return a.rect.left < b.rect.left;
        if (a.rect.top != b.rect.top) return a.rect.top < b.rect.top;
        return a.device < b.device;
    });

    std::vector<std::wstring> sel = DpReadSelectedMonitors();
    int anyChecked = 0;
    for (int i = 0; i < kDpMaxMonChecks; i++) {
        if (!g_dpMonChecks[i]) continue;
        if (i < (int)g_dpMonitors.size()) {
            const DpMonitorInfo& m = g_dpMonitors[i];
            wchar_t label[256];
            const wchar_t* tag = m.primary ? L"主屏" : (m.h > m.w ? L"竖屏" : L"副屏");
            if (!m.name.empty() && _wcsicmp(m.name.c_str(), L"Generic PnP Monitor") != 0 &&
                wcscmp(m.name.c_str(), L"通用即插即用监视器") != 0) {
                swprintf(label, 256, L"屏幕%d (%ls) %dx%d · %ls", i + 1, tag, m.w, m.h, m.name.c_str());
            } else {
                swprintf(label, 256, L"屏幕%d (%ls) %dx%d", i + 1, tag, m.w, m.h);
            }
            SetWindowTextW(g_dpMonChecks[i], label);
            bool chk = false;
            for (size_t j = 0; j < sel.size(); j++) {
                if (_wcsicmp(sel[j].c_str(), m.device.c_str()) == 0) { chk = true; break; }
            }
            if (chk) anyChecked++;
            SendMessageW(g_dpMonChecks[i], BM_SETCHECK, chk ? BST_CHECKED : BST_UNCHECKED, 0);
            ShowWindow(g_dpMonChecks[i], g_dpPageVisible ? SW_SHOW : SW_HIDE);
        } else {
            ShowWindow(g_dpMonChecks[i], SW_HIDE);
        }
    }
    // 如果之前保存的屏幕都不在线了，默认勾选第 1 块可用屏
    if (anyChecked == 0 && !g_dpMonitors.empty() && g_dpMonChecks[0]) {
        SendMessageW(g_dpMonChecks[0], BM_SETCHECK, BST_CHECKED, 0);
    }
    if (g_dpMonEmptyLbl) {
        ShowWindow(g_dpMonEmptyLbl, (g_dpPageVisible && g_dpMonitors.empty()) ? SW_SHOW : SW_HIDE);
    }
    (void)h;
}

static void DpFillBgCombo(HWND h) {
    if (!g_dpBgCombo) return;
    SendMessageW(g_dpBgCombo, CB_RESETCONTENT, 0, 0);
    SendMessageW(g_dpBgCombo, CB_ADDSTRING, 0, (LPARAM)L"星空宇宙（立体）");
    SendMessageW(g_dpBgCombo, CB_ADDSTRING, 0, (LPARAM)L"明亮云端露台");
    SendMessageW(g_dpBgCombo, CB_ADDSTRING, 0, (LPARAM)L"纯黑背景");
    SendMessageW(g_dpBgCombo, CB_ADDSTRING, 0, (LPARAM)L"双目摄像头透视");
    std::vector<std::wstring> list = DpPanoList();
    for (size_t i = 0; i < list.size(); i++)
        SendMessageW(g_dpBgCombo, CB_ADDSTRING, 0, (LPARAM)DpBaseName(list[i]).c_str());

    int venv = DpInt(L"background", L"venv", 1);
    int bgMode = DpInt(L"background", L"mode", 1);
    wchar_t curPath[MAX_PATH] = {0};
    GetPrivateProfileStringW(L"background", L"panorama", L"", curPath, MAX_PATH, g_dpIni.c_str());
    int sel = 0;
    if (bgMode == 3) sel = 3;
    else if (bgMode == 2) sel = 2;
    else if (bgMode == 0 && venv == 3 && wcsstr(curPath, L"black360") != NULL) sel = 2;
    else if (bgMode == 1) sel = 0;
    else if (venv == 3) sel = 1;
    else if (venv == 2) {
        sel = 0;
        for (size_t i = 0; i < list.size(); i++) if (list[i] == curPath) { sel = 4 + (int)i; break; }
    }
    SendMessageW(g_dpBgCombo, CB_SETCURSEL, sel, 0);
    (void)h;
}

static void DpSyncBgSelection() {
    if (!g_dpBgCombo) return;
    if (SendMessageW(g_dpBgCombo, CB_GETDROPPEDSTATE, 0, 0)) return;
    int venv = DpInt(L"background", L"venv", 1);
    int bgMode = DpInt(L"background", L"mode", 1);
    wchar_t curPath[MAX_PATH] = {0};
    GetPrivateProfileStringW(L"background", L"panorama", L"", curPath, MAX_PATH, g_dpIni.c_str());
    int want = 0;
    if (bgMode == 3) want = 3;
    else if (bgMode == 2) want = 2;
    else if (bgMode == 0 && venv == 3 && wcsstr(curPath, L"black360") != NULL) want = 2;
    else if (bgMode == 1) want = 0;
    else if (venv == 3) want = 1;
    else if (venv == 2) {
        std::vector<std::wstring> list = DpPanoList();
        for (size_t i = 0; i < list.size(); i++) if (list[i] == curPath) { want = 4 + (int)i; break; }
    }
    int curSel = (int)SendMessageW(g_dpBgCombo, CB_GETCURSEL, 0, 0);
    if (want != curSel) SendMessageW(g_dpBgCombo, CB_SETCURSEL, want, 0);
}

static void DpPickBackground(HWND owner, int panoKind) {
    wchar_t file[MAX_PATH] = {0};
    OPENFILENAMEW ofn; ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"图片 (*.jpg;*.png;*.bmp)\0*.jpg;*.jpeg;*.png;*.bmp\0所有文件\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return;

    std::vector<std::wstring> list = DpPanoList();
    bool exists = false;
    for (size_t i = 0; i < list.size(); i++) if (list[i] == file) exists = true;
    if (!exists) list.push_back(file);
    DpSetPanoList(list);
    DpSetInt(L"background", L"pano_kind", panoKind);
    DpSetInt(L"background", L"mode", 0);
    DpSetInt(L"background", L"venv", 2);
    WritePrivateProfileStringW(L"background", L"panorama", file, g_dpIni.c_str());
    DpFillBgCombo(owner);
    DpSyncActiveProfileSnapshot();
}

static void DpShowBgImportMenu(HWND h) {
    HMENU pm = CreatePopupMenu();
    int curKind = DpInt(L"background", L"pano_kind", 0);
    const wchar_t* labels[4] = {
        L"导入 360° 2D 全景图…",
        L"导入 180° 2D 全景图…",
        L"导入 360° 立体(左右) 全景图…",
        L"导入 180° 立体(左右) 全景图…"
    };
    for (int i = 0; i < 4; i++) {
        UINT fl = MF_STRING | (curKind == i ? MF_CHECKED : 0);
        AppendMenuW(pm, fl, 100 + i, labels[i]);
    }
    RECT br = {0};
    HWND btn = GetDlgItem(h, IDC_DP_BGPICK);
    if (btn) GetWindowRect(btn, &br);
    int x = btn ? br.left : 0, y = btn ? br.bottom : 0;
    if (!btn) { POINT pt; GetCursorPos(&pt); x = pt.x; y = pt.y; }
    int cmd = (int)TrackPopupMenu(pm, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, x, y, 0, h, NULL);
    DestroyMenu(pm);
    if (cmd >= 100 && cmd <= 103) {
        DpPickBackground(h, cmd - 100);
    }
}

// 移除旧方向微调按钮：改为在桌面模式中按住自定义修饰键（默认 Ctrl+Alt）拖动任务栏直接移动窗口
static HWND g_dpDragHint = NULL;

// ================ 多配置管理（profiles\profiles.ini + profiles\<id>.ini） ================
// 3DoF 手柄配对信息 [cf20] 全局共享；[cf20_bind]、[ctrl_bind] 等其余全部参数分配置独立保存。
struct DpProfileMeta {
    int id = 1;
    std::wstring name;
    std::wstring bind;
    std::wstring bindName;
};

static std::vector<DpProfileMeta> g_dpProfiles;
static int g_dpActiveProfId = 1;
static int g_dpProfNextId = 2;
static std::vector<std::pair<std::wstring, std::wstring>> g_dpGlobalCf20;
static bool g_dpProfReady = false;
static std::wstring g_lastBoundDevKey;
static std::wstring g_dpManualOverrideDev;

static std::wstring DpTrimW(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) a++;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) b--;
    return s.substr(a, b - a);
}

static std::wstring DpLowerW(const std::wstring& s) {
    std::wstring r = s;
    for (size_t i = 0; i < r.size(); i++) r[i] = (wchar_t)towlower(r[i]);
    return r;
}

static std::wstring DpProfilesDir() {
    if (g_dpIni.empty()) g_dpIni = DpIniPath();
    size_t p = g_dpIni.find_last_of(L"\\/");
    std::wstring dir = (p == std::wstring::npos) ? L"." : g_dpIni.substr(0, p);
    return dir + L"\\profiles";
}

static std::wstring DpProfilesMetaPath() {
    return DpProfilesDir() + L"\\profiles.ini";
}

static std::wstring DpProfileFilePath(int id) {
    wchar_t buf[32];
    swprintf(buf, 32, L"\\%d.ini", id);
    return DpProfilesDir() + buf;
}

static std::wstring DpProfileBindLabel(const DpProfileMeta& pm) {
    if (!pm.bindName.empty()) return pm.bindName;
    return pm.bind;
}

static bool DpReadTextFileW(const std::wstring& path, std::wstring* out) {
    if (out) out->clear();
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;
    DWORD sz = GetFileSize(hf, NULL);
    if (sz == INVALID_FILE_SIZE || sz == 0) { CloseHandle(hf); return true; }
    std::vector<BYTE> raw(sz);
    DWORD rd = 0;
    BOOL ok = ReadFile(hf, raw.data(), sz, &rd, NULL);
    CloseHandle(hf);
    if (!ok) return false;
    raw.resize(rd);
    if (rd >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        size_t wc = (rd - 2) / 2;
        if (out && wc > 0) {
            out->resize(wc);
            memcpy(&(*out)[0], raw.data() + 2, wc * 2);
        }
        return true;
    }
    const char* ptr = reinterpret_cast<const char*>(raw.data());
    int len = (int)rd;
    UINT cp = CP_ACP;
    if (rd >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
        ptr += 3; len -= 3; cp = CP_UTF8;
    } else {
        int testU8 = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ptr, len, NULL, 0);
        if (testU8 > 0) cp = CP_UTF8;
    }
    if (len > 0 && out) {
        int wl = MultiByteToWideChar(cp, 0, ptr, len, NULL, 0);
        if (wl > 0) {
            out->resize(wl);
            MultiByteToWideChar(cp, 0, ptr, len, &(*out)[0], wl);
        }
    }
    return true;
}

static bool DpWriteTextFileAtomicUtf16(const std::wstring& path, const std::wstring& text) {
    size_t sl = path.find_last_of(L"\\/");
    if (sl != std::wstring::npos) {
        SHCreateDirectoryExW(NULL, path.substr(0, sl).c_str(), NULL);
    }
    std::wstring tmp = path + L".tmp";
    HANDLE hf = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;
    BYTE bom[2] = { 0xFF, 0xFE };
    DWORD wr = 0;
    BOOL ok = WriteFile(hf, bom, 2, &wr, NULL);
    if (ok && !text.empty()) {
        ok = WriteFile(hf, text.data(), (DWORD)(text.size() * sizeof(wchar_t)), &wr, NULL);
    }
    FlushFileBuffers(hf);
    CloseHandle(hf);
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        Sleep(15);
        if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            HANDLE hd = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (hd != INVALID_HANDLE_VALUE) {
                WriteFile(hd, bom, 2, &wr, NULL);
                if (!text.empty()) WriteFile(hd, text.data(), (DWORD)(text.size() * sizeof(wchar_t)), &wr, NULL);
                FlushFileBuffers(hd);
                CloseHandle(hd);
                DeleteFileW(tmp.c_str());
                WritePrivateProfileStringW(NULL, NULL, NULL, path.c_str());
                return true;
            }
            DeleteFileW(tmp.c_str());
            return false;
        }
    }
    WritePrivateProfileStringW(NULL, NULL, NULL, path.c_str());
    return true;
}

static void DpSplitIniSections(const std::wstring& src,
                               std::wstring* outStripped,
                               std::vector<std::pair<std::wstring, std::wstring>>* outCf20,
                               bool* outHasCf20Sec) {
    if (outStripped) outStripped->clear();
    if (outCf20) outCf20->clear();
    if (outHasCf20Sec) *outHasCf20Sec = false;
    std::wstring curSec;
    size_t pos = 0, n = src.size();
    while (pos < n) {
        size_t eol = src.find(L'\n', pos);
        if (eol == std::wstring::npos) eol = n;
        std::wstring line = src.substr(pos, eol - pos);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        pos = (eol < n) ? (eol + 1) : n;

        std::wstring tr = DpTrimW(line);
        if (tr.size() >= 2 && tr.front() == L'[' && tr.back() == L']') {
            curSec = DpLowerW(DpTrimW(tr.substr(1, tr.size() - 2)));
            if (curSec == L"cf20" && outHasCf20Sec) *outHasCf20Sec = true;
            if (curSec != L"cf20" && curSec != L"debug") {
                if (outStripped) {
                    if (!outStripped->empty()) *outStripped += L"\r\n";
                    *outStripped += tr + L"\r\n";
                }
            }
            continue;
        }
        if (curSec == L"cf20") {
            if (!tr.empty() && tr[0] != L';' && tr[0] != L'#') {
                size_t eq = tr.find(L'=');
                if (eq != std::wstring::npos && outCf20) {
                    std::wstring k = DpTrimW(tr.substr(0, eq));
                    std::wstring v = DpTrimW(tr.substr(eq + 1));
                    if (!k.empty()) {
                        bool updated = false;
                        for (size_t i = 0; i < outCf20->size(); i++) {
                            if (_wcsicmp((*outCf20)[i].first.c_str(), k.c_str()) == 0) {
                                (*outCf20)[i].second = v;
                                updated = true;
                                break;
                            }
                        }
                        if (!updated) outCf20->push_back(std::make_pair(k, v));
                    }
                }
            }
        } else if (curSec == L"debug") {
            // 排除 [debug] 临时命令节
        } else {
            if (outStripped && !tr.empty()) {
                *outStripped += line + L"\r\n";
            }
        }
    }
}

static void DpSaveProfilesMeta() {
    std::wstring out;
    wchar_t buf[128];
    swprintf(buf, 128, L"[meta]\r\nactive=%d\r\ncount=%d\r\nnext_id=%d\r\n",
             g_dpActiveProfId, (int)g_dpProfiles.size(), g_dpProfNextId);
    out += buf;
    for (size_t i = 0; i < g_dpProfiles.size(); i++) {
        swprintf(buf, 128, L"\r\n[p_%d]\r\n", g_dpProfiles[i].id);
        out += buf;
        out += L"name=" + g_dpProfiles[i].name + L"\r\n";
        out += L"bind=" + g_dpProfiles[i].bind + L"\r\n";
        out += L"bind_name=" + g_dpProfiles[i].bindName + L"\r\n";
    }
    out += L"\r\n[global_cf20]\r\n";
    for (size_t i = 0; i < g_dpGlobalCf20.size(); i++) {
        out += g_dpGlobalCf20[i].first + L"=" + g_dpGlobalCf20[i].second + L"\r\n";
    }
    DpWriteTextFileAtomicUtf16(DpProfilesMetaPath(), out);
}

static void DpSyncGlobalCf20FromActiveIni() {
    if (!g_dpProfReady) return;
    WritePrivateProfileStringW(NULL, NULL, NULL, g_dpIni.c_str());
    std::wstring raw;
    if (!DpReadTextFileW(g_dpIni, &raw)) return;
    std::vector<std::pair<std::wstring, std::wstring>> cf20;
    bool hasCf = false;
    DpSplitIniSections(raw, NULL, &cf20, &hasCf);
    if (hasCf) {
        g_dpGlobalCf20 = cf20;
        DpSaveProfilesMeta();
    }
}

static void DpSyncActiveProfileSnapshot() {
    if (!g_dpProfReady || g_dpLoading) return;
    WritePrivateProfileStringW(NULL, NULL, NULL, g_dpIni.c_str());
    std::wstring raw;
    if (!DpReadTextFileW(g_dpIni, &raw)) return;
    std::wstring stripped;
    std::vector<std::pair<std::wstring, std::wstring>> cf20;
    bool hasCf = false;
    DpSplitIniSections(raw, &stripped, &cf20, &hasCf);
    DpWriteTextFileAtomicUtf16(DpProfileFilePath(g_dpActiveProfId), stripped);
    if (hasCf && cf20 != g_dpGlobalCf20) {
        g_dpGlobalCf20 = cf20;
        DpSaveProfilesMeta();
    }
}

static DpProfileMeta* DpFindProfileById(int id) {
    for (size_t i = 0; i < g_dpProfiles.size(); i++) {
        if (g_dpProfiles[i].id == id) return &g_dpProfiles[i];
    }
    return NULL;
}

static int DpFindProfileByBind(const std::wstring& bindKey) {
    if (bindKey.empty()) return -1;
    for (size_t i = 0; i < g_dpProfiles.size(); i++) {
        if (_wcsicmp(g_dpProfiles[i].bind.c_str(), bindKey.c_str()) == 0) return g_dpProfiles[i].id;
    }
    return -1;
}

static void DpRefreshProfileCombo(HWND h) {
    if (!g_dpProfCombo) return;
    bool prevLoad = g_dpLoading;
    g_dpLoading = true;
    SendMessageW(g_dpProfCombo, CB_RESETCONTENT, 0, 0);
    int selIdx = 0;
    for (size_t i = 0; i < g_dpProfiles.size(); i++) {
        const DpProfileMeta& pm = g_dpProfiles[i];
        std::wstring disp = pm.name;
        if (!pm.bind.empty()) {
            disp += L" [";
            disp += DpProfileBindLabel(pm);
            disp += L"]";
        }
        SendMessageW(g_dpProfCombo, CB_ADDSTRING, 0, (LPARAM)disp.c_str());
        if (pm.id == g_dpActiveProfId) selIdx = (int)i;
    }
    if (!g_dpProfiles.empty()) SendMessageW(g_dpProfCombo, CB_SETCURSEL, selIdx, 0);
    g_dpLoading = prevLoad;
    (void)h;
}

static void DpInitProfiles() {
    std::wstring pDir = DpProfilesDir();
    SHCreateDirectoryExW(NULL, pDir.c_str(), NULL);
    std::wstring metaPath = DpProfilesMetaPath();
    DWORD attr = GetFileAttributesW(metaPath.c_str());
    g_dpProfiles.clear();
    g_dpGlobalCf20.clear();

    if (attr == INVALID_FILE_ATTRIBUTES) {
        // 首次迁移：创建默认配置 1，剥离 [cf20]/[debug] 保存至 profiles\1.ini，备份 [cf20] 至 [global_cf20]
        WritePrivateProfileStringW(NULL, NULL, NULL, g_dpIni.c_str());
        std::wstring raw, stripped;
        bool hasCf = false;
        DpReadTextFileW(g_dpIni, &raw);
        DpSplitIniSections(raw, &stripped, &g_dpGlobalCf20, &hasCf);
        DpProfileMeta def;
        def.id = 1;
        def.name = L"默认配置";
        def.bind = L"";
        g_dpProfiles.push_back(def);
        g_dpActiveProfId = 1;
        g_dpProfNextId = 2;
        DpWriteTextFileAtomicUtf16(DpProfileFilePath(1), stripped);
        DpSaveProfilesMeta();
        g_dpProfReady = true;
        return;
    }

    WritePrivateProfileStringW(NULL, NULL, NULL, metaPath.c_str());
    g_dpActiveProfId = (int)GetPrivateProfileIntW(L"meta", L"active", 1, metaPath.c_str());
    g_dpProfNextId   = (int)GetPrivateProfileIntW(L"meta", L"next_id", 2, metaPath.c_str());

    // 枚举所有 [p_<id>] 与 [global_cf20]
    std::wstring metaRaw;
    if (DpReadTextFileW(metaPath, &metaRaw)) {
        std::wstring curSec;
        int curId = -1;
        DpProfileMeta curMeta;
        auto flushCur = [&]() {
            if (curId > 0) {
                if (curMeta.name.empty()) {
                    wchar_t nb[32]; swprintf(nb, 32, L"配置 %d", curId);
                    curMeta.name = nb;
                }
                g_dpProfiles.push_back(curMeta);
                if (curId >= g_dpProfNextId) g_dpProfNextId = curId + 1;
            }
            curId = -1;
        };
        size_t pos = 0, n = metaRaw.size();
        while (pos < n) {
            size_t eol = metaRaw.find(L'\n', pos);
            if (eol == std::wstring::npos) eol = n;
            std::wstring line = metaRaw.substr(pos, eol - pos);
            if (!line.empty() && line.back() == L'\r') line.pop_back();
            pos = (eol < n) ? (eol + 1) : n;
            std::wstring tr = DpTrimW(line);
            if (tr.empty() || tr[0] == L';' || tr[0] == L'#') continue;
            if (tr.size() >= 2 && tr.front() == L'[' && tr.back() == L']') {
                flushCur();
                curSec = DpLowerW(DpTrimW(tr.substr(1, tr.size() - 2)));
                if (curSec.size() > 2 && curSec[0] == L'p' && curSec[1] == L'_') {
                    int id = _wtoi(curSec.c_str() + 2);
                    if (id > 0) {
                        curId = id;
                        curMeta = DpProfileMeta();
                        curMeta.id = id;
                    }
                }
                continue;
            }
            size_t eq = tr.find(L'=');
            if (eq == std::wstring::npos) continue;
            std::wstring k = DpLowerW(DpTrimW(tr.substr(0, eq)));
            std::wstring v = DpTrimW(tr.substr(eq + 1));
            if (curId > 0) {
                if (k == L"name") curMeta.name = v;
                else if (k == L"bind") curMeta.bind = v;
                else if (k == L"bind_name") curMeta.bindName = v;
            } else if (curSec == L"global_cf20" && !k.empty()) {
                g_dpGlobalCf20.push_back(std::make_pair(DpTrimW(tr.substr(0, eq)), v));
            }
        }
        flushCur();
    }

    if (g_dpProfiles.empty()) {
        DpProfileMeta def;
        def.id = 1; def.name = L"默认配置"; def.bind = L"";
        g_dpProfiles.push_back(def);
        g_dpActiveProfId = 1;
        if (g_dpProfNextId < 2) g_dpProfNextId = 2;
        std::wstring raw, stripped;
        DpReadTextFileW(g_dpIni, &raw);
        DpSplitIniSections(raw, &stripped, NULL, NULL);
        DpWriteTextFileAtomicUtf16(DpProfileFilePath(1), stripped);
        DpSaveProfilesMeta();
    }
    if (!DpFindProfileById(g_dpActiveProfId)) {
        g_dpActiveProfId = g_dpProfiles[0].id;
    }
    g_dpProfReady = true;
    // 确保活动配置快照文件与全局 [cf20] 同步
    if (GetFileAttributesW(DpProfileFilePath(g_dpActiveProfId).c_str()) == INVALID_FILE_ATTRIBUTES) {
        DpSyncActiveProfileSnapshot();
    } else {
        DpSyncGlobalCf20FromActiveIni();
    }
}

static bool DpSwitchProfile(HWND h, int targetId, bool isAuto, bool saveCurrent) {
    if (!g_dpProfReady) return false;
    DpProfileMeta* target = DpFindProfileById(targetId);
    if (!target) return false;

    // 1) 读取当前活动 desktop_mode.ini 的 [cf20] 保护全局 3DoF 手柄配对，并同步至 [global_cf20]
    WritePrivateProfileStringW(NULL, NULL, NULL, g_dpIni.c_str());
    std::wstring curRaw, curStripped;
    std::vector<std::pair<std::wstring, std::wstring>> curCf20;
    bool curHasCf = false;
    if (DpReadTextFileW(g_dpIni, &curRaw)) {
        DpSplitIniSections(curRaw, &curStripped, &curCf20, &curHasCf);
        if (curHasCf) {
            g_dpGlobalCf20 = curCf20;
        }
        // 2) 将当前活动配置（剔除 [cf20] 与 [debug]）保存回 profiles\<curActiveId>.ini
        if (saveCurrent && DpFindProfileById(g_dpActiveProfId) != NULL) {
            DpWriteTextFileAtomicUtf16(DpProfileFilePath(g_dpActiveProfId), curStripped);
        }
    }

    // 3) 读取目标配置 profiles\<targetId>.ini 并拼回全局 [cf20]，原子写入 desktop_mode.ini
    std::wstring tgtRaw, tgtStripped;
    if (DpReadTextFileW(DpProfileFilePath(targetId), &tgtRaw)) {
        DpSplitIniSections(tgtRaw, &tgtStripped, NULL, NULL);
    }
    std::wstring merged = tgtStripped;
    if (!merged.empty() && merged.back() != L'\n') merged += L"\r\n";
    if (!g_dpGlobalCf20.empty()) {
        merged += L"\r\n[cf20]\r\n";
        for (size_t i = 0; i < g_dpGlobalCf20.size(); i++) {
            merged += g_dpGlobalCf20[i].first + L"=" + g_dpGlobalCf20[i].second + L"\r\n";
        }
    }
    DpWriteTextFileAtomicUtf16(g_dpIni, merged);
    // 写入 profile_id 标记以便 HwVRDesktop.exe 热重载时识别完整配置切换（刷新多屏布局等）
    DpSetInt(L"general", L"profile_id", targetId);

    // 4) 更新 profiles.ini active
    g_dpActiveProfId = targetId;
    DpSaveProfilesMeta();

    // 5) 刷新桌面配置页全部控件
    if (h) DpReloadAllControls(h);

    // 6) 底部状态提示
    if (isAuto) SetMsg(Fmt(L"已按设备自动切换桌面配置：%ls", target->name.c_str()));
    else        SetMsg(Fmt(L"已切换桌面配置：%ls", target->name.c_str()));
    return true;
}

static std::wstring DpBindPrefix(const std::wstring& bindId) {
    std::wstring low = DpLowerW(DpTrimW(bindId));
    if (low.rfind(L"cv10:", 0) == 0) return L"cv10:";
    if (low.rfind(L"ar:", 0) == 0) {
        size_t u1 = low.find(L'_', 3);
        if (u1 != std::wstring::npos) {
            size_t u2 = low.find(L'_', u1 + 1);
            if (u2 != std::wstring::npos) return low.substr(0, u2 + 1); // ar:vid4_pid4_
        }
        return L"ar:";
    }
    return L"";
}

static int DpFindProfileByBindPrefixUnique(const std::wstring& prefix) {
    if (prefix.empty()) return -1;
    int hitId = -1;
    int hitCount = 0;
    for (size_t i = 0; i < g_dpProfiles.size(); i++) {
        if (g_dpProfiles[i].bind.empty()) continue;
        std::wstring pfx = DpBindPrefix(g_dpProfiles[i].bind);
        if (!pfx.empty() && _wcsicmp(pfx.c_str(), prefix.c_str()) == 0) {
            hitId = g_dpProfiles[i].id;
            hitCount++;
        }
    }
    return (hitCount == 1) ? hitId : -1;
}

static std::wstring DpConnectedDevicesSig(const std::vector<DpBindDevice>& devs) {
    std::wstring sig;
    for (size_t i = 0; i < devs.size(); i++) {
        if (i) sig += L"|";
        sig += devs[i].id;
    }
    return sig;
}

static void DpCheckDeviceAutoSwitch(HWND h, bool forceCheck) {
    if (!g_dpProfReady) return;
    std::vector<DpBindDevice> devs = EnumConnectedBindDevices();
    std::wstring curDevSig = DpConnectedDevicesSig(devs);
    bool devChanged = (_wcsicmp(curDevSig.c_str(), g_lastBoundDevKey.c_str()) != 0);
    if (devChanged) {
        g_lastBoundDevKey = curDevSig;
        g_dpManualOverrideDev.clear();
    }
    if (devs.empty()) return;
    if (!devChanged && !forceCheck) return;
    // 若同一物理连接组合下用户已手动切换到其他配置，绝不强行切回
    if (!g_dpManualOverrideDev.empty() && _wcsicmp(g_dpManualOverrideDev.c_str(), curDevSig.c_str()) == 0) return;

    // 第一轮：遍历所有当前已连接设备，按完整 device_id 精确匹配
    int matchedId = -1;
    for (size_t i = 0; i < devs.size(); i++) {
        int id = DpFindProfileByBind(devs[i].id);
        if (id > 0) { matchedId = id; break; }
    }
    // 第二轮（兜底）：若精确匹配未命中，按设备类别/型号前缀唯一匹配（如 cv10: 或 ar:VID_PID_）
    if (matchedId <= 0) {
        for (size_t i = 0; i < devs.size(); i++) {
            std::wstring pfx = DpBindPrefix(devs[i].id);
            int id = DpFindProfileByBindPrefixUnique(pfx);
            if (id > 0) { matchedId = id; break; }
        }
    }
    if (matchedId > 0 && matchedId != g_dpActiveProfId) {
        DpSwitchProfile(h, matchedId, true, true);
    }
}

// ---------------- 新建 / 重命名配置名称模态输入对话框 ----------------
struct DpProfNameDlgState {
    HWND edit = NULL;
    std::wstring value;
    bool ok = false, done = false;
};
static DpProfNameDlgState* g_dpProfNameDlg = NULL;

static LRESULT CALLBACK DpProfNameDlgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND: {
        int id = LOWORD(w);
        if (id == IDOK && g_dpProfNameDlg) {
            wchar_t buf[96] = {0};
            GetWindowTextW(g_dpProfNameDlg->edit, buf, 96);
            std::wstring nm = DpTrimW(buf);
            if (nm.empty()) {
                MessageBoxW(h, L"配置名称不能为空。", L"提示", MB_OK | MB_ICONWARNING);
                SetFocus(g_dpProfNameDlg->edit);
                return 0;
            }
            g_dpProfNameDlg->value = nm;
            g_dpProfNameDlg->ok = true;
            g_dpProfNameDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        if (id == IDCANCEL && g_dpProfNameDlg) {
            g_dpProfNameDlg->ok = false;
            g_dpProfNameDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        if (g_dpProfNameDlg) { g_dpProfNameDlg->ok = false; g_dpProfNameDlg->done = true; }
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static bool DpPromptProfileName(HWND owner, const wchar_t* title, const wchar_t* prompt,
                                const std::wstring& initVal, std::wstring* outName) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc; ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = DpProfNameDlgProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = L"HwVRDpProfNameDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    DpProfNameDlgState st;
    g_dpProfNameDlg = &st;
    const int W = S(360), H = S(156);
    RECT pr = {0}; GetWindowRect(owner, &pr);
    int x = pr.left + ((pr.right - pr.left) - W) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - H) / 2;
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HwVRDpProfNameDlg", title,
                               WS_POPUP | WS_CAPTION | WS_SYSMENU,
                               x, y, W, H, owner, NULL, GetModuleHandleW(NULL), NULL);
    auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int cx, int cy, int cw, int ch, int id) -> HWND {
        HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, cx, cy, cw, ch, dlg, (HMENU)(INT_PTR)id, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_fontUi, TRUE);
        return c;
    };
    mk(L"STATIC", prompt, SS_LEFT, S(18), S(16), W - S(36), S(20), 0);
    st.edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", initVal.c_str(),
                              WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                              S(18), S(42), W - S(36), S(26), dlg, (HMENU)3401, NULL, NULL);
    SendMessageW(st.edit, WM_SETFONT, (WPARAM)g_fontUi, TRUE);
    SendMessageW(st.edit, EM_SETLIMITTEXT, 48, 0);
    mk(L"BUTTON", L"确定", BS_DEFPUSHBUTTON, W - S(202), S(82), S(86), S(28), IDOK);
    mk(L"BUTTON", L"取消", BS_PUSHBUTTON,    W - S(106), S(82), S(86), S(28), IDCANCEL);

    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(st.edit);
    SendMessageW(st.edit, EM_SETSEL, 0, -1);
    MSG msg;
    while (!st.done && GetMessageW(&msg, NULL, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) { PostMessageW(dlg, WM_CLOSE, 0, 0); continue; }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) { PostMessageW(dlg, WM_COMMAND, IDOK, 0); continue; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    g_dpProfNameDlg = NULL;
    if (st.ok && outName) *outName = st.value;
    return st.ok;
}

static void DpShowProfileBindMenu(HWND h) {
    DpProfileMeta* active = DpFindProfileById(g_dpActiveProfId);
    if (!active) return;
    std::vector<DpBindDevice> devs = EnumConnectedBindDevices();
    HMENU pm = CreatePopupMenu();
    AppendMenuW(pm, MF_STRING | (active->bind.empty() ? MF_CHECKED : 0), 200, L"不绑定设备");

    bool activeFoundOnline = false;
    bool needSep = !devs.empty() || !active->bind.empty();
    if (needSep) AppendMenuW(pm, MF_SEPARATOR, 0, NULL);

    if (!devs.empty()) {
        for (size_t i = 0; i < devs.size(); i++) {
            bool isCur = (!active->bind.empty() && _wcsicmp(active->bind.c_str(), devs[i].id.c_str()) == 0);
            if (isCur) activeFoundOnline = true;
            std::wstring label = devs[i].label + L"（当前已连接）";
            AppendMenuW(pm, MF_STRING | (isCur ? MF_CHECKED : 0), 201 + (UINT)i, label.c_str());
        }
    } else {
        AppendMenuW(pm, MF_STRING | MF_GRAYED, 0, L"（未检测到已连接设备）");
    }

    if (!active->bind.empty() && !activeFoundOnline) {
        std::wstring offLabel = DpProfileBindLabel(*active) + L"（未连接）";
        AppendMenuW(pm, MF_STRING | MF_CHECKED | MF_GRAYED, 0, offLabel.c_str());
    }

    RECT br = {0};
    HWND btn = GetDlgItem(h, IDC_DP_PROF_BIND);
    if (btn) GetWindowRect(btn, &br);
    int x = btn ? br.left : 0, y = btn ? br.bottom : 0;
    if (!btn) { POINT pt; GetCursorPos(&pt); x = pt.x; y = pt.y; }
    int cmd = (int)TrackPopupMenu(pm, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, x, y, 0, h, NULL);
    DestroyMenu(pm);

    if (cmd == 200) {
        active->bind.clear();
        active->bindName.clear();
        DpSaveProfilesMeta();
        DpRefreshProfileCombo(h);
        SetMsg(Fmt(L"已取消配置「%ls」的设备绑定", active->name.c_str()));
    } else if (cmd >= 201 && cmd < 201 + (int)devs.size()) {
        const DpBindDevice& chosen = devs[cmd - 201];
        // 同一具体设备最多绑定一个配置：清除其他配置上的相同 device_id
        for (size_t i = 0; i < g_dpProfiles.size(); i++) {
            if (g_dpProfiles[i].id != active->id &&
                _wcsicmp(g_dpProfiles[i].bind.c_str(), chosen.id.c_str()) == 0) {
                g_dpProfiles[i].bind.clear();
                g_dpProfiles[i].bindName.clear();
            }
        }
        active->bind = chosen.id;
        active->bindName = chosen.label;
        DpSaveProfilesMeta();
        DpRefreshProfileCombo(h);
        g_dpManualOverrideDev.clear();
        SetMsg(Fmt(L"已将配置「%ls」绑定到 %ls", active->name.c_str(), chosen.label.c_str()));
    }
}

// ---------------- 卡片几何计算（随主窗口大小自适应） ----------------
struct DpLayout {
    RECT profBar;
    RECT monCard;
    RECT paramCard;
    RECT envCard;
};

static DpLayout CalcDpLayout(int contentX, int contentW, int H) {
    DpLayout l;
    const int profY = S(64), profH = S(34), gap = S(6);
    int monY = profY + profH + gap;
    int monH = S(94);
    int paramY = monY + monH + gap;
    int paramH = S(162);
    int envY = paramY + paramH + gap;
    int envH = H - envY - S(38);
    if (envH < S(226)) envH = S(226);
    l.profBar   = { contentX, profY,  contentX + contentW, profY + profH };
    l.monCard   = { contentX, monY,   contentX + contentW, monY + monH };
    l.paramCard = { contentX, paramY, contentX + contentW, paramY + paramH };
    l.envCard   = { contentX, envY,   contentX + contentW, envY + envH };
    return l;
}

struct DpDragModOpt { const wchar_t* label; const wchar_t* val; const wchar_t* shortName; };
static const DpDragModOpt kDpDragModOpts[] = {
    { L"Ctrl + Alt（默认）", L"ctrl+alt",   L"Ctrl+Alt"   },
    { L"Ctrl + Shift",       L"ctrl+shift", L"Ctrl+Shift" },
    { L"Alt + Shift",        L"alt+shift",  L"Alt+Shift"  },
    { L"Win + Alt",          L"win+alt",    L"Win+Alt"    },
    { L"仅 Alt",             L"alt",        L"Alt"        },
    { L"仅 Ctrl",            L"ctrl",       L"Ctrl"       },
    { L"仅 Shift",           L"shift",      L"Shift"      },
    { L"禁用",               L"none",       L""           },
};
static const int kDpDragModCount = (int)(sizeof(kDpDragModOpts) / sizeof(kDpDragModOpts[0]));

static int DpDragModIndexFromIni() {
    wchar_t buf[64] = {0};
    GetPrivateProfileStringW(L"hotkeys", L"drag_mod", L"ctrl+alt", buf, 64, g_dpIni.c_str());
    std::wstring lo = DpLowerW(DpTrimW(buf));
    if (lo.empty()) return 0;
    if (lo == L"none" || lo == L"off") return 7;
    bool c = lo.find(L"ctrl")  != std::wstring::npos;
    bool a = lo.find(L"alt")   != std::wstring::npos;
    bool s = lo.find(L"shift") != std::wstring::npos;
    bool w = lo.find(L"win")   != std::wstring::npos;
    if (c && a && !s && !w) return 0;
    if (c && s && !a && !w) return 1;
    if (a && s && !c && !w) return 2;
    if (w && a && !c && !s) return 3;
    if (a && !c && !s && !w) return 4;
    if (c && !a && !s && !w) return 5;
    if (s && !c && !a && !w) return 6;
    return 0;
}

static void DpSyncDragModControls(HWND h) {
    int idx = DpDragModIndexFromIni();
    HWND cb = GetDlgItem(h, IDC_DP_DRAGMOD);
    if (cb) SendMessageW(cb, CB_SETCURSEL, idx, 0);
    if (g_dpDragHint) {
        if (idx == 7) {
            SetWindowTextW(g_dpDragHint, L"鼠标修饰键拖拽已禁用；可用手柄握持键移动/缩放单屏与监控窗");
        } else {
            wchar_t hint[160];
            swprintf(hint, 160, L"按住 %ls 或手柄握持键：移动/缩放单屏与监控窗", kDpDragModOpts[idx].shortName);
            SetWindowTextW(g_dpDragHint, hint);
        }
    }
}

static HWND DpAddCtrl(HWND parent, const wchar_t* cls, const wchar_t* txt, DWORD st, int id, HFONT font) {
    HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | st, 0, 0, 10, 10, parent, (HMENU)(INT_PTR)id, NULL, NULL);
    if (c) {
        SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
        g_dpCtrls.push_back(c);
    }
    return c;
}

static void DpCreatePage(HWND parent) {
    EnsureFonts();
    g_dpIni = DpIniPath();
    DpInitProfiles();
    g_dpLoading = true;
    g_dpCtrls.clear();

    // 0) 顶部配置方案栏（新建 / 重命名 / 绑定设备 / 删除）
    DpAddCtrl(parent, L"STATIC",   L"配置",       SS_LEFT,                        IDC_DP_PROF_LBL,   g_fontUi);
    g_dpProfCombo = DpAddCtrl(parent, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IDC_DP_PROF_COMBO, g_fontUi);
    DpAddCtrl(parent, L"BUTTON",   L"+ 新建",     BS_PUSHBUTTON | BS_OWNERDRAW,   IDC_DP_PROF_ADD,   g_fontUi);
    DpAddCtrl(parent, L"BUTTON",   L"重命名",     BS_PUSHBUTTON | BS_OWNERDRAW,   IDC_DP_PROF_REN,   g_fontUi);
    DpAddCtrl(parent, L"BUTTON",   L"绑定设备 ▾", BS_PUSHBUTTON | BS_OWNERDRAW,   IDC_DP_PROF_BIND,  g_fontUi);
    DpAddCtrl(parent, L"BUTTON",   L"删除",       BS_PUSHBUTTON | BS_OWNERDRAW,   IDC_DP_PROF_DEL,   g_fontUi);

    // 1) 投屏屏幕多选卡（支持勾选多屏 + 新建/移除虚拟屏）
    for (int i = 0; i < kDpMaxMonChecks; i++) {
        g_dpMonChecks[i] = DpAddCtrl(parent, L"BUTTON", L"", BS_AUTOCHECKBOX, IDC_DP_MON_CHK_BASE + i, g_fontUi);
    }
    g_dpMonEmptyLbl = DpAddCtrl(parent, L"STATIC", L"未检测到可投影的显示器（已自动过滤头显屏）", SS_LEFT, IDC_DP_STATIC_BASE + 0, g_fontSub);
    DpAddCtrl(parent, L"BUTTON", L"显示设置",     BS_PUSHBUTTON | BS_OWNERDRAW, IDC_DP_WIN_DISP, g_fontUi);
    DpAddCtrl(parent, L"BUTTON", L"+ 新建虚拟屏", BS_PUSHBUTTON | BS_OWNERDRAW, IDC_DP_VD_ADD, g_fontUi);
    DpAddCtrl(parent, L"BUTTON", L"移除虚拟屏",   BS_PUSHBUTTON | BS_OWNERDRAW, IDC_DP_VD_DEL, g_fontUi);
    DpAddCtrl(parent, L"BUTTON", L"刷新",         BS_PUSHBUTTON | BS_OWNERDRAW, IDC_DP_MONREF, g_fontUi);

    // 2) 画面与空间参数 + 跟随滑条 (0..7)
    for (int i = 0; i < kDpSliderCount; i++) {
        const DpSliderDef& d = kDpSliders[i];
        DpAddCtrl(parent, L"STATIC", d.label, SS_LEFT, IDC_DP_SLLBL_BASE + i, g_fontUi);
        HWND tb = DpAddCtrl(parent, L"msctls_trackbar32", L"", TBS_HORZ | TBS_NOTICKS, IDC_DP_SL_BASE + i, g_fontUi);
        SendMessageW(tb, TBM_SETRANGE, TRUE, MAKELPARAM(0, (int)((d.hi - d.lo) * d.div + 0.5)));
        SendMessageW(tb, TBM_SETPAGESIZE, 0, (d.div >= 10) ? (d.div / 5) : 5);
        SendMessageW(tb, TBM_SETLINESIZE, 0, (d.div >= 20) ? (d.div / 20) : 1);
        double v = DpFloat(d.sec, d.key, d.def * d.iniMul) / d.iniMul;
        if (v < d.lo) v = d.lo;
        if (v > d.hi) v = d.hi;
        SendMessageW(tb, TBM_SETPOS, TRUE, (int)((v - d.lo) * d.div + 0.5));
        DpAddCtrl(parent, L"STATIC", L"", SS_RIGHT, IDC_DP_VAL_BASE + i, g_fontSub);
    }

    // 3) 环境、3D 与交互（背景格式收进「导入图片 ▾」二级菜单）
    DpAddCtrl(parent, L"STATIC", L"背景", SS_LEFT, IDC_DP_STATIC_BASE + 1, g_fontUi);
    g_dpBgCombo = DpAddCtrl(parent, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IDC_DP_BG, g_fontUi);
    DpAddCtrl(parent, L"BUTTON", L"导入图片 ▾", BS_PUSHBUTTON | BS_OWNERDRAW, IDC_DP_BGPICK, g_fontUi);

    DpAddCtrl(parent, L"STATIC", L"3D", SS_LEFT, IDC_DP_STATIC_BASE + 2, g_fontUi);
    HWND cbS3d = DpAddCtrl(parent, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IDC_DP_S3D, g_fontUi);
    SendMessageW(cbS3d, CB_ADDSTRING, 0, (LPARAM)L"2D（两眼同画面）");
    SendMessageW(cbS3d, CB_ADDSTRING, 0, (LPARAM)L"左右并排（半宽）");
    SendMessageW(cbS3d, CB_ADDSTRING, 0, (LPARAM)L"左右并排（全宽）");
    SendMessageW(cbS3d, CB_ADDSTRING, 0, (LPARAM)L"上下并排");

    DpAddCtrl(parent, L"STATIC", L"跟随", SS_LEFT, IDC_DP_STATIC_BASE + 3, g_fontUi);
    HWND cbFollow = DpAddCtrl(parent, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IDC_DP_FOLLOW, g_fontUi);
    SendMessageW(cbFollow, CB_ADDSTRING, 0, (LPARAM)L"跟随头部");
    SendMessageW(cbFollow, CB_ADDSTRING, 0, (LPARAM)L"悬停（固定空间）");

    DpAddCtrl(parent, L"STATIC", L"交互", SS_LEFT, IDC_DP_STATIC_BASE + 5, g_fontUi);
    HWND cbHand = DpAddCtrl(parent, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IDC_DP_HANDMODE, g_fontUi);
    SendMessageW(cbHand, CB_ADDSTRING, 0, (LPARAM)L"6DoF 手柄");
    SendMessageW(cbHand, CB_ADDSTRING, 0, (LPARAM)L"3DoF 手柄 (CF20)");
    SendMessageW(cbHand, CB_ADDSTRING, 0, (LPARAM)L"头手交互 (头瞄+手势·实验性)");
    DpAddCtrl(parent, L"BUTTON", L"手柄按键…",      BS_PUSHBUTTON | BS_OWNERDRAW, IDC_DP_CTRLBIND, g_fontUi);
    DpAddCtrl(parent, L"STATIC", L"鼠标拖拽修饰键", SS_LEFT, IDC_DP_STATIC_BASE + 6, g_fontUi);
    HWND cbDrag = DpAddCtrl(parent, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IDC_DP_DRAGMOD, g_fontUi);
    for (int i = 0; i < kDpDragModCount; i++) {
        SendMessageW(cbDrag, CB_ADDSTRING, 0, (LPARAM)kDpDragModOpts[i].label);
    }

    HWND chkShow = DpAddCtrl(parent, L"BUTTON", L"显示桌面", BS_AUTOCHECKBOX, IDC_DP_SHOW, g_fontUi);
    HWND chkHud  = DpAddCtrl(parent, L"BUTTON", L"监控面板", BS_AUTOCHECKBOX, IDC_DP_HUD, g_fontUi);
    HWND chkNod  = DpAddCtrl(parent, L"BUTTON", L"快速点头重置定位", BS_AUTOCHECKBOX, IDC_DP_AUTOREZERO, g_fontUi);
    DpAddCtrl(parent, L"BUTTON", L"空间自由鼠标指针（实验性）", BS_AUTOCHECKBOX, IDC_DP_SPATIAL_CUR, g_fontUi);

    DpAddCtrl(parent, L"BUTTON", L"定位重置",       BS_PUSHBUTTON | BS_OWNERDRAW, IDC_DP_ZERO,   g_fontUi);
    DpAddCtrl(parent, L"BUTTON", L"自定义快捷键…",  BS_PUSHBUTTON | BS_OWNERDRAW, IDC_DP_HKEDIT, g_fontUi);
    g_dpDragHint = DpAddCtrl(parent, L"STATIC", L"按住 Ctrl+Alt 或手柄握持键：移动/缩放单屏与监控窗",
                             SS_LEFT | SS_ENDELLIPSIS, IDC_DP_STATIC_BASE + 9, g_fontSub);

    // 初值加载
    DpRefreshProfileCombo(parent);
    DpReloadAllControls(parent);
    DpBeginRestoreVirtualDisplays();
}

static void DpReloadAllControls(HWND h) {
    g_dpLoading = true;
    WritePrivateProfileStringW(NULL, NULL, NULL, g_dpIni.c_str());

    for (int i = 0; i < kDpSliderCount; i++) {
        const DpSliderDef& d = kDpSliders[i];
        HWND tb = GetDlgItem(h, IDC_DP_SL_BASE + i);
        if (!tb) continue;
        double v = DpFloat(d.sec, d.key, d.def * d.iniMul) / d.iniMul;
        if (v < d.lo) v = d.lo;
        if (v > d.hi) v = d.hi;
        SendMessageW(tb, TBM_SETPOS, TRUE, (int)((v - d.lo) * d.div + 0.5));
    }
    DpRefreshValueLabels(h);

    SendDlgItemMessageW(h, IDC_DP_SHOW,        BM_SETCHECK, DpFloat(L"display", L"opacity", 1.0) > 0.01 ? BST_CHECKED : BST_UNCHECKED, 0);
    SendDlgItemMessageW(h, IDC_DP_HUD,         BM_SETCHECK, DpInt(L"hud", L"panel", 0) ? BST_CHECKED : BST_UNCHECKED, 0);
    SendDlgItemMessageW(h, IDC_DP_AUTOREZERO,  BM_SETCHECK, DpInt(L"imu", L"auto_rezero", 1) ? BST_CHECKED : BST_UNCHECKED, 0);
    SendDlgItemMessageW(h, IDC_DP_SPATIAL_CUR, BM_SETCHECK, DpInt(L"display", L"spatial_cursor", 0) ? BST_CHECKED : BST_UNCHECKED, 0);
    DpSyncDragModControls(h);

    DpFillBgCombo(h);
    DpPushGlassesToOuterEdge();
    DpRefreshMonitorChecks(h);

    SendDlgItemMessageW(h, IDC_DP_S3D,    CB_SETCURSEL, DpInt(L"s3d", L"mode", 0), 0);
    SendDlgItemMessageW(h, IDC_DP_FOLLOW, CB_SETCURSEL, DpInt(L"mode", L"follow", 1) ? 0 : 1, 0);
    {
        int hm = DpInt(L"mode", L"hand_mode", 1);
        int sel = 0;                // 6DoF 手柄（自动切换）
        if (hm == 3) sel = 1;       // 3DoF 手柄 (CF20)
        else if (hm == 2) sel = 2;  // 头手交互（实验性）
        SendDlgItemMessageW(h, IDC_DP_HANDMODE, CB_SETCURSEL, sel, 0);
    }
    DpRefreshProfileCombo(h);
    g_dpLoading = false;
    DpRefreshFollowSliders(h);
    DpSyncHandModeButtons(h);
}

static void DpLayoutPage(HWND h, int contentX, int contentW, int H) {
    DpLayout l = CalcDpLayout(contentX, contentW, H);
    const int inP = S(16);

    // 0) 顶部配置方案栏
    {
        int px = l.profBar.left + S(12);
        int py = l.profBar.top + S(4);
        int innerW = (l.profBar.right - l.profBar.left) - S(24);
        const int lblW = S(36), addW = S(72), renW = S(68), bindW = S(104), delW = S(56), gap = S(6);
        int comboW = innerW - lblW - addW - renW - bindW - delW - gap * 5;
        if (comboW < S(120)) comboW = S(120);
        SetWindowPos(GetDlgItem(h, IDC_DP_PROF_LBL), NULL, px, py + S(4), lblW, S(20), SWP_NOZORDER);
        px += lblW + gap;
        SetWindowPos(g_dpProfCombo, NULL, px, py + S(1), comboW, S(260), SWP_NOZORDER);
        px += comboW + gap;
        SetWindowPos(GetDlgItem(h, IDC_DP_PROF_ADD),  NULL, px, py, addW,  S(26), SWP_NOZORDER); px += addW + gap;
        SetWindowPos(GetDlgItem(h, IDC_DP_PROF_REN),  NULL, px, py, renW,  S(26), SWP_NOZORDER); px += renW + gap;
        SetWindowPos(GetDlgItem(h, IDC_DP_PROF_BIND), NULL, px, py, bindW, S(26), SWP_NOZORDER); px += bindW + gap;
        SetWindowPos(GetDlgItem(h, IDC_DP_PROF_DEL),  NULL, px, py, delW,  S(26), SWP_NOZORDER);
    }

    // 1) 投屏屏幕多选卡（2x2 网格 + 右上角：显示设置 / + 新建虚拟屏 / 移除虚拟屏 / 刷新）
    int refW = S(64), delW = S(98), addW = S(114), winW = S(84), btnGap = S(6);
    int rxBtn = l.monCard.right - inP - refW;
    SetWindowPos(GetDlgItem(h, IDC_DP_MONREF), NULL, rxBtn, l.monCard.top + S(6), refW, S(26), SWP_NOZORDER);
    rxBtn -= (delW + btnGap);
    SetWindowPos(GetDlgItem(h, IDC_DP_VD_DEL), NULL, rxBtn, l.monCard.top + S(6), delW, S(26), SWP_NOZORDER);
    rxBtn -= (addW + btnGap);
    SetWindowPos(GetDlgItem(h, IDC_DP_VD_ADD), NULL, rxBtn, l.monCard.top + S(6), addW, S(26), SWP_NOZORDER);
    rxBtn -= (winW + btnGap);
    SetWindowPos(GetDlgItem(h, IDC_DP_WIN_DISP), NULL, rxBtn, l.monCard.top + S(6), winW, S(26), SWP_NOZORDER);

    int monColW = (contentW - inP * 2 - S(12)) / 2;
    for (int i = 0; i < kDpMaxMonChecks; i++) {
        if (!g_dpMonChecks[i]) continue;
        int rx = l.monCard.left + inP + (i % 2) * (monColW + S(12));
        int ry = l.monCard.top + S(40) + (i / 2) * S(26);
        SetWindowPos(g_dpMonChecks[i], NULL, rx, ry, monColW, S(24), SWP_NOZORDER);
    }
    if (g_dpMonEmptyLbl) {
        SetWindowPos(g_dpMonEmptyLbl, NULL, l.monCard.left + inP, l.monCard.top + S(46), contentW - inP * 2, S(22), SWP_NOZORDER);
    }

    // 2) 画面与空间参数（2列 x 3行滑条）
    int colW = (contentW - inP * 2 - S(24)) / 2;
    for (int i = 0; i < 6; i++) {
        int col = i % 2, row = i / 2;
        int sx = l.paramCard.left + inP + col * (colW + S(24));
        int sy = l.paramCard.top + S(36) + row * S(40);
        SetWindowPos(GetDlgItem(h, IDC_DP_SLLBL_BASE + i), NULL, sx, sy, colW - S(60), S(18), SWP_NOZORDER);
        SetWindowPos(GetDlgItem(h, IDC_DP_VAL_BASE + i),   NULL, sx + colW - S(60), sy, S(60), S(18), SWP_NOZORDER);
        SetWindowPos(GetDlgItem(h, IDC_DP_SL_BASE + i),    NULL, sx, sy + S(18), colW, S(20), SWP_NOZORDER);
    }

    // 3) 环境、3D 与交互
    int ex = l.envCard.left + inP;
    int innerEnvW = contentW - inP * 2;
    int ey = l.envCard.top + S(34);
    SetWindowPos(GetDlgItem(h, IDC_DP_STATIC_BASE + 1), NULL, ex, ey + S(4), S(38), S(20), SWP_NOZORDER);
    SetWindowPos(g_dpBgCombo,                           NULL, ex + S(42), ey, S(196), S(260), SWP_NOZORDER);
    SetWindowPos(GetDlgItem(h, IDC_DP_BGPICK),          NULL, ex + S(246), ey - S(1), S(114), S(26), SWP_NOZORDER);
    SetWindowPos(GetDlgItem(h, IDC_DP_SHOW),            NULL, ex + S(372), ey + S(2), S(96), S(22), SWP_NOZORDER);
    SetWindowPos(GetDlgItem(h, IDC_DP_HUD),             NULL, ex + S(476), ey + S(2), S(96), S(22), SWP_NOZORDER);

    int r2y = ey + S(28);
    SetWindowPos(GetDlgItem(h, IDC_DP_STATIC_BASE + 2), NULL, ex, r2y + S(4), S(38), S(20), SWP_NOZORDER);
    SetWindowPos(GetDlgItem(h, IDC_DP_S3D),             NULL, ex + S(42), r2y, S(196), S(200), SWP_NOZORDER);
    SetWindowPos(GetDlgItem(h, IDC_DP_STATIC_BASE + 3), NULL, ex + S(248), r2y + S(4), S(38), S(20), SWP_NOZORDER);
    SetWindowPos(GetDlgItem(h, IDC_DP_FOLLOW),          NULL, ex + S(290), r2y, S(166), S(200), SWP_NOZORDER);
    SetWindowPos(GetDlgItem(h, IDC_DP_AUTOREZERO),      NULL, ex + S(468), r2y + S(2), S(160), S(22), SWP_NOZORDER);

    int r2by = r2y + S(28);
    SetWindowPos(GetDlgItem(h, IDC_DP_STATIC_BASE + 5), NULL, ex, r2by + S(4), S(38), S(20), SWP_NOZORDER);
    SetWindowPos(GetDlgItem(h, IDC_DP_HANDMODE),        NULL, ex + S(42), r2by, S(196), S(200), SWP_NOZORDER);
    SetWindowPos(GetDlgItem(h, IDC_DP_CTRLBIND),        NULL, ex + S(244), r2by - S(1), S(98), S(26), SWP_NOZORDER);
    int dragLblX = ex + S(350);
    int dragCbX  = dragLblX + S(104);
    int dragCbW  = innerEnvW - S(454);
    if (dragCbW < S(150)) dragCbW = S(150);
    SetWindowPos(GetDlgItem(h, IDC_DP_STATIC_BASE + 6), NULL, dragLblX, r2by + S(4), S(100), S(20), SWP_NOZORDER);
    SetWindowPos(GetDlgItem(h, IDC_DP_DRAGMOD),         NULL, dragCbX,  r2by,        dragCbW, S(240), SWP_NOZORDER);

    int r2cy = r2by + S(28);
    SetWindowPos(GetDlgItem(h, IDC_DP_SPATIAL_CUR),     NULL, ex, r2cy + S(1), S(320), S(22), SWP_NOZORDER);

    int r3y = r2cy + S(26);
    for (int i = 6; i <= 7; i++) {
        int col = i - 6;
        int sx = ex + col * (colW + S(24));
        SetWindowPos(GetDlgItem(h, IDC_DP_SLLBL_BASE + i), NULL, sx, r3y, colW - S(56), S(16), SWP_NOZORDER);
        SetWindowPos(GetDlgItem(h, IDC_DP_VAL_BASE + i),   NULL, sx + colW - S(56), r3y, S(56), S(16), SWP_NOZORDER);
        SetWindowPos(GetDlgItem(h, IDC_DP_SL_BASE + i),    NULL, sx, r3y + S(16), colW, S(20), SWP_NOZORDER);
    }

    int r4y = l.envCard.bottom - S(34);
    SetWindowPos(GetDlgItem(h, IDC_DP_ZERO),   NULL, ex,          r4y, S(102), S(28), SWP_NOZORDER);
    SetWindowPos(GetDlgItem(h, IDC_DP_HKEDIT), NULL, ex + S(112), r4y, S(142), S(28), SWP_NOZORDER);
    if (g_dpDragHint) {
        SetWindowPos(g_dpDragHint, NULL, ex + S(264), r4y + S(5), innerEnvW - S(264), S(20), SWP_NOZORDER);
    }
}

static void DpSyncHandModeButtons(HWND h) {
    if (!g_dpPageVisible) return;
    int sel = (int)SendDlgItemMessageW(h, IDC_DP_HANDMODE, CB_GETCURSEL, 0, 0);
    HWND hBind = GetDlgItem(h, IDC_DP_CTRLBIND);
    if (hBind) ShowWindow(hBind, (sel == 0 || sel == 1) ? SW_SHOW : SW_HIDE);
}

static void DpSyncHandModeSelection(HWND h) {
    HWND cb = GetDlgItem(h, IDC_DP_HANDMODE);
    if (!cb || SendMessageW(cb, CB_GETDROPPEDSTATE, 0, 0)) return;
    int hm = DpInt(L"mode", L"hand_mode", 1);
    int want = 0;
    if (hm == 3) want = 1;
    else if (hm == 2) want = 2;
    if ((int)SendMessageW(cb, CB_GETCURSEL, 0, 0) != want) {
        g_dpLoading = true;
        SendMessageW(cb, CB_SETCURSEL, want, 0);
        g_dpLoading = false;
        DpSyncHandModeButtons(h);
    }
}

static void DpShowPage(HWND h, bool show) {
    g_dpPageVisible = show;
    int cmd = show ? SW_SHOW : SW_HIDE;
    for (size_t i = 0; i < g_dpCtrls.size(); i++) {
        if (g_dpCtrls[i]) ShowWindow(g_dpCtrls[i], cmd);
    }
    if (show) {
        // 切页时不重复枚举 DXGI/磁盘目录（避免卡顿）；仅轻量同步当前已加载控件的显隐
        for (int i = 0; i < kDpMaxMonChecks; i++) {
            if (g_dpMonChecks[i]) ShowWindow(g_dpMonChecks[i], (i < (int)g_dpMonitors.size()) ? SW_SHOW : SW_HIDE);
        }
        if (g_dpMonEmptyLbl) ShowWindow(g_dpMonEmptyLbl, g_dpMonitors.empty() ? SW_SHOW : SW_HIDE);
        DpRefreshFollowSliders(h);
        DpSyncHandModeButtons(h);
    }
}

static void DpPaintPage(HDC dc, int contentX, int contentW, int H) {
    DpLayout l = CalcDpLayout(contentX, contentW, H);
    {
        HBRUSH br = CreateSolidBrush(ThCard());
        HPEN pen = CreatePen(PS_SOLID, 1, ThBorder());
        HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
        RoundRect(dc, l.profBar.left, l.profBar.top, l.profBar.right, l.profBar.bottom, S(10), S(10));
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(br); DeleteObject(pen);
    }
    DrawCard(dc, l.monCard.left,   l.monCard.top,   l.monCard.right - l.monCard.left,   l.monCard.bottom - l.monCard.top,   L"投屏屏幕（勾选即显示，支持多屏）");
    DrawCard(dc, l.paramCard.left, l.paramCard.top, l.paramCard.right - l.paramCard.left, l.paramCard.bottom - l.paramCard.top, L"画面与空间参数");
    DrawCard(dc, l.envCard.left,   l.envCard.top,   l.envCard.right - l.envCard.left,   l.envCard.bottom - l.envCard.top,   L"环境、3D 与交互控制");
}

static bool DpIsControl(HWND ctrl) {
    int id = GetDlgCtrlID(ctrl);
    return (id >= 1200 && id <= 1499);
}

static bool DpHandleCommand(HWND h, WPARAM w) {
    int id = LOWORD(w);
    if (id < 1200 || id > 1499) return false;
    if (g_dpLoading) return true;
    if (id >= IDC_DP_MON_CHK_BASE && id < IDC_DP_MON_CHK_BASE + kDpMaxMonChecks) {
        DpSaveSelectedMonitors(h, id);
        return true;
    }
    switch (id) {
    case IDC_DP_PROF_COMBO:
        if (HIWORD(w) == CBN_SELCHANGE && g_dpProfCombo) {
            int sel = (int)SendMessageW(g_dpProfCombo, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < (int)g_dpProfiles.size()) {
                int targetId = g_dpProfiles[sel].id;
                if (targetId != g_dpActiveProfId) {
                    g_dpManualOverrideDev = DpConnectedDevicesSig(EnumConnectedBindDevices());
                    DpSwitchProfile(h, targetId, false, true);
                }
            }
        }
        return true;
    case IDC_DP_PROF_ADD: {
        wchar_t defName[48];
        swprintf(defName, 48, L"配置 %d", g_dpProfNextId);
        std::wstring newName;
        if (!DpPromptProfileName(h, L"新建桌面配置", L"请输入新配置名称（以当前配置为蓝本创建）：", defName, &newName))
            return true;
        // 先落盘当前活动配置，并以当前配置内容作为新配置蓝本
        DpSyncActiveProfileSnapshot();
        int newId = g_dpProfNextId++;
        std::wstring curStripped;
        DpReadTextFileW(DpProfileFilePath(g_dpActiveProfId), &curStripped);
        DpWriteTextFileAtomicUtf16(DpProfileFilePath(newId), curStripped);
        DpProfileMeta pm;
        pm.id = newId;
        pm.name = newName;
        pm.bind = L"";
        g_dpProfiles.push_back(pm);
        DpSaveProfilesMeta();
        g_dpManualOverrideDev = DpConnectedDevicesSig(EnumConnectedBindDevices());
        DpSwitchProfile(h, newId, false, false);
        SetMsg(Fmt(L"已新建并切换到桌面配置：%ls", newName.c_str()));
        return true;
    }
    case IDC_DP_PROF_REN: {
        DpProfileMeta* cur = DpFindProfileById(g_dpActiveProfId);
        if (!cur) return true;
        std::wstring newName;
        if (!DpPromptProfileName(h, L"重命名桌面配置", L"请输入新的配置名称：", cur->name, &newName))
            return true;
        cur->name = newName;
        DpSaveProfilesMeta();
        DpRefreshProfileCombo(h);
        SetMsg(Fmt(L"已将当前配置重命名为：%ls", newName.c_str()));
        return true;
    }
    case IDC_DP_PROF_BIND:
        DpShowProfileBindMenu(h);
        return true;
    case IDC_DP_PROF_DEL: {
        if (g_dpProfiles.size() <= 1) {
            MessageBoxW(h, L"至少需要保留 1 个配置方案，无法删除当前唯一的配置。", L"无法删除", MB_OK | MB_ICONINFORMATION);
            return true;
        }
        DpProfileMeta* cur = DpFindProfileById(g_dpActiveProfId);
        if (!cur) return true;
        std::wstring oldName = cur->name;
        int delId = cur->id;
        std::wstring q = Fmt(L"确定删除桌面配置「%ls」吗？此操作不可撤销。", oldName.c_str());
        if (MessageBoxW(h, q.c_str(), L"删除配置", MB_YESNO | MB_ICONQUESTION) != IDYES) return true;
        DeleteFileW(DpProfileFilePath(delId).c_str());
        for (size_t i = 0; i < g_dpProfiles.size(); i++) {
            if (g_dpProfiles[i].id == delId) { g_dpProfiles.erase(g_dpProfiles.begin() + i); break; }
        }
        int nextId = g_dpProfiles[0].id;
        DpSaveProfilesMeta();
        g_dpManualOverrideDev = DpConnectedDevicesSig(EnumConnectedBindDevices());
        DpSwitchProfile(h, nextId, false, false);
        DpProfileMeta* nextP = DpFindProfileById(nextId);
        SetMsg(Fmt(L"已删除配置「%ls」，已切换到：%ls", oldName.c_str(), nextP ? nextP->name.c_str() : L""));
        return true;
    }
    case IDC_DP_SHOW:
        DpSetFloat(L"display", L"opacity",
                   SendDlgItemMessageW(h, IDC_DP_SHOW, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1.0 : 0.0);
        DpSyncActiveProfileSnapshot();
        return true;
    case IDC_DP_AUTOREZERO:
        DpSetInt(L"imu", L"auto_rezero",
                 SendDlgItemMessageW(h, IDC_DP_AUTOREZERO, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0);
        DpSyncActiveProfileSnapshot();
        return true;
    case IDC_DP_HUD: {
        int on = SendDlgItemMessageW(h, IDC_DP_HUD, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0;
        DpSetInt(L"hud", L"panel", on);
        DpSetInt(L"hud", L"keys", on);
        DpSyncActiveProfileSnapshot();
        return true;
    }
    case IDC_DP_SPATIAL_CUR: {
        int on = SendDlgItemMessageW(h, IDC_DP_SPATIAL_CUR, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0;
        DpSetInt(L"display", L"spatial_cursor", on);
        DpSyncActiveProfileSnapshot();
        SetMsg(on ? L"已开启：空间自由鼠标指针（移出屏幕边缘可在 3D 空间跨屏及拖拽监控窗）"
                  : L"已关闭：空间自由鼠标指针");
        return true;
    }
    case IDC_DP_DRAGMOD: {
        if (HIWORD(w) == CBN_SELCHANGE) {
            int sel = (int)SendDlgItemMessageW(h, IDC_DP_DRAGMOD, CB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= kDpDragModCount) sel = 0;
            WritePrivateProfileStringW(L"hotkeys", L"drag_mod", kDpDragModOpts[sel].val, g_dpIni.c_str());
            DpSyncActiveProfileSnapshot();
            DpSyncDragModControls(h);
            SetMsg(Fmt(L"鼠标拖拽/缩放修饰键已设为：%ls（已实时生效）", kDpDragModOpts[sel].label));
        }
        return true;
    }
    case IDC_DP_BG: {
        if (HIWORD(w) != CBN_SELCHANGE) return true;
        int s = (int)SendDlgItemMessageW(h, IDC_DP_BG, CB_GETCURSEL, 0, 0);
        if (s == 0) {
            DpSetInt(L"background", L"mode", 1);
            DpSetInt(L"background", L"last_mode", 1);
        } else if (s == 1) {
            DpSetInt(L"background", L"mode", 0);
            DpSetInt(L"background", L"venv", 3);
            DpSetInt(L"background", L"last_mode", 0);
            DpSetInt(L"background", L"last_venv", 3);
            WritePrivateProfileStringW(L"background", L"panorama", L"", g_dpIni.c_str());
        } else if (s == 2) {
            DpSetInt(L"background", L"mode", 2);
            DpSetInt(L"background", L"last_mode", 2);
        } else if (s == 3) {
            DpSetInt(L"background", L"mode", 3);
        } else {
            std::vector<std::wstring> list = DpPanoList();
            int i = s - 4;
            if (i >= 0 && i < (int)list.size()) {
                DpSetInt(L"background", L"mode", 0);
                DpSetInt(L"background", L"venv", 2);
                DpSetInt(L"background", L"last_mode", 0);
                DpSetInt(L"background", L"last_venv", 2);
                WritePrivateProfileStringW(L"background", L"panorama", list[i].c_str(), g_dpIni.c_str());
            }
        }
        DpSyncActiveProfileSnapshot();
        return true;
    }
    case IDC_DP_BGPICK:
        DpShowBgImportMenu(h);
        return true;
    case IDC_DP_S3D:
        if (HIWORD(w) == CBN_SELCHANGE) {
            DpSetInt(L"s3d", L"mode", (int)SendDlgItemMessageW(h, IDC_DP_S3D, CB_GETCURSEL, 0, 0));
            DpSyncActiveProfileSnapshot();
        }
        return true;
    case IDC_DP_MONREF:
        DpPushGlassesToOuterEdge();
        DpRefreshMonitorChecks(h);
        SetMsg(L"已刷新显示器列表");
        return true;
    case IDC_DP_WIN_DISP:
        ShellExecuteW(h, L"open", L"ms-settings:display", NULL, NULL, SW_SHOWNORMAL);
        SetMsg(L"已打开 Windows 显示屏管理设置");
        return true;
    case IDC_DP_VD_ADD: {
        int reqW = 1920, reqH = 1080;
        if (!DpShowAddVirtualDialog(h, &reqW, &reqH)) return true;
        int serial = 1;
        for (int s = 1; s <= 4; s++) {
            bool used = false;
            for (size_t i = 0; i < g_dpVirtDisps.size(); i++) {
                if (g_dpVirtDisps[i].serial == s) { used = true; break; }
            }
            if (!used) { serial = s; break; }
        }
        g_dpVdBeforeDevs.clear();
        for (size_t i = 0; i < g_dpMonitors.size(); i++) g_dpVdBeforeDevs.push_back(g_dpMonitors[i].device);
        g_dpPendingVd = DpVirtualDisp();
        g_dpPendingVd.serial = serial;
        g_dpPendingVd.w = reqW;
        g_dpPendingVd.h = reqH;
        g_dpPendingVd.hasPos = false;
        g_dpPendingVd.checked = true;
        g_dpHasPendingVd = true;
        std::wstring msg;
        if (PlugInVirtualDisplayBySerial(serial, msg)) {
            g_dpVdRefreshAt = GetTickCount64() + 900;
            g_dpVdRetriesLeft = 5;
        } else {
            g_dpHasPendingVd = false;
        }
        SetMsg(msg);
        return true;
    }
    case IDC_DP_VD_DEL: {
        DpShowRemoveVirtualDialog(h);
        return true;
    }
    case IDC_DP_FOLLOW:
        if (HIWORD(w) == CBN_SELCHANGE) {
            DpSetInt(L"mode", L"follow", (int)SendDlgItemMessageW(h, IDC_DP_FOLLOW, CB_GETCURSEL, 0, 0) == 0 ? 1 : 0);
            DpRefreshFollowSliders(h);
            DpSyncActiveProfileSnapshot();
        }
        return true;
    case IDC_DP_HANDMODE:
        if (HIWORD(w) == CBN_SELCHANGE) {
            int sel = (int)SendDlgItemMessageW(h, IDC_DP_HANDMODE, CB_GETCURSEL, 0, 0);
            if (sel < 0 || sel > 2) sel = 0;
            static const int kComboToHm[3] = { 1, 3, 2 };
            static const wchar_t* nm[3] = { L"6DoF 手柄", L"3DoF 手柄 (CF20)", L"头手交互 (头瞄+手势·实验性)" };
            DpSetInt(L"mode", L"hand_mode", kComboToHm[sel]);
            DpSyncHandModeButtons(h);
            DpSyncActiveProfileSnapshot();
            SetMsg(Fmt(L"交互模式：%ls", nm[sel]));
        }
        return true;
    case IDC_DP_CTRLBIND: {
        int sel = (int)SendDlgItemMessageW(h, IDC_DP_HANDMODE, CB_GETCURSEL, 0, 0);
        if (sel == 1) DpShowCf20BindDialog(h);
        else          DpShowCtrlBindDialog(h);
        return true;
    }
    case IDC_DP_CF20PAIR:
        DpShowCf20PairDialog(h);
        return true;
    case IDC_DP_HKEDIT:
        OpenHotkeyEditor(h);
        DpSyncDragModControls(h);
        return true;
    case IDC_DP_ZERO:
        WritePrivateProfileStringW(L"debug", L"cmd", L"rezero", g_dpIni.c_str());
        SetMsg(L"已下发定位重置（桌面正在回到正中心）");
        return true;
    }
    return false;
}

static void DpHandleHScroll(HWND h, WORD reqCode) {
    if (g_dpLoading) return;
    DpRefreshValueLabels(h);
    ULONGLONG now = GetTickCount64();
    if (reqCode == TB_ENDTRACK || reqCode == TB_THUMBPOSITION || (now - g_dpLastWrite >= 40)) {
        g_dpPending = false;
        g_dpLastWrite = now;
        DpWriteAllSliders(h);
    } else {
        g_dpPending = true;
    }
}

int g_dpVdOrderIdx = 0;

struct DpDevModeInfo { std::wstring dev; DEVMODEW dm; bool isGlasses; bool isPrimary; };

static std::vector<DpDevModeInfo> DpEnumAllAttachedModes() {
    std::vector<DpDevModeInfo> all;
    DISPLAY_DEVICEW dd; ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &dd, 0); i++) {
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) { ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd); continue; }
        DEVMODEW dm; ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm)) { ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd); continue; }
        DpDevModeInfo info;
        info.dev = dd.DeviceName;
        info.dm = dm;
        info.isPrimary = (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
        info.isGlasses = ((dm.dmPelsWidth == 3200 && dm.dmPelsHeight == 1600) || (dm.dmPelsWidth == 1600 && dm.dmPelsHeight == 3200)) ||
                         (dm.dmPelsWidth == 3840 && (dm.dmPelsHeight == 1080 || dm.dmPelsHeight == 1200) && arglasses::IsConnected());
        if (!info.isGlasses) {
            DISPLAY_DEVICEW md; ZeroMemory(&md, sizeof(md)); md.cb = sizeof(md);
            if (EnumDisplayDevicesW(dd.DeviceName, 0, &md, 0)) {
                std::wstring ms = std::wstring(md.DeviceString) + L" " + md.DeviceID;
                for (size_t k = 0; k < ms.size(); k++) ms[k] = (wchar_t)towupper(ms[k]);
                if (ms.find(L"HUAWEI") != std::wstring::npos || ms.find(L"HWV") != std::wstring::npos ||
                    ms.find(L"AV03") != std::wstring::npos || arglasses::IsArMonitorId(ms))
                    info.isGlasses = true;
            }
        }
        all.push_back(info);
        ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd);
    }
    return all;
}

// 始终把头显屏放在所有安全屏最右侧最底端外边缘（仅与最右屏底角轻微相切，Windows 不会弹回，且绝不影响任意桌面屏间的鼠标移动）
static void DpPushGlassesToOuterEdge() {
    auto all = DpEnumAllAttachedModes();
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
    all[glassesIdx].dm.dmPosition.x = gx;
    all[glassesIdx].dm.dmPosition.y = gy;
    all[glassesIdx].dm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT;
    ChangeDisplaySettingsExW(all[glassesIdx].dev.c_str(), &all[glassesIdx].dm, NULL, CDS_UPDATEREGISTRY | CDS_NORESET, NULL);
    ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL);
}

static bool DpPickSupportedMode(const std::wstring& dev, int wantW, int wantH, DEVMODEW* outDm, bool* exactOut) {
    if (exactOut) *exactOut = false;
    DEVMODEW dm; ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
    bool haveBest = false;
    DEVMODEW bestDm; ZeroMemory(&bestDm, sizeof(bestDm));
    double bestScore = 1e30;
    for (DWORD i = 0; EnumDisplaySettingsW(dev.c_str(), i, &dm); i++) {
        if (dm.dmBitsPerPel < 32) { ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm); continue; }
        if ((int)dm.dmPelsWidth == wantW && (int)dm.dmPelsHeight == wantH) {
            if (!haveBest || !(*exactOut) || dm.dmDisplayFrequency > bestDm.dmDisplayFrequency) {
                bestDm = dm;
                haveBest = true;
                if (exactOut) *exactOut = true;
            }
        } else if (!(exactOut && *exactOut)) {
            double dw = (double)dm.dmPelsWidth - (double)wantW;
            double dh = (double)dm.dmPelsHeight - (double)wantH;
            double score = dw * dw + dh * dh;
            if (!haveBest || score < bestScore) {
                bestScore = score;
                bestDm = dm;
                haveBest = true;
            }
        }
        ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
    }
    if (haveBest && outDm) *outDm = bestDm;
    return haveBest;
}

// 为新建/恢复的虚拟屏应用分辨率与位置（新建按「右 -> 左 -> 上 -> 下」，恢复按记忆坐标），并把眼镜屏推至最边缘
static const wchar_t* DpArrangeNewVirtualMonitor(const std::wstring& newDev, int wantW, int wantH,
                                                 bool useSavedPos, LONG savedX, LONG savedY,
                                                 int* actualWOut, int* actualHOut, LONG* outPosX, LONG* outPosY) {
    auto all = DpEnumAllAttachedModes();
    int newIdx = -1, glassesIdx = -1;
    LONG minX = 0, maxX = 1920, minY = 0, maxY = 1080;
    bool haveSafe = false;
    for (size_t i = 0; i < all.size(); i++) {
        if (_wcsicmp(all[i].dev.c_str(), newDev.c_str()) == 0) { newIdx = (int)i; continue; }
        if (all[i].isGlasses) { glassesIdx = (int)i; continue; }
        LONG l = all[i].dm.dmPosition.x;
        LONG t = all[i].dm.dmPosition.y;
        LONG r = l + (LONG)all[i].dm.dmPelsWidth;
        LONG b = t + (LONG)all[i].dm.dmPelsHeight;
        if (!haveSafe) { minX = l; maxX = r; minY = t; maxY = b; haveSafe = true; }
        else {
            if (l < minX) minX = l; if (r > maxX) maxX = r;
            if (t < minY) minY = t; if (b > maxY) maxY = b;
        }
    }
    if (newIdx < 0) return L"右侧";

    // 分辨率设置：先尝试目标分辨率，若驱动未列出则选择最接近的支持模式
    DEVMODEW targetDm = all[newIdx].dm;
    if (wantW >= 640 && wantH >= 480) {
        DEVMODEW matched; bool exact = false;
        if (DpPickSupportedMode(newDev, wantW, wantH, &matched, &exact) && exact) {
            targetDm = matched;
        } else {
            targetDm.dmPelsWidth = (DWORD)wantW;
            targetDm.dmPelsHeight = (DWORD)wantH;
            targetDm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
            if (ChangeDisplaySettingsExW(newDev.c_str(), &targetDm, NULL, CDS_TEST, NULL) != DISP_CHANGE_SUCCESSFUL) {
                if (DpPickSupportedMode(newDev, wantW, wantH, &matched, &exact)) {
                    targetDm = matched;
                } else {
                    targetDm = all[newIdx].dm;
                }
            }
        }
    }
    LONG vW = (LONG)targetDm.dmPelsWidth;
    LONG vH = (LONG)targetDm.dmPelsHeight;
    LONG nx = maxX, ny = 0;
    const wchar_t* dirName = L"右侧";
    if (useSavedPos) {
        nx = savedX; ny = savedY;
        dirName = L"记忆位置";
    } else {
        int slot = g_dpVdOrderIdx % 4;
        g_dpVdOrderIdx++;
        if (slot == 0)      { nx = maxX;      ny = 0;         dirName = L"右侧"; }
        else if (slot == 1) { nx = minX - vW; ny = 0;         dirName = L"左侧"; }
        else if (slot == 2) { nx = 0;         ny = minY - vH; dirName = L"上方"; }
        else                { nx = 0;         ny = maxY;      dirName = L"下方"; }
    }

    targetDm.dmPosition.x = nx;
    targetDm.dmPosition.y = ny;
    targetDm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT | (targetDm.dmDisplayFrequency ? DM_DISPLAYFREQUENCY : 0);
    ChangeDisplaySettingsExW(newDev.c_str(), &targetDm, NULL, CDS_UPDATEREGISTRY | CDS_NORESET, NULL);
    all[newIdx].dm = targetDm;

    // 把眼镜屏挪到所有安全屏最右侧底角外边缘（绝不夹在桌面屏中间挡鼠标）
    if (glassesIdx >= 0) {
        int rightMostIdx = newIdx;
        LONG nMaxX = nx + vW;
        for (size_t i = 0; i < all.size(); i++) {
            if ((int)i == glassesIdx) continue;
            LONG r = all[i].dm.dmPosition.x + (LONG)all[i].dm.dmPelsWidth;
            if (r > nMaxX) { nMaxX = r; rightMostIdx = (int)i; }
        }
        all[glassesIdx].dm.dmPosition.x = nMaxX;
        all[glassesIdx].dm.dmPosition.y = all[rightMostIdx].dm.dmPosition.y + (LONG)all[rightMostIdx].dm.dmPelsHeight - 16;
        all[glassesIdx].dm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT;
        ChangeDisplaySettingsExW(all[glassesIdx].dev.c_str(), &all[glassesIdx].dm, NULL, CDS_UPDATEREGISTRY | CDS_NORESET, NULL);
    }
    ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL);

    if (actualWOut) *actualWOut = (int)vW;
    if (actualHOut) *actualHOut = (int)vH;
    if (outPosX) *outPosX = nx;
    if (outPosY) *outPosY = ny;
    return dirName;
}

// ---------------- 虚拟屏参数与位置记忆（退出自动移除，下次启动自动恢复） ----------------
static void DpSyncLiveVirtualDisps() {
    auto sel = DpReadSelectedMonitors();
    for (size_t i = 0; i < g_dpVirtDisps.size(); i++) {
        DpVirtualDisp& vd = g_dpVirtDisps[i];
        if (vd.device.empty()) continue;
        DEVMODEW dm; ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(vd.device.c_str(), ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth > 0 && dm.dmPelsHeight > 0) {
            vd.w = (int)dm.dmPelsWidth;
            vd.h = (int)dm.dmPelsHeight;
            vd.posX = dm.dmPosition.x;
            vd.posY = dm.dmPosition.y;
            vd.hasPos = true;
        }
        bool chk = false;
        for (size_t j = 0; j < sel.size(); j++) {
            if (_wcsicmp(sel[j].c_str(), vd.device.c_str()) == 0) { chk = true; break; }
        }
        vd.checked = chk;
    }
}

static void DpSaveVirtualMemory() {
    if (g_dpIni.empty()) g_dpIni = DpIniPath();
    DpSyncLiveVirtualDisps();
    DpSetInt(L"virtual_memory", L"count", (int)g_dpVirtDisps.size());
    for (size_t i = 0; i < g_dpVirtDisps.size() && i < 4; i++) {
        const DpVirtualDisp& vd = g_dpVirtDisps[i];
        wchar_t key[32], val[128];
        swprintf(key, 32, L"v%d", (int)i);
        swprintf(val, 128, L"%d,%d,%d,%ld,%ld,%d", vd.serial, vd.w, vd.h, vd.posX, vd.posY, vd.checked ? 1 : 0);
        WritePrivateProfileStringW(L"virtual_memory", key, val, g_dpIni.c_str());
    }
    for (size_t i = g_dpVirtDisps.size(); i < 4; i++) {
        wchar_t key[32]; swprintf(key, 32, L"v%d", (int)i);
        WritePrivateProfileStringW(L"virtual_memory", key, NULL, g_dpIni.c_str());
    }
    DpSyncActiveProfileSnapshot();
}

static void DpShutdownVirtualDisplays() {
    if (g_dpVdShutdownDone) return;
    g_dpVdShutdownDone = true;
    if (!g_dpVirtDisps.empty()) {
        DpSaveVirtualMemory();
        std::wstring msg;
        UnplugAllVirtualDisplays(msg);
    }
}

static void DpBeginRestoreVirtualDisplays() {
    if (g_dpIni.empty()) g_dpIni = DpIniPath();
    int cnt = DpInt(L"virtual_memory", L"count", 0);
    if (cnt <= 0) return;
    if (cnt > 4) cnt = 4;
    g_dpRestoreQueue.clear();
    for (int i = 0; i < cnt; i++) {
        wchar_t key[32], val[128] = {0};
        swprintf(key, 32, L"v%d", i);
        GetPrivateProfileStringW(L"virtual_memory", key, L"", val, 128, g_dpIni.c_str());
        if (!val[0]) continue;
        DpVirtualDisp vd;
        int chk = 1;
        long px = 0, py = 0;
        if (swscanf(val, L"%d,%d,%d,%ld,%ld,%d", &vd.serial, &vd.w, &vd.h, &px, &py, &chk) >= 5) {
            if (vd.serial < 1 || vd.serial > 4) vd.serial = i + 1;
            vd.posX = (LONG)px; vd.posY = (LONG)py;
            vd.hasPos = true;
            vd.checked = (chk != 0);
            g_dpRestoreQueue.push_back(vd);
        }
    }
    if (!g_dpRestoreQueue.empty()) {
        g_dpRestoringVd = true;
        g_dpVdRefreshAt = GetTickCount64() + 700;
    }
}

// ---------------- 自定义分辨率弹窗（+ 新建虚拟屏） ----------------
struct DpAddVdDlgState {
    HWND hwnd = NULL, cbPreset = NULL, edW = NULL, edH = NULL;
    bool ok = false, done = false;
    int w = 1920, h = 1080;
};
static DpAddVdDlgState* g_dpAddDlg = NULL;

static LRESULT CALLBACK DpAddVdDlgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    static const int kPresets[][2] = {
        {1920, 1080}, {2560, 1440}, {2560, 1600}, {3840, 2160}, {1280, 720}, {1080, 1920}
    };
    switch (m) {
    case WM_COMMAND: {
        int id = LOWORD(w);
        if (id == 3001 && HIWORD(w) == CBN_SELCHANGE && g_dpAddDlg) {
            int sel = (int)SendMessageW(g_dpAddDlg->cbPreset, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < 6) {
                wchar_t bw[16], bh[16];
                swprintf(bw, 16, L"%d", kPresets[sel][0]);
                swprintf(bh, 16, L"%d", kPresets[sel][1]);
                SetWindowTextW(g_dpAddDlg->edW, bw);
                SetWindowTextW(g_dpAddDlg->edH, bh);
            }
            return 0;
        }
        if (id == IDOK && g_dpAddDlg) {
            wchar_t bw[32] = {0}, bh[32] = {0};
            GetWindowTextW(g_dpAddDlg->edW, bw, 32);
            GetWindowTextW(g_dpAddDlg->edH, bh, 32);
            int vw = _wtoi(bw), vh = _wtoi(bh);
            if (vw < 640 || vw > 7680 || vh < 480 || vh > 4320) {
                MessageBoxW(h, L"请输入有效分辨率（宽度 640~7680，高度 480~4320）。", L"分辨率无效", MB_OK | MB_ICONWARNING);
                return 0;
            }
            g_dpAddDlg->w = vw; g_dpAddDlg->h = vh;
            g_dpAddDlg->ok = true; g_dpAddDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        if (id == IDCANCEL && g_dpAddDlg) {
            g_dpAddDlg->ok = false; g_dpAddDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        if (g_dpAddDlg) { g_dpAddDlg->ok = false; g_dpAddDlg->done = true; }
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static bool DpShowAddVirtualDialog(HWND owner, int* outW, int* outH) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc; ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = DpAddVdDlgProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = L"HwVRVdAddDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    DpAddVdDlgState st;
    st.w = DpInt(L"virtual_memory", L"last_w", 1920);
    st.h = DpInt(L"virtual_memory", L"last_h", 1080);
    if (st.w < 640 || st.w > 7680) st.w = 1920;
    if (st.h < 480 || st.h > 4320) st.h = 1080;
    g_dpAddDlg = &st;

    int W = S(340), H = S(200);
    RECT orRect; GetWindowRect(owner, &orRect);
    int x = orRect.left + ((orRect.right - orRect.left) - W) / 2;
    int y = orRect.top + ((orRect.bottom - orRect.top) - H) / 2;
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HwVRVdAddDlg", L"新建虚拟显示器 — 分辨率设置",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, W, H, owner, NULL, GetModuleHandleW(NULL), NULL);
    st.hwnd = dlg;
    auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int cx, int cy, int cw, int ch, int id) {
        HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, cx, cy, cw, ch, dlg, (HMENU)(INT_PTR)id, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_fontUi, TRUE);
        return c;
    };
    mk(L"STATIC", L"常用预设：", SS_LEFT, S(18), S(20), S(74), S(20), 0);
    st.cbPreset = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, S(96), S(16), S(214), S(220), 3001);
    SendMessageW(st.cbPreset, CB_ADDSTRING, 0, (LPARAM)L"1920 × 1080 (1080p 16:9)");
    SendMessageW(st.cbPreset, CB_ADDSTRING, 0, (LPARAM)L"2560 × 1440 (2K 16:9)");
    SendMessageW(st.cbPreset, CB_ADDSTRING, 0, (LPARAM)L"2560 × 1600 (2K 16:10)");
    SendMessageW(st.cbPreset, CB_ADDSTRING, 0, (LPARAM)L"3840 × 2160 (4K 16:9)");
    SendMessageW(st.cbPreset, CB_ADDSTRING, 0, (LPARAM)L"1280 × 720 (720p 16:9)");
    SendMessageW(st.cbPreset, CB_ADDSTRING, 0, (LPARAM)L"1080 × 1920 (竖屏 9:16)");
    SendMessageW(st.cbPreset, CB_ADDSTRING, 0, (LPARAM)L"自定义分辨率");
    int initSel = 6;
    if (st.w == 1920 && st.h == 1080) initSel = 0;
    else if (st.w == 2560 && st.h == 1440) initSel = 1;
    else if (st.w == 2560 && st.h == 1600) initSel = 2;
    else if (st.w == 3840 && st.h == 2160) initSel = 3;
    else if (st.w == 1280 && st.h == 720) initSel = 4;
    else if (st.w == 1080 && st.h == 1920) initSel = 5;
    SendMessageW(st.cbPreset, CB_SETCURSEL, initSel, 0);

    mk(L"STATIC", L"自定义：", SS_LEFT, S(18), S(58), S(74), S(20), 0);
    wchar_t bw[16], bh[16]; swprintf(bw, 16, L"%d", st.w); swprintf(bh, 16, L"%d", st.h);
    st.edW = mk(L"EDIT", bw, WS_BORDER | ES_NUMBER | ES_CENTER, S(96), S(54), S(88), S(24), 3002);
    mk(L"STATIC", L"×", SS_CENTER, S(188), S(58), S(20), S(20), 0);
    st.edH = mk(L"EDIT", bh, WS_BORDER | ES_NUMBER | ES_CENTER, S(212), S(54), S(88), S(24), 3003);
    mk(L"STATIC", L"注：若虚拟驱动不支持该自定义尺寸，将自动匹配最接近分辨率。", SS_LEFT, S(18), S(88), S(294), S(30), 0);
    mk(L"BUTTON", L"确定创建", BS_DEFPUSHBUTTON, S(118), S(126), S(100), S(28), IDOK);
    mk(L"BUTTON", L"取消",     BS_PUSHBUTTON,    S(226), S(126), S(88),  S(28), IDCANCEL);

    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    MSG msg;
    while (!st.done && GetMessageW(&msg, NULL, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) { PostMessageW(dlg, WM_CLOSE, 0, 0); continue; }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) { PostMessageW(dlg, WM_COMMAND, IDOK, 0); continue; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    g_dpAddDlg = NULL;
    if (st.ok) {
        DpSetInt(L"virtual_memory", L"last_w", st.w);
        DpSetInt(L"virtual_memory", L"last_h", st.h);
        if (outW) *outW = st.w;
        if (outH) *outH = st.h;
    }
    return st.ok;
}

// ---------------- 勾选确认移除虚拟屏弹窗 ----------------
struct DpDelVdItem { int serial; std::wstring device; std::wstring label; bool isForceAll; };
struct DpDelVdDlgState {
    std::vector<DpDelVdItem> items;
    std::vector<HWND> checks;
    std::vector<bool> selected;
    bool ok = false, done = false;
};
static DpDelVdDlgState* g_dpDelDlg = NULL;

static LRESULT CALLBACK DpDelVdDlgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND: {
        int id = LOWORD(w);
        if (id == 3101 && g_dpDelDlg) {
            for (size_t i = 0; i < g_dpDelDlg->checks.size(); i++)
                SendMessageW(g_dpDelDlg->checks[i], BM_SETCHECK, BST_CHECKED, 0);
            return 0;
        }
        if (id == IDOK && g_dpDelDlg) {
            bool any = false;
            g_dpDelDlg->selected.assign(g_dpDelDlg->checks.size(), false);
            for (size_t i = 0; i < g_dpDelDlg->checks.size(); i++) {
                if (SendMessageW(g_dpDelDlg->checks[i], BM_GETCHECK, 0, 0) == BST_CHECKED) {
                    g_dpDelDlg->selected[i] = true;
                    any = true;
                }
            }
            if (!any) {
                MessageBoxW(h, L"请先勾选至少一个要移除的虚拟显示器。", L"未勾选", MB_OK | MB_ICONINFORMATION);
                return 0;
            }
            g_dpDelDlg->ok = true; g_dpDelDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        if (id == IDCANCEL && g_dpDelDlg) {
            g_dpDelDlg->ok = false; g_dpDelDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        if (g_dpDelDlg) { g_dpDelDlg->ok = false; g_dpDelDlg->done = true; }
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void DpShowRemoveVirtualDialog(HWND owner) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc; ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = DpDelVdDlgProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = L"HwVRVdDelDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    DpSyncLiveVirtualDisps();
    DpDelVdDlgState st;
    for (size_t i = 0; i < g_dpVirtDisps.size(); i++) {
        const DpVirtualDisp& vd = g_dpVirtDisps[i];
        DpDelVdItem it;
        it.serial = vd.serial;
        it.device = vd.device;
        it.isForceAll = false;
        wchar_t buf[160];
        swprintf(buf, 160, L"虚拟屏 #%d  (%ls)  %dx%d", vd.serial, vd.device.empty() ? L"挂载中" : vd.device.c_str(), vd.w, vd.h);
        it.label = buf;
        st.items.push_back(it);
    }
    if (st.items.empty()) {
        DpDelVdItem it;
        it.serial = -1;
        it.isForceAll = true;
        it.label = L"强制移除全部虚拟显示器（驱动级清理）";
        st.items.push_back(it);
    }
    g_dpDelDlg = &st;

    int W = S(380), H = S(138 + (int)st.items.size() * 28);
    RECT orRect; GetWindowRect(owner, &orRect);
    int x = orRect.left + ((orRect.right - orRect.left) - W) / 2;
    int y = orRect.top + ((orRect.bottom - orRect.top) - H) / 2;
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HwVRVdDelDlg", L"移除虚拟显示器 — 请勾选要移除的屏幕",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, W, H, owner, NULL, GetModuleHandleW(NULL), NULL);
    auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int cx, int cy, int cw, int ch, int id) {
        HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, cx, cy, cw, ch, dlg, (HMENU)(INT_PTR)id, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_fontUi, TRUE);
        return c;
    };
    mk(L"STATIC", L"请勾选要移除的虚拟显示器，再点击「确认移除」：", SS_LEFT, S(18), S(16), S(340), S(20), 0);
    for (size_t i = 0; i < st.items.size(); i++) {
        HWND chk = mk(L"BUTTON", st.items[i].label.c_str(), BS_AUTOCHECKBOX, S(22), S(44 + (int)i * 28), S(336), S(22), 3200 + (int)i);
        st.checks.push_back(chk);
    }
    int by = S(56 + (int)st.items.size() * 28);
    mk(L"BUTTON", L"全选",     BS_PUSHBUTTON,    S(18),  by, S(78),  S(28), 3101);
    mk(L"BUTTON", L"确认移除", BS_DEFPUSHBUTTON, S(162), by, S(100), S(28), IDOK);
    mk(L"BUTTON", L"取消",     BS_PUSHBUTTON,    S(270), by, S(88),  S(28), IDCANCEL);

    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    MSG msg;
    while (!st.done && GetMessageW(&msg, NULL, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) { PostMessageW(dlg, WM_CLOSE, 0, 0); continue; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    g_dpDelDlg = NULL;

    if (!st.ok) return;

    bool forceAll = false;
    int checkedCnt = 0;
    for (size_t i = 0; i < st.items.size(); i++) {
        if (st.selected[i]) {
            checkedCnt++;
            if (st.items[i].isForceAll) forceAll = true;
        }
    }
    std::wstring resMsg;
    if (forceAll || (checkedCnt == (int)g_dpVirtDisps.size() && !g_dpVirtDisps.empty())) {
        UnplugAllVirtualDisplays(resMsg);
        g_dpVirtDisps.clear();
        g_dpVdOrderIdx = 0;
    } else {
        int removed = 0;
        for (size_t i = 0; i < st.items.size(); i++) {
            if (!st.selected[i] || st.items[i].serial <= 0) continue;
            std::wstring m1;
            if (UnplugVirtualDisplayBySerial(st.items[i].serial, m1)) removed++;
            for (size_t j = 0; j < g_dpVirtDisps.size(); ) {
                if (g_dpVirtDisps[j].serial == st.items[i].serial) g_dpVirtDisps.erase(g_dpVirtDisps.begin() + j);
                else j++;
            }
        }
        resMsg = Fmt(L"已移除 %d 块勾选的虚拟显示器", removed);
    }
    WritePrivateProfileStringW(L"multi", L"virtual_devs", L"", DpIniPath().c_str());
    DpSaveVirtualMemory();
    g_dpVdBeforeDevs.clear();
    g_dpVdRetriesLeft = 0;
    g_dpVdRefreshAt = GetTickCount64() + 900;
    SetMsg(resMsg);
}

static void DpHandleTimer(HWND h) {
    ULONGLONG now = GetTickCount64();
    if (g_dpPending) {
        g_dpPending = false;
        g_dpLastWrite = now;
        DpWriteAllSliders(h);
    }
    // 定期同步虚拟屏实时分辨率与位置到记忆（捕获在 Windows 显示设置或 VR 内拖动后的最新位置）
    if (!g_dpVirtDisps.empty() && !g_dpRestoringVd && !g_dpHasPendingVd && (now - g_dpLastMemSync > 4000)) {
        g_dpLastMemSync = now;
        DpSaveVirtualMemory();
    }
    if (g_dpVdRefreshAt > 0 && now >= g_dpVdRefreshAt) {
        g_dpVdRefreshAt = 0;
        // 启动恢复队列：尚未触发挂载时，按顺序挂载下一块记忆中的虚拟屏
        if (g_dpRestoringVd && !g_dpHasPendingVd && !g_dpRestoreQueue.empty()) {
            DpRefreshMonitorChecks(h);
            g_dpVdBeforeDevs.clear();
            for (size_t i = 0; i < g_dpMonitors.size(); i++) g_dpVdBeforeDevs.push_back(g_dpMonitors[i].device);
            g_dpPendingVd = g_dpRestoreQueue.front();
            g_dpRestoreQueue.erase(g_dpRestoreQueue.begin());
            g_dpHasPendingVd = true;
            std::wstring msg;
            if (PlugInVirtualDisplayBySerial(g_dpPendingVd.serial, msg)) {
                g_dpVdRefreshAt = now + 1000;
                g_dpVdRetriesLeft = 6;
                SetMsg(Fmt(L"正在自动恢复虚拟屏 #%d (%dx%d)…", g_dpPendingVd.serial, g_dpPendingVd.w, g_dpPendingVd.h));
            } else {
                g_dpHasPendingVd = false;
                if (!g_dpRestoreQueue.empty()) g_dpVdRefreshAt = now + 500;
                else g_dpRestoringVd = false;
            }
            return;
        }

        DpRefreshMonitorChecks(h);
        if (!g_dpVdBeforeDevs.empty() && g_dpHasPendingVd) {
            bool foundNew = false;
            const wchar_t* lastDir = L"右侧";
            int actW = g_dpPendingVd.w, actH = g_dpPendingVd.h;
            LONG actX = g_dpPendingVd.posX, actY = g_dpPendingVd.posY;
            for (size_t i = 0; i < g_dpMonitors.size() && i < (size_t)kDpMaxMonChecks; i++) {
                bool existed = false;
                for (size_t j = 0; j < g_dpVdBeforeDevs.size(); j++) {
                    if (_wcsicmp(g_dpMonitors[i].device.c_str(), g_dpVdBeforeDevs[j].c_str()) == 0) {
                        existed = true; break;
                    }
                }
                if (!existed && g_dpMonChecks[i]) {
                    lastDir = DpArrangeNewVirtualMonitor(g_dpMonitors[i].device,
                                                         g_dpPendingVd.w, g_dpPendingVd.h,
                                                         g_dpPendingVd.hasPos, g_dpPendingVd.posX, g_dpPendingVd.posY,
                                                         &actW, &actH, &actX, &actY);
                    g_dpPendingVd.device = g_dpMonitors[i].device;
                    g_dpPendingVd.w = actW; g_dpPendingVd.h = actH;
                    g_dpPendingVd.posX = actX; g_dpPendingVd.posY = actY;
                    g_dpPendingVd.hasPos = true;
                    g_dpVirtDisps.push_back(g_dpPendingVd);
                    SendMessageW(g_dpMonChecks[i], BM_SETCHECK, g_dpPendingVd.checked ? BST_CHECKED : BST_UNCHECKED, 0);
                    foundNew = true;
                    break;
                }
            }
            if (foundNew) {
                WritePrivateProfileStringW(L"multi", L"virtual_devs", L"", DpIniPath().c_str());
                DpRefreshMonitorChecks(h);
                // 恢复勾选状态并落盘
                for (size_t i = 0; i < g_dpMonitors.size() && i < (size_t)kDpMaxMonChecks; i++) {
                    if (_wcsicmp(g_dpMonitors[i].device.c_str(), g_dpPendingVd.device.c_str()) == 0 && g_dpMonChecks[i]) {
                        SendMessageW(g_dpMonChecks[i], BM_SETCHECK, g_dpPendingVd.checked ? BST_CHECKED : BST_UNCHECKED, 0);
                    }
                }
                DpSaveSelectedMonitors(h, -1);
                DpSaveVirtualMemory();
                g_dpVdBeforeDevs.clear();
                g_dpVdRetriesLeft = 0;
                g_dpHasPendingVd = false;
                if (g_dpRestoringVd && !g_dpRestoreQueue.empty()) {
                    g_dpVdRefreshAt = now + 700;
                } else {
                    if (g_dpRestoringVd) {
                        g_dpRestoringVd = false;
                        SetMsg(Fmt(L"已自动恢复 %d 块记忆的虚拟屏（眼镜屏已保持在最边缘）", (int)g_dpVirtDisps.size()));
                    } else {
                        SetMsg(Fmt(L"新建虚拟屏 #%d (%dx%d) 已排布在%ls（眼镜屏已避让）",
                                   g_dpPendingVd.serial, actW, actH, lastDir));
                    }
                }
            } else if (g_dpVdRetriesLeft > 0) {
                g_dpVdRetriesLeft--;
                g_dpVdRefreshAt = now + 700;
            } else {
                g_dpVdBeforeDevs.clear();
                g_dpHasPendingVd = false;
                if (g_dpRestoringVd && !g_dpRestoreQueue.empty()) g_dpVdRefreshAt = now + 500;
                else g_dpRestoringVd = false;
            }
        } else {
            // 移除虚拟屏后的延迟刷新：确保眼镜屏保持在最边缘
            DpPushGlassesToOuterEdge();
            DpRefreshMonitorChecks(h);
        }
    }
    if (g_dpPageVisible) {
        DpSyncBgSelection();
        DpSyncHandModeSelection(h);
    }
}

// ---------------- 6DoF 手柄自定义按键对话框 ----------------
struct DpCtrlBindState {
    bool ok = false, done = false;
    HWND chkGrip = NULL;
    HWND cb[6] = {0};
};
static DpCtrlBindState* g_dpCbDlg = NULL;

static LRESULT CALLBACK DpCtrlBindProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND: {
        int id = LOWORD(w);
        if (id == 3201 && g_dpCbDlg) { // 恢复默认
            SendMessageW(g_dpCbDlg->chkGrip, BM_SETCHECK, BST_CHECKED, 0);
            const int defs[6] = { 7, 1, 2, 3, 4, 0 };
            for (int i = 0; i < 6; i++) SendMessageW(g_dpCbDlg->cb[i], CB_SETCURSEL, defs[i], 0);
            return 0;
        }
        if (id == IDOK && g_dpCbDlg) {
            int grip = (SendMessageW(g_dpCbDlg->chkGrip, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            DpSetInt(L"ctrl_bind", L"grip_mod", grip);
            const wchar_t* keys[6] = { L"trigger_click", L"stick_click", L"menu_click", L"home_long", L"secondary", L"primary" };
            for (int i = 0; i < 6; i++) {
                int sel = (int)SendMessageW(g_dpCbDlg->cb[i], CB_GETCURSEL, 0, 0);
                if (sel < 0 || sel > 9) sel = 0;
                DpSetInt(L"ctrl_bind", keys[i], sel);
            }
            g_dpCbDlg->ok = true;
            g_dpCbDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        if (id == IDCANCEL && g_dpCbDlg) {
            g_dpCbDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        if (g_dpCbDlg) g_dpCbDlg->done = true;
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void DpShowCtrlBindDialog(HWND owner) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc; ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = DpCtrlBindProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = L"HwVRDpCtrlBindDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    RECT pr = {0}; GetWindowRect(owner, &pr);
    const int W = S(440), H = S(352);
    int x = pr.left + ((pr.right - pr.left) - W) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - H) / 2;

    DpCtrlBindState st;
    g_dpCbDlg = &st;
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HwVRDpCtrlBindDlg", L"6DoF 手柄自定义按键",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU,
                               x, y, W, H, owner, NULL, GetModuleHandleW(NULL), NULL);
    auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int cx, int cy, int cw, int ch, int id) -> HWND {
        HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, cx, cy, cw, ch, dlg, (HMENU)(INT_PTR)id, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_fontUi, TRUE);
        return c;
    };

    st.chkGrip = mk(L"BUTTON", L"握持键 (Grip) = Ctrl+Alt（射线直接拖屏 + 摇杆调单屏距/大小）", BS_AUTOCHECKBOX, S(18), S(16), W - S(36), S(22), 3210);
    SendMessageW(st.chkGrip, BM_SETCHECK, DpInt(L"ctrl_bind", L"grip_mod", 1) ? BST_CHECKED : BST_UNCHECKED, 0);

    const wchar_t* rowLabels[6] = {
        L"扳机键 (Trigger)",
        L"摇杆按下 (Stick Click)",
        L"菜单键短按 (Menu)",
        L"菜单/Home 键长按 (0.75s)",
        L"副键 (B / Y)",
        L"主键 (A / X)"
    };
    const wchar_t* keys[6] = { L"trigger_click", L"stick_click", L"menu_click", L"home_long", L"secondary", L"primary" };
    const int defs[6] = { 7, 1, 2, 3, 4, 0 };
    const wchar_t* actNames[10] = {
        L"无动作",
        L"3D 合成轮转",
        L"更换透视与背景",
        L"重置定位",
        L"鼠标右键",
        L"显示/隐藏桌面",
        L"跟随/悬停切换",
        L"鼠标左键（点击/拖拽）",
        L"系统音量 +",
        L"系统音量 -"
    };

    for (int i = 0; i < 6; i++) {
        int ry = S(52 + i * 34);
        mk(L"STATIC", rowLabels[i], SS_LEFT, S(18), ry + S(4), S(178), S(20), 0);
        st.cb[i] = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, S(202), ry, S(210), S(260), 3220 + i);
        for (int a = 0; a < 10; a++) SendMessageW(st.cb[i], CB_ADDSTRING, 0, (LPARAM)actNames[a]);
        int cur = DpInt(L"ctrl_bind", keys[i], defs[i]);
        if (cur < 0 || cur > 9) cur = defs[i];
        SendMessageW(st.cb[i], CB_SETCURSEL, cur, 0);
    }

    int by = H - S(72);
    mk(L"BUTTON", L"恢复默认", BS_PUSHBUTTON,    S(18),  by, S(98), S(28), 3201);
    mk(L"BUTTON", L"确定",     BS_DEFPUSHBUTTON, S(228), by, S(88), S(28), IDOK);
    mk(L"BUTTON", L"取消",     BS_PUSHBUTTON,    S(324), by, S(88), S(28), IDCANCEL);

    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    MSG msg;
    while (!st.done && GetMessageW(&msg, NULL, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) { PostMessageW(dlg, WM_CLOSE, 0, 0); continue; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    g_dpCbDlg = NULL;
    if (st.ok) {
        DpSyncActiveProfileSnapshot();
        SetMsg(L"已保存 6DoF 手柄按键映射（已热重载生效）");
    }
}

// ---------------- 3DoF 手柄 (CF20) 自定义按键对话框 ----------------
struct DpCf20BindState {
    bool ok = false, done = false;
    HWND cb[6] = {0};
};
static DpCf20BindState* g_dpCfBindDlg = NULL;

static LRESULT CALLBACK DpCf20BindProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND: {
        int id = LOWORD(w);
        if (id == 3251 && g_dpCfBindDlg) { // 恢复默认
            const int defs[6] = { 7, 7, 4, 3, 8, 9 };
            for (int i = 0; i < 6; i++) SendMessageW(g_dpCfBindDlg->cb[i], CB_SETCURSEL, defs[i], 0);
            return 0;
        }
        if (id == IDOK && g_dpCfBindDlg) {
            const wchar_t* keys[6] = { L"trigger", L"pad_click", L"back", L"home", L"vol_up", L"vol_down" };
            for (int i = 0; i < 6; i++) {
                int sel = (int)SendMessageW(g_dpCfBindDlg->cb[i], CB_GETCURSEL, 0, 0);
                if (sel < 0 || sel > 9) sel = 0;
                DpSetInt(L"cf20_bind", keys[i], sel);
            }
            g_dpCfBindDlg->ok = true;
            g_dpCfBindDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        if (id == IDCANCEL && g_dpCfBindDlg) {
            g_dpCfBindDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        if (g_dpCfBindDlg) g_dpCfBindDlg->done = true;
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void DpShowCf20BindDialog(HWND owner) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc; ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = DpCf20BindProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = L"HwVRDpCf20BindDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    RECT pr = {0}; GetWindowRect(owner, &pr);
    const int W = S(440), H = S(318);
    int x = pr.left + ((pr.right - pr.left) - W) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - H) / 2;

    DpCf20BindState st;
    g_dpCfBindDlg = &st;
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HwVRDpCf20BindDlg", L"3DoF 手柄 (CF20) 自定义按键",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU,
                               x, y, W, H, owner, NULL, GetModuleHandleW(NULL), NULL);
    auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int cx, int cy, int cw, int ch, int id) -> HWND {
        HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, cx, cy, cw, ch, dlg, (HMENU)(INT_PTR)id, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_fontUi, TRUE);
        return c;
    };

    const wchar_t* rowLabels[6] = {
        L"扳机键 (Trigger)",
        L"触控盘按压 (Touchpad Click)",
        L"返回键 (Back)",
        L"主页键 (Home)",
        L"音量 + (Vol+)",
        L"音量 - (Vol-)"
    };
    const wchar_t* keys[6] = { L"trigger", L"pad_click", L"back", L"home", L"vol_up", L"vol_down" };
    const int defs[6] = { 7, 7, 4, 3, 8, 9 };
    const wchar_t* actNames[10] = {
        L"无动作",
        L"3D 合成轮转",
        L"更换透视与背景",
        L"重置定位",
        L"鼠标右键",
        L"显示/隐藏桌面",
        L"跟随/悬停切换",
        L"鼠标左键（点击/拖拽）",
        L"系统音量 +",
        L"系统音量 -"
    };

    for (int i = 0; i < 6; i++) {
        int ry = S(18 + i * 34);
        mk(L"STATIC", rowLabels[i], SS_LEFT, S(18), ry + S(4), S(184), S(20), 0);
        st.cb[i] = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, S(206), ry, S(206), S(260), 3260 + i);
        for (int a = 0; a < 10; a++) SendMessageW(st.cb[i], CB_ADDSTRING, 0, (LPARAM)actNames[a]);
        int cur = DpInt(L"cf20_bind", keys[i], defs[i]);
        if (cur < 0 || cur > 9) cur = defs[i];
        SendMessageW(st.cb[i], CB_SETCURSEL, cur, 0);
    }

    int by = H - S(72);
    mk(L"BUTTON", L"恢复默认", BS_PUSHBUTTON,    S(18),  by, S(98), S(28), 3251);
    mk(L"BUTTON", L"确定",     BS_DEFPUSHBUTTON, S(228), by, S(88), S(28), IDOK);
    mk(L"BUTTON", L"取消",     BS_PUSHBUTTON,    S(324), by, S(88), S(28), IDCANCEL);

    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    MSG msg;
    while (!st.done && GetMessageW(&msg, NULL, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) { PostMessageW(dlg, WM_CLOSE, 0, 0); continue; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    g_dpCfBindDlg = NULL;
    if (st.ok) {
        DpSyncActiveProfileSnapshot();
        SetMsg(L"已保存 3DoF 手柄按键映射（已热重载生效）");
    }
}

// ---------------- 3DoF 手柄 (CF20) 蓝牙配对 / 目标 MAC 绑定对话框 ----------------
struct DpCf20PairState {
    bool done = false;
    HWND list = NULL;
    HWND editMac = NULL;
    HWND lblStatus = NULL;
    std::vector<std::wstring> macs;
    std::wstring scanIni;
};
static DpCf20PairState* g_dpCfDlg = NULL;

static std::wstring DpCf20ScanIniPath() {
    size_t p = g_dpIni.find_last_of(L"\\/");
    std::wstring dir = (p == std::wstring::npos) ? L"." : g_dpIni.substr(0, p);
    return dir + L"\\cf20_scan.ini";
}

static void DpCf20ReloadScanList(DpCf20PairState* st) {
    if (!st || !st->list) return;
    SendMessageW(st->list, LB_RESETCONTENT, 0, 0);
    st->macs.clear();
    int cnt = (int)GetPrivateProfileIntW(L"scan", L"count", 0, st->scanIni.c_str());
    if (cnt <= 0) {
        SendMessageW(st->list, LB_ADDSTRING, 0, (LPARAM)L"（暂未扫描到蓝牙设备，请唤醒 3DoF 手柄后点「扫描蓝牙」）");
        return;
    }
    for (int i = 0; i < cnt && i < 32; i++) {
        wchar_t kMac[32], kName[32], kRssi[32], kCf[32];
        swprintf(kMac,  32, L"dev%d_mac",  i);
        swprintf(kName, 32, L"dev%d_name", i);
        swprintf(kRssi, 32, L"dev%d_rssi", i);
        swprintf(kCf,   32, L"dev%d_cf20", i);
        wchar_t mac[64] = {0}, name[128] = {0};
        GetPrivateProfileStringW(L"scan", kMac,  L"", mac,  64,  st->scanIni.c_str());
        GetPrivateProfileStringW(L"scan", kName, L"", name, 128, st->scanIni.c_str());
        int rssi = (int)GetPrivateProfileIntW(L"scan", kRssi, -100, st->scanIni.c_str());
        int isCf = (int)GetPrivateProfileIntW(L"scan", kCf,   0,    st->scanIni.c_str());
        if (!mac[0]) continue;
        st->macs.push_back(mac);
        wchar_t line[256];
        swprintf(line, 256, L"%ls%ls  (%d dBm)  %ls",
                 isCf ? L"[CF20 推荐] " : L"", mac, rssi, name[0] ? name : L"(未广播名称)");
        SendMessageW(st->list, LB_ADDSTRING, 0, (LPARAM)line);
    }
}

static LRESULT CALLBACK DpCf20PairProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_TIMER:
        if (w == 771 && g_dpCfDlg) {
            KillTimer(h, 771);
            DpCf20ReloadScanList(g_dpCfDlg);
            if (g_dpCfDlg->lblStatus) {
                wchar_t msg[128];
                swprintf(msg, 128, L"扫描完成：发现 %d 台 BLE 设备（按信号强度排序）", (int)g_dpCfDlg->macs.size());
                SetWindowTextW(g_dpCfDlg->lblStatus, msg);
            }
            return 0;
        }
        break;
    case WM_COMMAND: {
        int id = LOWORD(w), code = HIWORD(w);
        if (!g_dpCfDlg) break;
        if (id == 3301) { // 扫描蓝牙
            DeleteFileW(g_dpCfDlg->scanIni.c_str());
            WritePrivateProfileStringW(L"debug", L"cmd", L"cf20_scan", g_dpIni.c_str());
            if (g_dpCfDlg->lblStatus)
                SetWindowTextW(g_dpCfDlg->lblStatus, L"正在从桌面模式获取周边 BLE 广播（请先启动桌面模式并按手柄按键唤醒）…");
            SetTimer(h, 771, 900, NULL);
            return 0;
        }
        if (id == 3302 && code == LBN_SELCHANGE) {
            int sel = (int)SendMessageW(g_dpCfDlg->list, LB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < (int)g_dpCfDlg->macs.size()) {
                SetWindowTextW(g_dpCfDlg->editMac, g_dpCfDlg->macs[sel].c_str());
            }
            return 0;
        }
        if (id == 3303 || (id == 3302 && code == LBN_DBLCLK)) { // 绑定目标 MAC
            wchar_t mac[64] = {0};
            GetWindowTextW(g_dpCfDlg->editMac, mac, 64);
            WritePrivateProfileStringW(L"cf20", L"target_mac", mac, g_dpIni.c_str());
            DpSyncGlobalCf20FromActiveIni();
            SetMsg(mac[0] ? Fmt(L"已绑定 3DoF 手柄 MAC：%ls（桌面模式将自动直连）", mac)
                          : L"已清除 3DoF 手柄 MAC 绑定（恢复自动发现）");
            g_dpCfDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        if (id == 3304) { // 清除绑定
            SetWindowTextW(g_dpCfDlg->editMac, L"");
            WritePrivateProfileStringW(L"cf20", L"target_mac", L"", g_dpIni.c_str());
            DpSyncGlobalCf20FromActiveIni();
            if (g_dpCfDlg->lblStatus)
                SetWindowTextW(g_dpCfDlg->lblStatus, L"已清除目标 MAC，恢复自动发现 CF20 广播。");
            return 0;
        }
        if (id == IDCANCEL) {
            g_dpCfDlg->done = true;
            DestroyWindow(h);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        if (g_dpCfDlg) g_dpCfDlg->done = true;
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void DpShowCf20PairDialog(HWND owner) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc; ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = DpCf20PairProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = L"HwVRDpCf20PairDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    RECT pr = {0}; GetWindowRect(owner, &pr);
    const int W = S(480), H = S(370);
    int x = pr.left + ((pr.right - pr.left) - W) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - H) / 2;

    DpCf20PairState st;
    st.scanIni = DpCf20ScanIniPath();
    g_dpCfDlg = &st;
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"HwVRDpCf20PairDlg", L"3DoF 手柄 (CF20) 蓝牙配对",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU,
                               x, y, W, H, owner, NULL, GetModuleHandleW(NULL), NULL);
    auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int cx, int cy, int cw, int ch, int id) -> HWND {
        HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, cx, cy, cw, ch, dlg, (HMENU)(INT_PTR)id, NULL, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_fontUi, TRUE);
        return c;
    };

    mk(L"STATIC", L"Windows 蓝牙设置无法直接识别 CF20 时，可在此扫描 BLE 广播并绑定 MAC 直连：", SS_LEFT, S(16), S(12), W - S(32), S(32), 0);
    st.list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                              WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                              S(16), S(48), W - S(32), S(164), dlg, (HMENU)3302, NULL, NULL);
    SendMessageW(st.list, WM_SETFONT, (WPARAM)g_fontUi, TRUE);

    mk(L"STATIC", L"目标 MAC：", SS_LEFT, S(16), S(224), S(72), S(20), 0);
    st.editMac = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                 S(90), S(220), S(180), S(24), dlg, (HMENU)3305, NULL, NULL);
    SendMessageW(st.editMac, WM_SETFONT, (WPARAM)g_fontUi, TRUE);
    wchar_t curMac[64] = {0};
    GetPrivateProfileStringW(L"cf20", L"target_mac", L"", curMac, 64, g_dpIni.c_str());
    SetWindowTextW(st.editMac, curMac);
    mk(L"BUTTON", L"清除绑定", BS_PUSHBUTTON, S(276), S(219), S(92), S(26), 3304);
    mk(L"BUTTON", L"扫描蓝牙", BS_PUSHBUTTON, S(374), S(219), S(92), S(26), 3301);

    st.lblStatus = mk(L"STATIC", L"提示：先启动桌面模式并按住手柄电源/Home 键唤醒，再点击「扫描蓝牙」。",
                      SS_LEFT, S(16), S(254), W - S(32), S(32), 0);
    SendMessageW(st.lblStatus, WM_SETFONT, (WPARAM)g_fontSub, TRUE);

    int by = H - S(72);
    mk(L"BUTTON", L"绑定并连接", BS_DEFPUSHBUTTON, S(248), by, S(118), S(28), 3303);
    mk(L"BUTTON", L"关闭",       BS_PUSHBUTTON,    S(374), by, S(92),  S(28), IDCANCEL);

    // 打开时自动触发一次扫描
    WritePrivateProfileStringW(L"debug", L"cmd", L"cf20_scan", g_dpIni.c_str());
    SetTimer(dlg, 771, 800, NULL);

    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    MSG msg;
    while (!st.done && GetMessageW(&msg, NULL, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) { PostMessageW(dlg, WM_CLOSE, 0, 0); continue; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    g_dpCfDlg = NULL;
}
