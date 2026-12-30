// ctrl_telemetry.h —— 跨进程共享手柄在线状态与真实电量（Local\HwVRGlassCtrlStatus）
// 写入方：driver_huaweiVR.dll (SteamVR 模式) / HwVRDesktop.exe (桌面模式)
// 读取方：HwVRGlassLite.exe (首页设备与运行状态)
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>

#define HWVR_CTRL_SHM_NAME  "Local\\HwVRGlassCtrlStatus"
#define HWVR_CTRL_SHM_MAGIC 0x4354524Cu  // 'CTRL'

#pragma pack(push, 1)
struct HwVrCtrlTelemetry {
    uint32_t  magic;        // HWVR_CTRL_SHM_MAGIC
    uint32_t  seq;          // 递增序号
    uint64_t  tickMs;       // GetTickCount64()
    uint8_t   source;       // 1=SteamVR 驱动  2=桌面模式
    uint8_t   is6DofMode;   // 1=6DoF 模式  0=3DoF 模式
    uint8_t   cf20Conn;     // 1=CF20 3DoF 手柄已连接
    uint8_t   cf20Bat;      // 0=未知  1..100=真实电量百分比
    uint8_t   left6Conn;    // 1=6DoF 左手柄在线
    uint8_t   left6Bat;     // 0=未知  1..100=真实电量百分比
    uint8_t   right6Conn;   // 1=6DoF 右手柄在线
    uint8_t   right6Bat;    // 0=未知  1..100=真实电量百分比
    char      cf20Mac[20];  // 可选：CF20 BLE MAC 字符串
    uint8_t   reserved[20];
};
#pragma pack(pop)

inline void HwVrCtrlTelemetryWrite(const HwVrCtrlTelemetry& src) {
    static HANDLE hMap = NULL;
    static HwVrCtrlTelemetry* view = NULL;
    if (!view) {
        hMap = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                  sizeof(HwVrCtrlTelemetry), HWVR_CTRL_SHM_NAME);
        if (hMap) {
            view = (HwVrCtrlTelemetry*)MapViewOfFile(hMap, FILE_MAP_WRITE, 0, 0, sizeof(HwVrCtrlTelemetry));
        }
    }
    if (!view) return;
    HwVrCtrlTelemetry tmp = src;
    tmp.magic  = HWVR_CTRL_SHM_MAGIC;
    tmp.seq    = view->seq + 1;
    tmp.tickMs = GetTickCount64();
    memcpy(view, &tmp, sizeof(tmp));
}

inline bool HwVrCtrlTelemetryRead(HwVrCtrlTelemetry* out, ULONGLONG maxAgeMs = 4000ULL) {
    if (!out) return false;
    HANDLE hMap = OpenFileMappingA(FILE_MAP_READ, FALSE, HWVR_CTRL_SHM_NAME);
    if (!hMap) return false;
    const HwVrCtrlTelemetry* view = (const HwVrCtrlTelemetry*)MapViewOfFile(
        hMap, FILE_MAP_READ, 0, 0, sizeof(HwVrCtrlTelemetry));
    bool ok = false;
    if (view && view->magic == HWVR_CTRL_SHM_MAGIC) {
        ULONGLONG now = GetTickCount64();
        if (now >= view->tickMs && (now - view->tickMs) <= maxAgeMs) {
            memcpy(out, view, sizeof(HwVrCtrlTelemetry));
            ok = true;
        }
    }
    if (view) UnmapViewOfFile(view);
    CloseHandle(hMap);
    return ok;
}
