// hvdisplay.h —— 「直连模式 ⇄ 扩展模式」的显示切换（复刻官方 HwPCVRAssistant 做法）
//
// 背景（对官方二进制的逆向结论）：
//   1. 眼镜面板是 NVIDIA 显卡上的一块 DP 显示器（HWV0003 / HUAWEIAV03，3200x1600）。
//   2. SteamVR 启动时驱动把它切进 NVIDIA 的 "Direct Mode"，它就不在 Windows 桌面里了。
//      强杀 vrserver 后 NVIDIA 不会自动退出 DM —— 这就是"切不回桌面模式"的根因。
//   3. 官方助手启动时会调 DISP_DisableDirectMode：
//        fn = nvapi_QueryInterface(0x7951E57C);  ret = fn(0xF622, 0);   // 0xF622=63010=华为 EDID VendorID
//      ret==0 表示成功。本文件复刻这一条（不依赖官方任何 DLL）。
//   4. 官方另外用虚拟显示器总线（hwvr_DisplayManager.dll 的 DisplayPlugIn/Unplug）来做桌面模式的
//      "画布"，与面板本身无关；我们不用它，所以绝不会凭空多出虚拟显示器。
#pragma once
#include <winioctl.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <stdarg.h>
#include "ar_glasses_hid.h"

// ---------------------------------------------------------------- 日志
static void HvSwitchLog(const char* fmt, ...) {
    static FILE* f = NULL;
    static bool inited = false;
    if (!inited) {
        inited = true;
        std::wstring p = ExeDir() + L"\\display_switch.log";
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        bool trunc = (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad) && fad.nFileSizeLow > 65536);
        f = _wfopen(p.c_str(), trunc ? L"wb" : L"ab");
    }
    if (!f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap; va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fprintf(f, "\n");
    fflush(f);
}

// ---------------------------------------------------------------- 找眼镜屏
// 返回当前"已挂到桌面"的眼镜显示器设备名（如 \\.\DISPLAY2），兼容横/竖屏与 EDID 名称识别
static bool HvFindGlassesDisplay(std::wstring* devOut, int* wOut, int* hOut) {
    DISPLAY_DEVICEW dd; ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd);
    for (int i = 0; EnumDisplayDevicesW(NULL, i, &dd, 0); i++) {
        DISPLAY_DEVICEW mon; ZeroMemory(&mon, sizeof(mon)); mon.cb = sizeof(mon);
        for (int j = 0; EnumDisplayDevicesW(dd.DeviceName, j, &mon, 0); j++) {
            if (!(mon.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
            DEVMODEW dm; ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
            if (!EnumDisplaySettingsW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm)) continue;
            const bool isRes = (dm.dmPelsWidth == 3200 && dm.dmPelsHeight == 1600) ||
                               (dm.dmPelsWidth == 1600 && dm.dmPelsHeight == 3200);
            std::wstring devId = mon.DeviceID;
            for (size_t k = 0; k < devId.size(); ++k) devId[k] = (wchar_t)towupper(devId[k]);
            const bool isHw = (devId.find(L"HWV") != std::wstring::npos ||
                               devId.find(L"HUAWEI") != std::wstring::npos ||
                               devId.find(L"AV03") != std::wstring::npos);
            if (isRes || isHw) {
                if (devOut) *devOut = dd.DeviceName;
                if (wOut) *wOut = (int)dm.dmPelsWidth;
                if (hOut) *hOut = (int)dm.dmPelsHeight;
                return true;
            }
        }
        ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd);
    }
    return false;
}

