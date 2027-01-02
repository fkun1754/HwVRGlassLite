// ============================================================================
//  XGlassDesktop —— VR / AR 头显轻量客户端（支持 CV10 6DoF/3DoF 与多品牌 AR 眼镜）
//
//  功能：
//    1. 设备状态：6DOF 设备 / 头显显示 / 驱动注册 / SteamVR 运行 / 当前模式
//    2. 一键启动·关闭 SteamVR
//    3. 震动补丁面板（模式 + 时长上限 + 最小间隔）
//    4. 原厂 ⇄ 补丁 一键切换（带 SHA256 校验，绝不破坏原厂文件）
//
//  设计原则：不修改厂商任何原始文件；原厂 DLL 只是"改名保存"，
//            切回原厂时逐字节还原（哈希与厂商清单一致）。
//
//  编译：见 build.sh（mingw-w64 g++）
// ============================================================================
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <setupapi.h>
#include <shellapi.h>
#include "openvr.h"          // 只为接口定义（运行时用 GetProcAddress 拿 openvr_api.dll 的 C 导出）
#include <shlobj.h>
#include <tlhelp32.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <cwctype>
#include <commctrl.h>
#include "sha256.h"
#include "ctrl_telemetry.h"
#include "cf20_autopair.h"
#include "ar_glasses_hid.h"

// ---------------------------------------------------------------- 常量
static const wchar_t* kAppName    = L"XGlassDesktop";
static const wchar_t* kTitle      = L"XGlassDesktop VR / AR 头显客户端 v1.6.5";
static const wchar_t* kOriginalSha=
    L"A4D70633ACB659C4A404533E9EA178457F06176AE08F47B4ADB6FDEAED5B3D07"; // 原厂 driver_huaweiVR.dll
static const wchar_t* kProxyName  = L"driver_huaweiVR.dll";
static const wchar_t* kRealName   = L"driver_huaweiVR_real.dll";
static const wchar_t* kIniName    = L"haptic_patch.ini";
static const wchar_t* kCamIniName = L"cam_patch.ini";
static const wchar_t* kLogName    = L"haptic_patch.log";
static const wchar_t* kDefaultBase= L"C:\\Program Files\\HwPCVR Assistant";
static const wchar_t* kDefaultSv  = L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR";

// ---------------------------------------------------------------- 基础工具
static std::wstring ExeDir() {
    wchar_t buf[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, buf, MAX_PATH);
    std::wstring s(buf);
    size_t p = s.find_last_of(L'\\');
    return p == std::wstring::npos ? L"." : s.substr(0, p);
}
static std::wstring Fmt(const wchar_t* fmt, ...) {
    wchar_t buf[2048]; va_list ap; va_start(ap, fmt);
    _vsnwprintf(buf, 2048 - 1, fmt, ap); buf[2047] = 0; va_end(ap);
    return buf;
}
static std::wstring ReadRegStr(HKEY root, const wchar_t* sub, const wchar_t* val, const std::wstring& def) {
    HKEY k;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS) return def;
    wchar_t buf[1024] = {0}; DWORD sz = sizeof(buf), type = 0;
    std::wstring out = def;
    if (RegQueryValueExW(k, val, NULL, &type, (LPBYTE)buf, &sz) == ERROR_SUCCESS && type == REG_SZ)
        out = buf;
    RegCloseKey(k);
    return out;
}
static bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static std::wstring Sha(const std::wstring& p, bool* ok = nullptr) {
    bool o = false;
    std::string h = sha256::ofFile(p, &o);
    if (ok) *ok = o;
    if (!o) return L"(读取失败)";
    std::wstring w(h.begin(), h.end());
    return w;
}
static bool CopyTo(const std::wstring& s, const std::wstring& d) {
    return CopyFileW(s.c_str(), d.c_str(), FALSE) != 0;
}
static bool DelFile(const std::wstring& p) {
    if (!FileExists(p)) return true;
    return DeleteFileW(p.c_str()) != 0;
}
static bool Rename(const std::wstring& a, const std::wstring& b) {
    return MoveFileExW(a.c_str(), b.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// ---------------------------------------------------------------- 环境路径
static std::wstring BaseDir() {
    // 优先用"我们自己所在的目录"：安装后驱动/补丁都在 <安装目录>
    if (FileExists(ExeDir() + L"\\steamVRDriver\\huaweiVR\\bin\\win64\\driver_huaweiVR_real.dll") ||
        FileExists(ExeDir() + L"\\steamVRDriver\\huaweiVR\\bin\\win64\\driver_huaweiVR.dll") ||
        FileExists(ExeDir() + L"\\patch\\driver_huaweiVR.dll"))
        return ExeDir();
    // 退路：原版助手留下的注册表 / 默认路径
    std::wstring p = ReadRegStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"Path", L"");
    return p.empty() ? kDefaultBase : p;
}
static std::wstring DriverDir()  { return BaseDir() + L"\\steamVRDriver\\huaweiVR\\bin\\win64"; }
static std::wstring OpenVrPaths();      // 定义见后面
static std::wstring SteamVRDir() {
    // ⓪ 最权威：%LOCALAPPDATA%\openvr\openvrpaths.vrpath 里 SteamVR 自己记的 runtime 路径
    {
        FILE* f = _wfopen(OpenVrPaths().c_str(), L"rb");
        if (f) {
            std::string s; char b[8192]; size_t n;
            while ((n = fread(b, 1, sizeof(b), f)) > 0) s.append(b, n);
            fclose(f);
            const int wl = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
            std::wstring w(wl, 0);
            MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], wl);
            const size_t k = w.find(L"\"runtime\"");
            if (k != std::wstring::npos) {
                const size_t lb = w.find(L'[', k);
                const size_t q0 = (lb == std::wstring::npos) ? std::wstring::npos : w.find(L'"', lb + 1);
                if (q0 != std::wstring::npos) {
                    const size_t q1 = w.find(L'"', q0 + 1);
                    if (q1 != std::wstring::npos) {
                        const std::wstring raw = w.substr(q0 + 1, q1 - q0 - 1);
                        std::wstring o;
                        for (size_t i = 0; i < raw.size(); i++) {
                            if (raw[i] == L'\\' && i + 1 < raw.size() && raw[i + 1] == L'\\') { o += L'\\'; i++; }
                            else o += raw[i];
                        }
                        if (FileExists(o + L"\\bin\\win64\\vrmonitor.exe")) return o;
                    }
                }
            }
        }
    }
    // ① 原版助手留下的（若装过）
    std::wstring p = ReadRegStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"SteamVRInstalledPath", L"");
    if (!p.empty() && FileExists(p + L"\\bin\\win64\\vrmonitor.exe")) return p;
    // ② 从 Steam 自己的注册表推（任何电脑都适用）
    const wchar_t* keys[3] = { L"SteamPath", L"InstallPath", L"SteamExe" };
    const HKEY roots[2] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    for (int r = 0; r < 2; r++) {
        for (int i = 0; i < 3; i++) {
            std::wstring v = ReadRegStr(roots[r], L"SOFTWARE\\Valve\\Steam", keys[i], L"");
            if (v.empty()) continue;
            if (v.size() > 4 && _wcsicmp(v.c_str() + v.size() - 4, L".exe") == 0) {   // SteamExe 是完整 exe 路径
                size_t s = v.find_last_of(L"\\/"); if (s != std::wstring::npos) v = v.substr(0, s);
            }
            std::wstring cand = v + L"\\steamapps\\common\\SteamVR";
            if (FileExists(cand + L"\\bin\\win64\\vrmonitor.exe")) return cand;
        }
    }
    // ③ 常见路径兜底
    const wchar_t* cands[5] = {
        L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR",
        L"C:\\Program Files\\Steam\\steamapps\\common\\SteamVR",
        L"D:\\Steam\\steamapps\\common\\SteamVR",
        L"D:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR",
        kDefaultSv };
    for (int i = 0; i < 5; i++)
        if (cands[i] && FileExists(std::wstring(cands[i]) + L"\\bin\\win64\\vrmonitor.exe")) return cands[i];
    return kDefaultSv;
}
static std::wstring PathIni() { return DriverDir() + L"\\" + kIniName; }
static std::wstring PathCamIni() { return DriverDir() + L"\\" + kCamIniName; }
static std::wstring PathLog() { return DriverDir() + L"\\" + kLogName; }
static std::wstring PathProxySrc()  { return ExeDir() + L"\\patch\\" + kProxyName; }
static std::wstring PathIniSrc()    { return ExeDir() + L"\\patch\\" + kIniName; }
static std::wstring PathCamIniSrc() { return ExeDir() + L"\\patch\\" + kCamIniName; }
static std::wstring OpenVrPaths() {
    wchar_t buf[MAX_PATH] = {0};
    if (!SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, buf))) return L"";
    return std::wstring(buf) + L"\\openvr\\openvrpaths.vrpath";
}
static std::wstring OpenVrPathArrayFirst(const wchar_t* fieldName) {
    FILE* f = _wfopen(OpenVrPaths().c_str(), L"rb");
    if (!f) return L"";
    std::string s; char b[8192]; size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0) s.append(b, n);
    fclose(f);
    if (s.empty()) return L"";
    int wl = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w(wl, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], wl);
    std::wstring needle = std::wstring(L"\"") + fieldName + L"\"";
    size_t k = w.find(needle);
    if (k == std::wstring::npos) return L"";
    size_t lb = w.find(L'[', k);
    size_t q0 = (lb == std::wstring::npos) ? std::wstring::npos : w.find(L'"', lb + 1);
    size_t q1 = (q0 == std::wstring::npos) ? std::wstring::npos : w.find(L'"', q0 + 1);
    if (q0 == std::wstring::npos || q1 == std::wstring::npos) return L"";
    std::wstring raw = w.substr(q0 + 1, q1 - q0 - 1), out;
    for (size_t i = 0; i < raw.size(); i++) {
        if (raw[i] == L'\\' && i + 1 < raw.size() && raw[i + 1] == L'\\') { out += L'\\'; i++; }
        else out += raw[i];
    }
    return out;
}
static std::wstring SteamVrConfigDir() {
    std::wstring c = OpenVrPathArrayFirst(L"config");
    if (!c.empty() && GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) return c;
    std::wstring sp = ReadRegStr(HKEY_CURRENT_USER, L"SOFTWARE\\Valve\\Steam", L"SteamPath", L"");
    if (!sp.empty()) {
        for (auto& ch : sp) if (ch == L'/') ch = L'\\';
        std::wstring cand = sp + L"\\config";
        if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) return cand;
    }
    return SteamVRDir() + L"\\..\\..\\..\\config";
}
static std::wstring SteamVrLogDir() {
    std::wstring l = OpenVrPathArrayFirst(L"log");
    if (!l.empty() && GetFileAttributesW(l.c_str()) != INVALID_FILE_ATTRIBUTES) return l;
    std::wstring sp = ReadRegStr(HKEY_CURRENT_USER, L"SOFTWARE\\Valve\\Steam", L"SteamPath", L"");
    if (!sp.empty()) {
        for (auto& ch : sp) if (ch == L'/') ch = L'\\';
        std::wstring cand = sp + L"\\logs";
        if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) return cand;
    }
    return SteamVRDir() + L"\\..\\..\\..\\logs";
}

// ---------------------------------------------------------------- 驱动注册 / 注销（原生实现）
// 旧版是靠 register.ps1 + "1-注册驱动(管理员).cmd"：里面有个 pause，安装器又是隐藏等待，
// 于是"装到写注册表就卡住"（Win10 用户反馈）；还顺手 reg import 了一个 NVIDIA 白名单 .reg。
// 现在全部改成这里原生做：不依赖 PowerShell、不弹子进程、不写任何与本机环境绑定的东西。
static bool RunHiddenWait(const std::wstring& exe, const std::wstring& args, DWORD* code) {
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si; PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si)); ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(0);
    if (!CreateProcessW(NULL, buf.data(), NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return false;
    WaitForSingleObject(pi.hProcess, 60000);
    if (code) GetExitCodeProcess(pi.hProcess, code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return true;
}
static bool RegWriteStr(HKEY root, const std::wstring& sub, const wchar_t* name, const std::wstring& val) {
    HKEY k = NULL;
    if (RegCreateKeyExW(root, sub.c_str(), 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return false;
    const LONG r = RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)val.c_str(),
                                  (DWORD)((val.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}
// 把驱动目录写进 SteamVR 的登记表：优先用它自带的 vrpathreg.exe（官方做法），
// 找不到就退回直接改 %LOCALAPPDATA%\openvr\openvrpaths.vrpath 的 external_drivers。
static bool VrPathRegRun(const std::wstring& steamvr, const std::wstring& drv, const wchar_t* verb, std::wstring& out) {
    const std::wstring exe = steamvr + L"\\bin\\win64\\vrpathreg.exe";
    if (!FileExists(exe)) return false;
    DWORD code = 0;
    if (!RunHiddenWait(exe, Fmt(L"%s \"%s\"", verb, drv.c_str()), &code)) return false;
    out += Fmt(L"  vrpathreg %s → exit=%lu\r\n", verb, code);
    return true;
}
static std::wstring JsonEscape(const std::wstring& s) {
    std::wstring o; for (wchar_t c : s) { if (c == L'\\') o += L"\\\\"; else o += c; } return o;
}
static int RemoveForeignDriverRegs(const std::wstring& keepDir);
static std::wstring OfficialDir();
static void SaveOfficialDir(const std::wstring& d);
static void RegisterDriver(bool unregister, std::wstring& msg) {
    const std::wstring drv = BaseDir() + L"\\steamVRDriver\\huaweiVR";
    const std::wstring steamvr = SteamVRDir();
    const bool hasVr = FileExists(steamvr + L"\\bin\\win64\\vrmonitor.exe");
    if (!unregister) {
        // 先记住官方助手目录，再覆盖注册表与清理 openvrpaths.vrpath（含旧 HwVRGlassLite/HWlite 残留路径）
        std::wstring off = OfficialDir();
        if (!off.empty()) SaveOfficialDir(off);
        RemoveForeignDriverRegs(BaseDir());
    }
    std::wstring r;
    bool done = false;
    if (hasVr) {
        if (unregister) {
            done = VrPathRegRun(steamvr, drv, L"removedriver", r);
        } else {
            VrPathRegRun(steamvr, drv, L"removedriver", r);          // 先删掉旧的，避免重复登记
            done = VrPathRegRun(steamvr, drv, L"adddriver", r);
        }
    }
    // 兜底：直接改 openvrpaths.vrpath（SteamVR 还没装/没跑过时也能登记上）
    if (!done) {
        const std::wstring vp = OpenVrPaths();
        FILE* f = _wfopen(vp.c_str(), L"rb");
        if (f) {
            std::string s; char b[8192]; size_t n;
            while ((n = fread(b, 1, sizeof(b), f)) > 0) s.append(b, n);
            fclose(f);
            // 转成宽字符做简单字符串处理
            int wlen = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
            std::wstring w(wlen, 0);
            MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], wlen);
            const std::wstring quoted = L"\"" + JsonEscape(drv) + L"\"";
            if (w.find(quoted) != std::wstring::npos) {
                r += L"  openvrpaths.vrpath 里已经有本驱动登记\r\n"; done = true;
            } else {
                const size_t k = w.find(L"\"external_drivers\"");
                const size_t lb = (k == std::wstring::npos) ? std::wstring::npos : w.find(L'[', k);
                if (lb != std::wstring::npos) {
                    w.insert(lb + 1, L"\r\n\t\t" + quoted + L",");
                    FILE* o = _wfopen(vp.c_str(), L"wb");
                    if (o) {
                        int u8 = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
                        std::string o8(u8, 0);
                        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &o8[0], u8, NULL, NULL);
                        fwrite(o8.data(), 1, o8.size(), o); fclose(o);
                        r += L"  已写入 openvrpaths.vrpath 的 external_drivers\r\n"; done = true;
                    }
                }
            }
        }
    }
    if (!unregister) {
        // 厂商驱动靠 HKCU\SOFTWARE\HuaweiPCVRAssistant 找 SteamVR 路径 —— 保留这一步（官方助手共用同一份配置）
        const std::wstring k = L"SOFTWARE\\HuaweiPCVRAssistant";
        RegWriteStr(HKEY_CURRENT_USER, k, L"Path", BaseDir());
        if (hasVr) RegWriteStr(HKEY_CURRENT_USER, k, L"SteamVRInstalledPath", steamvr);
        RegWriteStr(HKEY_CURRENT_USER, k, L"SteamVrFirstRunningStatus", L"TRUE");
        RegWriteStr(HKEY_CURRENT_USER, k, L"XmlStatus",  L"true");
        RegWriteStr(HKEY_CURRENT_USER, k, L"GetXmlData", L"true");
        RegWriteStr(HKEY_CURRENT_USER, k, L"DirectMode", L"true");
        r += Fmt(L"  已写入 HKCU\\SOFTWARE\\HuaweiPCVRAssistant（厂商驱动据此定位 SteamVR：%s）\r\n",
                 hasVr ? steamvr.c_str() : L"未找到，跳过");
    }
    if (!done) r += L"  ★没能登记（SteamVR 还没装/没启动过一次）—— 装好 SteamVR 启动一次后，再执行一次本操作即可。\r\n";
    msg = (unregister ? L"驱动已从 SteamVR 注销\r\n" : L"驱动已登记进 SteamVR\r\n") + r;
}

// ---------------------------------------------------------------- 设备检测
static bool HasHidVidPid(const wchar_t* needle) {
    HMODULE hid = LoadLibraryW(L"hid.dll");
    if (!hid) return false;
    typedef void (WINAPI *PFN_GUID)(GUID*);
    PFN_GUID pGet = (PFN_GUID)GetProcAddress(hid, "HidD_GetHidGuid");
    if (!pGet) { FreeLibrary(hid); return false; }
    GUID g; pGet(&g);
    HDEVINFO di = SetupDiGetClassDevsW(&g, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    bool found = false;
    if (di != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA ifd; ifd.cbSize = sizeof(ifd);
        for (DWORD i = 0; !found && SetupDiEnumDeviceInterfaces(di, NULL, &g, i, &ifd); i++) {
            DWORD need = 0;
            SetupDiGetDeviceInterfaceDetailW(di, &ifd, NULL, 0, &need, NULL);
            if (!need) continue;
            std::vector<BYTE> bufv(need);
            SP_DEVICE_INTERFACE_DETAIL_DATA_W* det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)bufv.data();
            det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (SetupDiGetDeviceInterfaceDetailW(di, &ifd, det, need, NULL, NULL)) {
                std::wstring p = det->DevicePath;
                for (auto& c : p) c = towlower(c);
                if (p.find(needle) != std::wstring::npos) found = true;
            }
        }
        SetupDiDestroyDeviceInfoList(di);
    }
    FreeLibrary(hid);
    return found;
}
static bool Has6DofDevice() {
    // HID 枚举，找 vid_12d1&pid_3a09（VR Glass 的 6DOF/手柄 HID 接口）
    return HasHidVidPid(L"vid_12d1&pid_3a09");
}
static bool HasCv10UsbDevice() {
    // HID 枚举，找 vid_12d1&pid_1092（CV10 头显本体 USB HID 接口，NVAPI 直连模式下依然在线）
    return HasHidVidPid(L"vid_12d1&pid_1092");
}
static bool HasHmdDisplay() {
    // 用 SetupAPI 枚举“当前存在的监视器设备”，头显在直连模式下也能识别到
    static const GUID kMonitorClass = { 0x4d36e96e, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };
    HDEVINFO di = SetupDiGetClassDevsW(&kMonitorClass, NULL, NULL, DIGCF_PRESENT);
    if (di == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    SP_DEVINFO_DATA d; ZeroMemory(&d, sizeof(d)); d.cbSize = sizeof(d);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(di, i, &d); i++) {
        wchar_t id[512] = {0};
        DWORD need = 0;
        if (SetupDiGetDeviceInstanceIdW(di, &d, id, 511, &need)) {
            std::wstring s = id;
            for (auto& c : s) c = towupper(c);
            if (s.find(L"DISPLAY\\HWV") != std::wstring::npos || s.find(L"HUAWEI") != std::wstring::npos) { found = true; break; }
        }
        d.cbSize = sizeof(d);
    }
    SetupDiDestroyDeviceInfoList(di);
    return found;
}
static bool DriverRegistered() {
    std::wstring p = OpenVrPaths();
    if (p.empty() || !FileExists(p)) return false;
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return false;
    std::string all; char buf[4096]; size_t r;
    while ((r = fread(buf, 1, sizeof(buf), f)) > 0) all.append(buf, r);
    fclose(f);
    return all.find("huaweiVR") != std::string::npos;
}

// ---------------------------------------------------------------- 进程
// 注意顺序：必须先结束 vrmonitor.exe / vrstartup.exe，再结束 vrserver.exe 等核心进程，
// 否则 vrmonitor 检测到 vrserver 退出后会触发自动重启循环。
static const wchar_t* kSteamVrProcs[] = {
    L"vrmonitor.exe", L"vrstartup.exe", L"vrdashboard.exe", L"vrcompositor.exe", L"vrserver.exe", L"vrwebhelper.exe"
};
static std::vector<DWORD> FindProcs(const wchar_t* name) {
    std::vector<DWORD> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe; pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) do {
        if (_wcsicmp(pe.szExeFile, name) == 0) out.push_back(pe.th32ProcessID);
    } while (Process32NextW(snap, &pe));
    CloseHandle(snap);
    return out;
}
static bool SteamVrRunning(bool* elevatedFail = nullptr) {
    bool any = false, fail = false;
    for (auto* n : kSteamVrProcs) {
        auto v = FindProcs(n);
        if (!v.empty()) any = true;
    }
    if (elevatedFail) *elevatedFail = fail;
    return any;
}
static bool KillSteamVr(std::wstring& report) {
    bool ok = true;
    for (size_t idx = 0; idx < _countof(kSteamVrProcs); ++idx) {
        const wchar_t* n = kSteamVrProcs[idx];
        bool killedAny = false;
        for (DWORD pid : FindProcs(n)) {
            HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            if (!h) { report += Fmt(L"  无法结束 %s (PID %lu)：权限不足（它由管理员/助手启动）\n", n, pid); ok = false; continue; }
            if (TerminateProcess(h, 0)) { report += Fmt(L"  已结束 %s (PID %lu)\n", n, pid); killedAny = true; }
            else { report += Fmt(L"  结束 %s 失败\n", n); ok = false; }
            CloseHandle(h);
        }
        // 结束 vrmonitor/vrstartup 后短暂等待，确保它们彻底退出后再结束 vrserver，避免反复拉起
        if (killedAny && idx <= 1) Sleep(150);
    }
    return ok;
}
static bool SetAssistantDisabled(bool dis, std::wstring& msg);   // 定义在后面
static void HoldAssistantMutex(bool hold);
static bool HasNvidiaDriver() {
    static int cached = -1;
    if (cached < 0) {
        cached = (SearchPathW(NULL, L"nvapi64.dll", NULL, 0, NULL, NULL) != 0) ? 1 : 0;
    }
    return cached == 1;
}
static std::wstring ClientIni();
static std::wstring PathCamIni();
static bool HvFindGlassesDisplay(std::wstring* devOut = NULL, int* wOut = NULL, int* hOut = NULL);
static bool HvEnsureGlassesDisplay(std::wstring& outLog);
static bool HvIsArGlassesActive(arglasses::DeviceInfo* outInfo = NULL);
static bool HvIsRayNeoActive();
static std::wstring HvArDeviceNameW();
static int GetAmdVrMode() {
    int v = GetPrivateProfileIntW(L"general", L"amd_vr_mode", 0, ClientIni().c_str());
    return (v == 1) ? 1 : 0;
}
static void WriteAmdVrModeToCamIniFile(const std::wstring& p, int mode) {
    std::string text;
    if (FILE* f = _wfopen(p.c_str(), L"rb")) {
        char buf[4096]; size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
        fclose(f);
    }
    bool hasPatchSec = (text.find("[patch]") != std::string::npos);
    std::string out; size_t i = 0; bool done = false;
    while (i <= text.size()) {
        size_t e = text.find('\n', i);
        std::string line = text.substr(i, (e == std::string::npos ? text.size() : e) - i);
        std::string trimmed = line;
        while (!trimmed.empty() && (trimmed.back() == '\r' || trimmed.back() == ' ')) trimmed.pop_back();
        if (!done && trimmed.rfind("amd_vr_mode=", 0) == 0) {
            line = "amd_vr_mode=" + std::to_string(mode ? 1 : 0);
            done = true;
        }
        out += line;
        if (e == std::string::npos) break;
        out += '\n'; i = e + 1;
    }
    if (!done) {
        if (!hasPatchSec) {
            if (!out.empty() && out.back() != '\n') out += "\n";
            out += "[patch]\n";
        } else if (!out.empty() && out.back() != '\n') {
            out += "\n";
        }
        out += "amd_vr_mode=" + std::to_string(mode ? 1 : 0) + "\n";
    }
    if (FILE* o = _wfopen(p.c_str(), L"wb")) {
        fwrite(out.data(), 1, out.size(), o);
        fclose(o);
    }
}
static bool EnsureCamPatchIni() {
    std::wstring dst = PathCamIni();
    std::string cur;
    if (FILE* f = _wfopen(dst.c_str(), L"rb")) {
        char buf[4096]; size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) cur.append(buf, n);
        fclose(f);
    }
    if (cur.find("cam_proj_sx=") != std::string::npos || cur.find("cam_bouguet=") != std::string::npos) {
        return true;
    }
    std::wstring src = PathCamIniSrc();
    if (!FileExists(src)) return false;
    bool keepAmd1 = (cur.find("amd_vr_mode=1") != std::string::npos);
    SHCreateDirectoryExW(NULL, DriverDir().c_str(), NULL);
    if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) return false;
    WriteAmdVrModeToCamIniFile(dst, keepAmd1 ? 1 : GetAmdVrMode());
    return true;
}
static void SyncAmdVrModeToCamIni(int mode) {
    if (!EnsureCamPatchIni()) return;
    WriteAmdVrModeToCamIniFile(PathCamIni(), mode ? 1 : 0);
}
static void SaveAmdVrMode(int mode) {
    int v = (mode == 1) ? 1 : 0;
    wchar_t b[8]; swprintf(b, 8, L"%d", v);
    WritePrivateProfileStringW(L"general", L"amd_vr_mode", b, ClientIni().c_str());
    RegWriteStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"AmdVrMode", b);
    SyncAmdVrModeToCamIni(v);
}
static bool SetSteamVrDirectMode(bool enable, std::wstring& note);
static void ApplyGpuVrMode(bool ensureDisplayForExtended, std::wstring& note) {
    arglasses::DeviceInfo arInfo{};
    if (HvIsArGlassesActive(&arInfo)) {
        // 多品牌 AR 眼镜为扩展模式（IsDisplayOnDesktop == true），即使在 NVIDIA 显卡上也必须禁用直连模式，避免 SteamVR 报错 (-202)
        RegWriteStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"DirectMode", L"false");
        std::wstring dmNote;
        SetSteamVrDirectMode(false, dmNote);
        if (ensureDisplayForExtended) {
            arglasses::Ensure3DDisplay(5500);
        }
        std::wstring arName = (arInfo.displayNameW && arInfo.displayNameW[0]) ? std::wstring(arInfo.displayNameW) : L"AR 眼镜";
        note = arName + L" 3DoF 模式（扩展模式 3840×1080）" + (dmNote.empty() ? L"" : (L" — " + dmNote));
        return;
    }
    int amdMode = GetAmdVrMode();
    wchar_t ab[8]; swprintf(ab, 8, L"%d", amdMode);
    RegWriteStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"AmdVrMode", ab);
    SyncAmdVrModeToCamIni(amdMode);
    if (HasNvidiaDriver()) {
        RegWriteStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"DirectMode", L"true");
        SetSteamVrDirectMode(true, note);
        return;
    }
    // 非 N 卡（AMD / Intel）
    RegWriteStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"DirectMode", L"false");
    if (amdMode == 0) {
        std::wstring dmNote;
        SetSteamVrDirectMode(false, dmNote);
        if (ensureDisplayForExtended) {
            std::wstring dispNote;
            HvEnsureGlassesDisplay(dispNote);
        }
        note = L"SteamVR 非 N 卡兼容模式（方案 A：扩展模式）" + (dmNote.empty() ? L"" : (L" — " + dmNote));
    } else {
        std::wstring dmNote;
        SetSteamVrDirectMode(true, dmNote);
        note = L"SteamVR 非 N 卡兼容模式（方案 B：实验性原生直连，性能更优）" + (dmNote.empty() ? L"" : (L" — " + dmNote));
    }
}
static int RemoveForeignDriverRegs(const std::wstring& keepDir);
static bool EnsureSteamVrDriverEnabled(std::wstring& note) {
    std::wstring p = SteamVrConfigDir() + L"\\steamvr.vrsettings";
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return false;
    std::string text; char buf[8192]; size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
    fclose(f);
    size_t k = text.find("\"driver_huaweiVR\"");
    if (k == std::string::npos) return false;
    size_t b = text.find('{', k);
    size_t e = (b == std::string::npos) ? std::string::npos : text.find('}', b);
    if (b == std::string::npos || e == std::string::npos) return false;
    std::string block = text.substr(b, e - b + 1);
    bool changed = false;
    // 解除 SteamVR 安全模式对 driver_huaweiVR 的静默拦截，并确保 enable=true
    auto flipBool = [&](const char* key, const char* fromVal, const char* toVal) {
        size_t pos = block.find(key);
        if (pos == std::string::npos) return;
        size_t col = block.find(':', pos);
        if (col == std::string::npos) return;
        size_t val = block.find(fromVal, col);
        size_t nl  = block.find('\n', col);
        if (val != std::string::npos && (nl == std::string::npos || val < nl)) {
            block.replace(val, strlen(fromVal), toVal);
            changed = true;
        }
    };
    flipBool("\"blocked_by_safe_mode\"", "true", "false");
    flipBool("\"enable\"", "false", "true");
    if (!changed) return false;
    text.replace(b, e - b + 1, block);
    FILE* o = _wfopen(p.c_str(), L"wb");
    if (!o) return false;
    fwrite(text.data(), 1, text.size(), o);
    fclose(o);
    note = L"已解除 SteamVR 安全模式拦截并启用 driver_huaweiVR";
    return true;
}
static bool EnsureOfficialDriverExtracted(std::wstring* noteOut = nullptr);
static void OpenXrStopClient();
static void StopHuaweiOpenXr();
static bool OpenXrRestoreSteamVrRuntimeEx(std::wstring* outJsonPath, bool* outChanged);
static bool OpenXrRestoreSteamVrRuntime(std::wstring* outJsonPath = nullptr);
static bool OpenXrActivateSteamVr(std::wstring* note = nullptr);
static bool OpenXrLaunchNonElevated(const std::wstring& exe, const std::wstring& args,
                                    const std::wstring& workDir, bool hidden);
