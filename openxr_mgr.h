// openxr_mgr.h —— OnlyLix的OpenXR（Huawei-Vrglass-Runtime）检测、引导下载与运行时切换
#pragma once

#include <windows.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <string>
#include <vector>

static const wchar_t* kOpenXrDownloadUrl = L"https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases";

static bool OpenXrIsValidDir(const std::wstring& dir) {
    if (dir.empty()) return false;
    return FileExists(dir + L"\\OpenXR.exe") && FileExists(dir + L"\\runtime\\openxr_monado.dll");
}

static void OpenXrSaveCustomDir(const std::wstring& dir) {
    WritePrivateProfileStringW(L"openxr", L"dir", dir.c_str(), ClientIni().c_str());
}

static std::wstring OpenXrFindHuaweiDir() {
    // 1) 用户手动指定并保存的外置路径
    wchar_t saved[MAX_PATH] = {0};
    GetPrivateProfileStringW(L"openxr", L"dir", L"", saved, MAX_PATH, ClientIni().c_str());
    if (saved[0] && OpenXrIsValidDir(saved)) return saved;

    // 2) 常见标准安装目录（不写死个人路径）
    const wchar_t* cands[] = {
        L"C:\\Program Files\\HWvrglass-Runtime",
        L"C:\\Program Files (x86)\\HWvrglass-Runtime",
        L"C:\\Program Files\\Huawei-Vrglass-Runtime"
    };
    for (auto* c : cands) {
        if (OpenXrIsValidDir(c)) return c;
    }

    // 3) %LOCALAPPDATA%\HWvrglass-Runtime
    wchar_t localApp[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, localApp)) && localApp[0]) {
        std::wstring p = std::wstring(localApp) + L"\\HWvrglass-Runtime";
        if (OpenXrIsValidDir(p)) return p;
    }

    // 4) 从系统已登记的 OpenXR ActiveRuntime 反推外置目录
    std::wstring cur = ReadRegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", L"ActiveRuntime", L"");
    if (!cur.empty()) {
        std::wstring low;
        for (wchar_t ch : cur) low += (wchar_t)towlower(ch);
        if (low.find(L"openxr_hwrx") != std::wstring::npos || low.find(L"hwvrglass") != std::wstring::npos) {
            size_t p1 = cur.find_last_of(L"\\/");
            if (p1 != std::wstring::npos) {
                std::wstring parent = cur.substr(0, p1);
                if (OpenXrIsValidDir(parent)) return parent;
                size_t p2 = parent.find_last_of(L"\\/");
                if (p2 != std::wstring::npos) {
                    std::wstring gp = parent.substr(0, p2);
                    if (OpenXrIsValidDir(gp)) return gp;
                }
            }
        }
    }
    return L"";
}