// ---------------------------------------------------------------- Windows CCD：通用激活未启用的眼镜屏（兼容 N/A/I 卡）
static bool HvEnableGlassesDisplayCcd() {
    UINT32 numPaths = 0, numModes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ALL_PATHS, &numPaths, &numModes) != ERROR_SUCCESS || numPaths == 0)
        return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(numPaths);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(numModes);
    if (QueryDisplayConfig(QDC_ALL_PATHS, &numPaths, &paths[0], &numModes, &modes[0], NULL) != ERROR_SUCCESS)
        return false;

    auto sameLuid = [](const LUID& a, const LUID& b) {
        return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
    };

    // 仅保留当前已激活的路径，并记录已占用的 (adapterId, sourceId) 与 (adapterId, targetId)
    std::vector<DISPLAYCONFIG_PATH_INFO> applyPaths;
    for (UINT32 i = 0; i < numPaths; ++i) {
        if (paths[i].flags & DISPLAYCONFIG_PATH_ACTIVE) {
            DISPLAYCONFIG_PATH_INFO p = paths[i];
            p.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            p.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            applyPaths.push_back(p);
        }
    }

    auto sourceUsed = [&](const LUID& ad, UINT32 srcId) {
        for (size_t k = 0; k < applyPaths.size(); ++k) {
            if (sameLuid(applyPaths[k].sourceInfo.adapterId, ad) && applyPaths[k].sourceInfo.id == srcId)
                return true;
        }
        return false;
    };
    auto targetUsed = [&](const LUID& ad, UINT32 tgtId) {
        for (size_t k = 0; k < applyPaths.size(); ++k) {
            if (sameLuid(applyPaths[k].targetInfo.adapterId, ad) && applyPaths[k].targetInfo.id == tgtId)
                return true;
        }
        return false;
    };

    bool found = false;
    for (UINT32 i = 0; i < numPaths; ++i) {
        if (paths[i].flags & DISPLAYCONFIG_PATH_ACTIVE) continue;
        if (!paths[i].targetInfo.targetAvailable) continue;
        if (targetUsed(paths[i].targetInfo.adapterId, paths[i].targetInfo.id)) continue;
        if (sourceUsed(paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id)) continue;

        DISPLAYCONFIG_TARGET_DEVICE_NAME tname{};
        tname.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tname.header.size = sizeof(tname);
        tname.header.adapterId = paths[i].targetInfo.adapterId;
        tname.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&tname.header) != ERROR_SUCCESS) continue;
        std::wstring s = tname.monitorFriendlyDeviceName;
        s += L" ";
        s += tname.monitorDevicePath;
        for (size_t k = 0; k < s.size(); ++k) s[k] = (wchar_t)towupper(s[k]);
        if (s.find(L"HWV") != std::wstring::npos ||
            s.find(L"HUAWEI") != std::wstring::npos ||
            s.find(L"AV03") != std::wstring::npos) {
            DISPLAYCONFIG_PATH_INFO add = paths[i];
            add.flags |= DISPLAYCONFIG_PATH_ACTIVE;
            add.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            add.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            applyPaths.push_back(add);
            found = true;
            HvSwitchLog("CCD: 发现未激活的眼镜屏 (%ls)，尝试 SetDisplayConfig 激活 (paths=%u)",
                        tname.monitorFriendlyDeviceName, (unsigned)applyPaths.size());
            break;
        }
    }

    LONG rc = ERROR_GEN_FAILURE;
    if (found) {
        rc = SetDisplayConfig((UINT32)applyPaths.size(), &applyPaths[0], 0, NULL,
                              SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE);
        HvSwitchLog("CCD: SetDisplayConfig(USE_SUPPLIED) rc=%ld", rc);
    }
    if (rc != ERROR_SUCCESS) {
        rc = SetDisplayConfig(0, NULL, 0, NULL, SDC_APPLY | SDC_TOPOLOGY_EXTEND | SDC_ALLOW_CHANGES);
        HvSwitchLog("CCD: SetDisplayConfig(TOPOLOGY_EXTEND) rc=%ld", rc);
    }
    return (rc == ERROR_SUCCESS);
}

