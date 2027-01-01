// hmd_hidfix.h —— 修复华为 Hmd.dll 在多 HID 集合环境下误开 CV10 非 IMU 接口的问题
// 原理：CV10 (VID=0x12D1, PID=0x107E) 在 Windows 上暴露多个 HID Top-Level Collection
//       （如音量/触控按键、厂商控制、IMU 传感器）。官方 Hmd.dll 的 enableHmdImu()
//       会按系统枚举顺序直接打开第一个匹配 VID/PID 的 HID 设备，不校验 UsagePage 与
//       FeatureReportByteLength；当 Windows 先枚举到非 IMU 接口时，Hmd.dll 打开错误句柄，
//       导致 getRawPose() 永远返回全 0（3DoF 画面卡死不动）。
//       本补丁通过 IAT Hook 拦截 Hmd.dll 的 CreateFileA：对 CV10 (12D1:107E) 仅放行
//       UsagePage == 0x00FF 且 FeatureReportByteLength >= 4 的 IMU 接口，其余跳过。
#pragma once

#include <windows.h>
#include <string.h>

namespace hmd_hidfix {

struct HmdHidAttributes {
    ULONG  Size;
    USHORT VendorID;
    USHORT ProductID;
    USHORT VersionNumber;
};

struct HmdHidpCaps {
    USHORT Usage;
    USHORT UsagePage;
    USHORT InputReportByteLength;
    USHORT OutputReportByteLength;
    USHORT FeatureReportByteLength;
    USHORT Reserved[17];
    USHORT NumberLinkCollectionNodes;
    USHORT NumberInputButtonCaps;
    USHORT NumberInputValueCaps;
    USHORT NumberInputDataIndices;
    USHORT NumberOutputButtonCaps;
    USHORT NumberOutputValueCaps;
    USHORT NumberOutputDataIndices;
    USHORT NumberFeatureButtonCaps;
    USHORT NumberFeatureValueCaps;
    USHORT NumberFeatureDataIndices;
};

typedef BOOLEAN (WINAPI *PFN_HidD_GetPreparsedData)(HANDLE, void**);
typedef BOOLEAN (WINAPI *PFN_HidD_FreePreparsedData)(void*);
typedef BOOLEAN (WINAPI *PFN_HidD_GetAttributes)(HANDLE, HmdHidAttributes*);
typedef LONG    (WINAPI *PFN_HidP_GetCaps)(void*, HmdHidpCaps*);
typedef HANDLE  (WINAPI *PFN_CreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

static PFN_CreateFileA            g_origCreateFileA = nullptr;
static PFN_HidD_GetPreparsedData  g_getPpd          = nullptr;
static PFN_HidD_FreePreparsedData g_freePpd         = nullptr;
static PFN_HidD_GetAttributes     g_getAttrs        = nullptr;
static PFN_HidP_GetCaps           g_getCaps         = nullptr;
static volatile LONG              g_hidSkipped      = 0;

static void EnsureHidApi() {
    if (g_getPpd) return;
    HMODULE hm = LoadLibraryA("hid.dll");
    if (!hm) return;
    g_getPpd   = (PFN_HidD_GetPreparsedData)GetProcAddress(hm, "HidD_GetPreparsedData");
    g_freePpd  = (PFN_HidD_FreePreparsedData)GetProcAddress(hm, "HidD_FreePreparsedData");
    g_getAttrs = (PFN_HidD_GetAttributes)GetProcAddress(hm, "HidD_GetAttributes");
    g_getCaps  = (PFN_HidP_GetCaps)GetProcAddress(hm, "HidP_GetCaps");
}

static HANDLE WINAPI HookedCreateFileA(
    LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile)
{
    PFN_CreateFileA fn = g_origCreateFileA ? g_origCreateFileA : &CreateFileA;
    HANDLE h = fn(lpFileName, dwDesiredAccess, dwShareMode,
                  lpSecurityAttributes, dwCreationDisposition,
                  dwFlagsAndAttributes, hTemplateFile);
    if (h == INVALID_HANDLE_VALUE) return h;

    EnsureHidApi();
    if (!g_getPpd || !g_freePpd || !g_getAttrs || !g_getCaps) return h;

    void* ppd = nullptr;
    if (!g_getPpd(h, &ppd) || !ppd) return h;

    HmdHidpCaps caps;
    memset(&caps, 0, sizeof(caps));
    LONG st = g_getCaps(ppd, &caps);
    g_freePpd(ppd);

    // HIDP_STATUS_SUCCESS == 0x00110000
    if (st != 0x00110000L) return h;

    // 放行 CV10 的 IMU/控制 HID 接口（UsagePage == 0x00FF 且支持 Feature Report >= 4B）
    if (caps.UsagePage == 0x00FF && caps.FeatureReportByteLength >= 4) {
        return h;
    }

    // 检查是否属于华为 CV10 (VID=0x12D1, PID=0x107E) 的其他非 IMU HID 接口
    HmdHidAttributes attrs;
    memset(&attrs, 0, sizeof(attrs));
    attrs.Size = sizeof(attrs);
    if (g_getAttrs(h, &attrs) && attrs.VendorID == 0x12D1 && attrs.ProductID == 0x107E) {
        CloseHandle(h);
        InterlockedIncrement(&g_hidSkipped);
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    return h;
}

static bool Install(HMODULE hmdDll) {
    if (!hmdDll) return false;
    EnsureHidApi();

    BYTE* base = (BYTE*)hmdDll;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    IMAGE_DATA_DIRECTORY& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!impDir.VirtualAddress || !impDir.Size) return false;

    IMAGE_IMPORT_DESCRIPTOR* imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + impDir.VirtualAddress);
    for (; imp->Name; imp++) {
        const char* dllName = (const char*)(base + imp->Name);
        if (_stricmp(dllName, "KERNEL32.dll") != 0) continue;

        IMAGE_THUNK_DATA* orig = (IMAGE_THUNK_DATA*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        IMAGE_THUNK_DATA* iat  = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        for (; orig->u1.AddressOfData; orig++, iat++) {
            if (IMAGE_SNAP_BY_ORDINAL(orig->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME* ibn = (IMAGE_IMPORT_BY_NAME*)(base + orig->u1.AddressOfData);
            if (strcmp((const char*)ibn->Name, "CreateFileA") != 0) continue;

            if ((void*)iat->u1.Function == (void*)&HookedCreateFileA) return true;

            DWORD oldProt = 0;
            if (!VirtualProtect(&iat->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProt))
                return false;
            if (!g_origCreateFileA) g_origCreateFileA = (PFN_CreateFileA)(void*)iat->u1.Function;
            iat->u1.Function = (ULONG_PTR)(void*)&HookedCreateFileA;
            VirtualProtect(&iat->u1.Function, sizeof(void*), oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), &iat->u1.Function, sizeof(void*));
            return true;
        }
    }
    return false;
}

static LONG SkippedCount() {
    return g_hidSkipped;
}

} // namespace hmd_hidfix
