#pragma once
// ============================================================================
//  diag_export.h —— 一键全面诊断日志采集与 ZIP 打包导出
//  依赖：在 main.cpp 中定义基础路径/状态函数之后 #include
// ============================================================================

#include <commdlg.h>

namespace DiagExport {

static void AppendUtf8File(FILE* out, const std::wstring& line) {
    if (!out) return;
    std::string u = ToUtf8(line);
    fwrite(u.data(), 1, u.size(), out);
}

static bool CopyTailFile(const std::wstring& src, const std::wstring& dst, size_t maxBytes = 1024 * 1024) {
    FILE* f = _wfopen(src.c_str(), L"rb");
    if (!f) return false;
    _fseeki64(f, 0, SEEK_END);
    long long sz = _ftelli64(f);
    if (sz < 0) sz = 0;
    long long start = (sz > (long long)maxBytes) ? (sz - (long long)maxBytes) : 0;
    _fseeki64(f, start, SEEK_SET);
    FILE* o = _wfopen(dst.c_str(), L"wb");
    if (!o) { fclose(f); return false; }
    if (start > 0) {
        char hdr[128];
        int n = snprintf(hdr, sizeof(hdr), "=== [Truncated: showing last %zu bytes of %lld bytes] ===\r\n", maxBytes, sz);
        if (n > 0) fwrite(hdr, 1, (size_t)n, o);
    }
    char buf[16384];
    size_t r;
    while ((r = fread(buf, 1, sizeof(buf), f)) > 0) {
        fwrite(buf, 1, r, o);
    }
    fclose(o);
    fclose(f);
    return true;
}

static void DumpRegKey(FILE* out, HKEY root, const wchar_t* rootName, const wchar_t* subKey) {
    AppendUtf8File(out, Fmt(L"[%s\\%s]\r\n", rootName, subKey));
    HKEY k = NULL;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ, &k) != ERROR_SUCCESS) {
        AppendUtf8File(out, L"  (键不存在或无权读取)\r\n\r\n");
        return;
    }
    for (DWORD i = 0; i < 64; i++) {
        wchar_t name[256] = {0};
        DWORD nameLen = 255;
        DWORD type = 0;
        BYTE data[1024] = {0};
        DWORD dataLen = sizeof(data) - 2;
        LONG rc = RegEnumValueW(k, i, name, &nameLen, NULL, &type, data, &dataLen);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        if (type == REG_SZ || type == REG_EXPAND_SZ) {
            AppendUtf8File(out, Fmt(L"  %s = %s\r\n", name, (const wchar_t*)data));
        } else if (type == REG_DWORD && dataLen >= 4) {
            DWORD v = *(const DWORD*)data;
            AppendUtf8File(out, Fmt(L"  %s = 0x%08lX (%lu)\r\n", name, v, v));
        } else {
            AppendUtf8File(out, Fmt(L"  %s = <type=%lu, len=%lu>\r\n", name, type, dataLen));
        }
    }
    RegCloseKey(k);
    AppendUtf8File(out, L"\r\n");
}