// ---------------------------------------------------------------- NVAPI：关掉直连模式（复刻官方）
// 返回 NVAPI 原始返回值：0 = 成功；其余见官方日志（-213 表示当前没有可释放的直连显示器）
static int HvNvapiDisableDirectMode() {
    static const unsigned NVAPI_INIT_ID    = 0x0150E828;
    static const unsigned DISABLE_DM_ID    = 0x7951E57C;   // 官方 HwPCVRAssistant 用的 ID
    static const unsigned HUAWEI_EDID_VID  = 0xF622;        // 63010
    typedef void* (__cdecl* PFN_QUERY)(unsigned int);
    typedef int   (__cdecl* PFN_INIT)(void);
    typedef int   (__cdecl* PFN_DM)(unsigned int, unsigned int);

    HMODULE nv = LoadLibraryW(L"nvapi64.dll");
    if (!nv) { HvSwitchLog("NVAPI: LoadLibrary(nvapi64.dll) 失败 err=%lu", GetLastError()); return -1000; }
    PFN_QUERY q = (PFN_QUERY)GetProcAddress(nv, "nvapi_QueryInterface");
    if (!q) { HvSwitchLog("NVAPI: 找不到 nvapi_QueryInterface"); return -1001; }
    PFN_INIT init = (PFN_INIT)q(NVAPI_INIT_ID);
    if (init) init();
    PFN_DM dis = (PFN_DM)q(DISABLE_DM_ID);
    if (!dis) { HvSwitchLog("NVAPI: query(0x%08X) 返回空", DISABLE_DM_ID); return -1002; }
    int r = dis(HUAWEI_EDID_VID, 0);
    HvSwitchLog("NVAPI: DisableDirectMode(0x%X,0) -> %d", HUAWEI_EDID_VID, r);
    return r;
}

// ---------------------------------------------------------------- 兜底：软重插眼镜的 USB 复合设备
// 等价于"拔插一次线"。用 pnputil（Windows 自带）做 disable+enable，不依赖 PowerShell/.NET。
static bool HvRestartGlassesUsb(std::wstring& note) {
    // 枚举 VID_12D1&PID_1092 的复合设备实例（不带 &MI_）
    HDEVINFO hDev = SetupDiGetClassDevsW(NULL, L"USB", NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (hDev == INVALID_HANDLE_VALUE) { note += L"（枚举 USB 失败）"; return false; }
    bool any = false;
    for (DWORD i = 0; ; i++) {
        SP_DEVINFO_DATA did; ZeroMemory(&did, sizeof(did)); did.cbSize = sizeof(did);
        if (!SetupDiEnumDeviceInfo(hDev, i, &did)) break;
        wchar_t iid[512] = { 0 };
        if (!SetupDiGetDeviceInstanceIdW(hDev, &did, iid, 512, NULL)) continue;
        std::wstring id = iid;
        for (size_t k = 0; k < id.size(); k++) id[k] = (wchar_t)towupper(id[k]);
        if (id.find(L"USB\\VID_12D1&PID_1092\\") != 0) continue;   // 只匹配复合设备本身
        HvSwitchLog("软重插：重启 %ls", iid);
        std::wstring cmd = L"pnputil.exe /restart-device \"";
        cmd += iid; cmd += L"\"";
        STARTUPINFOW si; ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof(pi));
        std::wstring mut = cmd;
        if (CreateProcessW(NULL, &mut[0], NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 20000);
            DWORD rc = (DWORD)-1; GetExitCodeProcess(pi.hProcess, &rc);
            HvSwitchLog("  pnputil rc=%lu", rc);
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
            any = true;
        } else {
            HvSwitchLog("  CreateProcess 失败 err=%lu", GetLastError());
        }
    }
    SetupDiDestroyDeviceInfoList(hDev);
    if (!any) note += L"（没找到眼镜 USB 复合设备）";
    return any;
}