static bool StartSteamVr(std::wstring& report) {
    EnsureOfficialDriverExtracted(nullptr);
    EnsureCamPatchIni();
    if (!FileExists(DriverDir() + L"\\driver_huaweiVR_real.dll")) {
        report = L"当前不是补丁模式：请用官方助手启动，或到「设备与驱动」切换到补丁模式后再启动。";
        return false;
    }
    std::wstring svDir = SteamVRDir();
    std::wstring exe = svDir + L"\\bin\\win64\\vrmonitor.exe";
    if (!FileExists(exe)) { report = L"找不到 SteamVR (vrmonitor.exe)：\n" + exe; return false; }

    // 启动 SteamVR 前停止 Huawei OpenXR 待命服务，并恢复 SteamVR OpenXR ActiveRuntime
    OpenXrStopClient();
    std::wstring oxrJson;
    bool oxrRestored = false;
    bool oxrOk = OpenXrRestoreSteamVrRuntimeEx(&oxrJson, &oxrRestored);

    // 若当前为多品牌 AR 眼镜，启动 SteamVR 前自动确保进入 3840x1080 3D SBS 模式并关闭 SteamVR 直连模式
    bool rayneoActive = HvIsArGlassesActive(NULL);
    if (rayneoActive) {
        arglasses::Ensure3DDisplay(5500);
        std::wstring rnDmNote;
        SetSteamVrDirectMode(false, rnDmNote);
    }

    // 跨机自愈：每次启动前同步当前用户注册表 + 确认驱动已登记（解决管理员安装与普通用户配置错位、先装本软件后装 SteamVR、以及安全模式静默拦截）
    {
        const std::wstring k = L"SOFTWARE\\HuaweiPCVRAssistant";
        RegWriteStr(HKEY_CURRENT_USER, k, L"Path", BaseDir());
        RegWriteStr(HKEY_CURRENT_USER, k, L"SteamVRInstalledPath", svDir);
        RegWriteStr(HKEY_CURRENT_USER, k, L"SteamVrFirstRunningStatus", L"TRUE");
        RegWriteStr(HKEY_CURRENT_USER, k, L"XmlStatus",  L"true");
        RegWriteStr(HKEY_CURRENT_USER, k, L"GetXmlData", L"true");
    }
    if (!DriverRegistered()) {
        std::wstring regMsg;
        RegisterDriver(false, regMsg);
    }
    RemoveForeignDriverRegs(BaseDir());
    std::wstring safeNote;
    EnsureSteamVrDriverEnabled(safeNote);

    std::wstring gpuNote;
    ApplyGpuVrMode(true, gpuNote);
    if ((INT_PTR)ShellExecuteW(NULL, L"open", exe.c_str(), L"", svDir.c_str(), SW_SHOWNORMAL) <= 32) {
        report = L"启动 SteamVR 失败";
        return false;
    }
    bool hasVc = (SearchPathW(NULL, L"VCRUNTIME140.dll", NULL, 0, NULL, NULL) != 0) &&
                 (SearchPathW(NULL, L"MSVCP140.dll", NULL, 0, NULL, NULL) != 0);
    std::wstring extra;
    if (oxrRestored) extra += L"（已自动恢复 SteamVR OpenXR 运行时）";
    else if (!oxrOk && !oxrJson.empty()) extra += L"（恢复 SteamVR OpenXR 运行时失败，请以管理员身份运行）";
    if (!safeNote.empty()) extra += L"（" + safeNote + L"）";
    if (!hasVc) extra += L"  [警告：系统缺少 VC++ 2015-2022 x64 运行库，3DoF 姿态可能无法加载]";
    report = (rayneoActive
        ? (L"已请求启动 SteamVR — " + gpuNote)
        : (HasNvidiaDriver()
            ? L"已请求启动 SteamVR（约 20 秒后就绪）"
            : (L"已请求启动 SteamVR — " + gpuNote))) + extra +
        L"；SteamVR 将以管理员身份启动（确保头显内可正常操作窗口；如同时使用 Quest 助手/串流工具，请同样以管理员身份运行即可正常启动）。";
    return true;
}

// ---------------------------------------------------------------- 管理员权限
// 结束 SteamVR、切换驱动 DLL 都需要管理员权限（SteamVR 常被提权启动，普通权限杀不掉）
static bool IsElevated() {
    HANDLE h = NULL;
    TOKEN_ELEVATION te = { 0 }; DWORD sz = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &h)) return false;
    bool ok = GetTokenInformation(h, TokenElevation, &te, sizeof(te), &sz) && te.TokenIsElevated != 0;
    CloseHandle(h);
    return ok;
}

// ---------------------------------------------------------------- 阻止原版助手自动启动
// 原理：驱动 driver_huaweiVR.dll 用命名互斥体 "HwPCVRAssistant.exe" 判断助手是否在运行，
//       不存在就 ShellExecute 把它拉起来。我们占住同名互斥体 = "假装助手已在运行"，
//       驱动就不会再启动它。不修改任何厂商文件、不需要管理员、随时可逆。
static HANDLE g_assistantMutex = NULL;
static void HoldAssistantMutex(bool hold) {
    if (hold) { if (!g_assistantMutex) g_assistantMutex = CreateMutexW(NULL, FALSE, L"HwPCVRAssistant.exe"); }
    else { if (g_assistantMutex) { CloseHandle(g_assistantMutex); g_assistantMutex = NULL; } }
}
static bool AssistantRunning() { return !FindProcs(L"HwPCVRAssistant.exe").empty(); }
// 判断某个进程是否加载了指定模块（用于提示“Steam 占着驱动 DLL”）
static bool ProcessHasModule(DWORD pid, const wchar_t* name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W me; ZeroMemory(&me, sizeof(me)); me.dwSize = sizeof(me);
    bool found = false;
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsicmp(me.szModule, name) == 0) { found = true; break; }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}
static bool SteamHoldsDriver() {
    std::vector<DWORD> pids = FindProcs(L"steam.exe");
    for (size_t i = 0; i < pids.size(); i++)
        if (ProcessHasModule(pids[i], L"driver_huaweiVR.dll") ||
            ProcessHasModule(pids[i], L"driver_huaweiVR_real.dll")) return true;
    return false;
}
// 切换需要 Steam 释放驱动 DLL：提示后自动退出，切完再拉起来
static bool EnsureDriverUnlocked(std::wstring& msg, bool& restartSteam) {
    restartSteam = false;
    if (!SteamHoldsDriver()) return true;
    int r = MessageBoxW(NULL,
        L"切换驱动需要先完全退出 Steam（它正占用驱动 DLL）。\n\n现在自动退出 Steam 并继续切换吗？",
        L"XGlassDesktop", MB_YESNO | MB_ICONQUESTION);
    if (r != IDYES) { msg = L"已取消：请完全退出 Steam 后再切换。"; return false; }
    std::vector<DWORD> pids = FindProcs(L"steam.exe");
    for (size_t i = 0; i < pids.size(); i++) {
        HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pids[i]);
        if (h) { TerminateProcess(h, 0); CloseHandle(h); }
    }
    for (int i = 0; i < 10; i++) { Sleep(500); if (!SteamHoldsDriver()) break; }
    restartSteam = true;
    return true;
}
struct SteamRestarter {
    bool on;
    SteamRestarter() : on(false) {}
    ~SteamRestarter() {
        if (!on) return;
        std::wstring exe = SteamVRDir() + L"\\..\\..\\..\\..\\steam.exe";
        if (FileExists(exe)) ShellExecuteW(NULL, L"open", exe.c_str(), L"-silent", NULL, SW_SHOWNORMAL);
    }
};
// 切换驱动前：SteamVR 在跑就先询问并自动关掉
static bool EnsureSteamVrClosed(std::wstring& msg, std::wstring& report) {
    if (!SteamVrRunning()) return true;
    int r = MessageBoxW(NULL,
        L"切换驱动需要先关闭 SteamVR。\n\n现在自动关闭 SteamVR 并继续切换吗？",
        L"XGlassDesktop", MB_YESNO | MB_ICONQUESTION);
    if (r != IDYES) { msg = L"已取消：请先关闭 SteamVR 再切换。"; return false; }
    KillSteamVr(report);
    Sleep(1500);
    return true;
}

// ---------------------------------------------------------------- 禁用原版助手（改名法）
// 驱动是用 ShellExecute 按“文件名”去拉起 HwPCVRAssistant.exe 的。
// 把 exe 改个名 → 驱动拉不起来（它只是执行失败，不影响驱动和 SteamVR 正常工作）。
// 完全可逆：需要原版助手时改回来即可。
// 从 openvrpaths.vrpath 读出当前登记的所有 huaweiVR 驱动目录
static std::wstring ReadOpenVrPathsText() {
    FILE* f = _wfopen(OpenVrPaths().c_str(), L"rb");
    if (!f) return L"";
    std::string s; char b[8192]; size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0) s.append(b, n);
    fclose(f);
    int wl = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w(wl, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], wl);
    return w;
}
static void RegisteredDriverDirs(std::vector<std::wstring>& out) {
    out.clear();
    std::wstring w = ReadOpenVrPathsText();
    const std::wstring tag = L"huaweiVR";
    size_t pos = 0;
    while ((pos = w.find(tag, pos)) != std::wstring::npos) {
        size_t q0 = pos;
        while (q0 > 0 && w[q0] != L'"') q0--;
        size_t q1 = pos + tag.size();
        while (q1 < w.size() && w[q1] != L'"') q1++;
        if (q0 < pos && q1 < w.size()) {
            std::wstring raw = w.substr(q0 + 1, q1 - q0 - 1), un;
            for (size_t i = 0; i < raw.size(); i++) {
                wchar_t c = raw[i];
                if (c == L'\\' && i + 1 < raw.size() && raw[i + 1] == L'\\') i++;
                un += c;
            }
            if (un.find(L"\\steamVRDriver\\huaweiVR") != std::wstring::npos) out.push_back(un);
        }
        pos = q1 + 1;
    }
}
// 从 openvrpaths.vrpath 的单行提取并反转义引号内的目录路径
static std::wstring ExtractQuotedPathFromVrLine(const std::wstring& line) {
    size_t q0 = line.find(L'"');
    if (q0 == std::wstring::npos) return L"";
    size_t q1 = line.find(L'"', q0 + 1);
    if (q1 == std::wstring::npos || q1 <= q0 + 1) return L"";
    std::wstring raw = line.substr(q0 + 1, q1 - q0 - 1);
    std::wstring out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == L'\\' && i + 1 < raw.size() && raw[i + 1] == L'\\') {
            out += L'\\';
            ++i;
        } else {
            out += raw[i];
        }
    }
    return out;
}
// 检查指定外部驱动目录是否包含竞争性的 huaweiVR 驱动（兼容 Steam 商店版 "HUAWEI VR Glass 6DoF Driver" 等任意目录名）
static bool DirHostsHuaweiVrDriver(const std::wstring& dir) {
    if (dir.size() < 4 || dir[1] != L':') return false;
    if (FileExists(dir + L"\\bin\\win64\\driver_huaweiVR.dll")) return true;
    std::wstring mf = dir + L"\\driver.vrdrivermanifest";
    FILE* f = _wfopen(mf.c_str(), L"rb");
    if (!f) return false;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    std::string s(buf, n);
    for (size_t i = 0; i < s.size(); ++i) s[i] = (char)tolower((unsigned char)s[i]);
    return s.find("\"huaweivr\"") != std::string::npos;
}
// 判断某一行是不是旧客户端（HwVRGlassLite / HWlite）的残留驱动登记
static bool IsLegacyClientDriverLine(const std::wstring& line) {
    std::wstring dir = ExtractQuotedPathFromVrLine(line);
    if (dir.empty()) return false;
    std::wstring norm;
    norm.reserve(dir.size());
    for (size_t i = 0; i < dir.size(); i++) {
        wchar_t c = (wchar_t)towlower(dir[i]);
        norm.push_back(c == L'/' ? L'\\' : c);
    }
    while (!norm.empty() && norm.back() == L'\\') norm.pop_back();
    const std::wstring suf1 = L"\\hwvrglasslite\\steamvrdriver\\huaweivr";
    const std::wstring suf2 = L"\\hwlite\\steamvrdriver\\huaweivr";
    if (norm.size() >= suf1.size() && norm.compare(norm.size() - suf1.size(), suf1.size(), suf1) == 0) return true;
    if (norm.size() >= suf2.size() && norm.compare(norm.size() - suf2.size(), suf2.size(), suf2) == 0) return true;
    return false;
}
// 判断某一行是不是"非本程序"的驱动登记（nolo / 官方华为助手 / Steam 6DoF Driver / 任意 huaweiVR 驱动 / 旧版残留路径）
static bool IsForeignDriverLine(const std::wstring& line) {
    if (IsLegacyClientDriverLine(line)) return true;
    std::wstring l;
    for (size_t i = 0; i < line.size(); i++) l += (wchar_t)towlower(line[i]);
    if (l.find(L"huaweivr") != std::wstring::npos
        || l.find(L"huawei vr") != std::wstring::npos
        || l.find(L"vr glass")  != std::wstring::npos
        || l.find(L"6dof driver") != std::wstring::npos
        || l.find(L"nolo")     != std::wstring::npos
        || l.find(L"hwpcvr")   != std::wstring::npos
        || l.find(L"pcvrassistant") != std::wstring::npos) {
        return true;
    }
    std::wstring dir = ExtractQuotedPathFromVrLine(line);
    if (!dir.empty() && DirHostsHuaweiVrDriver(dir)) return true;
    return false;
}
static int RemoveLegacyClientDriverRegs(const std::wstring& keepDir) {
    std::wstring w = ReadOpenVrPathsText();
    if (w.empty()) return 0;
    std::vector<std::wstring> lines;
    size_t start = 0;
    while (start <= w.size()) {
        size_t e = w.find(L'\n', start);
        lines.push_back(w.substr(start, (e == std::wstring::npos ? w.size() : e) - start));
        if (e == std::wstring::npos) break;
        start = e + 1;
    }
    std::wstring keepDrv = keepDir + L"\\steamvrdriver\\huaweivr";
    std::wstring keepNorm;
    for (size_t k = 0; k < keepDrv.size(); k++) {
        wchar_t c = (wchar_t)towlower(keepDrv[k]);
        keepNorm.push_back(c == L'/' ? L'\\' : c);
    }
    while (!keepNorm.empty() && keepNorm.back() == L'\\') keepNorm.pop_back();
    std::vector<std::wstring> keep;
    int removed = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        const std::wstring& L = lines[i];
        std::wstring dir = ExtractQuotedPathFromVrLine(L);
        std::wstring norm;
        for (size_t k = 0; k < dir.size(); k++) {
            wchar_t c = (wchar_t)towlower(dir[k]);
            norm.push_back(c == L'/' ? L'\\' : c);
        }
        while (!norm.empty() && norm.back() == L'\\') norm.pop_back();
        if (!norm.empty() && norm != keepNorm && IsLegacyClientDriverLine(L)) {
            removed++;
            continue;
        }
        keep.push_back(L);
    }
    if (!removed) return 0;
    size_t a = std::wstring::npos, b = std::wstring::npos;
    for (size_t i = 0; i < keep.size(); i++) {
        if (a == std::wstring::npos && keep[i].find(L"\"external_drivers\"") != std::wstring::npos) a = i;
        if (a != std::wstring::npos && keep[i].find(L']') != std::wstring::npos) { b = i; break; }
    }
    if (a != std::wstring::npos && b != std::wstring::npos) {
        std::vector<size_t> elems;
        for (size_t i = a + 1; i < b; i++)
            if (keep[i].find(L'"') != std::wstring::npos) elems.push_back(i);
        for (size_t k = 0; k < elems.size(); k++) {
            std::wstring& s = keep[elems[k]];
            while (!s.empty() && (s.back() == L',' || s.back() == L'\r')) s.pop_back();
            if (k + 1 < elems.size()) s += L',';
        }
    }
    std::wstring outw;
    for (size_t i = 0; i < keep.size(); i++) { outw += keep[i]; if (i + 1 < keep.size()) outw += L'\n'; }
    FILE* o = _wfopen(OpenVrPaths().c_str(), L"wb");
    if (!o) return 0;
    int u8 = WideCharToMultiByte(CP_UTF8, 0, outw.c_str(), (int)outw.size(), NULL, 0, NULL, NULL);
    std::string o8(u8, 0);
    WideCharToMultiByte(CP_UTF8, 0, outw.c_str(), (int)outw.size(), &o8[0], u8, NULL, NULL);
    fwrite(o8.data(), 1, o8.size(), o);
    fclose(o);
    return removed;
}
static int RemoveForeignDriverRegs(const std::wstring& keepDir) {
    std::wstring w = ReadOpenVrPathsText();
    if (w.empty()) return 0;
    std::vector<std::wstring> lines;
    size_t start = 0;
    while (start <= w.size()) {
        size_t e = w.find(L'\n', start);
        lines.push_back(w.substr(start, (e == std::wstring::npos ? w.size() : e) - start));
        if (e == std::wstring::npos) break;
        start = e + 1;
    }
    std::vector<std::wstring> keep;
    int removed = 0;
    std::wstring keepEsc, keepLow, keepEscLow;
    for (size_t k = 0; k < keepDir.size(); k++) {
        if (keepDir[k] == L'\\') keepEsc += L"\\\\"; else keepEsc += keepDir[k];
    }
    for (size_t k = 0; k < keepDir.size(); k++) keepLow += (wchar_t)towlower(keepDir[k]);
    for (size_t k = 0; k < keepEsc.size(); k++) keepEscLow += (wchar_t)towlower(keepEsc[k]);
    for (size_t i = 0; i < lines.size(); i++) {
        const std::wstring& L = lines[i];
        std::wstring lLow;
        for (size_t k = 0; k < L.size(); k++) lLow += (wchar_t)towlower(L[k]);
        bool isOur = (!keepEscLow.empty() && lLow.find(keepEscLow) != std::wstring::npos)
                  || (!keepLow.empty() && lLow.find(keepLow) != std::wstring::npos);
        if (!isOur && IsForeignDriverLine(L)) { removed++; continue; }
        keep.push_back(L);
    }
    if (!removed) return 0;
    size_t a = std::wstring::npos, b = std::wstring::npos;
    for (size_t i = 0; i < keep.size(); i++) {
        if (a == std::wstring::npos && keep[i].find(L"\"external_drivers\"") != std::wstring::npos) a = i;
        if (a != std::wstring::npos && keep[i].find(L']') != std::wstring::npos) { b = i; break; }
    }
    if (a != std::wstring::npos && b != std::wstring::npos) {
        std::vector<size_t> elems;
        for (size_t i = a + 1; i < b; i++)
            if (keep[i].find(L'"') != std::wstring::npos) elems.push_back(i);
        for (size_t k = 0; k < elems.size(); k++) {
            std::wstring& s = keep[elems[k]];
            while (!s.empty() && (s.back() == L',' || s.back() == L'\r')) s.pop_back();
            if (k + 1 < elems.size()) s += L',';
        }
    }
    std::wstring outw;
    for (size_t i = 0; i < keep.size(); i++) { outw += keep[i]; if (i + 1 < keep.size()) outw += L'\n'; }
    FILE* o = _wfopen(OpenVrPaths().c_str(), L"wb");
    if (!o) return 0;
    int u8 = WideCharToMultiByte(CP_UTF8, 0, outw.c_str(), (int)outw.size(), NULL, 0, NULL, NULL);
    std::string o8(u8, 0);
    WideCharToMultiByte(CP_UTF8, 0, outw.c_str(), (int)outw.size(), &o8[0], u8, NULL, NULL);
    fwrite(o8.data(), 1, o8.size(), o);
    fclose(o);
    return removed;
}
static void SaveOfficialDir(const std::wstring& d) {
    if (d.empty()) return;
    FILE* f = _wfopen((ExeDir() + L"\\official_dir.txt").c_str(), L"wb");
    if (!f) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, d.c_str(), -1, NULL, 0, NULL, NULL);
    std::string u8(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, d.c_str(), -1, &u8[0], n, NULL, NULL);
    fwrite(u8.c_str(), 1, u8.size() - 1, f);
    fclose(f);
}
static std::wstring LoadOfficialDir() {
    FILE* f = _wfopen((ExeDir() + L"\\official_dir.txt").c_str(), L"rb");
    if (!f) return L"";
    std::string s; char b[4096]; size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0) s.append(b, n);
    fclose(f);
    if (s.empty()) return L"";
    int wl = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w(wl, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], wl);
    return w;
}
static std::wstring OfficialDir() {
    std::wstring memo = LoadOfficialDir();
    if (!memo.empty() && _wcsicmp(memo.c_str(), BaseDir().c_str()) != 0) return memo;
    std::wstring p = ReadRegStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"Path", L"");
    if (!p.empty() && _wcsicmp(p.c_str(), BaseDir().c_str()) != 0) return p;
    std::vector<std::wstring> dirs; RegisteredDriverDirs(dirs);
    for (size_t i = 0; i < dirs.size(); i++) {
        size_t k = dirs[i].rfind(L"\\steamVRDriver\\huaweiVR");
        if (k == std::wstring::npos) continue;
        std::wstring root = dirs[i].substr(0, k);
        if (_wcsicmp(root.c_str(), BaseDir().c_str()) != 0) return root;
    }
    // 兜底：扫描各固定盘常见官方助手安装目录，防止注册表和 vrpath 覆盖后找不到原厂目录
    wchar_t drives[256] = {0};
    DWORD dn = GetLogicalDriveStringsW(255, drives);
    for (wchar_t* d = drives; dn && *d; d += wcslen(d) + 1) {
        if (GetDriveTypeW(d) != DRIVE_FIXED) continue;
        const wchar_t* subs[] = { L"Program Files\\HwPCVR Assistant", L"Program Files (x86)\\HwPCVR Assistant", L"Program\\HwPCVR Assistant" };
        for (int s = 0; s < 3; s++) {
            std::wstring cand = std::wstring(d) + subs[s];
            if (_wcsicmp(cand.c_str(), BaseDir().c_str()) == 0) continue;
            if (FileExists(cand + L"\\HwPCVRAssistant.exe") ||
                FileExists(cand + L"\\HwPCVRAssistant.exe.disabled") ||
                FileExists(cand + L"\\steamVRDriver\\huaweiVR\\bin\\win64\\driver_huaweiVR.dll")) {
                return cand;
            }
        }
    }
    return L"";
}

// ---------------- 合规运行时提取：从 Steam 6DoF 驱动（优先）或华为官方助手提取原厂驱动 ----------------
static std::wstring FindSteam6DofDriverDir() {
    std::vector<std::wstring> steamRoots;
    auto addRoot = [&](const std::wstring& p) {
        if (p.empty()) return;
        std::wstring s = p;
        for (wchar_t& c : s) if (c == L'/') c = L'\\';
        while (!s.empty() && s.back() == L'\\') s.pop_back();
        if (!s.empty()) steamRoots.push_back(s);
    };
    addRoot(ReadRegStr(HKEY_CURRENT_USER,  L"SOFTWARE\\Valve\\Steam", L"SteamPath", L""));
    addRoot(ReadRegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath", L""));
    addRoot(ReadRegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", L""));

    std::vector<std::wstring> libs = steamRoots;
    for (const auto& sr : steamRoots) {
        std::wstring vdf = sr + L"\\steamapps\\libraryfolders.vdf";
        FILE* f = _wfopen(vdf.c_str(), L"rb");
        if (!f) continue;
        std::string text; char b[4096]; size_t n;
        while ((n = fread(b, 1, sizeof(b), f)) > 0) text.append(b, n);
        fclose(f);
        size_t pos = 0;
        while ((pos = text.find("\"path\"", pos)) != std::string::npos) {
            pos += 6;
            size_t q0 = text.find('"', pos);
            if (q0 == std::string::npos) break;
            size_t q1 = text.find('"', q0 + 1);
            if (q1 == std::string::npos) break;
            std::string raw = text.substr(q0 + 1, q1 - q0 - 1);
            pos = q1 + 1;
            int wl = MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(), NULL, 0);
            std::wstring w(wl, 0);
            if (wl > 0) MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(), &w[0], wl);
            std::wstring unesc;
            for (size_t i = 0; i < w.size(); i++) {
                if (w[i] == L'\\' && i + 1 < w.size() && w[i + 1] == L'\\') { unesc += L'\\'; i++; }
                else if (w[i] == L'/') unesc += L'\\';
                else unesc += w[i];
            }
            while (!unesc.empty() && unesc.back() == L'\\') unesc.pop_back();
            if (!unesc.empty()) libs.push_back(unesc);
        }
    }
    for (const auto& lib : libs) {
        std::wstring base = lib + L"\\steamapps\\common\\HUAWEI VR Glass 6DoF Driver";
        if (FileExists(base + L"\\bin\\win64\\driver_huaweiVR.dll")) return base;
        if (FileExists(base + L"\\huaweiVR\\bin\\win64\\driver_huaweiVR.dll")) return base + L"\\huaweiVR";
        if (FileExists(base + L"\\steamVRDriver\\huaweiVR\\bin\\win64\\driver_huaweiVR.dll")) return base + L"\\steamVRDriver\\huaweiVR";
    }
    return L"";
}

static std::wstring FindOfficialDriverSourceDir(std::wstring* sourceLabel = nullptr) {
    std::wstring steamDrv = FindSteam6DofDriverDir();
    if (!steamDrv.empty()) {
        if (sourceLabel) *sourceLabel = L"Steam 6DoF 驱动";
        return steamDrv;
    }
    std::wstring off = OfficialDir();
    if (!off.empty()) {
        std::wstring d = off + L"\\steamVRDriver\\huaweiVR";
        if (FileExists(d + L"\\bin\\win64\\driver_huaweiVR.dll")) {
            if (sourceLabel) *sourceLabel = L"原厂 PC 助手";
            return d;
        }
    }
    return L"";
}

static void CopyOfficialDriverTree(const std::wstring& srcDir, const std::wstring& dstDir, bool hasRealBackup) {
    SHCreateDirectoryExW(NULL, dstDir.c_str(), NULL);
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW((srcDir + L"\\*").c_str(), &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring s = srcDir + L"\\" + fd.cFileName;
        std::wstring d = dstDir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            // 保留我们自制的磨砂黑 3DoF 手柄模型目录，不被官方覆盖
            if (_wcsicmp(fd.cFileName, L"huawei_controller_3dof") == 0) continue;
            CopyOfficialDriverTree(s, d, hasRealBackup);
        } else {
            // 若已有原厂备份（补丁模式），不覆盖当前代理 driver_huaweiVR.dll
            if (_wcsicmp(fd.cFileName, L"driver_huaweiVR.dll") == 0 && hasRealBackup) continue;
            // 已有同文件时，非 DLL/JSON 可跳过避免覆盖用户姿态文件；若目标不存在则复制
            if (!FileExists(d)) {
                CopyFileW(s.c_str(), d.c_str(), FALSE);
            }
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

static bool EnsureOfficialDriverExtracted(std::wstring* noteOut) {
    std::wstring dstRoot = ExeDir() + L"\\steamVRDriver\\huaweiVR";
    std::wstring dstBin  = dstRoot + L"\\bin\\win64";
    bool hasReal = FileExists(dstBin + L"\\driver_huaweiVR_real.dll");
    bool hasMain = FileExists(dstBin + L"\\driver_huaweiVR.dll");
    bool hasCore = FileExists(dstBin + L"\\Hmd.dll") && FileExists(dstBin + L"\\VR6DOF.dll") && FileExists(dstRoot + L"\\driver.vrdrivermanifest");
    if (hasCore && (hasReal || hasMain)) {
        return true;
    }
    std::wstring srcLabel;
    std::wstring srcRoot = FindOfficialDriverSourceDir(&srcLabel);
    if (srcRoot.empty()) {
        if (noteOut) *noteOut = L"未检测到原厂驱动组件（请先安装 Steam 6DoF 驱动或原厂 PC 助手）。";
        return false;
    }
    CopyOfficialDriverTree(srcRoot, dstRoot, hasReal);
    // 同步备份工厂手柄 JSON 到 pose_factory，供切回原厂时还原
    std::wstring pfDir = ExeDir() + L"\\pose_factory";
    SHCreateDirectoryExW(NULL, pfDir.c_str(), NULL);
    std::wstring srcL = srcRoot + L"\\resources\\rendermodels\\huawei_controller_left\\huawei_controller_left.json";
    std::wstring srcR = srcRoot + L"\\resources\\rendermodels\\huawei_controller_right\\huawei_controller_right.json";
    if (FileExists(srcL) && !FileExists(pfDir + L"\\huawei_controller_left.json"))
        CopyFileW(srcL.c_str(), (pfDir + L"\\huawei_controller_left.json").c_str(), FALSE);
    if (FileExists(srcR) && !FileExists(pfDir + L"\\huawei_controller_right.json"))
        CopyFileW(srcR.c_str(), (pfDir + L"\\huawei_controller_right.json").c_str(), FALSE);

    bool ok = FileExists(dstBin + L"\\Hmd.dll") && (FileExists(dstBin + L"\\driver_huaweiVR.dll") || FileExists(dstBin + L"\\driver_huaweiVR_real.dll"));
    if (noteOut) {
        *noteOut = ok ? (L"已从" + srcLabel + L"提取原厂驱动组件") : L"从官方组件提取驱动文件失败（请检查目录权限）。";
    }
    return ok;
}
static std::wstring AssistantDir() {
    std::wstring p = ReadRegStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"Path", L"");
    if (!p.empty() && (FileExists(p + L"\\HwPCVRAssistant.exe") || FileExists(p + L"\\HwPCVRAssistant.exe.disabled")))
        return p;
    std::wstring o = OfficialDir();
    if (!o.empty() && (FileExists(o + L"\\HwPCVRAssistant.exe") || FileExists(o + L"\\HwPCVRAssistant.exe.disabled")))
        return o;
    return BaseDir();
}
static std::wstring AssistantExePath()      { return AssistantDir() + L"\\HwPCVRAssistant.exe"; }
static std::wstring AssistantExeDisabled()  { return AssistantDir() + L"\\HwPCVRAssistant.exe.disabled"; }
static bool AssistantDisabled()             { return FileExists(AssistantExeDisabled()); }
static bool SetAssistantDisabled(bool dis, std::wstring& msg) {
    if (dis) {
        std::vector<DWORD> pids = FindProcs(L"HwPCVRAssistant.exe");
        for (size_t i = 0; i < pids.size(); i++) {
            HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pids[i]);
            if (h) { TerminateProcess(h, 0); CloseHandle(h); }
        }
        if (!pids.empty()) Sleep(1000);
        if (!FileExists(AssistantExePath())) {
            msg = AssistantDisabled() ? L"原版助手已处于禁用状态（文件已是 .disabled）。"
                                      : L"没找到 HwPCVRAssistant.exe，无法禁用。";
            return AssistantDisabled();
        }
        if (!MoveFileExW(AssistantExePath().c_str(), AssistantExeDisabled().c_str(), MOVEFILE_REPLACE_EXISTING)) {
            msg = Fmt(L"改名失败（错误码 %lu），文件可能被占用。", GetLastError());
            return false;
        }
        msg = L"已禁用原版助手：HwPCVRAssistant.exe → .disabled，驱动再也拉不起它（可随时恢复）。";
        return true;
    }
    if (!FileExists(AssistantExeDisabled())) { msg = L"没有被改名的助手文件，无需恢复。"; return true; }
    if (!MoveFileExW(AssistantExeDisabled().c_str(), AssistantExePath().c_str(), MOVEFILE_REPLACE_EXISTING)) {
        msg = Fmt(L"恢复失败（错误码 %lu）。", GetLastError());
        return false;
    }
    msg = L"已恢复原版助手：文件名已改回 HwPCVRAssistant.exe。";
    return true;
}