static void DumpHuaweiUsbHid(FILE* out) {
    AppendUtf8File(out, L"=== CV10 / AR 头显 USB / HID 设备 ===\r\n");
    {
        arglasses::DeviceInfo arInfo{};
        if (arglasses::FindConnectedDevice(&arInfo)) {
            arglasses::DisplayInfo adi = arglasses::FindDisplay();
            AppendUtf8File(out, Fmt(L"  [AR] %s (VID=0x%04X PID=0x%04X) | Display=%d (%dx%d@%dHz 3D=%d)\r\n",
                                    arInfo.displayNameW ? arInfo.displayNameW : L"AR Glasses",
                                    (unsigned)arInfo.vid, (unsigned)arInfo.pid,
                                    adi.found ? 1 : 0, adi.w, adi.h, adi.hz, adi.is3D ? 1 : 0));
        }
    }
    // 1) HID 接口
    HMODULE hid = LoadLibraryW(L"hid.dll");
    int hidCnt = 0;
    if (hid) {
        typedef void (WINAPI *PFN_GUID)(GUID*);
        PFN_GUID pGet = (PFN_GUID)GetProcAddress(hid, "HidD_GetHidGuid");
        if (pGet) {
            GUID g; pGet(&g);
            HDEVINFO di = SetupDiGetClassDevsW(&g, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
            if (di != INVALID_HANDLE_VALUE) {
                SP_DEVICE_INTERFACE_DATA ifd; ifd.cbSize = sizeof(ifd);
                for (DWORD i = 0; SetupDiEnumDeviceInterfaces(di, NULL, &g, i, &ifd); i++) {
                    DWORD need = 0;
                    SetupDiGetDeviceInterfaceDetailW(di, &ifd, NULL, 0, &need, NULL);
                    if (!need) continue;
                    std::vector<BYTE> bv(need);
                    SP_DEVICE_INTERFACE_DETAIL_DATA_W* det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)bv.data();
                    det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
                    if (SetupDiGetDeviceInterfaceDetailW(di, &ifd, det, need, NULL, NULL)) {
                        std::wstring p = det->DevicePath;
                        std::wstring low = p;
                        for (auto& c : low) c = towlower(c);
                        if (low.find(L"vid_12d1") != std::wstring::npos || low.find(L"12d1") != std::wstring::npos) {
                            AppendUtf8File(out, Fmt(L"  [HID] %s\r\n", p.c_str()));
                            hidCnt++;
                        }
                    }
                }
                SetupDiDestroyDeviceInfoList(di);
            }
        }
        FreeLibrary(hid);
    }
    if (hidCnt == 0) AppendUtf8File(out, L"  [HID] (未检测到 VID_12D1 HID 设备)\r\n");

    // 2) PnP 所有现存 VID_12D1 设备（USB / 音频 / 摄像头 / 蓝牙）
    int pnpCnt = 0;
    HDEVINFO allDi = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (allDi != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA d; ZeroMemory(&d, sizeof(d)); d.cbSize = sizeof(d);
        for (DWORD i = 0; SetupDiEnumDeviceInfo(allDi, i, &d); i++) {
            wchar_t id[512] = {0};
            if (SetupDiGetDeviceInstanceIdW(allDi, &d, id, 511, NULL)) {
                std::wstring up = id;
                for (auto& c : up) c = towupper(c);
                if (up.find(L"VID_12D1") != std::wstring::npos || up.find(L"DISPLAY\\HWV") != std::wstring::npos ||
                    up.find(L"HUAWEI") != std::wstring::npos) {
                    wchar_t desc[256] = {0};
                    SetupDiGetDeviceRegistryPropertyW(allDi, &d, SPDRP_FRIENDLYNAME, NULL, (PBYTE)desc, sizeof(desc) - 2, NULL);
                    if (!desc[0])
                        SetupDiGetDeviceRegistryPropertyW(allDi, &d, SPDRP_DEVICEDESC, NULL, (PBYTE)desc, sizeof(desc) - 2, NULL);
                    AppendUtf8File(out, Fmt(L"  [PnP] %s  (%s)\r\n", id, desc[0] ? desc : L""));
                    pnpCnt++;
                }
            }
            d.cbSize = sizeof(d);
        }
        SetupDiDestroyDeviceInfoList(allDi);
    }
    if (pnpCnt == 0) AppendUtf8File(out, L"  [PnP] (未检测到 VID_12D1 / HWV 设备)\r\n");
    AppendUtf8File(out, L"\r\n");
}

static void DumpDisplaysAndGpus(FILE* out) {
    AppendUtf8File(out, L"=== 显卡与显示器拓扑 ===\r\n");
    AppendUtf8File(out, Fmt(L"  nvapi64.dll 存在 : %s\r\n", HasNvidiaDriver() ? L"是 (NVIDIA)" : L"否 (AMD/Intel)"));
    AppendUtf8File(out, Fmt(L"  SteamVR 非 N 卡兼容模式 : %d (%s)\r\n", GetAmdVrMode(), GetAmdVrMode() == 0 ? L"方案 A 扩展模式" : L"方案 B 实验性原生直连（性能更优）"));
    for (DWORD i = 0; i < 32; i++) {
        DISPLAY_DEVICEW dd{}; dd.cb = sizeof(dd);
        if (!EnumDisplayDevicesW(NULL, i, &dd, 0)) break;
        bool active = (dd.StateFlags & DISPLAY_DEVICE_ACTIVE) != 0;
        bool primary = (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
        DEVMODEW dm{}; dm.dmSize = sizeof(dm);
        std::wstring modeStr = L"(未激活)";
        if (active && EnumDisplaySettingsW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm)) {
            modeStr = Fmt(L"%lux%lu @%luHz pos=(%ld,%ld)",
                          dm.dmPelsWidth, dm.dmPelsHeight, dm.dmDisplayFrequency,
                          dm.dmPosition.x, dm.dmPosition.y);
        }
        DISPLAY_DEVICEW mon{}; mon.cb = sizeof(mon);
        std::wstring monId = L"-";
        if (EnumDisplayDevicesW(dd.DeviceName, 0, &mon, 0)) monId = mon.DeviceID;
        AppendUtf8File(out, Fmt(L"  [%lu] %s | %s | %s%s | %s | Mon=%s\r\n",
                                i, dd.DeviceName, dd.DeviceString,
                                active ? L"ACTIVE" : L"INACTIVE",
                                primary ? L",PRIMARY" : L"",
                                modeStr.c_str(), monId.c_str()));
    }
    AppendUtf8File(out, L"\r\n");
}