static bool OpenXrPromptInstallOrLocate(HWND hOwner, std::wstring* note = nullptr) {
    std::wstring cur = OpenXrFindHuaweiDir();
    std::wstring text;
    if (cur.empty()) {
        text = L"未检测到外置 OnlyLix的OpenXR 组件（Huawei-Vrglass-Runtime）。\n\n"
               L"说明：OnlyLix 的 OpenXR 组件为华为 VR（Huawei VR Glass）专用组件，AR 眼镜请直接使用 SteamVR 模式。\n\n"
               L"若已安装到自定义目录，请点击「否」手动选择安装目录；否则点击「是」前往 GitHub 下载安装。\n\n"
               L"• 点击「是」：打开 GitHub 下载页安装 Huawei-Vrglass-Runtime\n"
               L"• 点击「否」：我已安装，手动选择安装目录\n"
               L"• 点击「取消」：返回";
    } else {
        text = L"已检测到外置 OnlyLix的OpenXR 组件（华为 VR 专用）：\n" + cur + L"\n\n"
               L"说明：该组件仅适用于华为 VR（Huawei VR Glass）眼镜，AR 眼镜请直接使用 SteamVR 模式。\n\n"
               L"• 点击「是」：打开 GitHub 页面查看或下载新版\n"
               L"• 点击「否」：重新选择外置 OnlyLix的OpenXR 安装目录\n"
               L"• 点击「取消」：保持当前路径";
    }
    int r = MessageBoxW(hOwner, text.c_str(), L"华为 VR · OnlyLix的OpenXR 组件",
                        MB_YESNOCANCEL | MB_ICONINFORMATION);
    if (r == IDYES) {
        ShellExecuteW(NULL, L"open", kOpenXrDownloadUrl, NULL, NULL, SW_SHOWNORMAL);
        if (note) *note = L"已打开 Huawei-Vrglass-Runtime 下载页，安装后即可直接启动 OnlyLix的OpenXR";
        return false;
    }
    if (r == IDNO) {
        BROWSEINFOW bi; ZeroMemory(&bi, sizeof(bi));
        bi.hwndOwner = hOwner;
        bi.lpszTitle = L"请选择 Huawei-Vrglass-Runtime 安装目录（包含 OpenXR.exe）";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
        if (pidl) {
            wchar_t path[MAX_PATH] = {0};
            if (SHGetPathFromIDListW(pidl, path) && path[0]) {
                if (OpenXrIsValidDir(path)) {
                    OpenXrSaveCustomDir(path);
                    CoTaskMemFree(pidl);
                    if (note) *note = std::wstring(L"已指定外置 OnlyLix的OpenXR 目录：") + path;
                    return true;
                } else {
                    MessageBoxW(hOwner,
                                L"所选目录下未找到 OpenXR.exe 与 runtime\\openxr_monado.dll，请确认选择了正确的 Huawei-Vrglass-Runtime 根目录。",
                                L"目录无效", MB_OK | MB_ICONWARNING);
                }
            }
            CoTaskMemFree(pidl);
        }
    }
    return false;
}

static bool OpenXrRunning() {
    return ProcExists(L"monado-service.exe") ||
           ProcExists(L"OpenXR.exe") ||
           ProcExists(L"hwrx-panel.exe") ||
           ProcExists(L"hwrx-overlay.exe");
}

static bool OpenXrIsRunning() {
    return OpenXrRunning();
}

static std::wstring OpenXrReadRegStrView(HKEY root, const wchar_t* sub, const wchar_t* val, REGSAM viewFlag) {
    HKEY k = NULL;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ | viewFlag, &k) != ERROR_SUCCESS) return L"";
    wchar_t buf[1024] = {0};
    DWORD sz = sizeof(buf), type = 0;
    std::wstring out;
    if (RegQueryValueExW(k, val, NULL, &type, (LPBYTE)buf, &sz) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        out = buf;
    }
    RegCloseKey(k);
    return out;
}