// ---------------------------------------------------------------- 震动配置
// ★ 只有三个模式：0=透传(原厂行为) 2=翻译(震动补丁) 3=静音(完全不震)
//   参数（单包时长/续包周期等）已经全部收进 patch\haptic_patch.ini，客户端不再暴露调参。
static const int kModeVal[3] = { 0, 2, 3 };
struct HapticCfg { int mode = 2; };
static HapticCfg ReadIni() {
    HapticCfg c;
    FILE* f = _wfopen(PathIni().c_str(), L"rb");
    if (!f) return c;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == ';' || line[0] == '[' || line[0] == '\n' || line[0] == '\r') continue;
        int v;
        if (sscanf(line, "mode=%d", &v) == 1 && v >= 0 && v <= 3) c.mode = v;
    }
    fclose(f);
    return c;
}
// 只改 mode 行：其余参数以 包内 patch\haptic_patch.ini 为模板（保证与代理版本一致）
static bool WriteIni(int mode, std::wstring& err) {
    std::string text;
    FILE* ft = _wfopen(PathIniSrc().c_str(), L"rb");
    if (ft) { char buf[4096]; size_t n; while ((n = fread(buf, 1, sizeof(buf), ft)) > 0) text.append(buf, n); fclose(ft); }
    if (text.empty()) text = "[patch]\nmode=2\n";
    std::string out; size_t i = 0; bool done = false;
    while (i <= text.size()) {
        size_t e = text.find('\n', i);
        std::string line = text.substr(i, (e == std::string::npos ? text.size() : e) - i);
        if (!done && line.rfind("mode=", 0) == 0) {
            char mb[32]; snprintf(mb, sizeof(mb), "mode=%d", mode);
            line = mb; done = true;
        }
        out += line;
        if (e == std::string::npos) break;
        out += '\n'; i = e + 1;
    }
    if (!done) { char mb[32]; snprintf(mb, sizeof(mb), "mode=%d\n", mode); out += mb; }
    FILE* f = _wfopen(PathIni().c_str(), L"wb");
    if (!f) { err = L"写入失败：目录只读或路径不存在\n" + PathIni(); return false; }
    fwrite(out.data(), 1, out.size(), f);
    fclose(f);
    return true;
}

// ---------------------------------------------------------------- 模式判断 / 切换
enum DrvState { DS_FACTORY, DS_PATCHED, DS_MIXED, DS_BROKEN };
// 姿态修正的两个辅助函数（实现放在 #include "pose.h" 之后，避免依赖顺序）
static void ApplyPoseFix(std::wstring& r);
static void RestorePoseFactory(std::wstring& r);
static std::wstring ModeName4(int m);
static std::wstring DrvPath()   { return DriverDir() + L"\\" + kProxyName; }
static std::wstring RealPath()  { return DriverDir() + L"\\" + kRealName; }

static DrvState GetDrvState(std::wstring* detail = nullptr) {
    bool hasMain = FileExists(DrvPath()), hasReal = FileExists(RealPath());
    std::wstring mainSha = hasMain ? Sha(DrvPath()) : L"";
    bool mainIsOrig = (mainSha == kOriginalSha);
    if (detail) *detail = Fmt(L"main=%s(%s) real=%s", hasMain ? L"有" : L"无", mainSha.c_str(), hasReal ? L"有" : L"无");
    if (hasMain && mainIsOrig && !hasReal) return DS_FACTORY;      // 纯原厂
    if (hasMain && !mainIsOrig && hasReal) return DS_PATCHED;      // 代理 + 原厂备份
    if (!hasMain && hasReal)               return DS_MIXED;        // 缺主体（不完整）
    if (!hasMain && !hasReal)              return DS_BROKEN;       // 都没有
    return DS_MIXED;
}

// 补丁模式持久守护：手动切换到补丁模式后持久生效，持续压住官方客户端并守护 openvrpaths.vrpath 不被官方顶掉；
// 手动切回原厂模式后 GetDrvState() != DS_PATCHED，本函数自动退出不再干涉。
static void EnforcePatchModeGuard(std::wstring* noteOut = nullptr) {
    if (GetDrvState(nullptr) != DS_PATCHED) return;
    std::wstring notes;
    std::wstring off = OfficialDir();
    if (!off.empty()) SaveOfficialDir(off);

    // 1) 压住官方客户端（占住互斥体 + 若官方 EXE 未改名或仍在运行则终止并改名为 .disabled）
    HoldAssistantMutex(true);
    if (FileExists(AssistantExePath()) || AssistantRunning()) {
        std::wstring m;
        if (SetAssistantDisabled(true, m)) {
            notes += m + L"\r\n";
        }
    }

    // 2) 保护 HKCU\SOFTWARE\HuaweiPCVRAssistant\Path 与 openvrpaths.vrpath 不被官方覆盖
    const std::wstring curReg = ReadRegStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"Path", L"");
    if (_wcsicmp(curReg.c_str(), BaseDir().c_str()) != 0) {
        RegWriteStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"Path", BaseDir());
    }
    int nRem = RemoveForeignDriverRegs(BaseDir());
    if (nRem > 0) {
        notes += Fmt(L"已清理 %d 条被官方写回的冲突驱动登记\r\n", nRem);
    }
    if (!DriverRegistered()) {
        std::wstring rm;
        RegisterDriver(false, rm);
        notes += L"已重新登记本客户端驱动到 openvrpaths.vrpath\r\n";
    }
    std::wstring safeNote;
    EnsureSteamVrDriverEnabled(safeNote);
    if (noteOut) *noteOut = notes;
}
static std::wstring DrvStateName(DrvState s) {
    switch (s) {
    case DS_FACTORY: return L"原厂模式（未打补丁）";
    case DS_PATCHED: return L"补丁模式（震动翻译生效）";
    case DS_MIXED:   return L"文件不完整（建议切回原厂后重打）";
    default:         return L"驱动文件缺失！";
    }
}

static bool SwitchToPatch(std::wstring& msg) {
    std::wstring r;
    {
        std::wstring extNote;
        if (!EnsureOfficialDriverExtracted(&extNote)) {
            msg = extNote + L"\n\n请先安装以下任一组件后再切换补丁模式：\n1) Steam「6DoF Driver」（推荐）\n2) 原厂 VR 电脑助手";
            return false;
        }
        if (!extNote.empty()) r += L"  " + extNote + L"\n";
    }
    { std::wstring kr; if (!EnsureSteamVrClosed(msg, kr)) return false; if (!kr.empty()) r += L"已关闭 SteamVR\n" + kr; }
    SteamRestarter sr;
    if (!EnsureDriverUnlocked(msg, sr.on)) return false;
    std::wstring src = PathProxySrc();
    if (!FileExists(src)) { msg = L"缺少补丁文件：\n" + src; return false; }
    std::wstring main = DrvPath(), real = RealPath();
    // 1) 确保原厂 DLL 已备份（且哈希正确）
    if (!FileExists(real)) {
        if (!FileExists(main)) { msg = L"找不到驱动 DLL：\n" + main; return false; }
        bool ok = false; std::wstring h = Sha(main, &ok);
        if (!ok || h != kOriginalSha) {
            msg = L"当前 DLL 不是原厂文件，拒绝操作（哈希不一致）：\n" + h +
                  L"\n请先用原厂安装包装回驱动。";
            return false;
        }
        if (!Rename(main, real)) { msg = SteamHoldsDriver() ? L"驱动 DLL 正被 Steam 占用：请完全退出 Steam（托盘右键→退出）后再切换。" : L"备份原厂 DLL 失败（可能被占用，先关 SteamVR）"; return false; }
        r += L"  已备份原厂 DLL → driver_huaweiVR_real.dll\n";
    }
    // 2) 放入代理
    if (!CopyTo(src, main)) { msg = SteamHoldsDriver() ? L"驱动 DLL 正被 Steam 占用：请完全退出 Steam（托盘右键→退出）后再切换。" : L"写入代理 DLL 失败（文件被占用？先关 SteamVR）"; return false; }
    r += L"  已安装代理 DLL\n";
    // 3) 配置（强制启用震动翻译模式；房间设置修复与手柄姿态修正都由 compat_fixes + 渲染模型完成）
    if (FileExists(PathIniSrc())) {
        CopyTo(PathIniSrc(), PathIni());
    }
    if (FileExists(PathCamIniSrc())) {
        if (CopyTo(PathCamIniSrc(), PathCamIni())) {
            r += L"  已同步透视标定配置（cam_patch.ini）\n";
        }
    }
    {
        std::wstring e2;
        WriteIni(2, e2);       // 默认强制震动翻译模式
        r += L"  已启用震动翻译模式（haptic_patch.ini）\n";
    }
    ApplyPoseFix(r);        // 手柄姿态修正（默认启用）
    // 3.2) 打补丁 = 持久禁用原版助手（改名 + 占住互斥体），手动切回原厂或卸载时恢复
    {
        std::wstring m; SetAssistantDisabled(true, m); HoldAssistantMutex(true);
        r += L"  " + m + L"\n";
    }
    // 3.3) 驱动/助手持久走本客户端自己的目录；其它同名驱动登记清掉
    {
        std::wstring off = OfficialDir();
        SaveOfficialDir(off);
        RegWriteStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"Path", BaseDir());
        {
            std::wstring gpuNote;
            ApplyGpuVrMode(false, gpuNote);
            if (!HasNvidiaDriver()) r += L"  " + gpuNote + L"\n";
        }
        std::wstring rm; RegisterDriver(false, rm);
        int n = RemoveForeignDriverRegs(BaseDir());
        if (n) r += Fmt(L"  已清理 %d 条非本目录的 huaweiVR 驱动登记\n", n);
        r += L"  驱动登记已持久指向本客户端目录\n";
    }
    // 4) 校验
    bool ok1 = false, ok2 = false;
    std::wstring hr = Sha(real, &ok1), hm = Sha(main, &ok2);
    if (!ok1 || hr != kOriginalSha) { msg = L"校验失败：备份的原厂 DLL 哈希不对！\n" + r; return false; }
    r += L"  校验通过：原厂备份哈希与厂商清单一致\n";
    msg = L"已切到【补丁模式】（持久生效）：\n" + r + L"\n重启 SteamVR 生效。";
    return true;
}

static bool SwitchToFactory(std::wstring& msg) {
    std::wstring r;
    { std::wstring kr; if (!EnsureSteamVrClosed(msg, kr)) return false; if (!kr.empty()) r += L"已关闭 SteamVR\n" + kr; }
    SteamRestarter sr;
    if (!EnsureDriverUnlocked(msg, sr.on)) return false;
    std::wstring main = DrvPath(), real = RealPath();
    if (!FileExists(real)) {
        if (FileExists(main) && Sha(main) == kOriginalSha) { msg = L"当前已是原厂模式，无需切换"; return true; }
        msg = L"找不到原厂备份 driver_huaweiVR_real.dll，无法还原。\n请用原厂安装包重装驱动。";
        return false;
    }
    // 校验备份确实是原厂
    bool ok = false; std::wstring hr = Sha(real, &ok);
    if (!ok || hr != kOriginalSha) { msg = L"备份文件哈希与厂商清单不一致，拒绝还原：\n" + hr; return false; }
    // 删代理 → 还原原名
    if (FileExists(main)) {
        std::wstring hm = Sha(main);
        if (hm == kOriginalSha) { msg = L"当前已是原厂模式，无需切换"; return true; }
        if (!DelFile(main)) { msg = SteamHoldsDriver() ? L"驱动 DLL 正被 Steam 占用：请完全退出 Steam（托盘右键→退出）后再切换。" : L"删除代理 DLL 失败（被占用？先关 SteamVR）"; return false; }
        r += L"  已删除代理 DLL\n";
    }
    if (!Rename(real, main)) { msg = SteamHoldsDriver() ? L"驱动 DLL 正被 Steam 占用：请完全退出 Steam（托盘右键→退出）后再切换。" : L"还原原厂 DLL 失败"; return false; }
    r += L"  已还原 driver_huaweiVR.dll（原厂）\n";
    DelFile(PathIni());
    r += L"  已移除 haptic_patch.ini\n";
    RestorePoseFactory(r);  // 还原手柄渲染模型（若包内备有工厂原件）
    { std::wstring m; SetAssistantDisabled(false, m); HoldAssistantMutex(false); r += L"  " + m + L"\n"; }
    // 4) 驱动/助手切回官方目录；没有官方安装就用本目录里的原厂文件
    {
        std::wstring off = OfficialDir();
        bool offDrv = !off.empty() && FileExists(off + L"\\steamVRDriver\\huaweiVR\\bin\\win64\\driver_huaweiVR.dll");
        RegWriteStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"Path", offDrv ? off : BaseDir());
        if (offDrv) {
            std::wstring rr;
            VrPathRegRun(SteamVRDir(), off + L"\\steamVRDriver\\huaweiVR", L"adddriver", rr);
            RemoveForeignDriverRegs(off);
            r += L"  驱动登记已切回官方目录（本客户端目录已注销）\n";
        } else {
            std::wstring rm; RegisterDriver(false, rm);
            r += L"  未检测到官方安装，继续使用本目录里的原厂驱动\n";
        }
    }
    if (Sha(main) != kOriginalSha) { msg = L"还原后哈希校验不一致，请重装驱动！\n" + r; return false; }
    r += L"  校验通过：哈希与厂商清单一致\n";
    msg = L"已切回【原厂模式】（原版助手可正常使用）：\n" + r;
    return true;
}

// ---------------------------------------------------------------- 状态汇总
static int DriverDirectModeFromLog() {
    std::wstring p = SteamVrLogDir() + L"\\vrserver.txt";
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return -1;
    std::string s; char b[8192]; size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0) s.append(b, n);
    fclose(f);
    const std::string tag = "huaweiVR: DirectMode :";
    size_t pos = s.rfind(tag);
    if (pos == std::string::npos) return -1;
    size_t i = pos + tag.size();
    while (i < s.size() && (s[i] < '0' || s[i] > '9')) i++;
    if (i >= s.size()) return -1;
    return s[i] - '0';
}
static std::wstring ModeName4(int m);
static std::wstring HintText() {
    if (GetDrvState() == DS_PATCHED)
        return L"当前为补丁模式：安装时已对原厂助手 EXE 做了重命名。要进入原厂模式，请在「高级设置」里切换。";
    return L"当前为原厂驱动：请关闭 lite，用原厂助手启动。要进入补丁模式，请在「高级设置」里切换。";
}
static bool OpenXrRunning();
static std::wstring OpenXrFindHuaweiDir();
static std::wstring StatusText() {
    bool svr = SteamVrRunning();
    bool oxr = OpenXrRunning();
    bool dmRun = !FindProcs(L"DesktopMode.exe").empty() || !FindProcs(L"HwVRDesktop.exe").empty();
    std::wstring svrPid;
    for (DWORD pid : FindProcs(L"vrserver.exe")) svrPid += Fmt(L"%lu ", pid);
    bool hmdExt = HvFindGlassesDisplay();
    bool hmd = HasHmdDisplay();
    bool cv10 = HasCv10UsbDevice();
    bool dongle = Has6DofDevice();
    arglasses::DeviceInfo arInfo{};
    bool arAct = HvIsArGlassesActive(&arInfo);
    HwVrCtrlTelemetry tel{};
    bool hasTel = HwVrCtrlTelemetryRead(&tel, 4000ULL);
    bool hmdPresent = hmdExt || hmd || cv10 || dongle || hasTel;

    std::wstring s;
    if (arAct) {
        arglasses::DisplayInfo adi = arglasses::FindDisplay();
        const wchar_t* arMode = adi.found
            ? (adi.is3D ? L"3840×1080 3D 模式" : L"1920×1080 2D 模式")
            : L"未检测到显示器输出";
        const wchar_t* arName = (arInfo.displayNameW && arInfo.displayNameW[0]) ? arInfo.displayNameW : L"AR 眼镜";
        s += Fmt(L"AR 眼镜              : %s (AR 3DoF) ✓\r\n", arName);
        s += Fmt(L"显示模式             : %s\r\n", arMode);
        s += L"当前模式             : 3DoF 模式\r\n";
    } else {
        const wchar_t* vrState = hmdExt
            ? L"HUAWEI VR Glass (CV10)（扩展模式） ✓"
            : (hmdPresent ? L"HUAWEI VR Glass (CV10)（直连模式） ✓" : L"未连接");
        s += Fmt(L"VR 头显              : %s\r\n", vrState);
        const wchar_t* trackMode = dongle ? L"6DoF 模式" : (hmdPresent ? L"3DoF 模式" : L"未就绪（请连接眼镜）");
        s += Fmt(L"当前模式             : %s\r\n", trackMode);
    }

    // 3DOF 手柄 (CF20 蓝牙手柄) 实时状态与电量
    std::wstring cfStr;
    if (hasTel && tel.cf20Conn) {
        cfStr = (tel.cf20Bat > 0) ? Fmt(L"已连接 ✓ ｜ 电量 %u%%", (unsigned)tel.cf20Bat)
                                  : L"已连接 ✓ ｜ 电量 读取中";
    } else if (svr || dmRun || oxr) {
        cfStr = L"未连接（按手柄任意键唤醒）";
    } else {
        cfStr = L"未连接（启动桌面/VR 模式自动连接）";
    }
    s += Fmt(L"3DOF 手柄            : %s\r\n", cfStr.c_str());

    if (dongle) {
        auto fmt6 = [&](uint8_t conn, uint8_t bat) -> std::wstring {
            if (hasTel) {
                if (!conn) return L"离线";
                return (bat > 0) ? Fmt(L"在线 ✓ ｜ 电量 %u%%", (unsigned)bat) : L"在线 ✓ ｜ 电量 —";
            }
            return L"在线 ｜ 电量 —（启动桌面/VR 读取）";
        };
        s += Fmt(L"6DOF 左/右手柄       : 左 %s  /  右 %s\r\n",
                 fmt6(tel.left6Conn, tel.left6Bat).c_str(),
                 fmt6(tel.right6Conn, tel.right6Bat).c_str());
    }
    std::wstring vrRunStr = svr ? (L"SteamVR 运行中 ✓ " + svrPid)
                          : (oxr ? L"OnlyLix的OpenXR 运行中 ✓" : L"未运行");
    s += Fmt(L"VR 模式              : %s\r\n", vrRunStr.c_str());
    return s;
}
static std::wstring ModeName4(int m) {
    switch (m) { case 0: return L"透传（等于没补丁）"; case 1: return L"只记录"; case 2: return L"翻译（推荐）"; default: return L"完全不震"; }
}

// ---------------------------------------------------------------- 输出（CLI）
static FILE* g_out = NULL;
static std::string ToUtf8(const std::wstring& s) {
    std::string u; u.reserve(s.size() * 3);
    for (wchar_t wc : s) {           // 转 UTF-8
        unsigned c = (unsigned)wc;
        if (c < 0x80) u += (char)c;
        else if (c < 0x800) { u += (char)(0xC0 | (c >> 6)); u += (char)(0x80 | (c & 0x3F)); }
        else { u += (char)(0xE0 | (c >> 12)); u += (char)(0x80 | ((c >> 6) & 0x3F)); u += (char)(0x80 | (c & 0x3F)); }
    }
    return u;
}
static void Out(const std::wstring& s) {
    if (g_out) { fputs(ToUtf8(s).c_str(), g_out); fflush(g_out); }
}
static void WriteFileUtf8(const std::wstring& path, const std::wstring& text) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    std::string u = ToUtf8(text);
    fwrite(u.data(), 1, u.size(), f);
    fclose(f);
}

// ---------------------------------------------------------------- GUI
#define IDC_STATUS       1001
#define IDC_MSG          1002
#define IDC_REFRESH      1010
#define IDC_START        1011
#define IDC_STOP         1012
#define IDC_TOPATCH      1013
#define IDC_TOFACT       1014
#define IDC_OPENLOG      1015
#define IDC_OPENDIR      1016
#define IDC_ADV_SWITCH   1036
#define IDC_ADV_POSE     1037
#define IDC_ADV_LOG      1038
#define IDC_ADV_DIR      1039
#define IDC_MAIN_SWITCH  1040
#define IDC_DESKTOP      1041
#define IDC_DESKTOP_PANEL 1042
#define IDC_AUTOSTART_DESK 1043
#define IDC_AUTOSTART_BOOT 1044
#define IDC_TRAY_SHOW    1045
#define IDC_TRAY_EXIT    1046
#define IDC_NAV_HOME     1050
#define IDC_NAV_DESK     1051
#define IDC_NAV_DEV      1052
#define IDC_NAV_SET      1053
#define IDC_THEME_AUTO   1070
#define IDC_THEME_LIGHT  1071
#define IDC_THEME_DARK   1072
#define IDC_ADV_VRMODE   1073
#define IDC_DEV_LOG      1074
#define IDC_DEV_HINT     1075
#define IDC_ABOUT_EDIT   1076
#define IDC_CAP_VIEW     1080
#define IDC_CAP_ASPECT   1081
#define IDC_CAP_QUAL     1082
#define IDC_CAP_DIR      1083
#define IDC_CAP_BROWSE   1084
#define IDC_CAP_OPEN     1085
#define IDC_CAP_SHOT     1086
#define IDC_CAP_REC      1087
#define IDC_CAP_HINT     1088
#define IDC_CAP_LBL_VIEW 1090
#define IDC_CAP_LBL_ASP  1091
#define IDC_CAP_LBL_QUAL 1092
#define IDC_CAP_LBL_DIR  1093
#define IDC_AMDVR_LBL    1094
#define IDC_AMDVR_MODE   1095
#define IDC_CAP_AUDIO    1096
#define IDC_CAP_LBL_AUD  1097
#define IDC_OXR_LBL      1098
#define IDC_OXR_MODE     1099
#define IDC_OXR_3DOF     1100
#define IDC_UPD_CHECK    1101
#define IDC_UPD_GITHUB   1102
#define IDC_UPD_STATUS   1103
#define IDC_DEV_VRLAUNCH_LBL  1105
#define IDC_DEV_VRLAUNCH_MODE 1106
#define IDC_KEEP_DESK_DISC    1107
#define WM_TRAYICON      (WM_APP + 77)
#ifndef WM_DPICHANGED
#define WM_DPICHANGED    0x02E0
#endif
#define IDC_TIMER        1
#define IDC_TIMER_DP     2

static float g_uiScale = 1.0f;
static inline int S(int px) {
    return (int)(px * g_uiScale + (px >= 0 ? 0.5f : -0.5f));
}
static inline int NavW() { return S(172); }

static void UpdateUiScale(HWND h = NULL) {
    UINT dpi = 96;
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
        typedef UINT (WINAPI *PFN_GetDpiForSystem)(void);
        if (h) {
            auto fnW = (PFN_GetDpiForWindow)GetProcAddress(u32, "GetDpiForWindow");
            if (fnW) { UINT d = fnW(h); if (d >= 72 && d <= 480) dpi = d; }
        } else {
            auto fnS = (PFN_GetDpiForSystem)GetProcAddress(u32, "GetDpiForSystem");
            if (fnS) { UINT d = fnS(); if (d >= 72 && d <= 480) dpi = d; }
        }
    }
    if (dpi == 96) {
        HDC dc = GetDC(h);
        if (dc) {
            int lx = GetDeviceCaps(dc, LOGPIXELSX);
            if (lx >= 72 && lx <= 480) dpi = (UINT)lx;
            ReleaseDC(h, dc);
        }
    }
    float dpiScale = (float)dpi / 96.0f;

    RECT rcWork = { 0, 0, 1920, 1080 };
    HMONITOR hm = h ? MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST)
                    : MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
    if (hm && GetMonitorInfoW(hm, &mi)) {
        rcWork = mi.rcWork;
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &rcWork, 0);
    }
    int workH = rcWork.bottom - rcWork.top;
    float sc = dpiScale;
    if (workH >= 1350) {
        float resScale = (float)workH / 1080.0f;
        if (resScale > 1.45f) resScale = 1.45f;
        if (resScale > sc) sc = resScale;
    }
    if (sc < 1.0f) sc = 1.0f;
    if (sc > 2.25f) sc = 2.25f;
    g_uiScale = sc;
}

