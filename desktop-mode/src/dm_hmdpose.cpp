// dm_hmdpose.cpp
#include "dm_hmdpose.h"
#include "dm_log.h"
#include "hmd_hidfix.h"
#include <stdio.h>
#include <cmath>
#include <string>
#include <vector>

typedef void* (*PFN_Create)();
typedef void* (*PFN_Pose)(void* out);
typedef void  (*PFN_Void)();

// 候选目录：全部由运行环境推导，不写死任何个人安装路径
static std::vector<std::wstring> BuildHmdCandidates() {
    std::vector<std::wstring> v;
    std::wstring exe = DmExeDir();
    // 1) 随客户端安装的驱动目录（desktop-mode 在安装根目录下一级）
    v.push_back(exe + L"\\..\\steamVRDriver\\huaweiVR\\bin\\win64");
    v.push_back(exe + L"\\steamVRDriver\\huaweiVR\\bin\\win64");
    // 2) 注册表记录的客户端 / 官方助手安装目录
    const wchar_t* keys[] = { L"SOFTWARE\\XGlassDesktop", L"SOFTWARE\\WOW6432Node\\XGlassDesktop",
                              L"SOFTWARE\\HWlite", L"SOFTWARE\\WOW6432Node\\HWlite",
                              L"SOFTWARE\\HwVRGlassLite", L"SOFTWARE\\WOW6432Node\\HwVRGlassLite" };
    for (int k = 0; k < 4; k++) {
        wchar_t buf[MAX_PATH] = {0}; DWORD sz = sizeof(buf);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, keys[k], L"InstallPath", RRF_RT_REG_SZ, NULL, buf, &sz) == ERROR_SUCCESS && buf[0])
            v.push_back(std::wstring(buf) + L"\\steamVRDriver\\huaweiVR\\bin\\win64");
    }
    // 3) 官方 PC 助手常见位置（盘符不固定：枚举所有固定盘）
    wchar_t drives[256] = {0};
    DWORD n = GetLogicalDriveStringsW(255, drives);
    for (wchar_t* d = drives; n && *d; d += wcslen(d) + 1) {
        if (GetDriveTypeW(d) != DRIVE_FIXED) continue;
        std::wstring r = d;
        v.push_back(r + L"Program\\HwPCVR Assistant\\pcCastScreen");
        v.push_back(r + L"Program Files\\HwPCVR Assistant\\pcCastScreen");
        v.push_back(r + L"Program Files (x86)\\HwPCVR Assistant\\pcCastScreen");
        v.push_back(r + L"Program Files\\HwVRGlassLite\\steamVRDriver\\huaweiVR\\bin\\win64");
        v.push_back(r + L"Program\\HwVRGlassLite\\steamVRDriver\\huaweiVR\\bin\\win64");
    }
    return v;
}

static ULONGLONG g_hmdStartMs = 0;
static ULONGLONG g_hmdLastRetryMs = 0;
static int g_hmdRetries = 0;

bool DmHmdPose::Start() {
    DmLog("姿态源：开始加载官方 Hmd.dll");
    if (dll) return true;
    wchar_t dir[MAX_PATH] = {0};
    std::vector<std::wstring> cands = BuildHmdCandidates();
    for (size_t i = 0; i < cands.size(); i++) {
        std::wstring probe = cands[i] + L"\\Hmd.dll";
        if (GetFileAttributesW(probe.c_str()) != INVALID_FILE_ATTRIBUTES) {
            wcsncpy(dir, cands[i].c_str(), MAX_PATH - 1);
            break;
        }
    }
    if (!dir[0]) { DmLog("姿态源：官方 Hmd.dll 没找到"); return false; }

    SetDllDirectoryW(dir);
    SetCurrentDirectoryW(dir);
    dll = LoadLibraryW(L"Hmd.dll");
    if (!dll) { DmLog("加载 Hmd.dll 失败（err=%lu）", GetLastError()); return false; }

    // 关键修复：在调用 createHmdDriver / enableHmdImu 前安装 HID 接口过滤补丁，
    // 防止 Hmd.dll 误开 CV10 非 IMU HID 接口导致 3DoF 姿态全 0
    bool hidFixOk = hmd_hidfix::Install(dll);

    crtFn = (void*)GetProcAddress(dll, "createHmdDriver");
    rawFn = (void*)GetProcAddress(dll, "getRawPose");
    imuFn = (void*)GetProcAddress(dll, "enableHmdImu");
    if (!rawFn) { DmLog("Hmd.dll 里没有 getRawPose"); return false; }

    if (crtFn) drv = ((PFN_Create)crtFn)();
    if (imuFn) ((PFN_Void)imuFn)();
    g_hmdStartMs = GetTickCount64();
    g_hmdLastRetryMs = g_hmdStartMs;
    g_hmdRetries = 0;
    DmLog("姿态源：已加载 官方 Hmd.dll (driver=%p rawPose=%p hidfix=%d skipped=%ld)",
          drv, rawFn, hidFixOk ? 1 : 0, (long)hmd_hidfix::SkippedCount());
    return true;
}