static bool OpenXrWriteRegStrView(HKEY root, const wchar_t* sub, const wchar_t* val,
                                  const std::wstring& data, REGSAM viewFlag) {
    HKEY k = NULL;
    if (RegCreateKeyExW(root, sub, 0, NULL, 0, KEY_SET_VALUE | viewFlag, NULL, &k, NULL) != ERROR_SUCCESS)
        return false;
    LONG r = RegSetValueExW(k, val, 0, REG_SZ, (const BYTE*)data.c_str(),
                            (DWORD)((data.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

static std::wstring OpenXrNormPath(std::wstring p) {
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i] == L'/') p[i] = L'\\';
    }
    while (!p.empty() && (p.back() == L'\\' || p.back() == L' ' || p.back() == L'\t')) p.pop_back();
    return p;
}

static bool OpenXrIsSteamVrJsonPath(const std::wstring& path, const wchar_t* expectedFile) {
    if (path.empty() || !FileExists(path)) return false;
    std::wstring low;
    for (wchar_t c : path) low += (wchar_t)towlower(c);
    std::wstring exp;
    for (const wchar_t* p = expectedFile; *p; ++p) exp += (wchar_t)towlower(*p);
    return low.find(exp) != std::wstring::npos;
}

static bool OpenXrFindSteamVrJson(std::wstring& out64, std::wstring& out32) {
    out64.clear();
    out32.clear();

    auto trySvDir = [&](const std::wstring& rawDir) -> bool {
        std::wstring d = OpenXrNormPath(rawDir);
        if (d.empty()) return false;
        std::wstring j64 = d + L"\\steamxr_win64.json";
        if (!FileExists(j64)) return false;
        out64 = j64;
        std::wstring j32 = d + L"\\steamxr_win32.json";
        if (FileExists(j32)) out32 = j32;
        return true;
    };

    auto trySteamRoot = [&](const std::wstring& rawRoot) -> bool {
        std::wstring root = OpenXrNormPath(rawRoot);
        if (root.empty()) return false;
        if (root.size() > 4 && _wcsicmp(root.c_str() + root.size() - 4, L".exe") == 0) {
            size_t slash = root.find_last_of(L'\\');
            if (slash != std::wstring::npos) root = root.substr(0, slash);
        }
        if (trySvDir(root + L"\\steamapps\\common\\SteamVR")) return true;

        // 解析 Steam libraryfolders.vdf，兼容 SteamVR 安装在其他库盘的情况
        std::wstring vdf = root + L"\\steamapps\\libraryfolders.vdf";
        FILE* f = _wfopen(vdf.c_str(), L"rb");
        if (f) {
            std::string s;
            char buf[4096];
            size_t n = 0;
            while ((n = fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
            fclose(f);
            int wl = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
            std::wstring w(wl > 0 ? wl : 0, 0);
            if (wl > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], wl);
            size_t pos = 0;
            while ((pos = w.find(L"\"path\"", pos)) != std::wstring::npos) {
                pos += 6;
                size_t q0 = w.find(L'"', pos);
                if (q0 == std::wstring::npos) break;
                size_t q1 = w.find(L'"', q0 + 1);
                if (q1 == std::wstring::npos) break;
                std::wstring raw = w.substr(q0 + 1, q1 - q0 - 1), lib;
                for (size_t i = 0; i < raw.size(); ++i) {
                    if (raw[i] == L'\\' && i + 1 < raw.size() && raw[i + 1] == L'\\') { lib += L'\\'; ++i; }
                    else lib += raw[i];
                }
                if (trySvDir(lib + L"\\steamapps\\common\\SteamVR")) return true;
                pos = q1 + 1;
            }
        }
        return false;
    };

    // 1) %LOCALAPPDATA%\openvr\openvrpaths.vrpath 中的 runtime 路径
    {
        wchar_t lad[MAX_PATH] = {0};
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, lad)) && lad[0]) {
            std::wstring vrpath = std::wstring(lad) + L"\\openvr\\openvrpaths.vrpath";
            FILE* f = _wfopen(vrpath.c_str(), L"rb");
            if (f) {
                std::string s;
                char buf[8192];
                size_t n = 0;
                while ((n = fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
                fclose(f);
                int wl = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
                std::wstring w(wl > 0 ? wl : 0, 0);
                if (wl > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], wl);
                size_t k = w.find(L"\"runtime\"");
                if (k != std::wstring::npos) {
                    size_t lb = w.find(L'[', k);
                    size_t rb = (lb == std::wstring::npos) ? std::wstring::npos : w.find(L']', lb + 1);
                    size_t p = (lb == std::wstring::npos) ? std::wstring::npos : lb + 1;
                    while (p != std::wstring::npos && rb != std::wstring::npos && p < rb) {
                        size_t q0 = w.find(L'"', p);
                        if (q0 == std::wstring::npos || q0 >= rb) break;
                        size_t q1 = w.find(L'"', q0 + 1);
                        if (q1 == std::wstring::npos || q1 >= rb) break;
                        std::wstring raw = w.substr(q0 + 1, q1 - q0 - 1), rt;
                        for (size_t i = 0; i < raw.size(); ++i) {
                            if (raw[i] == L'\\' && i + 1 < raw.size() && raw[i + 1] == L'\\') { rt += L'\\'; ++i; }
                            else rt += raw[i];
                        }
                        if (trySvDir(rt)) return true;
                        p = q1 + 1;
                    }
                }
            }
        }
    }

    // 2) Steam 注册表（HKCU SteamPath / HKLM WOW6432Node InstallPath / HKLM InstallPath）
    if (trySteamRoot(OpenXrReadRegStrView(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", 0))) return true;
    if (trySteamRoot(OpenXrReadRegStrView(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath", KEY_WOW64_64KEY))) return true;
    if (trySteamRoot(OpenXrReadRegStrView(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", KEY_WOW64_32KEY))) return true;
    if (trySteamRoot(OpenXrReadRegStrView(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", KEY_WOW64_64KEY))) return true;

    // 3) 复用主程序探测到的 SteamVRDir()
    if (trySvDir(SteamVRDir())) return true;

    // 4) 常见默认安装路径兜底（不硬编码任何个人路径）
    const wchar_t* cands[] = {
        L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR",
        L"C:\\Program Files\\Steam\\steamapps\\common\\SteamVR",
        L"D:\\Steam\\steamapps\\common\\SteamVR",
        L"D:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR",
        L"D:\\SteamLibrary\\steamapps\\common\\SteamVR",
        L"E:\\SteamLibrary\\steamapps\\common\\SteamVR"
    };
    for (auto* c : cands) {
        if (trySvDir(c)) return true;
    }
    return false;
}

static bool OpenXrRestoreSteamVrRuntimeEx(std::wstring* outJsonPath, bool* outChanged) {
    if (outChanged) *outChanged = false;
    std::wstring j64, j32;
    if (!OpenXrFindSteamVrJson(j64, j32)) {
        if (outJsonPath) outJsonPath->clear();
        return false;
    }
    if (outJsonPath) *outJsonPath = j64;

    bool ok64 = true;
    bool changed = false;
    std::wstring cur64 = OpenXrReadRegStrView(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1",
                                              L"ActiveRuntime", KEY_WOW64_64KEY);
    if (!OpenXrIsSteamVrJsonPath(cur64, L"steamxr_win64.json")) {
        ok64 = OpenXrWriteRegStrView(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1",
                                     L"ActiveRuntime", j64, KEY_WOW64_64KEY);
        if (ok64) changed = true;
    }

    if (!j32.empty()) {
        std::wstring cur32 = OpenXrReadRegStrView(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1",
                                                  L"ActiveRuntime", KEY_WOW64_32KEY);
        if (!OpenXrIsSteamVrJsonPath(cur32, L"steamxr_win32.json")) {
            if (OpenXrWriteRegStrView(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1",
                                      L"ActiveRuntime", j32, KEY_WOW64_32KEY)) {
                changed = true;
            }
        }
    }

    if (outChanged) *outChanged = changed;
    return ok64;
}

static bool OpenXrRestoreSteamVrRuntime(std::wstring* outJsonPath) {
    return OpenXrRestoreSteamVrRuntimeEx(outJsonPath, nullptr);
}

static void OpenXrStopProcGraceful(const wchar_t* exeName, DWORD waitMs) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    std::vector<DWORD> pids;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) pids.push_back(pe.th32ProcessID);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (pids.empty()) return;

    for (DWORD pid : pids) {
        wchar_t cmd[96];
        swprintf(cmd, 96, L"taskkill.exe /PID %lu", (unsigned long)pid);
        STARTUPINFOW si; PROCESS_INFORMATION pi;
        ZeroMemory(&si, sizeof(si)); ZeroMemory(&pi, sizeof(pi));
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 800);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < waitMs) {
        if (!ProcExists(exeName)) return;
        Sleep(100);
    }
    KillProcByName(exeName);
}

static void OpenXrStopClient() {
    std::wstring dir = OpenXrFindHuaweiDir();
    if (!dir.empty() && FileExists(dir + L"\\stop.ps1")) {
        std::wstring psExe = L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
        std::wstring cmd = L"\"" + psExe + L"\" -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" + dir + L"\\stop.ps1\"";
        STARTUPINFOW si; PROCESS_INFORMATION pi;
        ZeroMemory(&si, sizeof(si)); ZeroMemory(&pi, sizeof(pi));
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        std::vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(0);
        if (CreateProcessW(NULL, buf.data(), NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, dir.c_str(), &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 3500);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    // 先结束看门狗进程，避免被拉起
    OpenXrStopProcGraceful(L"hwrx-watch.exe", 400);
    OpenXrStopProcGraceful(L"hwrx-guard.exe", 400);
    OpenXrStopProcGraceful(L"OpenXR.exe", 1200);
    OpenXrStopProcGraceful(L"hwrx-panel.exe", 1000);
    OpenXrStopProcGraceful(L"monado-service.exe", 2000);
    const wchar_t* allProcs[] = {
        L"hwrx-watch.exe", L"hwrx-guard.exe", L"OpenXR.exe", L"monado-service.exe",
        L"hwrx-3dof.exe", L"hwrx-overlay.exe", L"hwrx-desktop.exe", L"hwrx-panel.exe",
        L"posehost.exe", L"hwrx-fusion.exe", L"hwrx-layer.exe"
    };
    for (auto* p : allProcs) KillProcByName(p);
    Sleep(250);
    if (OpenXrRunning()) {
        for (auto* p : allProcs) KillProcByName(p);
        Sleep(150);
    }
    // 彻底退出外置 OpenXR 后自动恢复 SteamVR OpenXR ActiveRuntime
    OpenXrRestoreSteamVrRuntime(nullptr);
}

static void StopHuaweiOpenXr() {
    OpenXrStopClient();
}

static bool OpenXrWriteManifest(const std::wstring& jsonPath, const std::wstring& dllPath) {
    std::wstring content =
        L"{\r\n"
        L"    \"file_format_version\": \"1.0.0\",\r\n"
        L"    \"runtime\": {\r\n"
        L"        \"name\": \"Huawei XR (Monado)\",\r\n"
        L"        \"library_path\": \"" + JsonEscape(dllPath) + L"\"\r\n"
        L"    }\r\n"
        L"}\r\n";
    FILE* f = _wfopen(jsonPath.c_str(), L"wb");
    if (!f) return false;
    int u8 = WideCharToMultiByte(CP_UTF8, 0, content.c_str(), (int)content.size(), NULL, 0, NULL, NULL);
    std::string buf(u8, 0);
    if (u8 > 0) WideCharToMultiByte(CP_UTF8, 0, content.c_str(), (int)content.size(), &buf[0], u8, NULL, NULL);
    fwrite(buf.data(), 1, buf.size(), f);
    fclose(f);
    return true;
}

static bool OpenXrEnsureHuaweiManifests(const std::wstring& dir, std::wstring& out64, std::wstring& out32) {
    if (dir.empty()) return false;
    std::wstring dll64 = dir + L"\\runtime\\openxr_monado.dll";
    if (!FileExists(dll64)) return false;
    out64 = dir + L"\\runtime\\openxr_hwrx.json";
    OpenXrWriteManifest(out64, dll64);

    std::wstring dll32 = dir + L"\\runtime\\x86\\openxr_monado.dll";
    if (FileExists(dll32)) {
        out32 = dir + L"\\runtime\\openxr_hwrx_x86.json";
        OpenXrWriteManifest(out32, dll32);
    } else {
        out32.clear();
    }
    return true;
}

static std::wstring OpenXrActiveRuntimePath() {
    return OpenXrReadRegStrView(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1",
                                L"ActiveRuntime", KEY_WOW64_64KEY);
}

static bool OpenXrIsHuaweiActive() {
    std::wstring cur = OpenXrActiveRuntimePath();
    std::wstring low;
    for (wchar_t c : cur) low += (wchar_t)towlower(c);
    return low.find(L"openxr_hwrx") != std::wstring::npos || low.find(L"monado") != std::wstring::npos;
}

static bool OpenXrIsSteamVrActive() {
    std::wstring cur = OpenXrActiveRuntimePath();
    std::wstring low;
    for (wchar_t c : cur) low += (wchar_t)towlower(c);
    return low.find(L"steamxr") != std::wstring::npos || low.find(L"steamvr") != std::wstring::npos;
}

static std::wstring OpenXrActiveSummary() {
    std::wstring cur = OpenXrActiveRuntimePath();
    if (cur.empty()) return L"未设置";
    if (OpenXrIsHuaweiActive()) return L"OnlyLix的OpenXR (Huawei-Vrglass-Runtime)";
    if (OpenXrIsSteamVrActive()) return L"SteamVR";
    size_t p = cur.find_last_of(L"\\/");
    return (p == std::wstring::npos) ? cur : cur.substr(p + 1);
}

static bool OpenXrActivateSteamVr(std::wstring* note) {
    std::wstring j64;
    bool changed = false;
    bool ok = OpenXrRestoreSteamVrRuntimeEx(&j64, &changed);
    if (j64.empty()) {
        if (note) *note = L"未找到 SteamVR OpenXR 清单（steamxr_win64.json）";
        return false;
    }
    if (note) {
        if (ok) *note = L"已切由 SteamVR 接管 OpenXR 运行时";
        else *note = L"写入 OpenXR 注册表失败（需管理员权限）";
    }
    return ok;
}

static bool OpenXrActivateHuawei(std::wstring* note = nullptr) {
    std::wstring dir = OpenXrFindHuaweiDir();
    std::wstring j64, j32;
    if (!OpenXrEnsureHuaweiManifests(dir, j64, j32)) {
        if (note) *note = L"未检测到外置 OnlyLix的OpenXR 运行时（Huawei-Vrglass-Runtime）";
        return false;
    }
    bool ok = OpenXrWriteRegStrView(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1",
                                    L"ActiveRuntime", j64, KEY_WOW64_64KEY);
    if (!j32.empty()) {
        OpenXrWriteRegStrView(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1",
                              L"ActiveRuntime", j32, KEY_WOW64_32KEY);
    }
    if (note) *note = ok ? L"已切至 OnlyLix的OpenXR（Huawei-Vrglass-Runtime）" : L"写入 OpenXR 注册表失败（需管理员权限）";
    return ok;
}

static void OpenXrTickAutoSwitch(std::wstring* switchedNote = nullptr) {
    if (SteamVrRunning(nullptr)) {
        if (!OpenXrIsSteamVrActive()) {
            OpenXrActivateSteamVr(switchedNote);
        }
        return;
    }
    if (OpenXrRunning()) {
        if (!OpenXrIsHuaweiActive()) {
            OpenXrActivateHuawei(switchedNote);
        }
    }
}

static bool OpenXrLaunchNonElevated(const std::wstring& exe, const std::wstring& args,
                                    const std::wstring& workDir, bool hidden) {
    HWND shellWnd = GetShellWindow();
    std::wstring cmd = L"\"" + exe + L"\"";
    if (!args.empty()) cmd += L" " + args;
    if (shellWnd) {
        DWORD shellPid = 0;
        GetWindowThreadProcessId(shellWnd, &shellPid);
        HANDLE hShell = shellPid ? OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, shellPid) : NULL;
        HANDLE hTok = NULL, hDup = NULL;
        if (hShell && OpenProcessToken(hShell, TOKEN_DUPLICATE, &hTok)) {
            if (DuplicateTokenEx(hTok, TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID,
                                 NULL, SecurityImpersonation, TokenPrimary, &hDup)) {
                STARTUPINFOW si; PROCESS_INFORMATION pi;
                ZeroMemory(&si, sizeof(si)); ZeroMemory(&pi, sizeof(pi));
                si.cb = sizeof(si);
                si.dwFlags = STARTF_USESHOWWINDOW;
                si.wShowWindow = hidden ? SW_HIDE : SW_SHOWNORMAL;
                std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end()); cmdBuf.push_back(0);
                DWORD flags = CREATE_NEW_PROCESS_GROUP | (hidden ? CREATE_NO_WINDOW : 0);
                BOOL ok = CreateProcessWithTokenW(hDup, 0, exe.c_str(), cmdBuf.data(),
                                                  flags, NULL,
                                                  workDir.empty() ? NULL : workDir.c_str(), &si, &pi);
                if (ok) {
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                    CloseHandle(hDup);
                    CloseHandle(hTok);
                    CloseHandle(hShell);
                    return true;
                }
                CloseHandle(hDup);
            }
            CloseHandle(hTok);
        }
        if (hShell) CloseHandle(hShell);
    }
    HINSTANCE r = ShellExecuteW(NULL, L"open", exe.c_str(), args.empty() ? NULL : args.c_str(),
                                workDir.empty() ? NULL : workDir.c_str(), hidden ? SW_HIDE : SW_SHOWNORMAL);
    return ((INT_PTR)r > 32);
}

static bool OpenXrStartClient(std::wstring& report) {
    std::wstring dir = OpenXrFindHuaweiDir();
    if (dir.empty()) {
        report = L"未检测到外置 OnlyLix的OpenXR 组件（Huawei-Vrglass-Runtime）。";
        return false;
    }
    std::wstring exe = dir + L"\\OpenXR.exe";
    if (!FileExists(exe)) {
        report = L"未找到外置 OnlyLix的OpenXR 客户端程序：" + exe;
        return false;
    }

    // 外置 OnlyLix的OpenXR 依赖扩展模式显示：启动前先自动将头显切换为扩展模式并等待屏幕枚举就绪
    if (!HvFindGlassesDisplay()) {
        std::wstring dispNote;
        if (HvEnsureGlassesDisplay(dispNote)) {
            Sleep(600);
        } else {
            report = L"OnlyLix的OpenXR 未启动：未能将头显切换为扩展模式。" +
                     (dispNote.empty() ? L"" : (L"\n\n" + dispNote));
            return false;
        }
    }

    std::wstring extNote;
    EnsureOfficialDriverExtracted(&extNote);

    std::wstring actNote;
    OpenXrActivateHuawei(&actNote);

    // 仅当外置 OnlyLix的OpenXR 尚无有效的 assistant_dir.txt 时，写入根目录（必须为包含 steamVRDriver\huaweiVR\bin\win64\Hmd.dll 的根目录）
    std::wstring aFile = dir + L"\\assistant_dir.txt";
    bool hasValidAssist = false;
    if (FILE* rf = _wfopen(aFile.c_str(), L"rb")) {
        char buf[512] = {0};
        size_t n = fread(buf, 1, sizeof(buf) - 1, rf);
        fclose(rf);
        while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ' || buf[n - 1] == '\t')) buf[--n] = 0;
        if (n > 0) {
            int wl = MultiByteToWideChar(CP_UTF8, 0, buf, (int)n, NULL, 0);
            std::wstring curAssist(wl, 0);
            if (wl > 0) MultiByteToWideChar(CP_UTF8, 0, buf, (int)n, &curAssist[0], wl);
            if (FileExists(curAssist + L"\\steamVRDriver\\huaweiVR\\bin\\win64\\Hmd.dll")) {
                hasValidAssist = true;
            }
        }
    }
    if (!hasValidAssist && FileExists(ExeDir() + L"\\steamVRDriver\\huaweiVR\\bin\\win64\\Hmd.dll")) {
        std::wstring rootDir = ExeDir();
        if (FILE* f = _wfopen(aFile.c_str(), L"wb")) {
            int u8 = WideCharToMultiByte(CP_UTF8, 0, rootDir.c_str(), (int)rootDir.size(), NULL, 0, NULL, NULL);
            std::string b(u8, 0);
            if (u8 > 0) WideCharToMultiByte(CP_UTF8, 0, rootDir.c_str(), (int)rootDir.size(), &b[0], u8, NULL, NULL);
            fwrite(b.data(), 1, b.size(), f);
            fclose(f);
        }
    }

    if (!OpenXrLaunchNonElevated(exe, L"", dir, false)) {
        report = L"启动外置 OnlyLix的OpenXR 客户端失败（可能被安全软件拦截）。";
        return false;
    }
    report = L"已启动 VR 模式（OnlyLix的OpenXR：" + dir + L"）";
    return true;
}