static int  g_curPage = 0;   // 0=首页 1=桌面投屏 2=设备与驱动 3=设置与关于
static HWND g_navBtns[4] = {0};
static HWND g_hStatus = NULL, g_hMsg = NULL;
static HWND g_btnRefresh = NULL, g_btnStart = NULL, g_btnDesktop = NULL;
static HWND g_mainSwitch = NULL;
static HWND g_capLblView = NULL, g_capLblAsp = NULL, g_capLblQual = NULL, g_capLblDir = NULL, g_capLblAud = NULL;
static HWND g_cbCapView = NULL, g_cbCapAspect = NULL, g_cbCapQual = NULL, g_cbCapAudio = NULL;
static HWND g_edCapDir = NULL, g_btnCapBrowse = NULL, g_btnCapOpen = NULL;
static HWND g_btnCapShot = NULL, g_btnCapRec = NULL, g_capHint = NULL;
static bool g_homeRecOn = false;
static std::wstring g_homeLastCapFile;
static HWND g_chkAutoDesk = NULL, g_chkAutoBoot = NULL, g_chkKeepDeskDisc = NULL;
static HWND g_lblAmdVr = NULL, g_cbAmdVr = NULL;
static HWND g_lblVrLaunch = NULL, g_cbVrLaunch = NULL;
static HWND g_lblOxr = NULL, g_cbOxrMode = NULL, g_chkOxr3Dof = NULL;
static HWND g_devHint = NULL, g_devLog = NULL;
#define IDC_ADV_DIAG     1091
#define IDC_ADV_OXR      1092
static HWND g_btnVrMode = NULL, g_btnCf20Pair = NULL, g_btnPose = NULL, g_btnDiag = NULL, g_btnOxr = NULL;
static bool g_cachedSvr = false, g_cachedOxr = false, g_cachedDesk = false;
static bool g_prevDeskRunning = false;
static bool g_prevGlassesConn = false;
static bool g_deskManualStopped = false;
static ULONGLONG g_runStateTick = 0;
static bool g_pageInited = false;
static HWND g_btnCheckUpd = NULL, g_btnGithubLog = NULL, g_lblUpdStatus = NULL;
static HWND g_aboutEdit = NULL;
static bool g_trayAdded = false;
static bool g_startInTray = false;
static void TrayAdd(HWND h, bool add) {
    static NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = h;
    nid.uID = 1;
    if (add) {
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = WM_TRAYICON;
        nid.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1));
        if (!nid.hIcon) nid.hIcon = LoadIconW(NULL, IDI_APPLICATION);
        wcscpy(nid.szTip, L"XGlassDesktop");
        g_trayAdded = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    } else if (g_trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &nid);
        g_trayAdded = false;
    }
}
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static void SetBootAutostart(bool on) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    if (on) {
        std::wstring cmd = L"\"" + ExeDir() + L"\\XGlassDesktop.exe\" --tray";
        RegSetValueExW(k, L"XGlassDesktop", 0, REG_SZ, (const BYTE*)cmd.c_str(),
                       (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
        RegDeleteValueW(k, L"HWlite");
        RegDeleteValueW(k, L"HwVRGlassLite");
    } else {
        RegDeleteValueW(k, L"XGlassDesktop");
        RegDeleteValueW(k, L"HWlite");
        RegDeleteValueW(k, L"HwVRGlassLite");
    }
    RegCloseKey(k);
}
static bool GetBootAutostart() {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    bool on = (RegQueryValueExW(k, L"XGlassDesktop", NULL, NULL, NULL, NULL) == ERROR_SUCCESS) ||
              (RegQueryValueExW(k, L"HWlite", NULL, NULL, NULL, NULL) == ERROR_SUCCESS) ||
              (RegQueryValueExW(k, L"HwVRGlassLite", NULL, NULL, NULL, NULL) == ERROR_SUCCESS);
    RegCloseKey(k);
    return on;
}
static std::wstring ClientIni() { return ExeDir() + L"\\XGlassDesktop.ini"; }
// 兼容迁移旧版 HwVRGlassLite.ini（及更早无分隔符误写文件）至 XGlassDesktop.ini，保留全部已有设置
static void MigrateLegacyIni() {
    std::wstring good = ClientIni();
    if (FileExists(good)) return;
    std::wstring legacy = ExeDir() + L"\\HwVRGlassLite.ini";
    if (FileExists(legacy)) {
        if (!MoveFileExW(legacy.c_str(), good.c_str(), MOVEFILE_COPY_ALLOWED)) {
            CopyFileW(legacy.c_str(), good.c_str(), TRUE);
        }
        return;
    }
    std::wstring bad = ExeDir() + L"HwVRGlassLite.ini";
    if (FileExists(bad)) CopyFileW(bad.c_str(), good.c_str(), TRUE);
}
// 将指向旧 HwVRGlassLite.exe 的 .lnk 快捷方式目标更新为当前目录的 XGlassDesktop.exe
static void RetargetShortcutIfLegacy(const std::wstring& lnkPath) {
    DWORD attr = GetFileAttributesW(lnkPath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) return;
    IShellLinkW* psl = NULL;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&psl)) || !psl)
        return;
    IPersistFile* ppf = NULL;
    if (SUCCEEDED(psl->QueryInterface(IID_IPersistFile, (void**)&ppf)) && ppf) {
        if (SUCCEEDED(ppf->Load(lnkPath.c_str(), STGM_READWRITE))) {
            wchar_t curTarget[MAX_PATH] = {0};
            if (SUCCEEDED(psl->GetPath(curTarget, MAX_PATH, NULL, 0)) && curTarget[0]) {
                std::wstring low = curTarget;
                for (size_t i = 0; i < low.size(); i++) low[i] = (wchar_t)towlower(low[i]);
                const std::wstring oldExe = L"hwvrglasslite.exe";
                if (low.size() >= oldExe.size() &&
                    low.compare(low.size() - oldExe.size(), oldExe.size(), oldExe) == 0) {
                    std::wstring newExe = ExeDir() + L"\\XGlassDesktop.exe";
                    if (FileExists(newExe)) {
                        psl->SetPath(newExe.c_str());
                        psl->SetWorkingDirectory(ExeDir().c_str());
                        ppf->Save(lnkPath.c_str(), TRUE);
                    }
                }
            }
        }
        ppf->Release();
    }
    psl->Release();
}
// 幂等迁移旧品牌注册表项、卸载显示名与开始菜单/桌面快捷方式至 XGlassDesktop（不触碰硬件驱动兼容键）
static void MigrateLegacyShortcutFile(const std::wstring& oldPath, const std::wstring& newPath, bool retargetExe = false) {
    DWORD aOld = GetFileAttributesW(oldPath.c_str());
    if (aOld != INVALID_FILE_ATTRIBUTES && !(aOld & FILE_ATTRIBUTE_DIRECTORY)) {
        DWORD aNew = GetFileAttributesW(newPath.c_str());
        if (aNew == INVALID_FILE_ATTRIBUTES) {
            MoveFileExW(oldPath.c_str(), newPath.c_str(), 0);
        } else {
            DeleteFileW(oldPath.c_str());
        }
    }
    if (retargetExe) RetargetShortcutIfLegacy(newPath);
}
static void MigrateLegacyBrandNames() {
    auto copyRegValues = [](HKEY hOld, HKEY hNew, bool overwrite) {
        DWORD maxNameLen = 0, maxDataLen = 0;
        RegQueryInfoKeyW(hOld, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &maxNameLen, &maxDataLen, NULL, NULL);
        std::vector<wchar_t> nameBuf((maxNameLen < 256 ? 256 : maxNameLen) + 2);
        std::vector<BYTE> dataBuf((maxDataLen < 4096 ? 4096 : maxDataLen) + 4);
        for (DWORD idx = 0; ; idx++) {
            DWORD nLen = (DWORD)nameBuf.size(), type = 0, dLen = (DWORD)dataBuf.size();
            if (RegEnumValueW(hOld, idx, nameBuf.data(), &nLen, NULL, &type, dataBuf.data(), &dLen) != ERROR_SUCCESS) break;
            if (overwrite || RegQueryValueExW(hNew, nameBuf.data(), NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
                RegSetValueExW(hNew, nameBuf.data(), 0, type, dataBuf.data(), dLen);
            }
        }
    };
    // 1) HKCU\Software\{HWlite, HwVRGlassLite} -> HKCU\Software\XGlassDesktop
    {
        const wchar_t* oldKeys[2] = { L"Software\\HWlite", L"Software\\HwVRGlassLite" };
        for (int ki = 0; ki < 2; ki++) {
            HKEY hOld = NULL;
            if (RegOpenKeyExW(HKEY_CURRENT_USER, oldKeys[ki], 0, KEY_READ, &hOld) == ERROR_SUCCESS) {
                HKEY hNew = NULL;
                if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\XGlassDesktop", 0, NULL, 0,
                                    KEY_SET_VALUE | KEY_QUERY_VALUE, NULL, &hNew, NULL) == ERROR_SUCCESS) {
                    copyRegValues(hOld, hNew, false);
                    RegCloseKey(hNew);
                    RegCloseKey(hOld);
                    hOld = NULL;
                    RegDeleteTreeW(HKEY_CURRENT_USER, oldKeys[ki]);
                }
                if (hOld) RegCloseKey(hOld);
            }
        }
    }
    // 2) HKCU\...\Run: {HWlite, HwVRGlassLite} -> XGlassDesktop ("<ExeDir>\XGlassDesktop.exe" --tray)
    {
        HKEY k = NULL;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
            bool hadLegacy = (RegQueryValueExW(k, L"HWlite", NULL, NULL, NULL, NULL) == ERROR_SUCCESS) ||
                             (RegQueryValueExW(k, L"HwVRGlassLite", NULL, NULL, NULL, NULL) == ERROR_SUCCESS);
            if (hadLegacy) {
                if (RegQueryValueExW(k, L"XGlassDesktop", NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
                    std::wstring cmd = L"\"" + ExeDir() + L"\\XGlassDesktop.exe\" --tray";
                    RegSetValueExW(k, L"XGlassDesktop", 0, REG_SZ, (const BYTE*)cmd.c_str(),
                                   (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
                }
                RegDeleteValueW(k, L"HWlite");
                RegDeleteValueW(k, L"HwVRGlassLite");
            }
            RegCloseKey(k);
        }
    }
    // 3) HKLM\SOFTWARE\{HWlite, HwVRGlassLite}（含 WOW6432Node）-> HKLM\SOFTWARE\XGlassDesktop
    {
        const wchar_t* oldNames[2] = { L"HWlite", L"HwVRGlassLite" };
        const REGSAM views[2] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY };
        for (int ni = 0; ni < 2; ni++) {
            std::wstring oldPath = std::wstring(L"SOFTWARE\\") + oldNames[ni];
            for (int vi = 0; vi < 2; vi++) {
                HKEY hOld = NULL;
                if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, oldPath.c_str(), 0, KEY_READ | views[vi], &hOld) == ERROR_SUCCESS) {
                    HKEY hNew = NULL;
                    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\XGlassDesktop", 0, NULL, 0,
                                        KEY_SET_VALUE | KEY_QUERY_VALUE | KEY_WOW64_64KEY, NULL, &hNew, NULL) == ERROR_SUCCESS) {
                        copyRegValues(hOld, hNew, false);
                        RegCloseKey(hNew);
                        RegCloseKey(hOld);
                        hOld = NULL;
                        HKEY hSoft = NULL;
                        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0,
                                          DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | views[vi], &hSoft) == ERROR_SUCCESS) {
                            RegDeleteTreeW(hSoft, oldNames[ni]);
                            RegCloseKey(hSoft);
                        }
                    }
                    if (hOld) RegCloseKey(hOld);
                }
            }
        }
    }
    // 4) 卸载注册表键名与键值完整迁移（{...HWVRGLASSLITE}_is1 / {...HWLITE}_is1 -> {...XGLASSDESKTOP}_is1）
    {
        const wchar_t* uninstRoot = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
        const wchar_t* oldKeys[2] = {
            L"{8F3A21C4-6D2B-4E77-9B1C-HWLITE}_is1",
            L"{8F3A21C4-6D2B-4E77-9B1C-HWVRGLASSLITE}_is1"
        };
        const wchar_t* newKeyName = L"{8F3A21C4-6D2B-4E77-9B1C-XGLASSDESKTOP}_is1";
        std::wstring newSub = std::wstring(uninstRoot) + L"\\" + newKeyName;
        const std::wstring newDisp = L"XGlassDesktop VR / AR 客户端 1.6.5";
        const std::wstring newIconGrp = L"XGlassDesktop";
        const REGSAM views[2] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY };
        for (int ki = 0; ki < 2; ki++) {
            std::wstring oldSub = std::wstring(uninstRoot) + L"\\" + oldKeys[ki];
            for (int vi = 0; vi < 2; vi++) {
                HKEY hOld = NULL;
                if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, oldSub.c_str(), 0, KEY_READ | views[vi], &hOld) == ERROR_SUCCESS) {
                    HKEY hNew = NULL;
                    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, newSub.c_str(), 0, NULL, 0,
                                        KEY_QUERY_VALUE | KEY_SET_VALUE | views[vi], NULL, &hNew, NULL) == ERROR_SUCCESS) {
                        copyRegValues(hOld, hNew, false);
                        RegSetValueExW(hNew, L"Inno Setup: Icon Group", 0, REG_SZ, (const BYTE*)newIconGrp.c_str(),
                                       (DWORD)((newIconGrp.size() + 1) * sizeof(wchar_t)));
                        RegSetValueExW(hNew, L"DisplayName", 0, REG_SZ, (const BYTE*)newDisp.c_str(),
                                       (DWORD)((newDisp.size() + 1) * sizeof(wchar_t)));
                        RegCloseKey(hNew);
                        RegCloseKey(hOld);
                        hOld = NULL;
                        HKEY hParent = NULL;
                        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, uninstRoot, 0,
                                          DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | views[vi], &hParent) == ERROR_SUCCESS) {
                            RegDeleteTreeW(hParent, oldKeys[ki]);
                            RegCloseKey(hParent);
                        }
                    }
                    if (hOld) RegCloseKey(hOld);
                }
            }
        }
    }
    // 4b) MuiCache 显示名更新与旧安装包残留清理
    {
        auto toLowerW = [](const std::wstring& s) {
            std::wstring r = s;
            for (size_t i = 0; i < r.size(); i++) r[i] = (wchar_t)towlower(r[i]);
            return r;
        };
        HKEY hMui = NULL;
        if (RegOpenKeyExW(HKEY_CURRENT_USER,
                          L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell\\MuiCache",
                          0, KEY_QUERY_VALUE | KEY_SET_VALUE, &hMui) == ERROR_SUCCESS) {
            DWORD maxNameLen = 0;
            RegQueryInfoKeyW(hMui, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &maxNameLen, NULL, NULL, NULL);
            std::vector<wchar_t> nameBuf((maxNameLen < 512 ? 512 : maxNameLen) + 2);
            std::vector<std::wstring> toUpdate;
            std::vector<std::wstring> toDelete;
            const std::wstring sufOld = L"hwvrglasslite.exe.friendlyappname";
            const std::wstring sufNew = L"xglassdesktop.exe.friendlyappname";
            for (DWORD idx = 0; ; idx++) {
                DWORD nLen = (DWORD)nameBuf.size(), type = 0;
                if (RegEnumValueW(hMui, idx, nameBuf.data(), &nLen, NULL, &type, NULL, NULL) != ERROR_SUCCESS) break;
                std::wstring orig(nameBuf.data(), nLen);
                std::wstring low = toLowerW(orig);
                if (low.find(L"hwvrglasslite-setup-") != std::wstring::npos ||
                    low.find(L"hwlite-setup-") != std::wstring::npos) {
                    toDelete.push_back(orig);
                } else if ((low.size() >= sufOld.size() && low.compare(low.size() - sufOld.size(), sufOld.size(), sufOld) == 0) ||
                           (low.size() >= sufNew.size() && low.compare(low.size() - sufNew.size(), sufNew.size(), sufNew) == 0)) {
                    toUpdate.push_back(orig);
                }
            }
            const std::wstring appName = L"XGlassDesktop";
            for (size_t i = 0; i < toUpdate.size(); i++) {
                RegSetValueExW(hMui, toUpdate[i].c_str(), 0, REG_SZ, (const BYTE*)appName.c_str(),
                               (DWORD)((appName.size() + 1) * sizeof(wchar_t)));
            }
            for (size_t i = 0; i < toDelete.size(); i++) {
                RegDeleteValueW(hMui, toDelete[i].c_str());
            }
            RegCloseKey(hMui);
        }
        // 4c) Start Menu 历史缓存清理（HKCU\...\UFH\SHC）
        HKEY hShc = NULL;
        if (RegOpenKeyExW(HKEY_CURRENT_USER,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\UFH\\SHC",
                          0, KEY_QUERY_VALUE | KEY_SET_VALUE, &hShc) == ERROR_SUCCESS) {
            DWORD maxNameLen = 0, maxDataLen = 0;
            RegQueryInfoKeyW(hShc, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &maxNameLen, &maxDataLen, NULL, NULL);
            std::vector<wchar_t> nameBuf((maxNameLen < 256 ? 256 : maxNameLen) + 2);
            std::vector<BYTE> dataBuf((maxDataLen < 4096 ? 4096 : maxDataLen) + 4);
            std::vector<std::wstring> toDelete;
            for (DWORD idx = 0; ; idx++) {
                DWORD nLen = (DWORD)nameBuf.size(), type = 0, dLen = (DWORD)dataBuf.size();
                if (RegEnumValueW(hShc, idx, nameBuf.data(), &nLen, NULL, &type, dataBuf.data(), &dLen) != ERROR_SUCCESS) break;
                if ((type == REG_MULTI_SZ || type == REG_SZ || type == REG_EXPAND_SZ) && dLen >= sizeof(wchar_t)) {
                    size_t wc = dLen / sizeof(wchar_t);
                    const wchar_t* wp = reinterpret_cast<const wchar_t*>(dataBuf.data());
                    std::wstring flat(wc, L' ');
                    for (size_t k = 0; k < wc; k++) {
                        flat[k] = (wp[k] == L'\0') ? L'\n' : (wchar_t)towlower(wp[k]);
                    }
                    if (flat.find(L"\\start menu\\programs\\hwvrglasslite\\") != std::wstring::npos ||
                        flat.find(L"\\start menu\\programs\\hwlite\\") != std::wstring::npos) {
                        toDelete.push_back(std::wstring(nameBuf.data(), nLen));
                    }
                }
            }
            for (size_t i = 0; i < toDelete.size(); i++) {
                RegDeleteValueW(hShc, toDelete[i].c_str());
            }
            RegCloseKey(hShc);
        }
    }
    // 5) 开始菜单目录与快捷方式迁移（HwVRGlassLite / HWlite -> XGlassDesktop，并修正 .lnk 指向 XGlassDesktop.exe）
    {
        wchar_t progDir[MAX_PATH] = {0};
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_COMMON_PROGRAMS, NULL, 0, progDir)) && progDir[0]) {
            std::wstring newDir = std::wstring(progDir) + L"\\XGlassDesktop";
            const wchar_t* oldFolders[2] = { L"HWlite", L"HwVRGlassLite" };
            for (int fi = 0; fi < 2; fi++) {
                std::wstring oldDir = std::wstring(progDir) + L"\\" + oldFolders[fi];
                DWORD aOld = GetFileAttributesW(oldDir.c_str());
                if (aOld != INVALID_FILE_ATTRIBUTES && (aOld & FILE_ATTRIBUTE_DIRECTORY)) {
                    DWORD aNew = GetFileAttributesW(newDir.c_str());
                    if (aNew == INVALID_FILE_ATTRIBUTES) {
                        MoveFileW(oldDir.c_str(), newDir.c_str());
                    } else {
                        MigrateLegacyShortcutFile(oldDir + L"\\HwVRGlassLite 客户端.lnk", newDir + L"\\XGlassDesktop.lnk", true);
                        MigrateLegacyShortcutFile(oldDir + L"\\HwVRGlassLite.lnk",       newDir + L"\\XGlassDesktop.lnk", true);
                        MigrateLegacyShortcutFile(oldDir + L"\\HWlite.lnk",              newDir + L"\\XGlassDesktop.lnk", true);
                        MigrateLegacyShortcutFile(oldDir + L"\\卸载 HwVRGlassLite.lnk",  newDir + L"\\卸载 XGlassDesktop.lnk", false);
                        MigrateLegacyShortcutFile(oldDir + L"\\卸载 HWlite.lnk",         newDir + L"\\卸载 XGlassDesktop.lnk", false);
                        RemoveDirectoryW(oldDir.c_str());
                    }
                }
            }
            DWORD aNew = GetFileAttributesW(newDir.c_str());
            if (aNew != INVALID_FILE_ATTRIBUTES && (aNew & FILE_ATTRIBUTE_DIRECTORY)) {
                MigrateLegacyShortcutFile(newDir + L"\\HwVRGlassLite 客户端.lnk", newDir + L"\\XGlassDesktop.lnk", true);
                MigrateLegacyShortcutFile(newDir + L"\\HwVRGlassLite.lnk",       newDir + L"\\XGlassDesktop.lnk", true);
                MigrateLegacyShortcutFile(newDir + L"\\HWlite.lnk",              newDir + L"\\XGlassDesktop.lnk", true);
                MigrateLegacyShortcutFile(newDir + L"\\卸载 HwVRGlassLite.lnk",  newDir + L"\\卸载 XGlassDesktop.lnk", false);
                MigrateLegacyShortcutFile(newDir + L"\\卸载 HWlite.lnk",         newDir + L"\\卸载 XGlassDesktop.lnk", false);
                RetargetShortcutIfLegacy(newDir + L"\\XGlassDesktop.lnk");
            }
        }
    }
    // 6) 公共桌面与当前用户桌面快捷方式迁移并修正目标 EXE
    {
        const int csidls[2] = { CSIDL_COMMON_DESKTOPDIRECTORY, CSIDL_DESKTOPDIRECTORY };
        for (int i = 0; i < 2; i++) {
            wchar_t dDir[MAX_PATH] = {0};
            if (SUCCEEDED(SHGetFolderPathW(NULL, csidls[i], NULL, 0, dDir)) && dDir[0]) {
                std::wstring base = std::wstring(dDir) + L"\\";
                MigrateLegacyShortcutFile(base + L"HwVRGlassLite 客户端.lnk", base + L"XGlassDesktop.lnk", true);
                MigrateLegacyShortcutFile(base + L"HwVRGlassLite.lnk",       base + L"XGlassDesktop.lnk", true);
                MigrateLegacyShortcutFile(base + L"HWlite.lnk",              base + L"XGlassDesktop.lnk", true);
                RetargetShortcutIfLegacy(base + L"XGlassDesktop.lnk");
            }
        }
    }
}
static bool ProcExists(const wchar_t* name) {
    HANDLE hs = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hs == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe; ZeroMemory(&pe, sizeof(pe)); pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(hs, &pe)) do {
        if (!_wcsicmp(pe.szExeFile, name)) { found = true; break; }
    } while (Process32NextW(hs, &pe));
    CloseHandle(hs);
    return found;
}
static void KillProcByName(const wchar_t* name) {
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
static bool DeskRunning() { return ProcExists(L"DesktopMode.exe") || ProcExists(L"HwVRDesktop.exe"); }
static void StopDesktop(bool restoreAr2D = true) {
    KillProcByName(L"DesktopMode.exe");
    KillProcByName(L"HwVRDesktop.exe");
    Sleep(280);
    g_prevDeskRunning = false;
    if (restoreAr2D) {
        arglasses::DeviceInfo arInfo{};
        if (HvIsArGlassesActive(&arInfo) && arInfo.supportsHid3D) {
            arglasses::SetMode2D();
        }
    }
}
static int ReadVrLaunchMode() {
    int m = (int)GetPrivateProfileIntW(L"general", L"vr_launch_mode", 1, ClientIni().c_str());
    return (m == 2) ? 2 : 1; // 1=SteamVR（默认，通用） 2=OnlyLix的OpenXR（仅华为 VR）
}
static void SaveVrLaunchMode(int m) {
    int v = (m == 2) ? 2 : 1;
    wchar_t b[8]; swprintf(b, 8, L"%d", v);
    WritePrivateProfileStringW(L"general", L"vr_launch_mode", b, ClientIni().c_str());
}
static void UpdateModeButtons() {
    static int sLastState = -1;
    bool svr = SteamVrRunning(), oxr = OpenXrRunning(), desk = DeskRunning();
    bool vr = svr || oxr;
    bool isRayNeo = HvIsArGlassesActive(NULL);
    bool isRayNeo3D = false;
    if (isRayNeo) {
        arglasses::DisplayInfo rdi = arglasses::FindDisplay();
        isRayNeo3D = (rdi.found && rdi.is3D);
    }
    bool isExt = HvFindGlassesDisplay();
    int vrm = isRayNeo ? 1 : ReadVrLaunchMode();
    int st = (isRayNeo ? 128 : 0) | (isRayNeo3D ? 64 : 0) | (svr ? 32 : 0) | (oxr ? 16 : 0) | (desk ? 8 : 0) | (isExt ? 4 : 0) | vrm;
    if (g_btnStart) {
        SetWindowTextW(g_btnStart, vr ? L"关闭 VR 模式" : L"启动 VR 模式");
    }
    if (g_btnDesktop) SetWindowTextW(g_btnDesktop, desk ? L"关闭桌面模式" : (vr ? L"切换桌面模式" : L"启动桌面模式"));
    if (g_btnVrMode) {
        if (isRayNeo) {
            SetWindowTextW(g_btnVrMode, isRayNeo3D ? L"切换为 1920×1080 2D 模式" : L"切换为 3840×1080 3D 模式");
        } else {
            SetWindowTextW(g_btnVrMode, isExt ? L"切换为直连模式" : L"切换为扩展模式");
        }
    }
    if (st != sLastState) {
        sLastState = st;
        if (g_btnStart)   InvalidateRect(g_btnStart, NULL, TRUE);
        if (g_btnDesktop) InvalidateRect(g_btnDesktop, NULL, TRUE);
        if (g_btnVrMode)  InvalidateRect(g_btnVrMode, NULL, TRUE);
        HWND parent = g_btnStart ? GetParent(g_btnStart) : NULL;
        if (parent) {
            RECT r = { 0, 0, S(2400), S(72) };
            InvalidateRect(parent, &r, TRUE);
        }
    }
}

static int  g_themeCfg = 0;         // 0=自动 1=浅色 2=深色
static bool g_dark = false;
static HBRUSH g_brCard = NULL, g_brBg = NULL, g_brSide = NULL;

// ---------------- 主题（Modern Fluent / 侧边导航 + 卡片式）----------------
static COLORREF ThBg()     { return g_dark ? RGB(15, 18, 25)    : RGB(243, 246, 250); }
static COLORREF ThSide()   { return g_dark ? RGB(20, 24, 34)    : RGB(234, 240, 247); }
static COLORREF ThNavAct() { return g_dark ? RGB(33, 45, 68)    : RGB(220, 232, 249); }
static COLORREF ThCard()   { return g_dark ? RGB(24, 29, 40)    : RGB(255, 255, 255); }
static COLORREF ThText()   { return g_dark ? RGB(236, 241, 248) : RGB(19, 28, 46); }
static COLORREF ThSub()    { return g_dark ? RGB(142, 156, 178) : RGB(100, 116, 139); }
static COLORREF ThAccent() { return g_dark ? RGB(59, 130, 246)  : RGB(37, 99, 235); }
static COLORREF ThGreen()  { return g_dark ? RGB(16, 185, 129)  : RGB(5, 150, 105); }
static COLORREF ThDanger() { return g_dark ? RGB(239, 68, 68)   : RGB(220, 38, 38); }
static COLORREF ThBtn()    { return g_dark ? RGB(34, 41, 56)    : RGB(248, 250, 252); }
static COLORREF ThBtnPr()  { return g_dark ? RGB(45, 55, 74)    : RGB(226, 232, 240); }
static COLORREF ThBorder() { return g_dark ? RGB(46, 56, 76)    : RGB(218, 226, 236); }
static HFONT g_fontUi = NULL, g_fontBold = NULL, g_fontTitle = NULL, g_fontSub = NULL, g_fontMono = NULL, g_fontLogo = NULL;

static void EnsureFonts(bool forceRebuild = false, HWND reapplyRoot = NULL) {
    if (g_fontUi && !forceRebuild) return;
    HFONT oldUi = g_fontUi, oldBold = g_fontBold, oldTitle = g_fontTitle, oldSub = g_fontSub, oldMono = g_fontMono, oldLogo = g_fontLogo;
    g_fontUi    = CreateFontW(-S(15), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontBold  = CreateFontW(-S(15), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontTitle = CreateFontW(-S(20), 0, 0, 0, FW_BOLD,     0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontLogo  = CreateFontW(-S(19), 0, 0, 0, FW_BOLD,     0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontSub   = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontMono  = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH,   L"Consolas");
    if (reapplyRoot) {
        struct FontMap { HFONT oUi, oBold, oTitle, oSub, oMono, oLogo; };
        FontMap fm = { oldUi, oldBold, oldTitle, oldSub, oldMono, oldLogo };
        EnumChildWindows(reapplyRoot, [](HWND c, LPARAM lp) -> BOOL {
            auto* m = (FontMap*)lp;
            HFONT cur = (HFONT)SendMessageW(c, WM_GETFONT, 0, 0);
            HFONT next = g_fontUi;
            if (cur == m->oBold)       next = g_fontBold;
            else if (cur == m->oTitle) next = g_fontTitle;
            else if (cur == m->oSub)   next = g_fontSub;
            else if (cur == m->oMono)  next = g_fontMono;
            else if (cur == m->oLogo)  next = g_fontLogo;
            SendMessageW(c, WM_SETFONT, (WPARAM)next, FALSE);
            return TRUE;
        }, (LPARAM)&fm);
    }
    if (oldUi)    DeleteObject(oldUi);
    if (oldBold)  DeleteObject(oldBold);
    if (oldTitle) DeleteObject(oldTitle);
    if (oldSub)   DeleteObject(oldSub);
    if (oldMono)  DeleteObject(oldMono);
    if (oldLogo)  DeleteObject(oldLogo);
}

static void ApplyWindowTheme(HWND h) {
    if (!h) return;
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return;
    typedef HRESULT (WINAPI *PFN_DwmSet)(HWND, DWORD, LPCVOID, DWORD);
    PFN_DwmSet fn = (PFN_DwmSet)GetProcAddress(dwm, "DwmSetWindowAttribute");
    if (fn) {
        BOOL dk = g_dark ? TRUE : FALSE;
        fn(h, 20, &dk, sizeof(dk));   // DWMWA_USE_IMMERSIVE_DARK_MODE (Win10 2004+ / Win11)
        fn(h, 19, &dk, sizeof(dk));   // 旧版 Win10 兜底
        DWORD corner = 2;             // DWMWCP_ROUND (Win11 圆角)
        fn(h, 33, &corner, sizeof(corner));
    }
    FreeLibrary(dwm);
}

static void DrawCard(HDC dc, int x, int y, int w, int h, const wchar_t* title) {
    EnsureFonts();
    HBRUSH br = CreateSolidBrush(ThCard());
    HPEN pen = CreatePen(PS_SOLID, 1, ThBorder());
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, x, y, x + w, y + h, S(14), S(14));
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);
    if (title && title[0]) {
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, ThText());
        HGDIOBJ of = SelectObject(dc, g_fontBold);
        RECT tr = { x + S(16), y + S(10), x + w - S(16), y + S(34) };
        DrawTextW(dc, title, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, of);
        HPEN div = CreatePen(PS_SOLID, 1, ThBorder());
        HGDIOBJ od = SelectObject(dc, div);
        MoveToEx(dc, x + S(16), y + S(38), NULL);
        LineTo(dc, x + w - S(16), y + S(38));
        SelectObject(dc, od);
        DeleteObject(div);
    }
}

static void DrawPill(HDC dc, int x, int y, int w, int h, COLORREF bg, COLORREF fg, const wchar_t* txt) {
    EnsureFonts();
    HBRUSH br = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, bg);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, x, y, x + w, y + h, h, h);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    HGDIOBJ of = SelectObject(dc, g_fontSub);
    RECT r = { x, y, x + w, y + h };
    DrawTextW(dc, txt, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, of);
}

static bool SystemUsesDark() {
    HKEY k = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    DWORD v = 1, sz = sizeof(v); bool dark = false;
    if (RegQueryValueExW(k, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&v, &sz) == ERROR_SUCCESS) dark = (v == 0);
    RegCloseKey(k);
    return dark;
}
static void LoadTheme() {
    g_themeCfg = _wtoi(ReadRegStr(HKEY_CURRENT_USER, L"Software\\XGlassDesktop", L"Theme", L"0").c_str());
    if (g_themeCfg < 0 || g_themeCfg > 2) g_themeCfg = 0;
    g_dark = (g_themeCfg == 2) || (g_themeCfg == 0 && SystemUsesDark());
}
static void SaveTheme(int v) {
    RegWriteStr(HKEY_CURRENT_USER, L"Software\\XGlassDesktop", L"Theme", v == 0 ? L"0" : (v == 1 ? L"1" : L"2"));
}
static void RebuildBrushes() {
    if (g_brCard) DeleteObject(g_brCard);
    if (g_brBg)   DeleteObject(g_brBg);
    if (g_brSide) DeleteObject(g_brSide);
    g_brCard = CreateSolidBrush(ThCard());
    g_brBg   = CreateSolidBrush(ThBg());
    g_brSide = CreateSolidBrush(ThSide());
}
#include "openxr_mgr.h"
#include "ui_modern.h"
static BOOL CALLBACK InvalidateAllProc(HWND h, LPARAM) { ApplyWindowTheme(h); UiApplyModernControls(h, g_dark); InvalidateRect(h, NULL, TRUE); return TRUE; }
static void RepaintAll() { EnumThreadWindows(GetCurrentThreadId(), InvalidateAllProc, 0); }