// ---------------------------------------------------------------- 彻底停掉 SteamVR
// 强杀一遍不够：Steam 会自己把 SteamVR 拉起来（实测 vrserver 被杀了又回来），
// 结果就是"屏刚回来又被抢走"。这里反复杀，直到连续两次检查都干净。
static void HvKillByName(const wchar_t* name) {
    HANDLE hs = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hs == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe; ZeroMemory(&pe, sizeof(pe)); pe.dwSize = sizeof(pe);
    if (Process32FirstW(hs, &pe)) do {
        if (!_wcsicmp(pe.szExeFile, name)) {
            HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
            if (hp) { TerminateProcess(hp, 0); CloseHandle(hp); }
        }
    } while (Process32NextW(hs, &pe));
    CloseHandle(hs);
}
static bool HvAnyVrAlive() {
    return ProcExists(L"vrserver.exe") || ProcExists(L"vrmonitor.exe");
}
static void HvStopSteamVrFully() {
    for (int round = 0; round < 8; round++) {
        HvKillByName(L"vrserver.exe");
        HvKillByName(L"vrmonitor.exe");
        HvKillByName(L"vrcompositor.exe");
        HvKillByName(L"vrdashboard.exe");
        HvKillByName(L"vrstartup.exe");
        Sleep(700);
        if (!HvAnyVrAlive()) {
            Sleep(1500);                       // 再等一会儿看它会不会自动重启
            if (!HvAnyVrAlive()) { HvSwitchLog("SteamVR 已完全退出（第 %d 轮）", round + 1); return; }
        }
    }
    HvSwitchLog("警告：SteamVR 反复自动重启，未能稳定退出");
}

// ---------------------------------------------------------------- 多品牌 AR 眼镜状态检测
// 当 CV10 未连接且检测到支持的多品牌 AR 眼镜 HID（RayNeo / XREAL / VITURE / Rokid）时返回 true
static bool HvIsArGlassesActive(arglasses::DeviceInfo* outInfo) {
    if (arglasses::HasCv10HmdHid()) return false;
    if (HvFindGlassesDisplay(NULL, NULL, NULL)) return false;
    return arglasses::FindConnectedDevice(outInfo);
}

static bool HvIsRayNeoActive() {
    return HvIsArGlassesActive(NULL);
}

static std::wstring HvArDeviceNameW() {
    arglasses::DeviceInfo info{};
    if (HvIsArGlassesActive(&info) && info.displayNameW && info.displayNameW[0]) {
        return std::wstring(info.displayNameW);
    }
    return L"AR 眼镜";
}

static bool HvFindRayNeoDisplay(arglasses::DisplayInfo* outInfo = NULL) {
    arglasses::DisplayInfo di = arglasses::FindDisplay();
    if (outInfo) *outInfo = di;
    return di.found;
}

static std::wstring HvRayNeoModeSummary(bool* outIs3D = NULL) {
    arglasses::DisplayInfo di = arglasses::FindDisplay();
    if (outIs3D) *outIs3D = (di.found && di.is3D);
    if (!di.found) return L"未检测到显示器输出";
    return di.is3D ? L"3840×1080 3D SBS" : L"1920×1080 2D";
}