static void DumpProcesses(FILE* out) {
    AppendUtf8File(out, L"=== 相关运行进程 ===\r\n");
    const wchar_t* names[] = {
        L"XGlassDesktop.exe", L"DesktopMode.exe", L"HwVRGlassLite.exe", L"HwVRDesktop.exe", L"HwPCVRAssistant.exe",
        L"steam.exe", L"vrmonitor.exe", L"vrserver.exe", L"vrcompositor.exe", L"vrdashboard.exe"
    };
    for (auto* n : names) {
        auto pids = FindProcs(n);
        if (pids.empty()) continue;
        std::wstring ps;
        for (DWORD p : pids) ps += Fmt(L"%lu ", p);
        AppendUtf8File(out, Fmt(L"  %-22s PIDs: %s\r\n", n, ps.c_str()));
    }
    AppendUtf8File(out, L"\r\n");
}

static void DumpDriverFiles(FILE* out) {
    AppendUtf8File(out, L"=== 驱动目录与核心文件校验 ===\r\n");
    DrvState ds = GetDrvState();
    const wchar_t* dsName = (ds == DS_PATCHED) ? L"PATCHED" : (ds == DS_FACTORY ? L"FACTORY" : (ds == DS_MIXED ? L"MIXED" : L"BROKEN"));
    AppendUtf8File(out, Fmt(L"  DriverState              : %s\r\n", dsName));
    AppendUtf8File(out, Fmt(L"  driver_huaweiVR.dll      : SHA256=%s\r\n", Sha(DrvPath()).c_str()));
    AppendUtf8File(out, Fmt(L"  driver_huaweiVR_real.dll : SHA256=%s\r\n", Sha(RealPath()).c_str()));

    wchar_t vcPath[MAX_PATH] = {0}, msvcpPath[MAX_PATH] = {0};
    bool hasVc = SearchPathW(NULL, L"VCRUNTIME140.dll", NULL, MAX_PATH, vcPath, NULL) != 0;
    bool hasMsvcp = SearchPathW(NULL, L"MSVCP140.dll", NULL, MAX_PATH, msvcpPath, NULL) != 0;
    AppendUtf8File(out, Fmt(L"  VCRUNTIME140.dll         : %s\r\n", hasVc ? vcPath : L"缺失！(将导致 Hmd.dll / 3DoF 姿态无法加载)"));
    AppendUtf8File(out, Fmt(L"  MSVCP140.dll             : %s\r\n", hasMsvcp ? msvcpPath : L"缺失！(将导致 Hmd.dll / 3DoF 姿态无法加载)"));

    std::wstring pat = DriverDir() + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE hf = FindFirstFileW(pat.c_str(), &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        AppendUtf8File(out, L"  [win64 文件列表]\r\n");
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            unsigned long long sz = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            AppendUtf8File(out, Fmt(L"    %-36s %10llu B%s\r\n",
                                    fd.cFileName, sz, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? L" <DIR>" : L""));
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    AppendUtf8File(out, L"\r\n");
}

static bool ExportBundle(HWND owner, bool interactive, std::wstring& outZipPath, std::wstring& outSummary) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::wstring stamp = Fmt(L"%04u%02u%02u-%02u%02u%02u",
                             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring defaultName = L"XGlassDesktop-Diag-" + stamp + L".zip";

    wchar_t desk[MAX_PATH] = {0};
    SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, desk);
    std::wstring targetZip = (desk[0] ? (std::wstring(desk) + L"\\") : (ExeDir() + L"\\")) + defaultName;

    if (interactive) {
        wchar_t buf[MAX_PATH] = {0};
        wcsncpy(buf, targetZip.c_str(), MAX_PATH - 1);
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = owner;
        ofn.lpstrFilter = L"诊断日志压缩包 (*.zip)\0*.zip\0所有文件 (*.*)\0*.*\0";
        ofn.lpstrFile = buf;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrDefExt = L"zip";
        ofn.lpstrTitle = L"导出 XGlassDesktop 诊断日志包";
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
        if (!GetSaveFileNameW(&ofn)) {
            outSummary = L"已取消导出诊断日志。";
            return false;
        }
        targetZip = buf;
    }

    wchar_t tmpRoot[MAX_PATH] = {0};
    GetTempPathW(MAX_PATH, tmpRoot);
    std::wstring stage = std::wstring(tmpRoot) + L"XGlassDesktop_Diag_" + stamp;
    CreateDirectoryW(stage.c_str(), NULL);

    // 1) 生成 01_system_summary.txt
    std::wstring sumPath = stage + L"\\01_system_summary.txt";
    FILE* f = _wfopen(sumPath.c_str(), L"wb");
    if (f) {
        const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };
        fwrite(bom, 1, 3, f);
        AppendUtf8File(f, Fmt(L"XGlassDesktop 全面诊断报告 (v%s)\r\n采集时间: %04u-%02u-%02u %02u:%02u:%02u\r\n\r\n",
                              kClientVer, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond));

        std::wstring osName = ReadRegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"ProductName", L"Windows");
        std::wstring osVer  = ReadRegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"DisplayVersion", L"");
        std::wstring osBld  = ReadRegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuildNumber", L"");
        MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms); GlobalMemoryStatusEx(&ms);
        SYSTEM_INFO si{}; GetNativeSystemInfo(&si);

        AppendUtf8File(f, L"=== 系统与路径概览 ===\r\n");
        AppendUtf8File(f, Fmt(L"  OS                : %s %s (Build %s)\r\n", osName.c_str(), osVer.c_str(), osBld.c_str()));
        AppendUtf8File(f, Fmt(L"  CPU 逻辑核 / 内存 : %lu 核 / %.1f GB\r\n", si.dwNumberOfProcessors, (double)ms.ullTotalPhys / (1024.0 * 1024.0 * 1024.0)));
        AppendUtf8File(f, Fmt(L"  管理员提权        : %s\r\n", IsElevated() ? L"是" : L"否"));
        AppendUtf8File(f, Fmt(L"  ExeDir            : %s\r\n", ExeDir().c_str()));
        AppendUtf8File(f, Fmt(L"  BaseDir           : %s\r\n", BaseDir().c_str()));
        AppendUtf8File(f, Fmt(L"  DriverDir         : %s\r\n", DriverDir().c_str()));
        AppendUtf8File(f, Fmt(L"  SteamVRDir        : %s\r\n", SteamVRDir().c_str()));
        AppendUtf8File(f, Fmt(L"  SteamVrConfigDir  : %s\r\n", SteamVrConfigDir().c_str()));
        AppendUtf8File(f, Fmt(L"  SteamVrLogDir     : %s\r\n", SteamVrLogDir().c_str()));
        AppendUtf8File(f, Fmt(L"  OpenVrPaths       : %s (已登记=%s)\r\n", OpenVrPaths().c_str(), DriverRegistered() ? L"是" : L"否"));
        AppendUtf8File(f, Fmt(L"  HMD显示器/CV10/6DoF: Display=%d | CV10_HID=%d | 6DoF_HID=%d\r\n\r\n",
                              HasHmdDisplay() ? 1 : 0, HasCv10UsbDevice() ? 1 : 0, Has6DofDevice() ? 1 : 0));

        AppendUtf8File(f, L"=== 首页状态文本 ===\r\n");
        AppendUtf8File(f, StatusText() + L"\r\n");

        DumpDisplaysAndGpus(f);
        DumpHuaweiUsbHid(f);
        DumpProcesses(f);
        DumpDriverFiles(f);

        AppendUtf8File(f, L"=== 关键注册表 ===\r\n");
        DumpRegKey(f, HKEY_CURRENT_USER,  L"HKCU", L"SOFTWARE\\HuaweiPCVRAssistant");
        DumpRegKey(f, HKEY_LOCAL_MACHINE, L"HKLM", L"SOFTWARE\\XGlassDesktop");
        DumpRegKey(f, HKEY_LOCAL_MACHINE, L"HKLM", L"SOFTWARE\\HWlite");
        DumpRegKey(f, HKEY_LOCAL_MACHINE, L"HKLM", L"SOFTWARE\\HwVRGlassLite");
        DumpRegKey(f, HKEY_CURRENT_USER,  L"HKCU", L"SOFTWARE\\Valve\\Steam");
        fclose(f);
    }

    // 2) 收集各类配置与日志文件
    struct CopyItem { std::wstring src; std::wstring dstName; size_t cap; };
    std::wstring cfgDir = SteamVrConfigDir();
    std::wstring logDir = SteamVrLogDir();
    std::wstring drvDir = DriverDir();
    std::wstring base   = BaseDir();
    std::vector<CopyItem> items = {
        { OpenVrPaths(),                             L"openvrpaths.vrpath",          256 * 1024 },
        { cfgDir + L"\\steamvr.vrsettings",          L"steamvr.vrsettings",          512 * 1024 },
        { logDir + L"\\vrserver.txt",                L"steamvr_vrserver.txt",        1024 * 1024 },
        { logDir + L"\\vrcompositor.txt",            L"steamvr_vrcompositor.txt",    512 * 1024 },
        { logDir + L"\\vrmonitor.txt",               L"steamvr_vrmonitor.txt",       512 * 1024 },
        { logDir + L"\\vrclient_vrcompositor.txt",   L"steamvr_vrclient_comp.txt",   256 * 1024 },
        { drvDir + L"\\haptic_patch.log",            L"haptic_patch.log",            1024 * 1024 },
        { drvDir + L"\\haptic_patch.ini",            L"haptic_patch.ini",            128 * 1024 },
        { drvDir + L"\\cam_patch.ini",               L"cam_patch.ini",               128 * 1024 },
        { drvDir + L"\\vrglass-handler.xml",         L"vrglass-handler.xml",         256 * 1024 },
        { base   + L"\\XGlassDesktop.ini",           L"XGlassDesktop.ini",           128 * 1024 },
        { base   + L"\\HwVRGlassLite.ini",           L"HwVRGlassLite.ini",           128 * 1024 },
        { base   + L"\\pose.ini",                    L"pose.ini",                    128 * 1024 },
        { base   + L"\\dimmer.log",                  L"dimmer.log",                  256 * 1024 },
        { base   + L"\\display_switch.log",          L"display_switch.log",          256 * 1024 },
        { base   + L"\\official_dir.txt",            L"official_dir.txt",            64 * 1024 },
        { base   + L"\\desktop-mode\\desktop_mode.ini", L"desktop_mode.ini",         128 * 1024 },
        { base   + L"\\desktop-mode\\desktop_mode.log", L"desktop_mode.log",         512 * 1024 },
    };

    int copied = 0;
    std::wstring manifest;
    for (const auto& it : items) {
        if (FileExists(it.src) && CopyTailFile(it.src, stage + L"\\" + it.dstName, it.cap)) {
            copied++;
            manifest += L"  ✓ " + it.dstName + L"\r\n";
        }
    }

    // 3) 打包成 ZIP（PowerShell 内置 Compress-Archive，无第三方依赖）
    DeleteFileW(targetZip.c_str());
    std::wstring psCmd = Fmt(
        L"-NoProfile -ExecutionPolicy Bypass -Command \"Compress-Archive -Path '%s\\*' -DestinationPath '%s' -Force\"",
        stage.c_str(), targetZip.c_str());
    DWORD code = 1;
    bool zipOk = RunHiddenWait(L"powershell.exe", psCmd, &code) && code == 0 && FileExists(targetZip);

    // 清理临时目录（如果打包成功）
    if (zipOk) {
        std::wstring cleanPat = stage + L"\\*";
        WIN32_FIND_DATAW fd{};
        HANDLE hf = FindFirstFileW(cleanPat.c_str(), &fd);
        if (hf != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                DeleteFileW((stage + L"\\" + fd.cFileName).c_str());
            } while (FindNextFileW(hf, &fd));
            FindClose(hf);
        }
        RemoveDirectoryW(stage.c_str());
        outZipPath = targetZip;
        outSummary = Fmt(L"诊断日志包已导出（含系统/USB/显卡/注册表报告 + %d 份配置与日志）：\r\n%s\r\n\r\n已收集文件：\r\n  ✓ 01_system_summary.txt\r\n%s",
                         copied, targetZip.c_str(), manifest.c_str());
        return true;
    }

    // 兜底：若 PowerShell 受限无法压缩，直接保留临时目录供用户发送
    outZipPath = stage;
    outSummary = Fmt(L"压缩 ZIP 失败（已保留原始诊断文件夹，可直接打包发送）：\r\n%s\r\n共收集 %d 份文件。",
                     stage.c_str(), copied + 1);
    return true;
}

} // namespace DiagExport