static LRESULT DrawFlatButton(const DRAWITEMSTRUCT* d) {
    EnsureFonts();
    wchar_t txt[256] = { 0 };
    GetWindowTextW(d->hwndItem, txt, 256);
    bool pressed  = (d->itemState & ODS_SELECTED) != 0;
    bool disabled = (d->itemState & ODS_DISABLED) != 0;
    HDC dc = d->hDC;

    // 左侧导航按钮专属绘制（左侧高亮指示条 + 选中底色）
    if (d->CtlID >= IDC_NAV_HOME && d->CtlID <= IDC_NAV_SET) {
        int idx = d->CtlID - IDC_NAV_HOME;
        bool active = (idx == g_curPage);
        HBRUSH sideBr = CreateSolidBrush(ThSide());
        FillRect(dc, &d->rcItem, sideBr);
        DeleteObject(sideBr);
        if (active || pressed) {
            HBRUSH bgBr = CreateSolidBrush(active ? ThNavAct() : ThBtnPr());
            HPEN pen = CreatePen(PS_SOLID, 1, active ? ThNavAct() : ThBtnPr());
            HGDIOBJ ob = SelectObject(dc, bgBr), op = SelectObject(dc, pen);
            RoundRect(dc, d->rcItem.left + S(8), d->rcItem.top + S(2), d->rcItem.right - S(8), d->rcItem.bottom - S(2), S(10), S(10));
            SelectObject(dc, ob); SelectObject(dc, op);
            DeleteObject(bgBr); DeleteObject(pen);
        }
        if (active) {
            HBRUSH indBr = CreateSolidBrush(ThAccent());
            HPEN indPen = CreatePen(PS_SOLID, 1, ThAccent());
            HGDIOBJ ob = SelectObject(dc, indBr), op = SelectObject(dc, indPen);
            RoundRect(dc, d->rcItem.left + S(12), d->rcItem.top + S(10), d->rcItem.left + S(16), d->rcItem.bottom - S(10), S(4), S(4));
            SelectObject(dc, ob); SelectObject(dc, op);
            DeleteObject(indBr); DeleteObject(indPen);
        }
        SetBkMode(dc, TRANSPARENT);
        HGDIOBJ of = SelectObject(dc, active ? g_fontBold : g_fontUi);
        SetTextColor(dc, active ? ThAccent() : ThText());
        RECT r = d->rcItem;
        r.left += S(26);
        DrawTextW(dc, txt, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, of);
        return TRUE;
    }

    bool isVrStart   = (d->CtlID == IDC_START);
    bool isDeskStart = (d->CtlID == IDC_DESKTOP);
    bool vrActive    = g_cachedSvr || g_cachedOxr;
    bool isStop      = (isVrStart && vrActive) || (isDeskStart && g_cachedDesk) || (d->CtlID == IDC_CAP_REC && g_homeRecOn);
    bool primary     = (isVrStart || d->CtlID == IDC_MAIN_SWITCH || d->CtlID == IDC_ADV_SWITCH || d->CtlID == IDC_ADV_VRMODE || d->CtlID == IDC_CAP_SHOT);
    COLORREF bg = pressed ? ThBtnPr() : ThBtn();
    COLORREF border = ThBorder();
    COLORREF fg = ThText();
    if (isStop) {
        bg = pressed ? RGB(185, 28, 28) : ThDanger();
        border = bg; fg = RGB(255, 255, 255);
    } else if (isDeskStart) {
        bg = pressed ? RGB(4, 120, 87) : ThGreen();
        border = bg; fg = RGB(255, 255, 255);
    } else if (primary) {
        bg = pressed ? RGB(29, 78, 216) : ThAccent();
        border = bg; fg = RGB(255, 255, 255);
    }
    if (disabled) fg = ThSub();

    bool onWindowBg = (d->CtlID == IDOK);
    HBRUSH clrBr = CreateSolidBrush(onWindowBg ? ThBg() : ThCard());
    FillRect(dc, &d->rcItem, clrBr);
    DeleteObject(clrBr);
    SetBkMode(dc, TRANSPARENT);
    HBRUSH br = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, d->rcItem.left, d->rcItem.top, d->rcItem.right, d->rcItem.bottom, S(10), S(10));
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);
    HGDIOBJ of = SelectObject(dc, (primary || isDeskStart || isStop) ? g_fontBold : g_fontUi);
    SetTextColor(dc, fg);
    RECT r = d->rcItem;
    if (pressed) OffsetRect(&r, 0, S(1));
    DrawTextW(dc, txt, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, of);
    return TRUE;
}
static LRESULT OnThemeMsg(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: {
        RECT r; GetClientRect(h, &r);
        FillRect((HDC)w, &r, g_brBg ? g_brBg : (HBRUSH)(COLOR_WINDOW + 1));
        return 1;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)w;
        HWND ctrl = (HWND)l;
        int id = GetDlgCtrlID(ctrl);
        bool onBg = (ctrl == g_hMsg);
        bool isSub = (ctrl == g_hMsg || ctrl == g_devHint || ctrl == g_capHint || ctrl == g_lblUpdStatus || (id >= 1340 && id < 1400));
        SetTextColor(dc, isSub ? ThSub() : ThText());
        SetBkColor(dc, onBg ? ThBg() : ThCard());
        SetBkMode(dc, OPAQUE);
        return (LRESULT)(onBg ? (g_brBg ? g_brBg : (HBRUSH)(COLOR_WINDOW + 1))
                              : (g_brCard ? g_brCard : (HBRUSH)(COLOR_WINDOW + 1)));
    }
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORBTN: {
        HDC dc = (HDC)w;
        SetTextColor(dc, ThText());
        SetBkColor(dc, ThCard());
        SetBkMode(dc, OPAQUE);
        return (LRESULT)(g_brCard ? g_brCard : (HBRUSH)(COLOR_WINDOW + 1));
    }
    case WM_NOTIFY: {
        LPNMHDR nm = (LPNMHDR)l;
        if (nm && nm->code == NM_CUSTOMDRAW) {
            wchar_t cls[64] = { 0 };
            GetClassNameW(nm->hwndFrom, cls, 64);
            if (_wcsicmp(cls, L"msctls_trackbar32") == 0) {
                return UiDrawModernTrackbar((LPNMCUSTOMDRAW)l);
            }
        }
        break;
    }
    case WM_DRAWITEM: return DrawFlatButton((const DRAWITEMSTRUCT*)l);
    }
    return -1;
}
static void CenterWindow(HWND h) {
    RECT r; GetWindowRect(h, &r);
    RECT work; SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int w = r.right - r.left, ht = r.bottom - r.top;
    int x = work.left + (work.right - work.left - w) / 2;
    int y = work.top + (work.bottom - work.top - ht) / 2;
    SetWindowPos(h, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}
static void LayoutChildren(HWND h);   // 前向声明（实现见 deskpanel.h 之后）
static void SwitchPage(HWND h, int page);

// ---------------- 显示模式（官方 hwvr_DisplayManager 协议）----------------
static const GUID kVirtualDisplayIface =
    { 0xB85B7C50, 0x6A01, 0x11D2, { 0xB8, 0x41, 0xFF, 0x22, 0x10, 0x91, 0x51, 0x71 } };
static bool SendVirtualBusIoctl(DWORD ioctlCode, const void* inBuf, DWORD inSize, DWORD* lastErrOut = NULL) {
    HDEVINFO di = SetupDiGetClassDevsW(&kVirtualDisplayIface, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) {
        if (lastErrOut) *lastErrOut = GetLastError();
        return false;
    }
    bool ok = false;
    DWORD lastErr = ERROR_FILE_NOT_FOUND;
    SP_DEVICE_INTERFACE_DATA ifd; ZeroMemory(&ifd, sizeof(ifd)); ifd.cbSize = sizeof(ifd);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(di, NULL, &kVirtualDisplayIface, i, &ifd); i++) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(di, &ifd, NULL, 0, &need, NULL);
        if (!need) continue;
        std::vector<BYTE> buf(need);
        SP_DEVICE_INTERFACE_DETAIL_DATA_W* det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)buf.data();
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(di, &ifd, det, need, NULL, NULL)) continue;
        HANDLE h = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileW(det->DevicePath, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        }
        if (h == INVALID_HANDLE_VALUE) { lastErr = GetLastError(); continue; }
        DWORD ret = 0;
        if (DeviceIoControl(h, ioctlCode, (LPVOID)inBuf, inSize, NULL, 0, &ret, NULL)) {
            ok = true;
            lastErr = 0;
        } else {
            lastErr = GetLastError();
        }
        CloseHandle(h);
        if (ok) break;
    }
    SetupDiDestroyDeviceInfoList(di);
    if (lastErrOut) *lastErrOut = lastErr;
    return ok;
}

static bool UnplugVirtualDisplays() {
    DWORD in[4] = { 0x10, 0, 0, 0 };   // SerialNo = 0 → 移除全部虚拟显示器
    return SendVirtualBusIoctl(0x2A4004, in, sizeof(in));
}

static int g_vdNextId = 1;
static bool PlugInVirtualDisplayBySerial(int serial, std::wstring& outMsg) {
    if (serial < 1) serial = 1;
    // 直连 virtual_display_device.sys WDF BusEnum IOCTL 0x2A4000（支持任意独立 SerialNo 单独挂载，
    // 不再通过 hwvr_DisplayManager.dll::DisplayPlugIn，避免其按 count 循环挂载 SerialNo 4..3+n 导致错位）
    #pragma pack(push, 1)
    struct BusPlugInReq {
        DWORD Size;              // +0x00: 必须为 8
        DWORD SerialNo;          // +0x04: 独立子 PDO 序号（>= 1）
        wchar_t HardwareId[27];  // +0x08: L"{HW}\\VirtualDisplayDevice\0\0"（双 NUL 结尾，总长 62 字节）
    };
    #pragma pack(pop)
    static_assert(sizeof(BusPlugInReq) == 0x3E, "BusPlugInReq must be 62 bytes");
    BusPlugInReq req;
    ZeroMemory(&req, sizeof(req));
    req.Size = 8;
    req.SerialNo = (DWORD)serial;
    const wchar_t kHwId[] = L"{HW}\\VirtualDisplayDevice";
    memcpy(req.HardwareId, kHwId, sizeof(kHwId));   // 含 NUL，后一 wchar_t 已清零构成双 NUL

    DWORD err = 0;
    if (SendVirtualBusIoctl(0x2A4000, &req, sizeof(req), &err)) {
        outMsg = Fmt(L"已新建虚拟显示器 #%d（正在等待 Windows 挂载…）", serial);
        return true;
    }
    outMsg = Fmt(L"新建虚拟显示器 #%d 失败（err=%lu，请确认已安装虚拟显示总线驱动 VirtualDisplayDriver）", serial, err);
    return false;
}

static bool PlugInVirtualDisplay(std::wstring& outMsg) {
    int serial = g_vdNextId++;
    if (g_vdNextId > 4) g_vdNextId = 1;
    return PlugInVirtualDisplayBySerial(serial, outMsg);
}

static bool UnplugVirtualDisplayBySerial(int serial, std::wstring& outMsg) {
    if (serial < 1) {
        outMsg = L"无效的虚拟显示器序号";
        return false;
    }
    DWORD in[4] = { 0x10, (DWORD)serial, 0, 0 };
    DWORD err = 0;
    bool ok = SendVirtualBusIoctl(0x2A4004, in, sizeof(in), &err);
    // 兼容旧版或官方助手通过 DisplayPlugIn 挂载的 SerialNo = serial + 3
    if (!ok && err == ERROR_INVALID_PARAMETER) {
        in[1] = (DWORD)(serial + 3);
        ok = SendVirtualBusIoctl(0x2A4004, in, sizeof(in), &err);
    }
    outMsg = ok ? Fmt(L"已移除虚拟显示器 #%d", serial) : Fmt(L"移除虚拟显示器 #%d 失败（err=%lu）", serial, err);
    return ok;
}

static bool UnplugAllVirtualDisplays(std::wstring& outMsg) {
    bool ok = UnplugVirtualDisplays();
    g_vdNextId = 1;
    outMsg = ok ? L"已移除全部虚拟显示器" : L"未检测到可移除的虚拟显示器";
    return ok;
}
static bool EnsureDirectModeEntry(std::wstring& note) {
    std::wstring p = SteamVrConfigDir() + L"\\steamvr.vrsettings";
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) { note = L"找不到 steamvr.vrsettings"; return false; }
    std::string text; char buf[8192]; size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
    fclose(f);
    size_t k = text.find("\"direct_mode\"");
    size_t b = (k == std::string::npos) ? std::string::npos : text.find('{', k);
    size_t e = (b == std::string::npos) ? std::string::npos : text.find('}', b);
    std::vector<std::pair<int, int> > pairs;
    bool found2 = false, found3 = false;
    if (b != std::string::npos && e != std::string::npos) {
        std::string block = text.substr(b, e - b + 1);
        int count = 0;
        size_t c = block.find("\"count\"");
        if (c != std::string::npos) count = atoi(block.c_str() + block.find(':', c) + 1);
        for (int i = 0; i < count; i++) {
            char kv[32], kp[32];
            snprintf(kv, sizeof(kv), "\"edidVid%d\"", i);
            snprintf(kp, sizeof(kp), "\"edidPid%d\"", i);
            size_t iv = block.find(kv), ip = block.find(kp);
            if (iv == std::string::npos || ip == std::string::npos) continue;
            int vid = atoi(block.c_str() + block.find(':', iv) + 1);
            int pid = atoi(block.c_str() + block.find(':', ip) + 1);
            pairs.push_back(std::make_pair(vid, pid));
            if (vid == 63010 && pid == 2) found2 = true;
            if (vid == 63010 && pid == 3) found3 = true;
        }
    }
    bool dmBoolFlipped = false;
    {
        size_t pos = text.find("\"directMode\"");
        if (pos != std::string::npos) {
            size_t col = text.find(':', pos);
            if (col != std::string::npos) {
                size_t val = text.find("false", col);
                size_t nl  = text.find('\n', col);
                if (val != std::string::npos && (nl == std::string::npos || val < nl)) {
                    text.replace(val, 5, "true");
                    dmBoolFlipped = true;
                }
            }
        }
    }
    if (found2 && found3 && !dmBoolFlipped) { note = L"SteamVR 配置里已包含本机头显直连项"; return false; }
    if (!found2 || !found3) {
        if (!found2) pairs.push_back(std::make_pair(63010, 2));
        if (!found3) pairs.push_back(std::make_pair(63010, 3));
        std::string nb = "\"direct_mode\" : {\n      \"count\" : " + std::to_string((int)pairs.size());
        for (size_t i = 0; i < pairs.size(); i++) {
            nb += ",\n      \"edidPid" + std::to_string(i) + "\" : " + std::to_string(pairs[i].second);
            nb += ",\n      \"edidVid" + std::to_string(i) + "\" : " + std::to_string(pairs[i].first);
        }
        nb += "\n   }";
        size_t k2 = text.find("\"direct_mode\"");
        size_t b2 = (k2 == std::string::npos) ? std::string::npos : text.find('{', k2);
        size_t e2 = (b2 == std::string::npos) ? std::string::npos : text.find('}', b2);
        if (k2 != std::string::npos && b2 != std::string::npos && e2 != std::string::npos) {
            text.replace(k2, e2 - k2 + 1, nb);
        } else {
            size_t first = text.find('{');
            if (first == std::string::npos) { note = L"配置文件格式不认识"; return false; }
            text.insert(first + 1, "\n   " + nb + ",");
        }
    }
    FILE* o = _wfopen(p.c_str(), L"wb");
    if (!o) { note = L"写入 steamvr.vrsettings 失败"; return false; }
    fwrite(text.data(), 1, text.size(), o);
    fclose(o);
    note = L"已在 SteamVR 配置里启用本机头显直连（direct_mode）";
    return true;
}
static bool SetSteamVrDirectMode(bool enable, std::wstring& note) {
    if (enable) return EnsureDirectModeEntry(note);
    std::wstring p = SteamVrConfigDir() + L"\\steamvr.vrsettings";
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) { note = L"找不到 steamvr.vrsettings"; return false; }
    std::string text; char buf[8192]; size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
    fclose(f);
    bool dmBoolFlipped = false;
    {
        size_t pos = text.find("\"directMode\"");
        if (pos != std::string::npos) {
            size_t col = text.find(':', pos);
            if (col != std::string::npos) {
                size_t val = text.find("true", col);
                size_t nl  = text.find('\n', col);
                if (val != std::string::npos && (nl == std::string::npos || val < nl)) {
                    text.replace(val, 4, "false");
                    dmBoolFlipped = true;
                }
            }
        }
    }
    size_t k = text.find("\"direct_mode\"");
    size_t b = (k == std::string::npos) ? std::string::npos : text.find('{', k);
    size_t e = (b == std::string::npos) ? std::string::npos : text.find('}', b);
    bool removed = false;
    if (k != std::string::npos && b != std::string::npos && e != std::string::npos) {
        std::string block = text.substr(b, e - b + 1);
        int count = 0;
        size_t c = block.find("\"count\"");
        if (c != std::string::npos) count = atoi(block.c_str() + block.find(':', c) + 1);
        std::vector<std::pair<int, int> > kept;
        for (int i = 0; i < count; i++) {
            char kv[32], kp[32];
            snprintf(kv, sizeof(kv), "\"edidVid%d\"", i);
            snprintf(kp, sizeof(kp), "\"edidPid%d\"", i);
            size_t iv = block.find(kv), ip = block.find(kp);
            if (iv == std::string::npos || ip == std::string::npos) continue;
            int vid = atoi(block.c_str() + block.find(':', iv) + 1);
            int pid = atoi(block.c_str() + block.find(':', ip) + 1);
            if (vid == 63010 && (pid == 2 || pid == 3)) { removed = true; continue; }
            kept.push_back(std::make_pair(vid, pid));
        }
        if (removed) {
            std::string nb = "\"direct_mode\" : {\n      \"count\" : " + std::to_string((int)kept.size());
            for (size_t i = 0; i < kept.size(); i++) {
                nb += ",\n      \"edidPid" + std::to_string(i) + "\" : " + std::to_string(kept[i].second);
                nb += ",\n      \"edidVid" + std::to_string(i) + "\" : " + std::to_string(kept[i].first);
            }
            nb += "\n   }";
            text.replace(k, e - k + 1, nb);
        }
    }
    if (!removed && !dmBoolFlipped) { note = L"SteamVR 已处于扩展模式"; return false; }
    FILE* o = _wfopen(p.c_str(), L"wb");
    if (!o) { note = L"写入 steamvr.vrsettings 失败"; return false; }
    fwrite(text.data(), 1, text.size(), o);
    fclose(o);
    note = L"已切为 SteamVR 扩展模式（关闭直连模式）";
    return true;
}
static void SwitchToDirectMode(std::wstring& msg) {
    std::wstring r;
    if (DeskRunning()) { StopDesktop(false); r += L"已关闭桌面模式\r\n"; }
    if (OpenXrRunning()) { StopHuaweiOpenXr(); r += L"已关闭外置 OnlyLix的OpenXR\r\n"; }
    if (SteamVrRunning()) { std::wstring kr; KillSteamVr(kr); r += L"已关闭 SteamVR\r\n"; Sleep(1500); }
    std::wstring note; ApplyGpuVrMode(false, note);
    if (!note.empty()) r += note + L"\r\n";
    if (!HasNvidiaDriver() && GetAmdVrMode() == 0) {
        r += L"提示：当前为非 N 卡且「SteamVR 非 N 卡兼容模式」为方案 A（扩展模式）；如需尝试原生直连，请切换为方案 B（实验性原生直连，性能更优）。\r\n";
    }
    RegWriteStr(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"Path", BaseDir());
    RemoveForeignDriverRegs(BaseDir());
    r += UnplugVirtualDisplays() ? L"已发送“断开虚拟显示器”命令\r\n"
                                 : L"没找到虚拟显示设备（可能没装官方投屏驱动）\r\n";
    std::wstring m; StartSteamVr(m);
    r += m + L"\r\n";
    msg = r;
}
static bool SwitchToExtendedMode(std::wstring& msg) {
    std::wstring note;
    if (HvEnsureGlassesDisplay(note)) {
        msg = L"已切换为扩展模式（眼镜屏已挂载为 Windows 扩展显示器）。\r\n";
        if (!note.empty()) msg += note + L"\r\n";
        return true;
    }
    msg = L"切换为扩展模式失败：\r\n" + note + L"\r\n";
    return false;
}

static HWND g_advSwitch = NULL;
static HWND g_themeRadio[3] = {0};

static void SetMsg(const std::wstring& s) { if (g_hMsg) SetWindowTextW(g_hMsg, s.c_str()); }

static void ThemeRefresh() {
    for (int i = 0; i < 3; i++) if (g_themeRadio[i])
        SendMessageW(g_themeRadio[i], BM_SETCHECK, (g_themeCfg == i) ? BST_CHECKED : BST_UNCHECKED, 0);
}

static void RefreshDriverUi() {
    bool arAct = HvIsArGlassesActive(NULL);
    DrvState s = GetDrvState();
    bool patched = (s == DS_PATCHED);
    if (g_mainSwitch)
        ShowWindow(g_mainSwitch, (g_curPage == 0 && !patched) ? SW_SHOW : SW_HIDE);
    if (g_advSwitch) {
        SetWindowTextW(g_advSwitch, patched ? L"切换华为VR原厂驱动" : L"切换补丁驱动");
        ShowWindow(g_advSwitch, (g_curPage == 2) ? SW_SHOW : SW_HIDE);
    }
    if (g_devHint) {
        if (arAct) {
            SetWindowTextW(g_devHint, patched
                ? L"当前为补丁驱动（AR 眼镜 SteamVR 3DoF 需保持补丁驱动生效）"
                : L"当前为原厂驱动（AR 眼镜 SteamVR 3DoF 需要先点击上方按钮切换补丁驱动）");
        } else {
            SetWindowTextW(g_devHint, patched
                ? L"当前为补丁驱动（手动切换、持久生效；已屏蔽原厂旧助手，切回原厂模式即可放回）"
                : L"当前为原厂驱动（未启用震动修复；点击上方按钮可手动切换到补丁模式）");
        }
    }
}

static void RefreshRunStateCache(bool force) {
    ULONGLONG now = GetTickCount64();
    if (!force && g_runStateTick != 0 && (now - g_runStateTick) < 1200ULL) return;
    g_cachedSvr  = SteamVrRunning();
    g_cachedOxr  = OpenXrRunning();
    g_cachedDesk = DeskRunning();
    g_runStateTick = now;
}

static HWND g_mainHwnd = NULL;
static void DpCheckDeviceAutoSwitch(HWND h, bool forceCheck);

static void RefreshStatus() {
    RefreshRunStateCache(true);
    bool arAct = HvIsArGlassesActive(NULL);
    if (g_mainHwnd) DpCheckDeviceAutoSwitch(g_mainHwnd, false);
    if (g_hStatus) {
        std::wstring t = StatusText();
        if (arAct) {
            t += L"驱动模式             : AR 独立 3DoF 驱动 ✓\r\n";
        } else {
            DrvState ds = GetDrvState();
            t += Fmt(L"驱动模式             : %s\r\n", ds == DS_PATCHED ? L"补丁模式（已内置震动翻译） ✓" : L"原厂驱动");
        }
        t += Fmt(L"桌面模式             : %s\r\n", g_cachedDesk ? L"运行中 ✓" : L"未运行");
        wchar_t cur[8192] = {0};
        GetWindowTextW(g_hStatus, cur, 8191);
        if (t != cur) {
            int first = (int)SendMessageW(g_hStatus, EM_GETFIRSTVISIBLELINE, 0, 0);
            SetWindowTextW(g_hStatus, t.c_str());
            int after = (int)SendMessageW(g_hStatus, EM_GETFIRSTVISIBLELINE, 0, 0);
            if (after != first) SendMessageW(g_hStatus, EM_LINESCROLL, 0, first - after);
        }
    }
    RefreshDriverUi();
    if (g_devHint) {
        std::wstring oxrDir = OpenXrFindHuaweiDir();
        std::wstring hint = oxrDir.empty()
            ? (L"华为 VR OpenXR 组件：未检测到（仅华为 VR 专用，点「华为 VR · OpenXR 组件…」配置） ｜ 当前运行时：" + OpenXrActiveSummary())
            : (L"华为 VR OpenXR 组件：已就绪 (" + oxrDir + L") ｜ 当前运行时：" + OpenXrActiveSummary());
        SetWindowTextW(g_devHint, hint.c_str());
    }
}

static HWND Mk(HWND p, const wchar_t* cls, const wchar_t* txt, DWORD st, int x, int y, int w, int h, int id, HFONT f) {
    DWORD s = st;
    if (cls && wcscmp(cls, L"BUTTON") == 0 && (st & BS_TYPEMASK) == BS_PUSHBUTTON) s |= BS_OWNERDRAW;
    HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | s, x, y, w, h, p, (HMENU)(INT_PTR)id, NULL, NULL);
    if (f && cls != L"EDIT") SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
    return c;
}

#include "pose.h"        // 手柄姿态微调（旋转, 二级窗口）：必须放在 ExeDir/Fmt/DriverDir/SetMsg/KillSteamVr 之后

// ================= 版本号 + 精简更新日志 =================
static const wchar_t* kClientVer = L"1.6.5";
static const wchar_t* kChangelog =
    L"XGlassDesktop v1.6.5（VR / AR 头显轻量客户端）\r\n"
    L"项目主页：https://github.com/fkun1754/HwVRGlassLite\r\n"
    L"\r\n"
    L"v1.6.5 更新摘要：\r\n"
    L"• 品牌升级为 XGlassDesktop，支持多品牌 AR 眼镜（RayNeo / XREAL / VITURE / Rokid）与 CV10\r\n"
    L"• 桌面多配置管理（设备绑定自动切换）、立体纯白与宇宙星空 3D 背景、0° 起调平滑跟随与 3.0× 超分\r\n"
    L"• Per-Monitor V2 高 DPI 与 2K 自动缩放，界面清晰锐利、零闪烁切页\r\n"
    L"• 合规驱动架构（不内置私有驱动、自动提取）与外置华为 VR OpenXR 组件防冲突联动\r\n"
    L"• 体验与稳定性修复：AR 退出桌面自动恢复 2D、直连/扩展一键互切、3DoF SteamVR 修复与诊断导出\r\n"
    L"\r\n"
    L"完整更新说明与历史版本请点击上方「前往 GitHub 查看完整日志」。\r\n";

static BOOL CALLBACK CloseSecondaryProc(HWND w, LPARAM) {
    wchar_t cls[64] = {0};
    GetClassNameW(w, cls, 64);
    if (_wcsicmp(cls, L"XGlassDesktopPoseWnd") == 0) DestroyWindow(w);
    return TRUE;
}
static void CloseSecondaryWindows() { EnumThreadWindows(GetCurrentThreadId(), CloseSecondaryProc, 0); }

// 打补丁默认启用：按 pose_baseline + pose.ini 重新生成两只手的渲染模型（即"手柄姿态修正"）
static void ApplyPoseFix(std::wstring& r) {
    std::wstring e1, e2;
    bool okL = WriteHandJson(true,  ReadPoseOff(true),  e1);
    bool okR = WriteHandJson(false, ReadPoseOff(false), e2);
    r += (okL && okR) ? L"  已应用手柄姿态修正（左右手）\n"
                      : (L"  手柄姿态修正失败：" + (okL ? e2 : e1) + L"\n");
}
// 切回原厂：把渲染模型还原成工厂原件（如果包内备了 pose_factory）
static void RestorePoseFactory(std::wstring& r) {
    std::wstring a = ExeDir() + L"\\pose_factory\\huawei_controller_left.json";
    std::wstring b = ExeDir() + L"\\pose_factory\\huawei_controller_right.json";
    if (FileExists(a) && FileExists(b) && CopyTo(a, PoseJsonPath(true)) && CopyTo(b, PoseJsonPath(false)))
        r += L"  已还原手柄渲染模型（工厂原件）\n";
}

struct DpBindDevice {
    std::wstring id;
    std::wstring label;
};

static std::wstring SanitizeBindTokenUpper(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        wchar_t c = (wchar_t)towupper(s[i]);
        if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'_') {
            out.push_back(c);
        } else if (c == L'-' || c == L'&') {
            if (!out.empty() && out.back() != L'_') out.push_back(L'_');
        }
    }
    while (!out.empty() && out.back() == L'_') out.pop_back();
    return out;
}

static std::wstring ExtractHidInstanceSegment(const std::wstring& devPath) {
    // 典型格式：\\?\hid#vid_xxxx&pid_yyyy&mi_zz#7&1a2b3c4d&0&0000#{guid}
    size_t h1 = devPath.find(L'#');
    if (h1 == std::wstring::npos) return L"";
    size_t h2 = devPath.find(L'#', h1 + 1);
    if (h2 == std::wstring::npos) return L"";
    size_t h3 = devPath.find(L'#', h2 + 1);
    std::wstring seg = (h3 == std::wstring::npos) ? devPath.substr(h2 + 1) : devPath.substr(h2 + 1, h3 - h2 - 1);
    // 去掉末尾类似 &0&0000 的接口索引段，保留稳定实例前缀
    size_t a1 = seg.find(L'&');
    if (a1 != std::wstring::npos) {
        size_t a2 = seg.find(L'&', a1 + 1);
        if (a2 != std::wstring::npos) seg = seg.substr(0, a2);
    }
    return SanitizeBindTokenUpper(seg);
}

static std::wstring QueryUsbParentInstanceToken(DWORD devInst) {
    typedef DWORD (WINAPI *PFN_CM_Get_Parent)(DWORD*, DWORD, ULONG);
    typedef DWORD (WINAPI *PFN_CM_Get_Device_IDW)(DWORD, PWSTR, ULONG, ULONG);
    static HMODULE hCfg = NULL;
    static PFN_CM_Get_Parent fnParent = NULL;
    static PFN_CM_Get_Device_IDW fnGetId = NULL;
    static bool inited = false;
    if (!inited) {
        inited = true;
        hCfg = LoadLibraryW(L"cfgmgr32.dll");
        if (hCfg) {
            fnParent = (PFN_CM_Get_Parent)GetProcAddress(hCfg, "CM_Get_Parent");
            fnGetId  = (PFN_CM_Get_Device_IDW)GetProcAddress(hCfg, "CM_Get_Device_IDW");
        }
    }
    if (!fnParent || !fnGetId || !devInst) return L"";
    DWORD cur = devInst;
    for (int hop = 0; hop < 4; hop++) {
        DWORD par = 0;
        if (fnParent(&par, cur, 0) != 0 || !par) break;
        cur = par;
        wchar_t idBuf[512] = {0};
        if (fnGetId(cur, idBuf, 511, 0) == 0) {
            std::wstring up = arglasses::ToUpperW(idBuf);
            if (up.rfind(L"USB\\VID_", 0) == 0 && up.find(L"&MI_") == std::wstring::npos) {
                size_t sl = up.find_last_of(L'\\');
                if (sl != std::wstring::npos && sl + 1 < up.size()) {
                    return SanitizeBindTokenUpper(up.substr(sl + 1));
                }
            }
        }
    }
    return L"";
}

static std::wstring ReadHidSerialClean(const wchar_t* devPath) {
    HANDLE hf = CreateFileW(devPath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, 0, NULL);
    if (hf == INVALID_HANDLE_VALUE) return L"";
    wchar_t sbuf[256] = {0};
    BOOL ok = HidD_GetSerialNumberString(hf, sbuf, sizeof(sbuf));
    CloseHandle(hf);
    if (!ok || !sbuf[0]) return L"";
    return SanitizeBindTokenUpper(sbuf);
}

static std::wstring MakeLabelWithSerialTail(const std::wstring& baseName, const std::wstring& cleanSerial) {
    if (cleanSerial.empty()) return baseName;
    std::wstring tail = (cleanSerial.size() > 4) ? cleanSerial.substr(cleanSerial.size() - 4) : cleanSerial;
    return baseName + L" (" + tail + L")";
}

static std::vector<DpBindDevice> EnumConnectedBindDevices() {
    struct ArCand {
        int brandOrder = 99;
        uint16_t vid = 0, pid = 0;
        bool hasSerial = false;
        DpBindDevice dev;
    };
    std::vector<ArCand> arCands;
    bool hasCv10Hmd = false;
    DpBindDevice cv10HmdDev;
    bool hasCv10Six = false;
    DpBindDevice cv10SixDev;

    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);
    HDEVINFO set = SetupDiGetClassDevsW(&hidGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA ifd;
        ZeroMemory(&ifd, sizeof(ifd));
        ifd.cbSize = sizeof(ifd);
        for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, NULL, &hidGuid, i, &ifd); ++i) {
            DWORD req = 0;
            SetupDiGetDeviceInterfaceDetailW(set, &ifd, NULL, 0, &req, NULL);
            if (req < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
            std::vector<BYTE> buf(req, 0);
            auto* det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
            det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            SP_DEVINFO_DATA devData;
            ZeroMemory(&devData, sizeof(devData));
            devData.cbSize = sizeof(devData);
            if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, det, req, NULL, &devData)) continue;

            std::wstring upPath = arglasses::ToUpperW(det->DevicePath);
            uint16_t vid = 0, pid = 0;
            if (!arglasses::ParseHex4After(upPath, L"VID_", &vid) ||
                !arglasses::ParseHex4After(upPath, L"PID_", &pid)) {
                continue;
            }

            arglasses::DeviceInfo arInfo{};
            if (arglasses::MatchKnownArVidPid(vid, pid, &arInfo)) {
                std::wstring serial = ReadHidSerialClean(det->DevicePath);
                bool hasSer = !serial.empty();
                std::wstring uniq = serial;
                if (uniq.empty()) uniq = QueryUsbParentInstanceToken(devData.DevInst);
                if (uniq.empty()) uniq = ExtractHidInstanceSegment(upPath);
                if (uniq.empty()) uniq = L"DEFAULT";

                wchar_t prefix[32];
                swprintf(prefix, 32, L"ar:%04X_%04X_", (unsigned)vid, (unsigned)pid);
                std::wstring devId = std::wstring(prefix) + uniq;
                std::wstring baseName = (arInfo.displayNameW && arInfo.displayNameW[0])
                    ? std::wstring(arInfo.displayNameW) : L"AR 眼镜";
                std::wstring devLabel = hasSer ? MakeLabelWithSerialTail(baseName, serial) : baseName;

                bool dup = false;
                for (size_t k = 0; k < arCands.size(); k++) {
                    if (_wcsicmp(arCands[k].dev.id.c_str(), devId.c_str()) == 0) { dup = true; break; }
                }
                if (!dup) {
                    ArCand c;
                    c.brandOrder = (int)arInfo.brand;
                    c.vid = vid; c.pid = pid;
                    c.hasSerial = hasSer;
                    c.dev.id = devId;
                    c.dev.label = devLabel;
                    arCands.push_back(c);
                }
                continue;
            }

            // 华为 VR Glass (CV10)：优先匹配头显本体 PID 0x1092，其次 6DoF 接口 PID 0x3A09
            if (vid == 0x12D1 && (pid == 0x1092 || pid == 0x3A09)) {
                std::wstring serial = ReadHidSerialClean(det->DevicePath);
                bool hasSer = !serial.empty();
                std::wstring uniq = hasSer ? serial : L"DEFAULT";
                wchar_t idBuf[64];
                swprintf(idBuf, 64, L"cv10:%04X_", (unsigned)pid);
                DpBindDevice d;
                d.id = std::wstring(idBuf) + uniq;
                d.label = MakeLabelWithSerialTail(L"HUAWEI VR Glass (CV10)", serial);
                if (pid == 0x1092) {
                    if (!hasCv10Hmd || (hasSer && cv10HmdDev.id.find(L"_DEFAULT") != std::wstring::npos)) {
                        hasCv10Hmd = true;
                        cv10HmdDev = d;
                    }
                } else {
                    if (!hasCv10Six || (hasSer && cv10SixDev.id.find(L"_DEFAULT") != std::wstring::npos)) {
                        hasCv10Six = true;
                        cv10SixDev = d;
                    }
                }
            }
        }
        SetupDiDestroyDeviceInfoList(set);
    }

    // 若同款 (VID, PID) 已有带真实序列号的条目，过滤掉同型号无序列号的附属接口回退项
    std::vector<ArCand> filteredAr;
    for (size_t i = 0; i < arCands.size(); i++) {
        if (!arCands[i].hasSerial) {
            bool hasBetter = false;
            for (size_t j = 0; j < arCands.size(); j++) {
                if (arCands[j].hasSerial && arCands[j].vid == arCands[i].vid && arCands[j].pid == arCands[i].pid) {
                    hasBetter = true; break;
                }
            }
            if (hasBetter) continue;
        }
        filteredAr.push_back(arCands[i]);
    }
    std::sort(filteredAr.begin(), filteredAr.end(), [](const ArCand& a, const ArCand& b) {
        if (a.brandOrder != b.brandOrder) return a.brandOrder < b.brandOrder;
        return a.dev.id < b.dev.id;
    });

    std::vector<DpBindDevice> out;
    for (size_t i = 0; i < filteredAr.size(); i++) out.push_back(filteredAr[i].dev);

    // 仅在有 CV10 HID 或 CV10 监视器/扩展显示时追加 CV10 设备（确保单台 6DoF CV10 只显示 1 项）
    if (hasCv10Hmd) {
        out.push_back(cv10HmdDev);
    } else if (hasCv10Six) {
        out.push_back(cv10SixDev);
    } else if (HvFindGlassesDisplay() || HasHmdDisplay()) {
        DpBindDevice d;
        d.id = L"cv10:default";
        d.label = L"HUAWEI VR Glass (CV10)";
        out.push_back(d);
    }
    return out;
}