// ---------------------------------------------------------------- 主流程：确保眼镜屏回到桌面
// 顺序：若为多品牌 AR 眼镜则确保 3840x1080 3D SBS；否则为 CV10 走原有流程
static bool HvEnsureGlassesDisplay(std::wstring& note) {
    arglasses::DeviceInfo arInfo{};
    if (HvIsArGlassesActive(&arInfo)) {
        arglasses::DisplayInfo di;
        HvSwitchLog("%s: 确保 3840x1080 3D SBS 模式…", arInfo.modelName);
        if (arglasses::Ensure3DDisplay(5500, &di)) {
            HvSwitchLog("%s: 已就绪 (%ls %dx%d@%dHz 3D SBS)",
                        arInfo.modelName, di.devName.c_str(), di.w, di.h, di.hz);
            return true;
        }
        note += std::wstring(arInfo.displayNameW ? arInfo.displayNameW : L"AR 眼镜") +
                L" 未能切换至 3840×1080 3D SBS 模式，请检查 Type-C 视频输出连接后重试。";
        HvSwitchLog("%s: 切换 3840x1080 3D SBS 超时", arInfo.modelName);
        return false;
    }
    // 0) 先判断当前显示模式：眼镜屏已经在 Windows 桌面里（扩展模式）就直接用，什么都不切
    {
        std::wstring dev;
        int gw = 0, gh = 0;
        if (HvFindGlassesDisplay(&dev, &gw, &gh)) {
            HvSwitchLog("眼镜屏已在扩展模式（%ls %dx%d），跳过切换", dev.c_str(), gw, gh);
            return true;
        }
    }
    // 1) 不在桌面 → 先把 SteamVR 彻底停掉（会自己重启，所以要反复杀到稳定为止）
    HvStopSteamVrFully();
    if (HvFindGlassesDisplay()) return true;
    Sleep(600);

    // 2) 若系统存在 NVIDIA 驱动，调 NVAPI 关直连模式（非 N 卡返回 -1000 时立即跳过，不空等 10 秒）
    bool hasNvapi = true;
    for (int attempt = 0; attempt < 2; attempt++) {
        int r = HvNvapiDisableDirectMode();
        if (r == -1000) {
            hasNvapi = false;
            HvSwitchLog("未检测到 nvapi64.dll（非 NVIDIA 显卡），跳过 NVAPI 直连释放");
            break;
        }
        for (int i = 0; i < 10; i++) {              // 每次最多等 5 秒
            Sleep(500);
            if (HvFindGlassesDisplay()) {
                Sleep(1200);
                if (HvFindGlassesDisplay()) {
                    HvSwitchLog("眼镜屏已出现（NVAPI 第 %d 次后）", attempt + 1);
                    return true;
                }
                HvSwitchLog("屏刚出现又被抢走，重新停 SteamVR");
                HvStopSteamVrFully();
            }
        }
    }

    // 2.5) 通用 Windows CCD：激活已接入但处于未启用/分离状态的眼镜屏（兼容 AMD / Intel / NVIDIA）
    if (HvEnableGlassesDisplayCcd()) {
        for (int i = 0; i < 8; i++) {
            Sleep(400);
            if (HvFindGlassesDisplay()) {
                HvSwitchLog("眼镜屏已出现（Windows CCD SetDisplayConfig 激活成功）");
                return true;
            }
        }
    }

    // 3) 兜底：软重插（默认开启，ini [display] replug_fallback=0 可关闭）
    int replug = (int)GetPrivateProfileIntW(L"display", L"replug_fallback", 1, ClientIni().c_str());
    if (replug) {
        HvSwitchLog("尝试软重插眼镜 USB");
        HvRestartGlassesUsb(note);
        for (int i = 0; i < 24; i++) {              // 最多等 12 秒
            Sleep(500);
            if (HvFindGlassesDisplay()) { HvSwitchLog("眼镜屏已出现（软重插后）"); return true; }
        }
        // 软重插后再尝试一次 CCD 扩展激活
        if (HvEnableGlassesDisplayCcd()) {
            for (int i = 0; i < 8; i++) {
                Sleep(400);
                if (HvFindGlassesDisplay()) { HvSwitchLog("眼镜屏已出现（软重插 + CCD 后）"); return true; }
            }
        }
    }

    if (hasNvapi) {
        note += L"眼镜屏未能切入扩展模式（可能仍处于直连模式或未启用）。";
        if (!replug) note += L"\n已尝试：关闭 SteamVR + NVAPI 释放直连 + Windows 显示激活。";
    } else {
        note += L"未检测到已启用的眼镜屏（3200×1600 / HWV）。";
        note += L"\n请确认眼镜已通过支持 DP 视频输出的 Type-C/DP 口连接，并在 Windows 显示设置中设为「扩展这些显示器」。";
    }
    HvSwitchLog("失败：眼镜屏始终未出现");
    return false;
}