void DmHmdPose::Stop() {
    if (dll) { FreeLibrary(dll); dll = NULL; }
    drv = NULL; rawFn = crtFn = imuFn = NULL; ok = 0;
}

bool DmHmdPose::Read(float* a, float* b, float* c, float* d) {
    if (!rawFn) return false;
    // 官方 getRawPose 写入的字段数量未知，给足空间避免踩栈（曾经用 8 个 float 导致崩溃）
    float buf[64];
    ZeroMemory(buf, sizeof(buf));
    ((PFN_Pose)rawFn)(buf);
    last[0] = buf[0]; last[1] = buf[1]; last[2] = buf[2]; last[3] = buf[3];
    if (a) *a = buf[0];
    if (b) *b = buf[1];
    if (c) *c = buf[2];
    if (d) *d = buf[3];
    // 三个角全是 0 视为没有数据（未连接/未使能）
    bool have = (fabsf(buf[0]) > 0.001f || fabsf(buf[1]) > 0.001f || fabsf(buf[2]) > 0.001f);
    ok = have ? 1 : 0;
    return have;
}

// 官方 getRawPose：11 个 float
//   [0..2] 加速度 m/s²   [3..5] 角速度 rad/s   [6..8] 磁力计 µT   [9] 时间戳 s   [10] 状态
// 依据：Hmd.dll 里 K1=1/9.8（g→m/s²）、K2=π/180（度→弧度）、K3=1e9（ns→s），
//       以及 ./log/imulog.txt 的格式串 accel/gyro/magn/orientation。
bool DmHmdPose::ReadRaw(float acc[3], float gyro[3], float mag[3], float* t, float* status) {
    if (!rawFn) return false;
    float buf[64];
    ZeroMemory(buf, sizeof(buf));
    ((PFN_Pose)rawFn)(buf);

    if (acc)  { acc[0] = buf[0];  acc[1] = buf[1];  acc[2] = buf[2]; }
    if (gyro) { gyro[0] = buf[3]; gyro[1] = buf[4]; gyro[2] = buf[5]; }
    if (mag)  { mag[0] = buf[6];  mag[1] = buf[7];  mag[2] = buf[8]; }
    if (t)    *t = buf[9];
    if (status) *status = buf[10];

    // 加速度模长应接近 9.8（重力）。远离这个量级说明没数据。
    float n = sqrtf(buf[0] * buf[0] + buf[1] * buf[1] + buf[2] * buf[2]);
    bool have = (n > 5.0f && n < 20.0f);
    if (!have && imuFn) {
        ULONGLONG now = GetTickCount64();
        if (g_hmdRetries < 5 && (now - g_hmdLastRetryMs) >= 1500ULL) {
            g_hmdLastRetryMs = now;
            g_hmdRetries++;
            if (dll) hmd_hidfix::Install(dll);
            ((PFN_Void)imuFn)();
            DmLog("姿态源：IMU 尚无数据，重试 enableHmdImu #%d (hid_skipped=%ld)",
                  g_hmdRetries, (long)hmd_hidfix::SkippedCount());
        }
    }
    ok = have ? 1 : 0;
    return have;
}