static std::wstring GetConnectedDeviceBindKey() {
    std::vector<DpBindDevice> devs = EnumConnectedBindDevices();
    return devs.empty() ? L"" : devs[0].id;
}

static bool HasAnyGlassesConnected() {
    return !EnumConnectedBindDevices().empty();
}

#include "deskpanel.h"
#include "hotkeyedit.h"
#include "hvdisplay.h"      // 桌面模式切换：NVAPI 关直连模式 + 显示就绪检查（复刻官方做法）
#include "vr_capture.h"
#include "diag_export.h"    // 一键全面诊断日志采集与 ZIP 导出

// ---------------- 首页眼镜视角截屏 / 录屏配置（桌面模式 & SteamVR 共用） ----------------
static std::wstring CapIniPath() {
    return g_dpIni.empty() ? (ExeDir() + L"\\desktop-mode\\desktop_mode.ini") : g_dpIni;
}
static std::wstring CapDefaultDir() {
    return ExeDir() + L"\\Captures";
}
static VrCapCfg ReadCapCfg() {
    VrCapCfg c;
    wchar_t buf[MAX_PATH] = {0};
    GetPrivateProfileStringW(L"capture", L"dir", L"", buf, MAX_PATH, CapIniPath().c_str());
    c.outDir     = buf[0] ? std::wstring(buf) : CapDefaultDir();
    c.quality    = GetPrivateProfileIntW(L"capture", L"quality", 1, CapIniPath().c_str());
    c.viewMode   = GetPrivateProfileIntW(L"capture", L"view", 0, CapIniPath().c_str());
    c.aspectMode = GetPrivateProfileIntW(L"capture", L"aspect", 0, CapIniPath().c_str());
    c.audioMode  = GetPrivateProfileIntW(L"capture", L"audio", 1, CapIniPath().c_str());
    if (c.quality < 0 || c.quality > 2) c.quality = 1;
    if (c.viewMode < 0 || c.viewMode > 1) c.viewMode = 0;
    if (c.aspectMode < 0 || c.aspectMode > 1) c.aspectMode = 0;
    if (c.audioMode < 0 || c.audioMode > 2) c.audioMode = 1;
    return c;
}
static void SaveCapCfgFromUi() {
    std::wstring ini = CapIniPath();
    if (g_edCapDir) {
        wchar_t b[MAX_PATH] = {0};
        GetWindowTextW(g_edCapDir, b, MAX_PATH);
        WritePrivateProfileStringW(L"capture", L"dir", b, ini.c_str());
    }
    if (g_cbCapQual) {
        int v = (int)SendMessageW(g_cbCapQual, CB_GETCURSEL, 0, 0);
        if (v < 0) v = 1;
        wchar_t b[16]; swprintf(b, 16, L"%d", v);
        WritePrivateProfileStringW(L"capture", L"quality", b, ini.c_str());
    }
    if (g_cbCapView) {
        int v = (int)SendMessageW(g_cbCapView, CB_GETCURSEL, 0, 0);
        if (v < 0) v = 0;
        wchar_t b[16]; swprintf(b, 16, L"%d", v);
        WritePrivateProfileStringW(L"capture", L"view", b, ini.c_str());
    }
    if (g_cbCapAspect) {
        int v = (int)SendMessageW(g_cbCapAspect, CB_GETCURSEL, 0, 0);
        if (v < 0) v = 0;
        wchar_t b[16]; swprintf(b, 16, L"%d", v);
        WritePrivateProfileStringW(L"capture", L"aspect", b, ini.c_str());
    }
    if (g_cbCapAudio) {
        int v = (int)SendMessageW(g_cbCapAudio, CB_GETCURSEL, 0, 0);
        if (v < 0) v = 1;
        wchar_t b[16]; swprintf(b, 16, L"%d", v);
        WritePrivateProfileStringW(L"capture", L"audio", b, ini.c_str());
    }
}
static bool g_wasOpenXrRunning = false;
static bool g_exitingClient = false;

static bool LaunchDesktopModeProcess(std::wstring& errOut) {
    if (g_mainHwnd) DpCheckDeviceAutoSwitch(g_mainHwnd, true);
    std::wstring note;
    if (!HvEnsureGlassesDisplay(note)) {
        errOut = note.empty() ? L"眼镜屏未能切回扩展模式" : note;
        return false;
    }
    std::wstring dir = ExeDir() + L"\\desktop-mode";
    std::wstring exe = dir + L"\\DesktopMode.exe";
    if (!FileExists(exe)) {
        errOut = L"未找到桌面模式程序：" + exe;
        return false;
    }
    wchar_t args[64];
    swprintf(args, 64, L"--parent %lu", (unsigned long)GetCurrentProcessId());
    HINSTANCE r = ShellExecuteW(NULL, L"open", exe.c_str(), args, dir.c_str(), SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) {
        errOut = L"启动桌面模式失败（可能被安全软件拦截）";
        return false;
    }
    return true;
}

static void HomeCapHandleTimer(HWND h) {
    bool deskRec = DeskRunning() && (GetPrivateProfileIntW(L"capture", L"recording", 0, CapIniPath().c_str()) != 0);
    bool vrRec   = VrCap::IsRecording();
    bool recNow  = deskRec || vrRec;
    if (recNow != g_homeRecOn) {
        g_homeRecOn = recNow;
        if (g_btnCapRec) {
            SetWindowTextW(g_btnCapRec, g_homeRecOn ? L"● 停止录屏" : L"开始录屏");
            InvalidateRect(g_btnCapRec, NULL, TRUE);
        }
    }
    std::wstring vrErr = VrCap::TakeLastError();
    if (!vrErr.empty()) {
        SetMsg(L"VR 录屏失败：" + vrErr);
    }
    wchar_t lf[MAX_PATH] = {0};
    GetPrivateProfileStringW(L"capture", L"last_file", L"", lf, MAX_PATH, CapIniPath().c_str());
    std::wstring curFile = lf[0] ? std::wstring(lf) : VrCap::LastFile();
    if (!curFile.empty() && curFile != g_homeLastCapFile) {
        bool firstLoad = g_homeLastCapFile.empty();
        g_homeLastCapFile = curFile;
        if (!firstLoad && !g_homeRecOn) {
            size_t p = curFile.find_last_of(L"\\/");
            std::wstring base = (p == std::wstring::npos) ? curFile : curFile.substr(p + 1);
            SetMsg(L"已保存眼镜视角媒体：" + base);
        }
    }
    (void)h;
}

// ---------------- 四分页几何与切换 ----------------
static void SwitchPage(HWND h, int page) {
    if (page < 0 || page > 3) page = 0;
    if (g_pageInited && g_curPage == page) return;
    g_pageInited = true;
    g_curPage = page;
    int p0 = (page == 0) ? SW_SHOW : SW_HIDE;
    int p2 = (page == 2) ? SW_SHOW : SW_HIDE;
    int p3 = (page == 3) ? SW_SHOW : SW_HIDE;

    SendMessageW(h, WM_SETREDRAW, FALSE, 0);

    // Page 0: 首页
    if (g_btnStart)     ShowWindow(g_btnStart, p0);
    if (g_btnDesktop)   ShowWindow(g_btnDesktop, p0);
    if (g_btnRefresh)   ShowWindow(g_btnRefresh, p0);
    if (g_hStatus)      ShowWindow(g_hStatus, p0);
    if (g_mainSwitch)   ShowWindow(g_mainSwitch, (page == 0 && GetDrvState() != DS_PATCHED) ? SW_SHOW : SW_HIDE);
    if (g_capLblView)   ShowWindow(g_capLblView, p0);
    if (g_capLblAsp)    ShowWindow(g_capLblAsp, p0);
    if (g_capLblQual)   ShowWindow(g_capLblQual, p0);
    if (g_capLblDir)    ShowWindow(g_capLblDir, p0);
    if (g_cbCapView)    ShowWindow(g_cbCapView, p0);
    if (g_cbCapAspect)  ShowWindow(g_cbCapAspect, p0);
    if (g_cbCapQual)    ShowWindow(g_cbCapQual, p0);
    if (g_edCapDir)     ShowWindow(g_edCapDir, p0);
    if (g_btnCapBrowse) ShowWindow(g_btnCapBrowse, p0);
    if (g_btnCapOpen)   ShowWindow(g_btnCapOpen, p0);
    if (g_btnCapShot)   ShowWindow(g_btnCapShot, p0);
    if (g_btnCapRec)    ShowWindow(g_btnCapRec, p0);
    if (g_capLblAud)    ShowWindow(g_capLblAud, p0);
    if (g_cbCapAudio)   ShowWindow(g_cbCapAudio, p0);
    if (g_capHint)      ShowWindow(g_capHint, p0);

    // Page 1: 桌面投屏（内嵌 deskpanel.h）
    DpShowPage(h, page == 1);

    // Page 2: 设备与驱动
    if (g_advSwitch)   ShowWindow(g_advSwitch, p2);
    if (g_btnVrMode)   ShowWindow(g_btnVrMode, p2);
    if (g_btnCf20Pair) ShowWindow(g_btnCf20Pair, p2);
    if (g_btnPose)     ShowWindow(g_btnPose, p2);
    if (g_btnDiag)     ShowWindow(g_btnDiag, p2);
    if (g_btnOxr)      ShowWindow(g_btnOxr, p2);
    if (g_lblAmdVr)    ShowWindow(g_lblAmdVr, p2);
    if (g_cbAmdVr)     ShowWindow(g_cbAmdVr, p2);
    if (g_lblVrLaunch) ShowWindow(g_lblVrLaunch, p2);
    if (g_cbVrLaunch)  ShowWindow(g_cbVrLaunch, p2);
    if (g_devHint)     ShowWindow(g_devHint, p2);
    if (g_devLog)      ShowWindow(g_devLog, p2);

    // Page 3: 设置与关于
    if (g_chkAutoDesk)     ShowWindow(g_chkAutoDesk, p3);
    if (g_chkAutoBoot)     ShowWindow(g_chkAutoBoot, p3);
    if (g_chkKeepDeskDisc) ShowWindow(g_chkKeepDeskDisc, p3);
    for (int i = 0; i < 3; i++) if (g_themeRadio[i]) ShowWindow(g_themeRadio[i], p3);
    if (g_btnCheckUpd)  ShowWindow(g_btnCheckUpd, p3);
    if (g_btnGithubLog) ShowWindow(g_btnGithubLog, p3);
    if (g_lblUpdStatus) ShowWindow(g_lblUpdStatus, p3);
    if (g_aboutEdit)    ShowWindow(g_aboutEdit, p3);

    SendMessageW(h, WM_SETREDRAW, TRUE, 0);
    RedrawWindow(h, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_NOERASE | RDW_UPDATENOW);
}

static void LayoutChildren(HWND h) {
    RECT rc; GetClientRect(h, &rc);
    int W = rc.right, H = rc.bottom;
    const int navW = NavW();
    const int contentX = navW + S(18);
    const int contentW = W - navW - S(36);
    const int inP = S(16);

    // 左侧导航栏按钮
    for (int i = 0; i < 4; i++) {
        if (g_navBtns[i]) SetWindowPos(g_navBtns[i], NULL, 0, S(86 + i * 46), navW, S(40), SWP_NOZORDER);
    }

    // Page 0: 首页（快速启动 + 眼镜视角截屏/录屏 + 设备与运行状态）
    {
        int c1Y = S(70), c1H = S(104);
        int ax = contentX + inP, ay = c1Y + S(48);
        if (g_btnStart)   { SetWindowPos(g_btnStart,   NULL, ax, ay, S(242), S(36), SWP_NOZORDER); ax += S(254); }
        if (g_btnDesktop) { SetWindowPos(g_btnDesktop, NULL, ax, ay, S(148), S(36), SWP_NOZORDER); ax += S(160); }
        if (g_mainSwitch) {
            int swW = contentX + contentW - inP - ax;
            if (swW < S(120)) swW = S(120);
            SetWindowPos(g_mainSwitch, NULL, contentX + contentW - inP - swW, ay, swW, S(36), SWP_NOZORDER);
        }

        int cCapY = c1Y + c1H + S(12), cCapH = S(152);
        int cx = contentX + inP, innerW = contentW - inP * 2;
        int r1y = cCapY + S(44);
        int colW = (innerW - S(16)) / 3;
        if (g_capLblView)  SetWindowPos(g_capLblView,  NULL, cx,                      r1y + S(4), S(42), S(20), SWP_NOZORDER);
        if (g_cbCapView)   SetWindowPos(g_cbCapView,   NULL, cx + S(44),              r1y,        colW - S(48), S(160), SWP_NOZORDER);
        if (g_capLblAsp)   SetWindowPos(g_capLblAsp,   NULL, cx + colW + S(8),        r1y + S(4), S(42), S(20), SWP_NOZORDER);
        if (g_cbCapAspect) SetWindowPos(g_cbCapAspect, NULL, cx + colW + S(52),       r1y,        colW - S(48), S(160), SWP_NOZORDER);
        if (g_capLblQual)  SetWindowPos(g_capLblQual,  NULL, cx + colW * 2 + S(16),   r1y + S(4), S(42), S(20), SWP_NOZORDER);
        if (g_cbCapQual)   SetWindowPos(g_cbCapQual,   NULL, cx + colW * 2 + S(60),   r1y,        innerW - (colW * 2 + S(60)), S(160), SWP_NOZORDER);

        int r2y = cCapY + S(78);
        int openW = S(88), browseW = S(98);
        int edW = innerW - S(44) - browseW - openW - S(16);
        if (edW < S(140)) edW = S(140);
        if (g_capLblDir)    SetWindowPos(g_capLblDir,    NULL, cx,                          r2y + S(4), S(42), S(20), SWP_NOZORDER);
        if (g_edCapDir)     SetWindowPos(g_edCapDir,     NULL, cx + S(44),                  r2y + S(1), edW, S(24), SWP_NOZORDER);
        if (g_btnCapBrowse) SetWindowPos(g_btnCapBrowse, NULL, cx + S(44) + edW + S(8),     r2y,        browseW, S(26), SWP_NOZORDER);
        if (g_btnCapOpen)   SetWindowPos(g_btnCapOpen,   NULL, cx + S(44) + edW + browseW + S(16), r2y, openW, S(26), SWP_NOZORDER);

        int r3y = cCapY + S(112);
        if (g_btnCapShot) SetWindowPos(g_btnCapShot, NULL, cx,          r3y,        S(106), S(30), SWP_NOZORDER);
        if (g_btnCapRec)  SetWindowPos(g_btnCapRec,  NULL, cx + S(114), r3y,        S(148), S(30), SWP_NOZORDER);
        if (g_capLblAud)  SetWindowPos(g_capLblAud,  NULL, cx + S(272), r3y + S(6), S(42),  S(20), SWP_NOZORDER);
        if (g_cbCapAudio) SetWindowPos(g_cbCapAudio, NULL, cx + S(316), r3y + S(2), S(180), S(160), SWP_NOZORDER);
        if (g_capHint)    SetWindowPos(g_capHint,    NULL, cx + S(506), r3y + S(6), (innerW > S(506) ? innerW - S(506) : 0), S(20), SWP_NOZORDER);

        int c2Y = cCapY + cCapH + S(12);
        int c2H = H - c2Y - S(46);
        if (c2H < S(150)) c2H = S(150);
        if (g_btnRefresh) SetWindowPos(g_btnRefresh, NULL, contentX + contentW - inP - S(94), c2Y + S(6), S(94), S(26), SWP_NOZORDER);
        if (g_hStatus)    SetWindowPos(g_hStatus, NULL, contentX + inP, c2Y + S(46), contentW - inP * 2, c2H - S(56), SWP_NOZORDER);
    }

    // Page 1: 桌面投屏
    DpLayoutPage(h, contentX, contentW, H);

    // Page 2: 设备与驱动
    {
        int c1Y = S(70), c1H = S(230);
        int ax = contentX + inP, innerW = contentW - inP * 2;
        int r1y = c1Y + S(46), r2y = c1Y + S(90);
        if (g_advSwitch)   SetWindowPos(g_advSwitch,   NULL, ax,          r1y, S(186), S(34), SWP_NOZORDER);
        if (g_btnVrMode)   SetWindowPos(g_btnVrMode,   NULL, ax + S(196), r1y, S(246), S(34), SWP_NOZORDER);
        if (g_btnCf20Pair) SetWindowPos(g_btnCf20Pair, NULL, ax + S(452), r1y, S(174), S(34), SWP_NOZORDER);
        if (g_btnPose)     SetWindowPos(g_btnPose,     NULL, ax,          r2y, S(200), S(34), SWP_NOZORDER);
        if (g_btnDiag)     SetWindowPos(g_btnDiag,     NULL, ax + S(210), r2y, S(160), S(34), SWP_NOZORDER);
        if (g_btnOxr)      SetWindowPos(g_btnOxr,      NULL, ax + S(380), r2y, S(246), S(34), SWP_NOZORDER);

        int r3y = c1Y + S(134);
        if (g_lblAmdVr) SetWindowPos(g_lblAmdVr, NULL, ax,          r3y + S(4), S(196), S(22), SWP_NOZORDER);
        if (g_cbAmdVr)  SetWindowPos(g_cbAmdVr,  NULL, ax + S(200), r3y,        innerW - S(200), S(140), SWP_NOZORDER);

        int r4y = c1Y + S(168);
        if (g_lblVrLaunch) SetWindowPos(g_lblVrLaunch, NULL, ax,          r4y + S(4), S(196), S(22), SWP_NOZORDER);
        if (g_cbVrLaunch)  SetWindowPos(g_cbVrLaunch,  NULL, ax + S(200), r4y,        innerW - S(200), S(140), SWP_NOZORDER);

        if (g_devHint)  SetWindowPos(g_devHint,  NULL, ax, c1Y + S(202), innerW, S(20), SWP_NOZORDER);

        int c2Y = c1Y + c1H + S(14);
        int c2H = H - c2Y - S(46);
        if (c2H < S(110)) c2H = S(110);
        if (g_devLog) SetWindowPos(g_devLog, NULL, contentX + inP, c2Y + S(48), contentW - inP * 2, c2H - S(60), SWP_NOZORDER);
    }

    // Page 3: 设置与关于
    {
        int c1Y = S(70), c1H = S(162);
        int ax = contentX + inP, innerW = contentW - inP * 2;
        if (g_chkAutoDesk)     SetWindowPos(g_chkAutoDesk,     NULL, ax,          c1Y + S(48), S(246), S(24), SWP_NOZORDER);
        if (g_chkAutoBoot)     SetWindowPos(g_chkAutoBoot,     NULL, ax + S(260), c1Y + S(48), S(270), S(24), SWP_NOZORDER);
        if (g_chkKeepDeskDisc) SetWindowPos(g_chkKeepDeskDisc, NULL, ax,          c1Y + S(80), innerW, S(24), SWP_NOZORDER);
        for (int i = 0; i < 3; i++) if (g_themeRadio[i])
            SetWindowPos(g_themeRadio[i], NULL, ax + S(i * 165), c1Y + S(116), S(155), S(24), SWP_NOZORDER);

        int c2Y = c1Y + c1H + S(14);
        int c2H = H - c2Y - S(46);
        if (c2H < S(150)) c2H = S(150);
        if (g_btnCheckUpd)  SetWindowPos(g_btnCheckUpd,  NULL, ax,          c2Y + S(48), S(120), S(32), SWP_NOZORDER);
        if (g_btnGithubLog) SetWindowPos(g_btnGithubLog, NULL, ax + S(132), c2Y + S(48), S(226), S(32), SWP_NOZORDER);
        if (g_lblUpdStatus) SetWindowPos(g_lblUpdStatus, NULL, ax + S(370), c2Y + S(55), (innerW > S(370) ? innerW - S(370) : 0), S(22), SWP_NOZORDER);
        if (g_aboutEdit)    SetWindowPos(g_aboutEdit,    NULL, contentX + inP, c2Y + S(90), innerW, c2H - S(102), SWP_NOZORDER);
    }

    // 底部状态栏
    if (g_hMsg) SetWindowPos(g_hMsg, NULL, contentX, H - S(32), contentW, S(22), SWP_NOZORDER);
    InvalidateRect(h, NULL, FALSE);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    LRESULT tr = OnThemeMsg(h, m, w, l);
    if (tr != -1) return tr;
    switch (m) {
    case WM_CREATE: {
        g_mainHwnd = h;
        UpdateUiScale(h);
        EnsureFonts();
        ApplyWindowTheme(h);

        // 补丁模式下启动自动确保震动为翻译模式，并自愈缺失/空壳 cam_patch.ini
        EnsureCamPatchIni();
        if (GetDrvState() == DS_PATCHED && ReadIni().mode != 2) {
            std::wstring err;
            WriteIni(2, err);
        }

        // 左侧导航
        const wchar_t* navNames[4] = { L"首页", L"桌面投屏", L"设备与驱动", L"设置与关于" };
        for (int i = 0; i < 4; i++)
            g_navBtns[i] = Mk(h, L"BUTTON", navNames[i], BS_PUSHBUTTON, 0, 0, 10, 10, IDC_NAV_HOME + i, g_fontUi);

        // Page 0: 首页
        g_btnStart     = Mk(h, L"BUTTON", L"启动 VR 模式", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_START, g_fontBold);
        g_btnDesktop   = Mk(h, L"BUTTON", L"启动桌面模式", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_DESKTOP, g_fontBold);
        g_mainSwitch   = Mk(h, L"BUTTON", L"切换到补丁模式", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_MAIN_SWITCH, g_fontBold);
        g_btnRefresh   = Mk(h, L"BUTTON", L"刷新状态", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_REFRESH, g_fontUi);
        g_hStatus      = Mk(h, L"EDIT",   L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL, 0, 0, 10, 10, IDC_STATUS, NULL);
        SendMessageW(g_hStatus, WM_SETFONT, (WPARAM)g_fontUi, TRUE);

        // Page 0: 眼镜视角截屏与录屏卡片控件
        g_capLblView   = Mk(h, L"STATIC", L"视角:", SS_LEFT, 0, 0, 10, 10, IDC_CAP_LBL_VIEW, g_fontUi);
        g_cbCapView    = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 10, 10, IDC_CAP_VIEW, g_fontUi);
        SendMessageW(g_cbCapView, CB_ADDSTRING, 0, (LPARAM)L"单视角（左眼）");
        SendMessageW(g_cbCapView, CB_ADDSTRING, 0, (LPARAM)L"双视角（左右双眼）");

        g_capLblAsp    = Mk(h, L"STATIC", L"区域:", SS_LEFT, 0, 0, 10, 10, IDC_CAP_LBL_ASP, g_fontUi);
        g_cbCapAspect  = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 10, 10, IDC_CAP_ASPECT, g_fontUi);
        SendMessageW(g_cbCapAspect, CB_ADDSTRING, 0, (LPARAM)L"16:9（居中裁剪）");
        SendMessageW(g_cbCapAspect, CB_ADDSTRING, 0, (LPARAM)L"1:1（完整方形）");

        g_capLblQual   = Mk(h, L"STATIC", L"质量:", SS_LEFT, 0, 0, 10, 10, IDC_CAP_LBL_QUAL, g_fontUi);
        g_cbCapQual    = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 10, 10, IDC_CAP_QUAL, g_fontUi);
        SendMessageW(g_cbCapQual, CB_ADDSTRING, 0, (LPARAM)L"流畅（720p / 30fps）");
        SendMessageW(g_cbCapQual, CB_ADDSTRING, 0, (LPARAM)L"高清（1080p / 30fps）");
        SendMessageW(g_cbCapQual, CB_ADDSTRING, 0, (LPARAM)L"原画（高码率 / 高帧率）");

        g_capLblDir    = Mk(h, L"STATIC", L"目录:", SS_LEFT, 0, 0, 10, 10, IDC_CAP_LBL_DIR, g_fontUi);
        g_edCapDir     = Mk(h, L"EDIT",   L"", ES_READONLY | ES_AUTOHSCROLL | WS_BORDER, 0, 0, 10, 10, IDC_CAP_DIR, g_fontUi);
        g_btnCapBrowse = Mk(h, L"BUTTON", L"更改目录…", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_CAP_BROWSE, g_fontUi);
        g_btnCapOpen   = Mk(h, L"BUTTON", L"打开目录", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_CAP_OPEN, g_fontUi);
        g_btnCapShot   = Mk(h, L"BUTTON", L"眼镜截屏", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_CAP_SHOT, g_fontBold);
        g_btnCapRec    = Mk(h, L"BUTTON", L"开始录屏", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_CAP_REC, g_fontBold);
        g_capLblAud    = Mk(h, L"STATIC", L"音频:", SS_LEFT, 0, 0, 10, 10, IDC_CAP_LBL_AUD, g_fontUi);
        g_cbCapAudio   = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 10, 10, IDC_CAP_AUDIO, g_fontUi);
        SendMessageW(g_cbCapAudio, CB_ADDSTRING, 0, (LPARAM)L"无音频（静音）");
        SendMessageW(g_cbCapAudio, CB_ADDSTRING, 0, (LPARAM)L"仅内部音频");
        SendMessageW(g_cbCapAudio, CB_ADDSTRING, 0, (LPARAM)L"麦克风 + 内部音频");
        g_capHint      = Mk(h, L"STATIC", L"桌面/VR 通用采集",
                            SS_LEFT | SS_ENDELLIPSIS, 0, 0, 10, 10, IDC_CAP_HINT, g_fontSub);

        // Page 1: 桌面投屏（先初始化 g_dpIni）
        DpCreatePage(h);

        // 载入截屏录屏持久配置
        {
            VrCapCfg cc = ReadCapCfg();
            SendMessageW(g_cbCapView,   CB_SETCURSEL, cc.viewMode, 0);
            SendMessageW(g_cbCapAspect, CB_SETCURSEL, cc.aspectMode, 0);
            SendMessageW(g_cbCapQual,   CB_SETCURSEL, cc.quality, 0);
            SendMessageW(g_cbCapAudio,  CB_SETCURSEL, cc.audioMode, 0);
            SetWindowTextW(g_edCapDir,  cc.outDir.c_str());
        }

        // Page 2: 设备与驱动
        g_advSwitch   = Mk(h, L"BUTTON", L"切换华为VR原厂驱动", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_ADV_SWITCH, g_fontBold);
        g_btnVrMode   = Mk(h, L"BUTTON", HvFindGlassesDisplay() ? L"切换为直连模式" : L"切换为扩展模式", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_ADV_VRMODE, g_fontBold);
        g_btnCf20Pair = Mk(h, L"BUTTON", L"3DoF 手柄手动配对…", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_DP_CF20PAIR, g_fontUi);
        g_btnPose     = Mk(h, L"BUTTON", L"手柄姿态微调（旋转）…", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_ADV_POSE, g_fontUi);
        g_btnDiag     = Mk(h, L"BUTTON", L"导出诊断日志…", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_ADV_DIAG, g_fontBold);
        g_btnOxr      = Mk(h, L"BUTTON", L"华为 VR · OpenXR 组件…", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_ADV_OXR, g_fontUi);
        g_lblAmdVr    = Mk(h, L"STATIC", L"SteamVR 非 N 卡兼容模式:", SS_LEFT, 0, 0, 10, 10, IDC_AMDVR_LBL, g_fontUi);
        g_cbAmdVr     = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 10, 10, IDC_AMDVR_MODE, g_fontUi);
        SendMessageW(g_cbAmdVr, CB_ADDSTRING, 0, (LPARAM)L"方案 A：扩展模式（默认，稳定兼容 A 卡/核显）");
        SendMessageW(g_cbAmdVr, CB_ADDSTRING, 0, (LPARAM)L"方案 B：实验性原生直连（性能更优，尝试 A 卡直连）");
        SendMessageW(g_cbAmdVr, CB_SETCURSEL, GetAmdVrMode(), 0);
        g_lblVrLaunch = Mk(h, L"STATIC", L"默认 VR 启动方式:", SS_LEFT, 0, 0, 10, 10, IDC_DEV_VRLAUNCH_LBL, g_fontUi);
        g_cbVrLaunch  = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 10, 10, IDC_DEV_VRLAUNCH_MODE, g_fontUi);
        SendMessageW(g_cbVrLaunch, CB_ADDSTRING, 0, (LPARAM)L"SteamVR（通用，支持华为 VR 与 AR 眼镜）");
        SendMessageW(g_cbVrLaunch, CB_ADDSTRING, 0, (LPARAM)L"OnlyLix的OpenXR（仅适用于华为 VR 眼镜）");
        SendMessageW(g_cbVrLaunch, CB_SETCURSEL, (ReadVrLaunchMode() == 2) ? 1 : 0, 0);
        g_devHint     = Mk(h, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 0, 0, 10, 10, IDC_DEV_HINT, g_fontSub);
        g_devLog      = Mk(h, L"EDIT",   L"提示：点击上方按钮执行驱动切换、华为 VR OpenXR 组件管理或直连/扩展显示模式切换，操作结果将在此处显示。\r\n说明：OnlyLix 的 OpenXR 组件仅适用于华为 VR（Huawei VR Glass）眼镜，多品牌 AR 眼镜请直接使用 SteamVR 模式。\r\n提示：SteamVR 将以管理员身份启动（确保头显内可正常操作窗口；如同时使用 Quest 助手/串流工具，请同样以管理员身份运行即可正常启动）。",
                         ES_MULTILINE | ES_READONLY | WS_VSCROLL, 0, 0, 10, 10, IDC_DEV_LOG, NULL);
        SendMessageW(g_devLog, WM_SETFONT, (WPARAM)g_fontUi, TRUE);

        // Page 3: 设置与关于
        g_chkAutoDesk = Mk(h, L"BUTTON", L"桌面模式跟随客户端开启", BS_AUTOCHECKBOX, 0, 0, 10, 10, IDC_AUTOSTART_DESK, g_fontUi);
        g_chkAutoBoot = Mk(h, L"BUTTON", L"开机自启（最小化到托盘）", BS_AUTOCHECKBOX, 0, 0, 10, 10, IDC_AUTOSTART_BOOT, g_fontUi);
        g_chkKeepDeskDisc = Mk(h, L"BUTTON", L"眼镜断连时保持桌面模式运行（不勾选则断连 15 秒后自动关闭）", BS_AUTOCHECKBOX, 0, 0, 10, 10, IDC_KEEP_DESK_DISC, g_fontUi);
        if (GetBootAutostart()) SendMessageW(g_chkAutoBoot, BM_SETCHECK, BST_CHECKED, 0);
        if (GetPrivateProfileIntW(L"general", L"autostart_desk", 0, ClientIni().c_str()))
            SendMessageW(g_chkAutoDesk, BM_SETCHECK, BST_CHECKED, 0);
        if (GetPrivateProfileIntW(L"general", L"keep_desk_on_disconnect", 0, ClientIni().c_str()))
            SendMessageW(g_chkKeepDeskDisc, BM_SETCHECK, BST_CHECKED, 0);
        const wchar_t* tn[3] = { L"外观：跟随系统", L"外观：浅色", L"外观：深色" };
        for (int i = 0; i < 3; i++)
            g_themeRadio[i] = Mk(h, L"BUTTON", tn[i], BS_AUTORADIOBUTTON | (i == 0 ? WS_GROUP : 0),
                                 0, 0, 10, 10, IDC_THEME_AUTO + i, g_fontUi);
        ThemeRefresh();
        g_btnCheckUpd  = Mk(h, L"BUTTON", L"检查更新", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_UPD_CHECK, g_fontBold);
        g_btnGithubLog = Mk(h, L"BUTTON", L"前往 GitHub 查看完整日志", BS_PUSHBUTTON, 0, 0, 10, 10, IDC_UPD_GITHUB, g_fontUi);
        g_lblUpdStatus = Mk(h, L"STATIC", L"当前版本：v1.6.5", SS_LEFT | SS_ENDELLIPSIS, 0, 0, 10, 10, IDC_UPD_STATUS, g_fontSub);
        g_aboutEdit    = Mk(h, L"EDIT", kChangelog, ES_MULTILINE | ES_READONLY | WS_VSCROLL, 0, 0, 10, 10, IDC_ABOUT_EDIT, NULL);
        SendMessageW(g_aboutEdit, WM_SETFONT, (WPARAM)g_fontUi, TRUE);

        // 底部反馈条
        g_hMsg = Mk(h, L"STATIC", L"就绪", SS_LEFT | SS_ENDELLIPSIS, 0, 0, 10, 10, IDC_MSG, g_fontSub);

        UiApplyModernControls(h, g_dark);
        LayoutChildren(h);
        SwitchPage(h, 0);
        DpCheckDeviceAutoSwitch(h, true);
        RefreshStatus();
        UpdateModeButtons();
        SetTimer(h, IDC_TIMER, 3000, NULL);
        SetTimer(h, IDC_TIMER_DP, 50, NULL);
        TrayAdd(h, true);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC screenDc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        int W = rc.right, H = rc.bottom;
        if (W <= 0 || H <= 0) { EndPaint(h, &ps); return 0; }
        HDC dc = CreateCompatibleDC(screenDc);
        HBITMAP memBmp = CreateCompatibleBitmap(screenDc, W, H);
        HGDIOBJ oldBmp = SelectObject(dc, memBmp);

        FillRect(dc, &rc, g_brBg ? g_brBg : (HBRUSH)(COLOR_WINDOW + 1));
        const int navW = NavW();
        const int contentX = navW + S(18);
        const int contentW = W - navW - S(36);
        EnsureFonts();

        // 1) 左侧导航栏背景 + 右侧细分割线
        RECT sideR = { 0, 0, navW, H };
        FillRect(dc, &sideR, g_brSide ? g_brSide : (HBRUSH)(COLOR_WINDOW + 1));
        HPEN divPen = CreatePen(PS_SOLID, 1, ThBorder());
        HGDIOBJ op = SelectObject(dc, divPen);
        MoveToEx(dc, navW - 1, 0, NULL);
        LineTo(dc, navW - 1, H);
        SelectObject(dc, op);
        DeleteObject(divPen);

        // 侧边栏品牌区
        SetBkMode(dc, TRANSPARENT);
        HGDIOBJ of = SelectObject(dc, g_fontLogo ? g_fontLogo : g_fontTitle);
        SetTextColor(dc, ThText());
        RECT br1 = { S(14), S(16), navW - S(8), S(44) };
        DrawTextW(dc, L"XGlassDesktop", -1, &br1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, g_fontSub);
        SetTextColor(dc, ThSub());
        RECT br2 = { S(14), S(44), navW - S(8), S(64) };
        DrawTextW(dc, L"VR / AR v1.6.5", -1, &br2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        // 2) 右侧内容区顶部标题栏 + 运行态胶囊（使用缓存，零进程快照开销）
        const wchar_t* pageTitles[4] = { L"首页概览", L"桌面投屏与空间设置", L"设备与驱动管理", L"常规设置与关于" };
        const wchar_t* pageSubs[4]   = {
            L"一键启动 VR 模式与独立 3DoF 桌面模式，实时监控头显状态",
            L"勾选投屏屏幕（支持多屏弧面），所有参数实时热生效",
            L"驱动模式切换、默认 VR 启动方式、华为 VR OpenXR 与日志诊断",
            L"开机自启、主题外观切换与版本更新记录"
        };
        SelectObject(dc, g_fontTitle);
        SetTextColor(dc, ThText());
        RECT pt = { contentX, S(14), contentX + contentW - S(210), S(42) };
        DrawTextW(dc, pageTitles[g_curPage], -1, &pt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, g_fontSub);
        SetTextColor(dc, ThSub());
        RECT psb = { contentX, S(42), contentX + contentW - S(210), S(62) };
        DrawTextW(dc, pageSubs[g_curPage], -1, &psb, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, of);

        RefreshRunStateCache(false);
        bool svr = g_cachedSvr, oxr = g_cachedOxr, desk = g_cachedDesk;
        const wchar_t* pillTxt = svr ? L"● SteamVR 运行中"
                               : (oxr ? L"● OnlyLix的OpenXR 运行中"
                               : (desk ? L"● 桌面模式运行中" : L"○ 空闲待机"));
        COLORREF pillBg = (svr || oxr) ? ThAccent() : (desk ? ThGreen() : ThBtn());
        COLORREF pillFg = (desk || svr || oxr) ? RGB(255, 255, 255) : ThSub();
        DrawPill(dc, contentX + contentW - S(196), S(22), S(196), S(28), pillBg, pillFg, pillTxt);

        // 3) 当前页卡片
        if (g_curPage == 0) {
            int c1Y = S(70), c1H = S(104);
            int cCapY = c1Y + c1H + S(12), cCapH = S(152);
            int c2Y = cCapY + cCapH + S(12);
            int c2H = H - c2Y - S(46); if (c2H < S(150)) c2H = S(150);
            DrawCard(dc, contentX, c1Y,   contentW, c1H,   L"快速启动");
            DrawCard(dc, contentX, cCapY, contentW, cCapH, L"眼镜视角截屏与录屏（桌面模式 / SteamVR / OnlyLix的OpenXR）");
            DrawCard(dc, contentX, c2Y,   contentW, c2H,   L"设备与运行状态");
        } else if (g_curPage == 1) {
            DpPaintPage(dc, contentX, contentW, H);
        } else if (g_curPage == 2) {
            int c1Y = S(70), c1H = S(230);
            int c2Y = c1Y + c1H + S(14);
            int c2H = H - c2Y - S(46); if (c2H < S(110)) c2H = S(110);
            DrawCard(dc, contentX, c1Y, contentW, c1H, L"驱动、默认 VR 模式与显示模式维护");
            DrawCard(dc, contentX, c2Y, contentW, c2H, L"操作日志与诊断结果");
        } else if (g_curPage == 3) {
            int c1Y = S(70), c1H = S(162);
            int c2Y = c1Y + c1H + S(14);
            int c2H = H - c2Y - S(46); if (c2H < S(150)) c2H = S(150);
            DrawCard(dc, contentX, c1Y, contentW, c1H, L"启动与外观");
            DrawCard(dc, contentX, c2Y, contentW, c2H, L"关于与更新");
        }

        BitBlt(screenDc, ps.rcPaint.left, ps.rcPaint.top,
               ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top,
               dc, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
        SelectObject(dc, oldBmp);
        DeleteObject(memBmp);
        DeleteDC(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        if (w != SIZE_MINIMIZED) LayoutChildren(h);
        return 0;
    case WM_DISPLAYCHANGE:
        DpRefreshMonitorChecks(h);
        return 0;
    case WM_HSCROLL:
        DpHandleHScroll(h, LOWORD(w));
        return 0;
    case WM_DPICHANGED: {
        UpdateUiScale(h);
        EnsureFonts(true, h);
        const RECT* sug = (const RECT*)l;
        if (sug) {
            int nw = sug->right - sug->left;
            int nh = sug->bottom - sug->top;
            HMONITOR hm = MonitorFromRect(sug, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
            if (hm && GetMonitorInfoW(hm, &mi)) {
                int maxW = (int)((mi.rcWork.right - mi.rcWork.left) * 0.94f);
                int maxH = (int)((mi.rcWork.bottom - mi.rcWork.top) * 0.94f);
                if (nw > maxW) nw = maxW;
                if (nh > maxH) nh = maxH;
            }
            SetWindowPos(h, NULL, sug->left, sug->top, nw, nh, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        LayoutChildren(h);
        RedrawWindow(h, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE | RDW_UPDATENOW);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mm = (MINMAXINFO*)l;
        int minW = S(860), minH = S(640);
        HMONITOR hm = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
        if (hm && GetMonitorInfoW(hm, &mi)) {
            int maxW = (mi.rcWork.right - mi.rcWork.left) - 24;
            int maxH = (mi.rcWork.bottom - mi.rcWork.top) - 24;
            if (minW > maxW) minW = maxW;
            if (minH > maxH) minH = maxH;
        }
        mm->ptMinTrackSize.x = minW;
        mm->ptMinTrackSize.y = minH;
        return 0;
    }
    case WM_TRAYICON:
        if (LOWORD(l) == WM_LBUTTONDBLCLK) { ShowWindow(h, SW_RESTORE); SetForegroundWindow(h); }
        else if (LOWORD(l) == WM_RBUTTONUP) {
            HMENU m = CreatePopupMenu();
            AppendMenuW(m, MF_STRING, IDC_TRAY_SHOW, L"显示主界面");
            bool desk = DeskRunning(), svr = SteamVrRunning(), oxr = OpenXrRunning();
            {
                std::wstring st = desk ? L"状态：桌面模式运行中"
                                : (svr ? L"状态：VR 模式（SteamVR）运行中"
                                : (oxr ? L"状态：VR 模式（OnlyLix的OpenXR）运行中" : L"状态：空闲"));
                AppendMenuW(m, MF_STRING | MF_GRAYED, 0, st.c_str());
            }
            AppendMenuW(m, MF_SEPARATOR, 0, NULL);
            AppendMenuW(m, MF_STRING, IDC_TRAY_EXIT, L"退出");
            POINT pt; GetCursorPos(&pt);
            SetForegroundWindow(h);
            int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, h, NULL);
            DestroyMenu(m);
            if (cmd == IDC_TRAY_SHOW) { ShowWindow(h, SW_RESTORE); SetForegroundWindow(h); }
            else if (cmd == IDC_TRAY_EXIT) {
                g_exitingClient = true;
                g_wasOpenXrRunning = false;
                VrCap::StopRecording();
                if (DeskRunning()) StopDesktop();
                OpenXrStopClient();
                DpShutdownVirtualDisplays();
                DestroyWindow(h);
            }
        }
        return 0;
    case WM_APP_UPD_RESULT: {
        UpdCheckResult* res = (UpdCheckResult*)l;
        if (res) {
            if (g_btnCheckUpd) EnableWindow(g_btnCheckUpd, TRUE);
            if (res->ok) {
                if (res->hasNewer) {
                    std::wstring st = L"发现新版本：" + res->latestTag + L"（当前 v" + kClientVer + L"）";
                    if (g_lblUpdStatus) SetWindowTextW(g_lblUpdStatus, st.c_str());
                    SetMsg(st);
                    std::wstring ask = st + L"\n\n是否立即前往 GitHub Release 页面下载？";
                    if (MessageBoxW(h, ask.c_str(), L"XGlassDesktop 检查更新", MB_YESNO | MB_ICONINFORMATION) == IDYES) {
                        ShellExecuteW(NULL, L"open", res->releaseUrl.c_str(), NULL, NULL, SW_SHOWNORMAL);
                    }
                } else {
                    std::wstring st = L"已是最新版本（" + res->latestTag + L"）";
                    if (g_lblUpdStatus) SetWindowTextW(g_lblUpdStatus, st.c_str());
                    SetMsg(st);
                }
            } else {
                if (g_lblUpdStatus) SetWindowTextW(g_lblUpdStatus, L"检查更新失败（可点右侧跳转 GitHub）");
                SetMsg(res->err);
            }
            delete res;
        }
        return 0;
    }
    case WM_TIMER:
        if (w == IDC_TIMER) {
            bool oxrNow = OpenXrIsRunning();
            if (g_wasOpenXrRunning && !oxrNow && !g_exitingClient && !SteamVrRunning() && !DeskRunning()) {
                g_wasOpenXrRunning = false;
                OpenXrRestoreSteamVrRuntime(nullptr);
                std::wstring deskErr;
                if (LaunchDesktopModeProcess(deskErr)) {
                    SetMsg(L"检测到 OnlyLix的OpenXR 已退出，已恢复 SteamVR OpenXR 运行时并自动开启桌面模式");
                } else {
                    SetMsg(L"检测到 OnlyLix的OpenXR 已退出，已恢复 SteamVR OpenXR 运行时（自动切桌面模式未就绪：" + deskErr + L"）");
                }
            } else {
                g_wasOpenXrRunning = oxrNow;
            }
            bool deskNow = DeskRunning();
            if (g_prevDeskRunning && !deskNow && !SteamVrRunning()) {
                arglasses::DeviceInfo arInfo{};
                if (HvIsArGlassesActive(&arInfo) && arInfo.supportsHid3D) {
                    arglasses::DisplayInfo di = arglasses::FindDisplay();
                    if (di.found && di.is3D) {
                        arglasses::SetMode2D();
                    }
                }
            }
            g_prevDeskRunning = deskNow;
            Cf20AutoPairSetPaused(SteamVrRunning() || oxrNow || deskNow);
            {
                std::wstring oxrNote;
                OpenXrTickAutoSwitch(&oxrNote);
                if (!oxrNote.empty()) SetMsg(oxrNote);
            }
            RefreshStatus();
            UpdateModeButtons();
            static ULONGLONG lastGuardTick = 0;
            ULONGLONG nowTick = GetTickCount64();
            if (lastGuardTick == 0 || nowTick - lastGuardTick >= 10000ULL) {
                lastGuardTick = nowTick;
                EnforcePatchModeGuard();
            }
            static ULONGLONG lastAutoDeskTryTick = 0;
            static ULONGLONG sDeskDiscSince = 0;
            bool connNow = HasAnyGlassesConnected();
            if (DeskRunning()) {
                bool keepOnDisc = (GetPrivateProfileIntW(L"general", L"keep_desk_on_disconnect", 0, ClientIni().c_str()) != 0);
                if (connNow || keepOnDisc) {
                    sDeskDiscSince = 0;
                } else {
                    if (sDeskDiscSince == 0) {
                        sDeskDiscSince = nowTick;
                    } else if (nowTick - sDeskDiscSince >= 15000ULL) {
                        StopDesktop(false);
                        sDeskDiscSince = 0;
                        g_prevDeskRunning = false;
                        // 不置 g_deskManualStopped = true，确保重新插入眼镜后仍可按自动启动策略拉起桌面模式
                        RefreshStatus();
                        UpdateModeButtons();
                        SetMsg(L"检测到眼镜已断连超过 15 秒，已自动关闭桌面模式");
                    }
                }
            } else {
                sDeskDiscSince = 0;
            }
            if (!connNow) {
                g_deskManualStopped = false;
                g_prevGlassesConn = false;
                lastAutoDeskTryTick = 0;
            } else {
                bool justConnected = !g_prevGlassesConn;
                g_prevGlassesConn = true;
                if (GetPrivateProfileIntW(L"general", L"autostart_desk", 0, ClientIni().c_str()) != 0
                    && !DeskRunning() && !SteamVrRunning() && !OpenXrRunning() && !g_deskManualStopped) {
                    if (justConnected || lastAutoDeskTryTick == 0 || (nowTick - lastAutoDeskTryTick >= 8000ULL)) {
                        lastAutoDeskTryTick = nowTick;
                        std::wstring autoErr;
                        if (LaunchDesktopModeProcess(autoErr)) {
                            g_prevDeskRunning = true;
                            SetMsg(L"检测到设备已连接，已自动启动桌面模式");
                            UpdateModeButtons();
                        } else if (!autoErr.empty()) {
                            SetMsg(L"自动启动桌面模式未就绪：" + autoErr);
                        }
                    }
                }
            }
            return 0;
        } else if (w == IDC_TIMER_DP) {
            DpHandleTimer(h);
            HomeCapHandleTimer(h);
            return 0;
        }
        break;
    case WM_COMMAND: {
        int id = LOWORD(w);
        if (DpHandleCommand(h, w)) {
            return 0;
        }
        std::wstring msg;
        switch (id) {
        case IDC_NAV_HOME: SwitchPage(h, 0); return 0;
        case IDC_NAV_DESK: SwitchPage(h, 1); return 0;
        case IDC_NAV_DEV:  SwitchPage(h, 2); return 0;
        case IDC_NAV_SET:  SwitchPage(h, 3); return 0;
        case IDC_REFRESH: RefreshStatus(); SetMsg(L"状态已刷新"); return 0;
        case IDC_START: {
            bool svrR = SteamVrRunning(), oxrR = OpenXrRunning();
            if (svrR) {
                std::wstring r;
                if (KillSteamVr(r)) SetMsg(L"已关闭 VR 模式（SteamVR）");
                else SetMsg(L"部分进程无法结束（权限不足）");
                Sleep(1200);
                RefreshStatus(); UpdateModeButtons(); return 0;
            }
            if (oxrR) {
                g_wasOpenXrRunning = false;
                SetMsg(L"正在关闭 VR 模式（OnlyLix的OpenXR）并恢复 SteamVR OpenXR 运行时…"); UpdateWindow(g_hMsg);
                OpenXrStopClient();
                SetMsg(L"正在切回扩展模式并自动开启桌面模式…"); UpdateWindow(g_hMsg);
                std::wstring deskErr;
                if (LaunchDesktopModeProcess(deskErr)) {
                    SetMsg(L"已关闭 VR 模式（OnlyLix的OpenXR），已恢复 SteamVR 运行时并自动开启桌面模式");
                } else {
                    SetMsg(L"已关闭 VR 模式（OnlyLix的OpenXR），但自动开启桌面模式失败：" + deskErr);
                }
                RefreshStatus(); UpdateModeButtons(); return 0;
            }
            int pick = HvIsArGlassesActive(NULL) ? 1 : ReadVrLaunchMode(); // AR 眼镜恒用 SteamVR；华为 VR 按「设备与驱动」默认启动方式
            if (pick == 1) {
                if (GetDrvState() != DS_PATCHED) {
                    MessageBoxW(h, L"当前不是补丁模式：请先在「设备与驱动」中切换到补丁模式后再启动 SteamVR。",
                                L"XGlassDesktop", MB_OK | MB_ICONINFORMATION);
                    return 0;
                }
                g_wasOpenXrRunning = false;
                if (DeskRunning()) StopDesktop(false);
                if (OpenXrRunning()) OpenXrStopClient();
                {
                    arglasses::DeviceInfo arInfo{};
                    if (HvIsArGlassesActive(&arInfo)) {
                        const wchar_t* arName = (arInfo.displayNameW && arInfo.displayNameW[0]) ? arInfo.displayNameW : L"AR 眼镜";
                        SetMsg(Fmt(L"正在将 %s 切换为 3840×1080 3D 模式并启动 SteamVR…", arName));
                        UpdateWindow(g_hMsg);
                        arglasses::Ensure3DDisplay(5500);
                    }
                }
                StartSteamVr(msg);
                if (g_devLog) SetWindowTextW(g_devLog, msg.c_str());
                SetMsg(msg); RefreshStatus(); UpdateModeButtons(); return 0;
            } else {
                // 仅在启动 OpenXR 且未检测到组件时提示配置/下载
                if (OpenXrFindHuaweiDir().empty()) {
                    std::wstring note;
                    bool located = OpenXrPromptInstallOrLocate(h, &note);
                    if (!note.empty()) SetMsg(note);
                    RefreshStatus();
                    if (!located) return 0;
                }
                if (DeskRunning()) StopDesktop(false);
                if (SteamVrRunning()) {
                    std::wstring rr; KillSteamVr(rr);
                    SetMsg(L"正在关闭 SteamVR…"); UpdateWindow(g_hMsg);
                    Sleep(800);
                }
                Cf20AutoPairSetPaused(true);
                SetMsg(L"正在切换头显为扩展模式并启动 VR 模式（OnlyLix的OpenXR）…"); UpdateWindow(g_hMsg);
                if (!OpenXrStartClient(msg)) {
                    MessageBoxW(h, msg.c_str(), L"XGlassDesktop", MB_OK | MB_ICONWARNING);
                }
                if (g_devLog) SetWindowTextW(g_devLog, msg.c_str());
                SetMsg(msg);
                RefreshStatus(); UpdateModeButtons(); return 0;
            }
        }
        case IDC_DEV_VRLAUNCH_MODE: {
            if (HIWORD(w) == CBN_SELCHANGE && g_cbVrLaunch) {
                int sel = (int)SendMessageW(g_cbVrLaunch, CB_GETCURSEL, 0, 0);
                int mode = (sel == 1) ? 2 : 1;
                SaveVrLaunchMode(mode);
                UpdateModeButtons();
                SetMsg(mode == 2
                    ? L"默认 VR 启动方式已设为：OnlyLix的OpenXR（仅适用于华为 VR 眼镜，AR 眼镜将自动使用 SteamVR）"
                    : L"默认 VR 启动方式已设为：SteamVR（通用，支持华为 VR 与 AR 眼镜）");
            }
            return 0;
        }
        case IDC_STOP: {
            std::wstring r;
            if (!SteamVrRunning()) { SetMsg(L"SteamVR 未在运行"); return 0; }
            if (KillSteamVr(r)) SetMsg(L"已关闭 SteamVR"); else SetMsg(L"部分进程无法结束（权限不足）");
            Sleep(1200); RefreshStatus(); return 0;
        }
        case IDC_AUTOSTART_DESK: {
            int on = (SendDlgItemMessageW(h, IDC_AUTOSTART_DESK, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            wchar_t b[8]; swprintf(b, 8, L"%d", on);
            WritePrivateProfileStringW(L"general", L"autostart_desk", b, ClientIni().c_str());
            if (on) g_deskManualStopped = false;
            SetMsg(on ? L"已开启：检测到设备连接时自动进入桌面模式" : L"已关闭：不再自动启动桌面模式");
            return 0;
        }
        case IDC_AUTOSTART_BOOT: {
            bool on = SendDlgItemMessageW(h, IDC_AUTOSTART_BOOT, BM_GETCHECK, 0, 0) == BST_CHECKED;
            SetBootAutostart(on);
            SetMsg(on ? L"已开启开机自启（启动后最小化到托盘）" : L"已关闭开机自启");
            return 0;
        }
        case IDC_KEEP_DESK_DISC: {
            int on = (SendDlgItemMessageW(h, IDC_KEEP_DESK_DISC, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            wchar_t b[8]; swprintf(b, 8, L"%d", on);
            WritePrivateProfileStringW(L"general", L"keep_desk_on_disconnect", b, ClientIni().c_str());
            SetMsg(on ? L"已开启：眼镜断连时保持桌面模式运行"
                      : L"已关闭：眼镜断连超过 15 秒将自动关闭桌面模式");
            return 0;
        }
        case IDC_THEME_AUTO:
        case IDC_THEME_LIGHT:
        case IDC_THEME_DARK: {
            int v = (id == IDC_THEME_AUTO) ? 0 : (id == IDC_THEME_LIGHT ? 1 : 2);
            SaveTheme(v); LoadTheme(); RebuildBrushes(); ThemeRefresh(); RepaintAll();
            SetMsg(L"外观主题已更新");
            return 0;
        }
        case IDC_OXR_MODE:
        case IDC_OXR_3DOF:
            return 0;
        case IDC_UPD_CHECK: {
            if (g_btnCheckUpd) EnableWindow(g_btnCheckUpd, FALSE);
            if (g_lblUpdStatus) SetWindowTextW(g_lblUpdStatus, L"正在连接 GitHub 检查更新…");
            SetMsg(L"正在检查 GitHub 最新版本…");
            UiCheckGithubUpdateAsync(h, kClientVer);
            return 0;
        }
        case IDC_UPD_GITHUB: {
            ShellExecuteW(NULL, L"open", L"https://github.com/fkun1754/HwVRGlassLite/releases", NULL, NULL, SW_SHOWNORMAL);
            SetMsg(L"已打开 GitHub Releases 页面");
            return 0;
        }
        case IDC_AMDVR_MODE: {
            if (HIWORD(w) == CBN_SELCHANGE && g_cbAmdVr) {
                int sel = (int)SendMessageW(g_cbAmdVr, CB_GETCURSEL, 0, 0);
                SaveAmdVrMode(sel == 1 ? 1 : 0);
                SetMsg(sel == 1
                    ? L"已切换 SteamVR 非 N 卡兼容模式：方案 B（实验性原生直连，性能更优，重启 SteamVR 生效）"
                    : L"已切换 SteamVR 非 N 卡兼容模式：方案 A（扩展模式，重启 SteamVR 生效）");
            }
            return 0;
        }
        case IDC_DESKTOP: {
            if (DeskRunning()) {
                g_deskManualStopped = true;
                StopDesktop();
                SetMsg(L"已关闭桌面模式"); RefreshStatus(); UpdateModeButtons(); return 0;
            }
            g_deskManualStopped = false;
            if (SteamVrRunning()) {
                std::wstring rr; KillSteamVr(rr);
                SetMsg(L"正在关闭 SteamVR…"); UpdateWindow(g_hMsg);
            }
            if (OpenXrRunning()) {
                g_wasOpenXrRunning = false;
                OpenXrStopClient();
                SetMsg(L"正在关闭 OnlyLix的OpenXR 模式…"); UpdateWindow(g_hMsg);
            }
            SetMsg(HvIsArGlassesActive(NULL)
                ? Fmt(L"正在将 %s 切换为 3840×1080 3D 模式…", HvArDeviceNameW().c_str())
                : L"正在把眼镜屏切回扩展模式…");
            UpdateWindow(g_hMsg);
            DpCheckDeviceAutoSwitch(h, true);
            {
                std::wstring note;
                if (!HvEnsureGlassesDisplay(note)) {
                    std::wstring m = L"桌面模式没启动：眼镜屏未能切换为扩展模式。\n\n" + note +
                                     L"\n\n临时办法：拔插一次眼镜的 USB-C 线（或重启眼镜），再点一次「启动桌面模式」。";
                    MessageBoxW(h, m.c_str(), L"XGlassDesktop", MB_OK | MB_ICONWARNING);
                    SetMsg(L"眼镜屏未就绪，桌面模式未启动（详见 display_switch.log）");
                    RefreshStatus(); UpdateModeButtons();
                    return 0;
                }
            }
            std::wstring dir = ExeDir() + L"\\desktop-mode";
            std::wstring exe = dir + L"\\DesktopMode.exe";
            if (!FileExists(exe)) {
                std::wstring m = L"未找到桌面模式程序：\n" + exe +
                                 L"\n\n请把 desktop-mode 文件夹放到程序目录下。";
                MessageBoxW(h, m.c_str(), L"XGlassDesktop", MB_OK | MB_ICONWARNING);
                return 0;
            }
            wchar_t args[64];
            swprintf(args, 64, L"--parent %lu", (unsigned long)GetCurrentProcessId());
            HINSTANCE r = ShellExecuteW(NULL, L"open", exe.c_str(), args, dir.c_str(), SW_SHOWNORMAL);
            if ((INT_PTR)r <= 32) {
                MessageBoxW(h, L"启动桌面模式失败（可能被安全软件拦截）。", L"XGlassDesktop", MB_OK | MB_ICONWARNING);
            } else {
                g_prevDeskRunning = true;
                SetMsg(L"已启动桌面模式：可在左侧「桌面投屏」页勾选多屏与实时调节参数");
                UpdateModeButtons();
                RefreshStatus();
            }
            return 0;
        }
        case IDC_MAIN_SWITCH:
        case IDC_TOPATCH:
            SwitchToPatch(msg); SetMsg(L"已切换到补丁模式");
            if (g_devLog) SetWindowTextW(g_devLog, msg.c_str());
            RefreshStatus(); return 0;
        case IDC_TOFACT:
            SwitchToFactory(msg); SetMsg(L"已切换到原厂模式");
            if (g_devLog) SetWindowTextW(g_devLog, msg.c_str());
            RefreshStatus(); return 0;
        case IDC_ADV_SWITCH:
            if (GetDrvState() == DS_PATCHED) SwitchToFactory(msg); else SwitchToPatch(msg);
            if (g_devLog) SetWindowTextW(g_devLog, msg.c_str());
            SetMsg(GetDrvState() == DS_PATCHED ? L"已切换到补丁模式（内置震动翻译）" : L"已切换到原厂模式");
            RefreshStatus(); return 0;
        case IDC_ADV_VRMODE: {
            arglasses::DeviceInfo arInfo{};
            if (HvIsArGlassesActive(&arInfo)) {
                const wchar_t* arName = (arInfo.displayNameW && arInfo.displayNameW[0]) ? arInfo.displayNameW : L"AR 眼镜";
                if (!arInfo.supportsHid3D) {
                    msg = Fmt(L"%s 暂不支持 USB 指令切换 3D/2D，请直接使用眼镜机身按键切换。", arName);
                    if (g_devLog) SetWindowTextW(g_devLog, msg.c_str());
                    SetMsg(msg);
                    return 0;
                }
                arglasses::DisplayInfo rdi = arglasses::FindDisplay();
                bool is3D = (rdi.found && rdi.is3D);
                if (is3D) {
                    if (DeskRunning()) StopDesktop();
                    SetMsg(Fmt(L"正在将 %s 切换为 1920×1080 2D 模式…", arName)); UpdateWindow(g_hMsg);
                    bool ok = arglasses::SetMode2D();
                    Sleep(600);
                    msg = ok ? Fmt(L"已将 %s 切换为 1920×1080 2D 模式。", arName)
                             : Fmt(L"切换 %s 为 2D 模式失败（请检查 USB 连接）。", arName);
                    if (g_devLog) SetWindowTextW(g_devLog, msg.c_str());
                    SetMsg(msg);
                } else {
                    SetMsg(Fmt(L"正在将 %s 切换为 3840×1080 3D 模式…", arName)); UpdateWindow(g_hMsg);
                    bool ok = arglasses::Ensure3DDisplay(5500);
                    msg = ok ? Fmt(L"已将 %s 切换为 3840×1080 3D 模式（SBS）。", arName)
                             : Fmt(L"已发送 3D 模式指令，但未检测到 %s 的 3840×1080 显示输出（请检查 Type-C 视频输出）。", arName);
                    if (g_devLog) SetWindowTextW(g_devLog, msg.c_str());
                    SetMsg(msg);
                }
                RefreshStatus();
                UpdateModeButtons();
                return 0;
            }
            bool wasExt = HvFindGlassesDisplay();
            if (wasExt) {
                SetMsg(L"正在切换为直连模式…"); UpdateWindow(g_hMsg);
                SwitchToDirectMode(msg);
                if (g_devLog) SetWindowTextW(g_devLog, msg.c_str());
                SetMsg(L"已请求切换为直连模式（SteamVR 启动后接管头显）");
            } else {
                SetMsg(L"正在切换为扩展模式…"); UpdateWindow(g_hMsg);
                bool ok = SwitchToExtendedMode(msg);
                if (g_devLog) SetWindowTextW(g_devLog, msg.c_str());
                SetMsg(ok ? L"已切换为扩展模式" : L"切换为扩展模式失败（详见下方日志）");
            }
            RefreshStatus();
            UpdateModeButtons();
            return 0;
        }
        case IDC_ADV_POSE:
        case IDC_POSE_BTN:
            CloseSecondaryWindows(); OpenPoseWindow(h); return 0;
        case IDC_ADV_LOG:
        case IDC_OPENLOG:
            ShellExecuteW(NULL, L"open", L"notepad.exe", PathLog().c_str(), NULL, SW_SHOWNORMAL); return 0;
        case IDC_ADV_DIR:
        case IDC_OPENDIR:
            ShellExecuteW(NULL, L"open", DriverDir().c_str(), NULL, NULL, SW_SHOWNORMAL); return 0;
        case IDC_ADV_DIAG: {
            std::wstring zipPath, summary;
            SetMsg(L"正在采集系统、USB、显卡、注册表与全部日志并打包…"); UpdateWindow(g_hMsg);
            if (DiagExport::ExportBundle(h, true, zipPath, summary)) {
                if (g_devLog) SetWindowTextW(g_devLog, summary.c_str());
                SetMsg(L"诊断日志已导出：" + zipPath);
                std::wstring sel = L"/select,\"" + zipPath + L"\"";
                ShellExecuteW(NULL, L"open", L"explorer.exe", sel.c_str(), NULL, SW_SHOWNORMAL);
            } else {
                SetMsg(summary);
            }
            return 0;
        }
        case IDC_ADV_OXR: {
            std::wstring note;
            OpenXrPromptInstallOrLocate(h, &note);
            if (!note.empty()) {
                SetMsg(note);
                if (g_devLog) SetWindowTextW(g_devLog, note.c_str());
            }
            RefreshStatus();
            return 0;
        }
        case IDC_CAP_VIEW:
        case IDC_CAP_ASPECT:
        case IDC_CAP_QUAL:
        case IDC_CAP_AUDIO:
            if (HIWORD(w) == CBN_SELCHANGE) {
                SaveCapCfgFromUi();
                SetMsg(L"已更新截屏/录屏参数（下次采集生效）");
            }
            return 0;
        case IDC_CAP_BROWSE: {
            BROWSEINFOW bi{};
            bi.hwndOwner = h;
            bi.lpszTitle = L"选择眼镜视角截屏/录屏保存目录";
            bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
            if (pidl) {
                wchar_t path[MAX_PATH] = {0};
                if (SHGetPathFromIDListW(pidl, path) && path[0]) {
                    SetWindowTextW(g_edCapDir, path);
                    SaveCapCfgFromUi();
                    SetMsg(std::wstring(L"保存目录已更改为：") + path);
                }
                CoTaskMemFree(pidl);
            }
            return 0;
        }
        case IDC_CAP_OPEN: {
            VrCapCfg cc = ReadCapCfg();
            VrCap::EnsureDirRecursive(cc.outDir);
            ShellExecuteW(NULL, L"open", cc.outDir.c_str(), NULL, NULL, SW_SHOWNORMAL);
            return 0;
        }
        case IDC_CAP_SHOT: {
            SaveCapCfgFromUi();
            if (DeskRunning()) {
                WritePrivateProfileStringW(L"debug", L"cmd", L"screenshot", CapIniPath().c_str());
                SetMsg(L"已触发桌面模式眼镜视角截屏…");
            } else if (SteamVrRunning()) {
                VrCapCfg cc = ReadCapCfg();
                std::wstring saved, err;
                SetMsg(L"正在抓取 SteamVR 眼镜视角画面…"); UpdateWindow(g_hMsg);
                if (VrCap::TakeScreenshot(cc, saved, err)) {
                    WritePrivateProfileStringW(L"capture", L"last_file", saved.c_str(), CapIniPath().c_str());
                    size_t p = saved.find_last_of(L"\\/");
                    SetMsg(L"SteamVR 截屏已保存：" + (p == std::wstring::npos ? saved : saved.substr(p + 1)));
                } else {
                    SetMsg(L"SteamVR 截屏失败：" + err);
                }
            } else if (OpenXrIsRunning()) {
                VrCapCfg cc = ReadCapCfg();
                std::wstring saved, err, srcDesc;
                SetMsg(L"正在抓取 OnlyLix的OpenXR 眼镜视角画面…"); UpdateWindow(g_hMsg);
                if (VrCap::TakeOpenXrScreenshot(cc, saved, err, &srcDesc)) {
                    WritePrivateProfileStringW(L"capture", L"last_file", saved.c_str(), CapIniPath().c_str());
                    size_t p = saved.find_last_of(L"\\/");
                    std::wstring base = (p == std::wstring::npos ? saved : saved.substr(p + 1));
                    SetMsg(L"OnlyLix的OpenXR 截屏已保存" + (srcDesc.empty() ? L"" : (L"（" + srcDesc + L"）")) + L"：" + base);
                } else {
                    SetMsg(L"OnlyLix的OpenXR 截屏失败：" + err);
                }
            } else {
                SetMsg(L"请先启动「桌面模式」或「VR 模式（SteamVR / OnlyLix的OpenXR）」后再进行眼镜视角截屏");
            }
            return 0;
        }
        case IDC_CAP_REC: {
            SaveCapCfgFromUi();
            if (VrCap::IsRecording()) {
                SetMsg(L"正在停止录屏并封装 MP4…"); UpdateWindow(g_hMsg);
                VrCap::StopRecording();
                std::wstring f = VrCap::LastFile();
                if (!f.empty()) {
                    WritePrivateProfileStringW(L"capture", L"last_file", f.c_str(), CapIniPath().c_str());
                    size_t p = f.find_last_of(L"\\/");
                    SetMsg(L"眼镜视角录屏已保存：" + (p == std::wstring::npos ? f : f.substr(p + 1)));
                } else {
                    SetMsg(L"录屏已停止");
                }
                HomeCapHandleTimer(h);
                return 0;
            }
            if (DeskRunning() || SteamVrRunning() || OpenXrIsRunning()) {
                VrCapCfg cc = ReadCapCfg();
                if (VrCap::StartRecording(cc, h)) {
                    if (!DeskRunning() && !SteamVrRunning() && OpenXrIsRunning()) {
                        SetMsg(L"● OnlyLix的OpenXR 眼镜视角录屏已开始（切换 VR / 桌面模式不断流）");
                    } else {
                        SetMsg(L"● 眼镜视角录屏已开始（切换 VR / 桌面模式不断流）");
                    }
                    HomeCapHandleTimer(h);
                } else {
                    SetMsg(L"启动录屏线程失败");
                }
            } else {
                SetMsg(L"请先启动「桌面模式」或「VR 模式（SteamVR / OnlyLix的OpenXR）」后再进行眼镜视角录屏");
            }
            return 0;
        }
        }
        return 0;
    }
    case WM_CLOSE:
        if (!g_trayAdded) TrayAdd(h, true);
        ShowWindow(h, SW_HIDE);
        SetMsg(L"已收进托盘（桌面模式继续运行；右键托盘图标可退出）");
        return 0;
    case WM_ENDSESSION:
        if (w) {
            g_exitingClient = true;
            g_wasOpenXrRunning = false;
            VrCap::StopRecording();
            if (DeskRunning()) StopDesktop();
            OpenXrStopClient();
            DpShutdownVirtualDisplays();
        }
        return 0;
    case WM_DESTROY:
        g_exitingClient = true;
        g_wasOpenXrRunning = false;
        VrCap::StopRecording();
        OpenXrStopClient();
        DpShutdownVirtualDisplays();
        KillTimer(h, IDC_TIMER);
        KillTimer(h, IDC_TIMER_DP);
        TrayAdd(h, false);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ---------------------------------------------------------------- CLI
// ================= 调光器（--dimmer）：SteamVR 亮度滑条 -> 全屏黑色 overlay 的 alpha =================
// 官方 PC 端在投屏模式里用的就是"把画面乘一个系数"（D3D11 亮度 shader）；这块屏没有可用的背光命令。
// 这里用公开的 overlay API 做等价的事：一个铺满视野的黑色 overlay，alpha = 1 - gain，
// 合成时 out = scene*(1-a) + 0*a —— 纯乘法压暗，效果与官方那个 shader 一致。
static void DimLog(const char* fmt, ...) {
    static FILE* f = NULL;
    if (!f) {
        std::wstring p = ExeDir() + L"\\dimmer.log";
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        bool trunc = (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad) && fad.nFileSizeLow > 32768);
        f = _wfopen(p.c_str(), trunc ? L"wb" : L"ab");
        if (f) { SYSTEMTIME st; GetLocalTime(&st);
                 fprintf(f, "=== %04d-%02d-%02d %02d:%02d:%02d ===\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond); }
    }
    if (!f) return;
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap); fputc('\n', f); fflush(f);
}
static int RunDimmer(void) {
    HANDLE mtx = CreateMutexW(NULL, FALSE, L"HwVRGlassLiteDimmer_SingleInstance");
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    std::wstring dll = SteamVRDir() + L"\\bin\\win64\\openvr_api.dll";
    if (!FileExists(dll)) dll = SteamVRDir() + L"\\bin\\win32\\openvr_api.dll";
    HMODULE hv = LoadLibraryW(dll.c_str());
    if (!hv) { DimLog("载入 openvr_api.dll 失败: %S", dll.c_str()); return 1; }
    // openvr.h 里的真实声明：uint32 VR_InitInternal2(EVRInitError*, type, startupinfo)  —— 返回的是 token，不是错误码！
    typedef uint32_t (*PFN_INIT)(vr::EVRInitError*, vr::EVRApplicationType, const char*);
    typedef void* (*PFN_IFACE)(const char*, vr::EVRInitError*);
    typedef void  (*PFN_SHUT)();
    PFN_INIT  pInit  = (PFN_INIT)GetProcAddress(hv, "VR_InitInternal2");
    PFN_IFACE pIface = (PFN_IFACE)GetProcAddress(hv, "VR_GetGenericInterface");
    PFN_SHUT  pShut  = (PFN_SHUT)GetProcAddress(hv, "VR_ShutdownInternal");
    if (!pInit || !pIface) { DimLog("openvr_api 缺少导出"); return 1; }
    // ★★ 防 SteamVR 关后反复重启：如果 vrserver/vrmonitor 已不在运行，绝不调用 VR_InitInternal2(Overlay)，
    //    因为 OpenVR 的 VRApplication_Overlay 在 SteamVR 已退出时会主动重新拉起 SteamVR！
    if (!SteamVrRunning()) { DimLog("SteamVR 未在运行，调光器直接退出"); return 0; }
    vr::EVRInitError e = vr::VRInitError_None;
    for (int i = 0; i < 30; i++) {
        if (!SteamVrRunning()) { DimLog("等待期间 SteamVR 已退出，调光器收工"); return 0; }
        e = vr::VRInitError_None;
        pInit(&e, vr::VRApplication_Overlay, NULL);
        if (e == vr::VRInitError_None) break;
        Sleep(500);
    }
    if (e != vr::VRInitError_None) { DimLog("VR 初始化超时 err=%d", (int)e); return 1; }
    vr::EVRInitError e2 = vr::VRInitError_None;
    vr::IVROverlay*  ov = (vr::IVROverlay*)pIface(vr::IVROverlay_Version, &e2);
    vr::IVRSettings* st = (vr::IVRSettings*)pIface(vr::IVRSettings_Version, &e2);
    vr::IVRSystem*   sy = (vr::IVRSystem*)pIface(vr::IVRSystem_Version, &e2);
    if (!ov || !st) { DimLog("取不到 IVROverlay/IVRSettings"); if (pShut) pShut(); return 1; }
    DimLog("overlay 接口已拿到（亮度能力见驱动日志里的 camprod 行）");
    vr::VROverlayHandle_t h = vr::k_ulOverlayHandleInvalid;
    vr::EVROverlayError oe = ov->CreateOverlay("hwvrglasslite.dimmer", "XGlassDesktop 亮度", &h);
    if (oe != vr::VROverlayError_None) { DimLog("CreateOverlay 失败 err=%d", (int)oe); if (pShut) pShut(); return 1; }
    unsigned char black[4] = { 0, 0, 0, 255 };                  // BGRA 纯黑
    ov->SetOverlayRaw(h, black, 1, 1, 4);
    ov->SetOverlayWidthInMeters(h, 200.0f);                     // 巨大 -> 铺满整个视野
    ov->SetOverlayInputMethod(h, vr::VROverlayInputMethod_None);
    ov->SetOverlayFlag(h, vr::VROverlayFlags_NoDashboardTab, true);
    ov->SetOverlayFlag(h, vr::VROverlayFlags_VisibleInDashboard, false);
    // ★ 不要用 SortWithNonSceneOverlays：那会把 overlay 排到"非场景"那一摞里去，
    //   可能被游戏画面盖住。默认（普通 overlay）就是画在场景之上。
    ov->SetOverlaySortOrder(h, 0);                              // 排在系统/仪表盘 overlay 之下
    {   // 跟着头显，放在正前方 1 米
        vr::HmdMatrix34_t m; memset(&m, 0, sizeof(m));
        m.m[0][0] = m.m[1][1] = m.m[2][2] = 1.0f;
        m.m[2][3] = -1.0f;
        vr::EVROverlayError te = ov->SetOverlayTransformTrackedDeviceRelative(h, vr::k_unTrackedDeviceIndex_Hmd, &m);
        DimLog("设置头显相对位姿(前方 1m) err=%d", (int)te);
    }
    ov->ShowOverlay(h);
    DimLog("overlay 建好，开始跟随 steamvr/analogGain");
    DimLog("overlay 可见=%d（1=合成器认为它可见）", (int)ov->IsOverlayVisible(h));
    float lastA = -1.0f;
    int aliveCheck = 0;
    for (;;) {
        if (sy) {
            vr::VREvent_t ev;
            while (sy->PollNextEvent(&ev, sizeof(ev))) {
                if (ev.eventType == vr::VREvent_Quit || ev.eventType == vr::VREvent_ProcessQuit) {
                    DimLog("收到退出事件，收工");
                    ov->DestroyOverlay(h);
                    if (pShut) pShut();
                    return 0;
                }
            }
        }
        if ((++aliveCheck % 10) == 0 && !SteamVrRunning()) {
            DimLog("检测到 SteamVR 进程已退出，调光器收工");
            ov->DestroyOverlay(h);
            if (pShut) pShut();
            return 0;
        }
        vr::EVRSettingsError se = vr::VRSettingsError_None;
        float g = st->GetFloat("steamvr", "analogGain", &se);
        if (se != vr::VRSettingsError_None) g = 1.0f;           // 没设过 = 不压暗
        if (!(g > 0.0f) || g > 1.0f) g = 1.0f;
        if (g < 0.05f) g = 0.05f;
        float a = 1.0f - g;
        if (a < 0.0f) a = 0.0f;
        if (a > 0.95f) a = 0.95f;                               // 别压成全黑，至少留 5%
        if (a != lastA) {
            ov->SetOverlayAlpha(h, a);
            DimLog("analogGain=%.3f -> 压暗 alpha=%.3f", g, a);
            lastA = a;
        }
        Sleep(300);
    }
}

static int RunCli(int argc, wchar_t** argv) {
    // 尝试附着到父控制台；同时把输出写进文件，便于脚本/终端读取
    AttachConsole(ATTACH_PARENT_PROCESS);
    g_out = freopen("CONOUT$", "w", stdout);

    std::wstring exeLog = ExeDir() + L"\\cli_output.txt";
    FILE* fe = _wfopen(exeLog.c_str(), L"wb");
    std::wstring result;

    std::wstring cmd = argv[1];
    if (cmd == L"--status" || cmd == L"-s") {
        result = StatusText();
    } else if (cmd == L"--start-vr") {
        std::wstring m; StartSteamVr(m); result = m + L"\r\n";
    } else if (cmd == L"--stop-vr") {
        std::wstring r; bool ok = KillSteamVr(r); result = (ok ? L"已关闭 SteamVR\r\n" : L"部分未能关闭\r\n") + r;
    } else if (cmd == L"--export-diag") {
        std::wstring zp, sm; DiagExport::ExportBundle(NULL, false, zp, sm); result = sm + L"\r\n";
    } else if (cmd == L"--autostart") {
        bool on = !(argc > 2 && _wcsicmp(argv[2], L"off") == 0);
        SetBootAutostart(on);
        result = on ? L"已开启开机自启\r\n" : L"已关闭开机自启\r\n";
        HKEY k;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
            wchar_t buf[1024] = { 0 }; DWORD sz = sizeof(buf);
            if (RegQueryValueExW(k, L"XGlassDesktop", NULL, NULL, (BYTE*)buf, &sz) == ERROR_SUCCESS)
                result += L"注册表 Run 值: " + std::wstring(buf) + L"\r\n";
            else result += L"注册表 Run 值: （无此项）\r\n";
            RegCloseKey(k);
        }
    } else if (cmd == L"--to-patch") {
        std::wstring m; SwitchToPatch(m); result = m + L"\r\n";
    } else if (cmd == L"--to-factory") {
        std::wstring m; SwitchToFactory(m); result = m + L"\r\n";
    } else if (cmd == L"--to-desktop") {
        // 切桌面模式：关 SteamVR → NVAPI 释放直连模式 → 等眼镜屏回到桌面 → 起渲染器
        if (SteamVrRunning()) { std::wstring r; KillSteamVr(r); result += L"已请求关闭 SteamVR\r\n"; }
        std::wstring note;
        bool okDisp = HvEnsureGlassesDisplay(note);
        result += okDisp ? L"眼镜屏：已回到桌面（3200x1600）\r\n" : (L"眼镜屏：未就绪 —— " + note + L"\r\n");
        if (!okDisp) {
            result += L"提示：拔插一次眼镜的 USB-C 线（或重启眼镜）后重试\r\n";
        } else {
            if (!DeskRunning()) {
                std::wstring dir = ExeDir() + L"\\desktop-mode";
                std::wstring exe = dir + L"\\DesktopMode.exe";
                if (!FileExists(exe)) {
                    result += L"未找到 " + exe + L"\r\n";
                } else {
                    // CLI 进程马上退出，不能把 --parent 指给它，否则渲染器会立刻跟着退出
                    HINSTANCE hr = ShellExecuteW(NULL, L"open", exe.c_str(), L"", dir.c_str(), SW_SHOWNORMAL);
                    result += ((INT_PTR)hr > 32) ? L"已启动桌面模式渲染器\r\n" : L"启动桌面模式渲染器失败\r\n";
                }
            } else result += L"桌面模式已在运行\r\n";
        }
    } else if (cmd == L"--to-vr") {
        // 切回 VR：先退桌面模式渲染器，再起 SteamVR（驱动会重新接管面板）
        if (DeskRunning()) { StopDesktop(); result += L"已关闭桌面模式\r\n"; }
        std::wstring m; StartSteamVr(m); result += m + L"\r\n";
    } else if (cmd == L"--register") {
        // 首次安装：记住原厂目录并从本机官方组件提取原厂驱动；若当前已是补丁模式则同步登记驱动
        std::wstring off = OfficialDir();
        if (!off.empty()) SaveOfficialDir(off);
        std::wstring m, extNote;
        EnsureOfficialDriverExtracted(&extNote);
        if (!extNote.empty()) m += extNote + L"\r\n";
        RemoveLegacyClientDriverRegs(BaseDir());
        if (GetDrvState() == DS_PATCHED) {
            std::wstring rm; RegisterDriver(false, rm);
            m += rm;
            std::wstring gm; EnforcePatchModeGuard(&gm);
            if (!gm.empty()) m += gm;
        } else {
            m += L"安装完成；可在客户端「首页」或「设备与驱动」中手动切换到补丁模式。\r\n";
        }
        result = m;
    } else if (cmd == L"--unregister") {
        std::wstring m; RegisterDriver(true, m); result = m;
    } else if (cmd == L"--haptic") {
        int mode = ReadIni().mode;
        for (int i = 2; i < argc; i++) {
            std::wstring a = argv[i];
            if (a.rfind(L"mode=", 0) == 0) mode = _wtoi(a.c_str() + 5);
        }
        std::wstring err;
        if (WriteIni(mode, err)) result = Fmt(L"已写入：mode=%d（%s）\r\n", mode, ModeName4(mode).c_str());
        else result = err + L"\r\n";
    } else if (cmd == L"--disable-assistant") {
        bool on = !(argc > 2 && _wcsicmp(argv[2], L"off") == 0);
        std::wstring m; SetAssistantDisabled(on, m);
        result = m + L"\r\n";
    } else if (cmd == L"--daemon") {
        bool block = true;
        for (int i = 2; i < argc; i++) if (_wcsicmp(argv[i], L"--no-block") == 0) block = false;
        if (block) HoldAssistantMutex(true);
        { std::wstring m; SetAssistantDisabled(true, m); }
        if (fe) { fclose(fe); fe = NULL; }
        Out(Fmt(L"[daemon] 常驻中：封堵原版助手=%s；状态每 5 秒写入 %s\r\n", block ? L"是" : L"否", exeLog.c_str()));
        while (true) {
            SYSTEMTIME st; GetLocalTime(&st);
            std::wstring s = Fmt(L"[%02d:%02d:%02d] 封堵助手=%s ｜ 助手进程=%s ｜ SteamVR=%s\r\n\r\n",
                                 st.wHour, st.wMinute, st.wSecond,
                                 g_assistantMutex ? L"是" : L"否",
                                 AssistantRunning() ? L"运行中" : L"未运行",
                                 SteamVrRunning() ? L"运行中" : L"未运行");
            s += StatusText();
            WriteFileUtf8(exeLog, s);
            Sleep(5000);
        }
        return 0;
    } else if (cmd == L"--verify") {
        std::wstring main = DrvPath(), real = RealPath();
        result += Fmt(L"目录: %s\r\n", DriverDir().c_str());
        result += Fmt(L"driver_huaweiVR.dll      : %s\r\n", FileExists(main) ? Sha(main).c_str() : L"(无)");
        result += Fmt(L"driver_huaweiVR_real.dll : %s\r\n", FileExists(real) ? Sha(real).c_str() : L"(无)");
        result += Fmt(L"厂商清单要求的原厂哈希    : %s\r\n", kOriginalSha);
        result += Fmt(L"本地补丁 DLL(应与之相同) : %s\r\n", FileExists(PathProxySrc()) ? Sha(PathProxySrc()).c_str() : L"(缺 patch\\driver_huaweiVR.dll)");
    } else {
        result = L"XGlassDesktop 命令行用法：\r\n"
                 L"  --status                     查看设备/驱动/SteamVR/模式状态\r\n"
                 L"  --start-vr / --stop-vr       启动 / 关闭 SteamVR\r\n"
                 L"  --to-patch / --to-factory    切换到 补丁模式 / 原厂模式（需先关 SteamVR）\r\n"
                 L"  --register / --unregister    把驱动登记进 SteamVR / 从 SteamVR 注销\r\n"
                 L"  --dimmer                     常驻调光器（跟 SteamVR 亮度滑条，一般由驱动自动拉起）\r\n"
                 L"  --disable-assistant [off]    禁用（改名）/ 恢复 原版助手\r\n"
                 L"  --haptic mode=2 dur=40 gap=120 inten=10   写震动参数\r\n"
                 L"  --to-desktop / --to-vr        切到桌面模式 / 切回 VR 模式\r\n"
    L"  --autostart [off]            开启 / 关闭开机自启（--tray 进托盘）\r\n"
    L"  --verify                     显示 DLL 哈希校验信息\r\n"
                 L"  --daemon [--no-block]        常驻后台（禁用助手，状态每 5 秒写 cli_output.txt）\r\n"
                 L"（双击不带参数 = 打开窗口界面）\r\n";
    }
    Out(result);
    if (fe) fclose(fe);
    WriteFileUtf8(exeLog, result);
    return 0;
}

// ---------------------------------------------------------------- 入口
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR cmdline, int) {
    MigrateLegacyIni();
    for (int i = 1; i < __argc; i++)
        if (!_wcsicmp(__wargv[i], L"--tray")) g_startInTray = true;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool noElev = (argc == 2 && _wcsicmp(argv[1], L"--no-elevate") == 0);
    bool trayFlag = (argc == 2 && _wcsicmp(argv[1], L"--tray") == 0);
    // --dimmer：常驻调光器（不弹窗、不提权），由驱动在 SteamVR 起来时自动拉起
    if (argc > 1 && _wcsicmp(argv[1], L"--dimmer") == 0) {
        int rc = RunDimmer();
        LocalFree(argv);
        return rc;
    }
    // 双击启动（无参数）时先请求管理员权限：UAC 弹窗点一次“是”，之后关 SteamVR/切驱动才生效
    if ((argc == 1 || trayFlag) && !IsElevated()) {
        wchar_t self[MAX_PATH] = { 0 };
        GetModuleFileNameW(NULL, self, MAX_PATH);
        SHELLEXECUTEINFOW sei; ZeroMemory(&sei, sizeof(sei)); sei.cbSize = sizeof(sei);
        sei.lpVerb = L"runas"; sei.lpFile = self; sei.nShow = SW_SHOWNORMAL;
        if (trayFlag) sei.lpParameters = L"--tray";
        if (ShellExecuteExW(&sei)) { LocalFree(argv); return 0; }   // 提权后的新实例接管
    }
    if (argc > 1 && !noElev && !trayFlag) {
        // --register / --unregister 需要管理员（写 SteamVR 登记表 / 系统位置）；没提权就自己提一次
        if ((_wcsicmp(argv[1], L"--register") == 0 || _wcsicmp(argv[1], L"--unregister") == 0) && !IsElevated()) {
            wchar_t self[MAX_PATH] = { 0 };
            GetModuleFileNameW(NULL, self, MAX_PATH);
            SHELLEXECUTEINFOW sei; ZeroMemory(&sei, sizeof(sei)); sei.cbSize = sizeof(sei);
            sei.lpVerb = L"runas"; sei.lpFile = self; sei.lpParameters = argv[1]; sei.nShow = SW_HIDE;
            if (ShellExecuteExW(&sei)) { LocalFree(argv); return 0; }
        }
        int rc = RunCli(argc, argv);
        LocalFree(argv);
        return rc;
    }
    if (argv) LocalFree(argv);

    // 进程级 Per-Monitor V2 DPI 感知兜底（与 manifest 一致）
    {
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        typedef BOOL (WINAPI* PFN_SetCtx)(HANDLE);
        auto fnCtx = u32 ? (PFN_SetCtx)GetProcAddress(u32, "SetProcessDpiAwarenessContext") : NULL;
        if (!fnCtx || !fnCtx((HANDLE)-4 /* PER_MONITOR_AWARE_V2 */)) SetProcessDPIAware();
    }

    // 单实例：已经开着就把已有窗口激活，不再开第二个
    HANDLE instMutex = CreateMutexW(NULL, FALSE, L"XGlassDesktop_UI_SingleInstance");
    if (instMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND ex = FindWindowW(L"XGlassDesktopWnd", NULL);
        if (ex) { ShowWindow(ex, SW_RESTORE); SetForegroundWindow(ex); }
        return 0;
    }

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    MigrateLegacyBrandNames();
    UiInitDarkModeSupport();
    EnsureOfficialDriverExtracted(nullptr);
    LoadTheme();
    RebuildBrushes();
    UpdateUiScale(NULL);

    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    wc.hbrBackground = g_brBg;
    wc.lpszClassName = L"XGlassDesktopWnd";
    RegisterClassExW(&wc);
    { INITCOMMONCONTROLSEX icc = { sizeof(INITCOMMONCONTROLSEX), ICC_BAR_CLASSES }; InitCommonControlsEx(&icc); }   // 滑条控件

    int initW = S(960), initH = S(716);
    {
        RECT work = { 0, 0, 1920, 1080 };
        HMONITOR hm = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
        if (hm && GetMonitorInfoW(hm, &mi)) work = mi.rcWork;
        else SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        int maxW = (int)((work.right - work.left) * 0.92f);
        int maxH = (int)((work.bottom - work.top) * 0.92f);
        if (initW > maxW) initW = maxW;
        if (initH > maxH) initH = maxH;
    }

    HWND h = CreateWindowExW(0, wc.lpszClassName, kTitle,
                             WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, initW, initH, NULL, NULL, hInst, NULL);
    if (!h) return 1;
    CenterWindow(h);
    if (g_startInTray) {
        // 开机自启：不弹窗，直接留在托盘（托盘图标在 WM_CREATE 里已挂上）
        SetMsg(L"已随开机启动，收在托盘；双击托盘图标打开界面");
    } else {
        ShowWindow(h, SW_SHOW);
        UpdateWindow(h);
    }
    Cf20AutoPairStart(ExeDir() + L"\\desktop-mode\\desktop_mode.ini");
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    Cf20AutoPairStop();
    CoUninitialize();
    return (int)msg.wParam;
}
