// dm_imu.cpp
#include "dm_imu.h"
#include "dm_log.h"
#include "dm_fusion.h"
#include "../../ar_glasses_hid.h"
#include <setupapi.h>
#include <hidsdi.h>
#include <stdio.h>
#include <math.h>
#include <vector>
#include <string>

static const GUID kHidGuid = { 0x4d1e55b2, 0xf16f, 0x11cf, { 0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30 } };

static std::wstring FindGlassImuHid() {
    HDEVINFO di = SetupDiGetClassDevsW(&kHidGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) return L"";
    SP_DEVICE_INTERFACE_DATA ifd; ZeroMemory(&ifd, sizeof(ifd)); ifd.cbSize = sizeof(ifd);
    std::wstring found;
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(di, NULL, &kHidGuid, i, &ifd); i++) {
        DWORD need = 0; SetupDiGetDeviceInterfaceDetailW(di, &ifd, NULL, 0, &need, NULL);
        if (!need) continue;
        std::vector<BYTE> b(need);
        auto* d = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)b.data();
        d->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(di, &ifd, d, need, NULL, NULL)) continue;
        std::wstring p = d->DevicePath, low = p;
        for (auto& c : low) c = towlower(c);
        // 6DoF 套件的 IMU/相机通道
        if (low.find(L"vid_12d1&pid_3a09&mi_02") != std::wstring::npos) { found = p; break; }
        if (found.empty() && low.find(L"vid_12d1&pid_107e&mi_03") != std::wstring::npos) found = p;
    }
    SetupDiDestroyDeviceInfoList(di);
    return found;
}

static inline float RdF32(const BYTE* b, int o) { float f; memcpy(&f, b + o, 4); return f; }
static inline short RdI16(const BYTE* b, int o) { short v; memcpy(&v, b + o, 2); return v; }

struct ImuCtx {
    DmImu* self;
    double qw, qx, qy, qz;
    double ix, iy, iz;
};

static inline void PublishQuat(DmImu* self, float w, float x, float y, float z) {
    InterlockedIncrement(&self->qSeq);
    self->q[0] = w; self->q[1] = x; self->q[2] = y; self->q[3] = z;
    InterlockedIncrement(&self->qSeq);
}

static inline void EulerDegToQuat(float yawDeg, float pitchDeg, float rollDeg,
                                  float* ow, float* ox, float* oy, float* oz) {
    const float kDeg2Rad = 0.017453292519943295f;
    float hy = yawDeg * kDeg2Rad * 0.5f;
    float hp = pitchDeg * kDeg2Rad * 0.5f;
    float hr = rollDeg * kDeg2Rad * 0.5f;
    // 与 dm_math.h QuatFromYawPitchRoll 一致：+yaw 右转，+pitch 抬头，+roll 绕 +Z 逆时针
    float cy = cosf(hy), sy = -sinf(hy);
    float cp = cosf(hp), sp =  sinf(hp);
    float cr = cosf(hr), sr =  sinf(hr);
    float tW = cy * cp, tX = cy * sp, tY = sy * cp, tZ = -sy * sp;
    float w = tW * cr - tZ * sr;
    float x = tX * cr + tY * sr;
    float y = tY * cr - tX * sr;
    float z = tZ * cr + tW * sr;
    float n = sqrtf(w * w + x * x + y * y + z * z);
    if (n > 1e-6f) { w /= n; x /= n; y /= n; z /= n; }
    else { w = 1.0f; x = y = z = 0.0f; }
    *ow = w; *ox = x; *oy = y; *oz = z;
}

static inline float WrapDeg180(float d) {
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
    return d;
}

// 多品牌 AR 眼镜 HID 3DoF IMU 循环（RayNeo / XREAL 原始 acc+gyro -> DmFusion；VITURE 直接欧拉角 -> 四元数）
static void RunArGlassesImuLoop(DmImu* self) {
    arglasses::DeviceInfo arInfo{};
    std::wstring imuPath, ctrlPath;
    if (!arglasses::FindConnectedDevice(&arInfo, &imuPath, &ctrlPath)) {
        Sleep(500);
        return;
    }
    if (!arInfo.supportsHidImu || imuPath.empty()) {
        static ULONGLONG s_lastNoImuLog = 0;
        ULONGLONG now = GetTickCount64();
        if (s_lastNoImuLog == 0 || now - s_lastNoImuLog > 10000ULL) {
            s_lastNoImuLog = now;
            DmLog("IMU(AR): 检测到 %s（无 HID IMU 流支持），保持 0DoF 模式", arInfo.modelName);
        }
        Sleep(1000);
        return;
    }

    // VITURE 的 IMU 开关指令走 MCU 控制口（ctrlPath）；RayNeo / XREAL 走 IMU 接口（imuPath）
    const std::wstring& cmdPath = (arInfo.brand == arglasses::Brand::Viture && !ctrlPath.empty()) ? ctrlPath : imuPath;

    // 1) 通过同步句柄下发开启 IMU 命令
    {
        HANDLE hCmd = arglasses::OpenHidPath(cmdPath, false);
        if (hCmd == INVALID_HANDLE_VALUE) {
            DmLog("IMU(%s): 打开 HID 下发启动命令失败 err=%lu", arInfo.modelName, GetLastError());
            Sleep(500);
            return;
        }
        bool ok = arglasses::ImuStartHandle(hCmd, arInfo.brand);
        CloseHandle(hCmd);
        if (!ok) {
            DmLog("IMU(%s): ImuStartHandle 失败", arInfo.modelName);
            Sleep(500);
            return;
        }
    }

    // 2) 以 OVERLAPPED 模式打开读取句柄，确保 Stop() / 超时永不阻塞
    HANDLE h = arglasses::OpenHidPath(imuPath, true);
    if (h == INVALID_HANDLE_VALUE) {
        DmLog("IMU(%s): 打开 OVERLAPPED HID 失败 err=%lu", arInfo.modelName, GetLastError());
        Sleep(500);
        return;
    }
    HANDLE hEvt = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!hEvt) {
        CloseHandle(h);
        return;
    }

    DmLog("IMU(AR): 已连接 %s (VID=0x%04X PID=0x%04X HID 3DoF)",
          arInfo.modelName, (unsigned)arInfo.vid, (unsigned)arInfo.pid);
    self->isRayNeo = 1;
    self->connected = 1;
    self->state = 1;
    InterlockedExchange(&self->samples, 0);
    PublishQuat(self, 1.0f, 0.0f, 0.0f, 0.0f);
    InterlockedIncrement(&self->recalEpoch); // 每次热插拔重连都通知上层重建水平基准偏航，避免沿用旧姿态

    DmFusion fus{};
    fus.Init();
    fus.gyroGate = DmFusion::Rad(0.95f); // 静止残余噪声门限，防止亚度级漂移积分

    LARGE_INTEGER qFreq{}, qPrev{};
    QueryPerformanceFrequency(&qFreq);
    QueryPerformanceCounter(&qPrev);

    // 严格静止零偏标定（~0.7s / 120 样本）+ 严格在线静止零偏学习 + ZUPT 静止角速度锁零
    double biasGx = 0.0, biasGy = 0.0, biasGz = 0.0; // deg/s（限幅 ±1.5 °/s）
    double calSumX = 0.0, calSumY = 0.0, calSumZ = 0.0;
    float  calMinX = 0.0f, calMaxX = 0.0f;
    float  calMinY = 0.0f, calMaxY = 0.0f;
    float  calMinZ = 0.0f, calMaxZ = 0.0f;
    int    calN = 0;
    bool   calibrated = false;
    float  stillSec = 0.0f;       // ZUPT 静止计时器
    float  biasStillSec = 0.0f;   // 更严格的在线零偏学习静止计时器
    double lastLoggedBias[3] = { 0.0, 0.0, 0.0 };
    ULONGLONG lastBiasLogMs = 0;
    ULONGLONG calStartMs = GetTickCount64();
    bool   prevEulerValid = false;
    float  prevEulerPitch = 0.0f, prevEulerYaw = 0.0f, prevEulerRoll = 0.0f;
    const int kArCalN = 120;              // ~0.7s @ 170Hz
    const double kMaxBiasDps = 1.5;       // 单轴物理零偏上限（°/s）
    const float kG = 9.80665f;
    const float kDeg2Rad = 0.017453292519943295f;
    auto clampBias = [kMaxBiasDps](double b) -> double {
        return (b > kMaxBiasDps) ? kMaxBiasDps : ((b < -kMaxBiasDps) ? -kMaxBiasDps : b);
    };
    auto resetCalWindow = [&]() {
        calN = 0;
        calSumX = calSumY = calSumZ = 0.0;
        calMinX = calMaxX = calMinY = calMaxY = calMinZ = calMaxZ = 0.0f;
    };

    uint8_t rbuf[65];
    int timeoutStreak = 0;

    while (self->run) {
        OVERLAPPED ov;
        ZeroMemory(&ov, sizeof(ov));
        ov.hEvent = hEvt;
        ResetEvent(hEvt);

        DWORD got = 0;
        BOOL ok = ReadFile(h, rbuf, sizeof(rbuf), &got, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                DWORD wr = WaitForSingleObject(hEvt, 100);
                if (wr == WAIT_OBJECT_0) {
                    ok = GetOverlappedResult(h, &ov, &got, FALSE);
                } else {
                    CancelIoEx(h, &ov);
                    WaitForSingleObject(hEvt, 50);
                    if (!self->run) break;
                    if (++timeoutStreak >= 25) {
                        DmLog("IMU(%s): 连续 2.5s 无 IMU 报文，尝试重连", arInfo.modelName);
                        break;
                    }
                    continue;
                }
            } else {
                DmLog("IMU(%s): ReadFile 失败 err=%lu，准备重连", arInfo.modelName, err);
                break;
            }
        }
        if (!ok || got < 32) continue;
        timeoutStreak = 0;

        arglasses::ImuSample s{};
        if (!arglasses::ParseImuReport65(rbuf, arInfo.brand, &s)) continue;

        LARGE_INTEGER qNow{};
        QueryPerformanceCounter(&qNow);
        float dt = (qFreq.QuadPart > 0)
                 ? (float)((double)(qNow.QuadPart - qPrev.QuadPart) / (double)qFreq.QuadPart)
                 : 0.00588f;
        qPrev = qNow;
        if (dt <= 0.0002f || dt > 0.05f) dt = 0.00588f;

        if (InterlockedCompareExchange(&self->recal, 0, 0) != 0) {
            calibrated = false;
            biasGx = biasGy = biasGz = 0.0;
            stillSec = 0.0f;
            biasStillSec = 0.0f;
            prevEulerValid = false;
            resetCalWindow();
            calStartMs = GetTickCount64();
            fus.Init();
            fus.gyroGate = DmFusion::Rad(0.95f);
            InterlockedExchange(&self->recal, 0);
            InterlockedIncrement(&self->recalEpoch);
            DmLog("IMU(%s): 开始重新标定陀螺仪零偏 (~0.7s，请保持静止)", arInfo.modelName);
        }

        // 分支 A：VITURE 直接欧拉角输出（板载融合）→ 直接转换 OpenVR 右手系四元数，同时差分角速度供点头检测使用
        if (s.hasDirectEuler) {
            float qw = 1.0f, qx = 0.0f, qy = 0.0f, qz = 0.0f;
            EulerDegToQuat(s.eulerYawDeg, s.eulerPitchDeg, -s.eulerRollDeg, &qw, &qx, &qy, &qz);
            PublishQuat(self, qw, qx, qy, qz);

            float gxEst = 0.0f, gyEst = 0.0f, gzEst = 0.0f;
            if (prevEulerValid && dt > 0.0005f) {
                gxEst = WrapDeg180(s.eulerPitchDeg - prevEulerPitch) / dt;
                gyEst = -WrapDeg180(s.eulerYawDeg - prevEulerYaw) / dt;
                gzEst = -WrapDeg180(s.eulerRollDeg - prevEulerRoll) / dt;
            }
            prevEulerPitch = s.eulerPitchDeg;
            prevEulerYaw   = s.eulerYawDeg;
            prevEulerRoll  = s.eulerRollDeg;
            prevEulerValid = true;

            self->accel[0] = 0.0f; self->accel[1] = 1.0f; self->accel[2] = 0.0f;
            self->gyro[0] = gxEst; self->gyro[1] = gyEst; self->gyro[2] = gzEst;
            self->state = 1;
            InterlockedIncrement(&self->samples);
            continue;
        }

        // 分支 B：RayNeo / XREAL 原始 acc(m/s²) + gyro(°/s) → 严格零偏标定 + 在线 ZUPT EMA + DmFusion
        float axG = s.ax / kG;
        float ayG = s.ay / kG;
        float azG = s.az / kG;
        float gxDps = s.gx;
        float gyDps = s.gy;
        float gzDps = s.gz;

        if (self->mapMode == 1) { float t = ayG; ayG = azG; azG = t; t = gyDps; gyDps = gzDps; gzDps = t; }
        else if (self->mapMode == 2) { axG = -axG; gxDps = -gxDps; }
        else if (self->mapMode == 3) { azG = -azG; gzDps = -gzDps; }

        float aNormG = sqrtf(axG * axG + ayG * ayG + azG * azG);
        float gRawNormDps = sqrtf(gxDps * gxDps + gyDps * gyDps + gzDps * gzDps);

        if (!calibrated) {
            bool still = (fabsf(aNormG - 1.0f) < 0.08f) && (gRawNormDps < 1.8f);
            if (still) {
                if (calN == 0) {
                    calMinX = calMaxX = gxDps;
                    calMinY = calMaxY = gyDps;
                    calMinZ = calMaxZ = gzDps;
                } else {
                    if (gxDps < calMinX) calMinX = gxDps;
                    if (gxDps > calMaxX) calMaxX = gxDps;
                    if (gyDps < calMinY) calMinY = gyDps;
                    if (gyDps > calMaxY) calMaxY = gyDps;
                    if (gzDps < calMinZ) calMinZ = gzDps;
                    if (gzDps > calMaxZ) calMaxZ = gzDps;
                }
                if ((calMaxX - calMinX) > 1.2f || (calMaxY - calMinY) > 1.2f || (calMaxZ - calMinZ) > 1.2f) {
                    resetCalWindow();
                } else {
                    calSumX += gxDps;
                    calSumY += gyDps;
                    calSumZ += gzDps;
                    calN++;
                }
            } else if (calN > 0) {
                resetCalWindow();
            }

            if (calN >= kArCalN) {
                biasGx = clampBias(calSumX / (double)calN);
                biasGy = clampBias(calSumY / (double)calN);
                biasGz = clampBias(calSumZ / (double)calN);
                lastLoggedBias[0] = biasGx; lastLoggedBias[1] = biasGy; lastLoggedBias[2] = biasGz;
                lastBiasLogMs = GetTickCount64();
                calibrated = true;
                stillSec = 0.0f;
                biasStillSec = 0.0f;
                DmLog("IMU(%s): 静止零偏标定完成 bias=(%.3f, %.3f, %.3f) °/s (%d samples)",
                      arInfo.modelName, biasGx, biasGy, biasGz, calN);
            } else if ((GetTickCount64() - calStartMs) >= 1500ULL) {
                biasGx = biasGy = biasGz = 0.0;
                lastLoggedBias[0] = lastLoggedBias[1] = lastLoggedBias[2] = 0.0;
                lastBiasLogMs = GetTickCount64();
                calibrated = true;
                stillSec = 0.0f;
                biasStillSec = 0.0f;
                DmLog("IMU(%s): 启动期间未检测到持续静止，保持 bias=0 并交由在线静止跟踪学习", arInfo.modelName);
            }
        }

        float gxCorr = (float)(gxDps - biasGx);
        float gyCorr = (float)(gyDps - biasGy);
        float gzCorr = (float)(gzDps - biasGz);

        bool zuptLock = false;
        if (calibrated) {
            float gCorrNorm = sqrtf(gxCorr * gxCorr + gyCorr * gyCorr + gzCorr * gzCorr);
            // 1) ZUPT 静止计时：检测头部静止，锁死偏航角速度 0 漂移
            if (gCorrNorm < 0.90f && fabsf(aNormG - 1.0f) < 0.05f) {
                stillSec += dt;
                if (stillSec >= 0.25f) zuptLock = true;
            } else {
                stillSec = 0.0f;
            }

            // 2) 更严格的在线零偏学习：彻底防止点头/转头减速尾段污染 bias
            if (gCorrNorm < 0.65f && gRawNormDps < 1.8f && fabsf(aNormG - 1.0f) < 0.04f) {
                biasStillSec += dt;
                if (biasStillSec >= 0.60f) {
                    float alpha = dt * 0.5f;
                    if (alpha < 0.0f) alpha = 0.0f;
                    if (alpha > 0.015f) alpha = 0.015f;
                    biasGx = clampBias(biasGx + ((double)gxDps - biasGx) * (double)alpha);
                    biasGy = clampBias(biasGy + ((double)gyDps - biasGy) * (double)alpha);
                    biasGz = clampBias(biasGz + ((double)gzDps - biasGz) * (double)alpha);
                    gxCorr = (float)(gxDps - biasGx);
                    gyCorr = (float)(gyDps - biasGy);
                    gzCorr = (float)(gzDps - biasGz);

                    ULONGLONG nowLog = GetTickCount64();
                    if ((nowLog - lastBiasLogMs) >= 10000ULL &&
                        (fabs(biasGx - lastLoggedBias[0]) > 0.05 ||
                         fabs(biasGy - lastLoggedBias[1]) > 0.05 ||
                         fabs(biasGz - lastLoggedBias[2]) > 0.05)) {
                        lastLoggedBias[0] = biasGx; lastLoggedBias[1] = biasGy; lastLoggedBias[2] = biasGz;
                        lastBiasLogMs = nowLog;
                        DmLog("IMU(%s): 在线静止零偏更新 bias=(%.3f, %.3f, %.3f) °/s",
                              arInfo.modelName, biasGx, biasGy, biasGz);
                    }
                }
            } else {
                biasStillSec = 0.0f;
            }
        }

        // 统一由本循环维护权威零偏，避免与 DmFusion 内部 bootBias 重复扣减导致反向漂移
        fus.bx = 0.0f; fus.by = 0.0f; fus.bz = 0.0f;
        fus.bootBiasCnt = 0;
        float accMs2[3] = { axG * kG, ayG * kG, azG * kG };
        float gyroRad[3] = {
            zuptLock ? 0.0f : (gxCorr * kDeg2Rad),
            zuptLock ? 0.0f : (gyCorr * kDeg2Rad),
            zuptLock ? 0.0f : (gzCorr * kDeg2Rad)
        };
        float zeroMag[3] = { 0.0f, 0.0f, 0.0f };
        fus.Update(accMs2, gyroRad, zeroMag, dt);
        fus.bx = 0.0f; fus.by = 0.0f; fus.bz = 0.0f;

        PublishQuat(self, fus.qw, fus.qx, fus.qy, fus.qz);
        self->accel[0] = axG; self->accel[1] = ayG; self->accel[2] = azG;
        self->gyro[0] = gxCorr; self->gyro[1] = gyCorr; self->gyro[2] = gzCorr;
        self->state = 1;
        InterlockedIncrement(&self->samples);
    }

    CloseHandle(hEvt);
    CloseHandle(h);
    {
        HANDLE hStop = arglasses::OpenHidPath(cmdPath, false);
        if (hStop != INVALID_HANDLE_VALUE) {
            arglasses::ImuStopHandle(hStop, arInfo.brand);
            CloseHandle(hStop);
        }
    }
    self->connected = 0;
    self->isRayNeo = 0;
    self->state = 0;
    DmLog("IMU(%s): 已停止并关闭 HID", arInfo.modelName);
}

static DWORD WINAPI ImuThread(LPVOID param) {
    DmImu* self = (DmImu*)param;
    double qw = 1, qx = 0, qy = 0, qz = 0, ix = 0, iy = 0, iz = 0;
    const double Kp = 1.0, Ki = 0.05;
    ULONGLONG tprev = GetTickCount64();
    std::vector<BYTE> ib(256);
    // 陀螺仪零偏标定：连上后先静止采 800 个样本（约 0.8s）取均值，之后一直减掉。
    // 采样期间做运动检测：方差过大说明眼镜在被拿着动，丢掉重采，避免把"运动"当零偏扣掉。
    double biasX = 0, biasY = 0, biasZ = 0;
    int    calN = 0;
    double calSX = 0, calSY = 0, calSZ = 0;
    double calS2X = 0, calS2Y = 0, calS2Z = 0;
    bool   calibrated = false;
    const int kCalN = 2000;   // 约 2 秒：陀螺这几字节噪声大，靠长均值把噪声平掉

    while (self->run) {
        std::wstring path = FindGlassImuHid();
        if (path.empty()) {
            if (!arglasses::HasCv10HmdHid() && arglasses::IsConnected()) {
                RunArGlassesImuLoop(self);
                if (self->run) Sleep(300);
                continue;
            }
            self->connected = 0;
            self->isRayNeo = 0;
            Sleep(1000);
            continue;
        }
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            DmLog("IMU: 打开 HID 失败 err=%lu", GetLastError());
            self->connected = 0;
            Sleep(1000);
            continue;
        }
        DmLog("IMU: 已连接 %S", path.c_str());
        self->isRayNeo = 0;
        self->connected = 1;
        tprev = GetTickCount64();
        while (self->run) {
            OVERLAPPED ov; ZeroMemory(&ov, sizeof(ov));
            ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
            DWORD got = 0;
            BOOL ok = ReadFile(h, ib.data(), (DWORD)ib.size(), &got, &ov);
            if (!ok && GetLastError() == ERROR_IO_PENDING) {
                if (WaitForSingleObject(ov.hEvent, 300) == WAIT_OBJECT_0) {
                    GetOverlappedResult(h, &ov, &got, FALSE);
                    ok = TRUE;
                } else {
                    CancelIo(h);
                }
            }
            CloseHandle(ov.hEvent);
            if (!ok) break;                 // 设备掉了 → 重连
            if (got < 40) continue;

            double ax = RdI16(ib.data(), 22) / self->accelScale;
            double ay = RdI16(ib.data(), 24) / self->accelScale;
            double az = RdI16(ib.data(), 26) / self->accelScale;
            double gx = RdI16(ib.data(), 28) / self->gyroScale;   // °/s
            double gy = RdI16(ib.data(), 30) / self->gyroScale;
            double gz = RdI16(ib.data(), 32) / self->gyroScale;

            // 轴映射（默认原样；可后续按实测调）
            if (self->mapMode == 1) { double t = ay; ay = az; az = t; }
            else if (self->mapMode == 2) { ax = -ax; gx = -gx; }
            else if (self->mapMode == 3) { az = -az; gz = -gz; }

            // 套件待机时 HID 仍在 1kHz 送包，但字段全 0（只剩心跳头），
            // 这种情况下积分只会得到噪声，直接跳过并标记状态。
            {
                double am = sqrt(ax * ax + ay * ay + az * az);
                if (am < 0.2) {
                    self->state = 2;
                    self->accel[0] = 0; self->accel[1] = 0; self->accel[2] = 0;
                    self->gyro[0] = 0; self->gyro[1] = 0; self->gyro[2] = 0;
                    InterlockedIncrement(&self->samples);
                    continue;
                }
                self->state = 1;
            }

            ULONGLONG now = GetTickCount64();
            double dt = (now - tprev) / 1000.0;
            tprev = now;
            if (dt <= 0 || dt > 0.05) dt = 0.001;

            // 需要标定时（首次连上 / 用户按热键重新归零）：一边采样一边继续用旧零偏积分
            if (!calibrated || self->recal != 0) {
                calSX += gx; calSY += gy; calSZ += gz;
                calS2X += ax; calS2Y += ay; calS2Z += az;   // 用加速度判"有没有在动"
                if (++calN >= kCalN) {
                    double mX = calSX / calN, mY = calSY / calN, mZ = calSZ / calN;
                    double aX = calS2X / calN, aY = calS2Y / calN, aZ = calS2Z / calN;
                    double a2 = aX * aX + aY * aY + aZ * aZ;   // 加速度合矢量稳定 = 静止
                    static double aRef = 0; static int aN = 0;
                    if (aRef < 0.5) { aRef = a2; aN = 0; }
                    double varA = fabs(a2 - aRef);
                    aN++;
                    double vX = varA, vY = varA, vZ = varA;
                    // 加速度合矢量变化 > 0.02 (≈0.1g) 才算在动；陀螺噪声大不影响标定，均值会把噪声平掉
                    if (varA > 0.02) {
                        calN = 0; calSX = calSY = calSZ = 0; calS2X = calS2Y = calS2Z = 0;
                        DmLog("IMU 标定：检测到眼镜在动，重新采集（加速度变化 %.4f）", varA);
                    } else {
                        biasX = mX; biasY = mY; biasZ = mZ;
                        InterlockedExchange(&self->recal, 0);
                        if (!calibrated) {
                            calibrated = true;
                            self->q[0] = 1; self->q[1] = self->q[2] = self->q[3] = 0;
                        }
                        calN = 0; calSX = calSY = calSZ = 0; calS2X = calS2Y = calS2Z = 0;
                        DmLog("IMU 零偏标定完成：%.2f %.2f %.2f °/s（%d 样本）", biasX, biasY, biasZ, kCalN);
                    }
                }
                if (!calibrated) {
                    self->accel[0] = (float)ax; self->accel[1] = (float)ay; self->accel[2] = (float)az;
                    self->gyro[0] = (float)gx; self->gyro[1] = (float)gy; self->gyro[2] = (float)gz;
                    InterlockedIncrement(&self->samples);
                    continue;
                }
            }
            gx -= biasX; gy -= biasY; gz -= biasZ;
            // 这几字节的噪声有 ±18°/s，直接积分会抖成一团：一阶低通（rc≈0.15s）后再用，
            // 反应慢一点正好符合"延迟跟随防眩晕"的诉求。
            {
                static double fx = 0, fy = 0, fz = 0;
                const double rc = 0.15;
                double k = dt / (rc + dt);
                fx += (gx - fx) * k;
                fy += (gy - fy) * k;
                fz += (gz - fz) * k;
                gx = fx; gy = fy; gz = fz;
            }
            if (fabs(gx) < 1.0) gx = 0;      // 静止死区
            if (fabs(gy) < 1.0) gy = 0;
            if (fabs(gz) < 1.0) gz = 0;

            // 数据可信度：静止时若扣完零偏的角速度仍然持续偏大，说明这几字节不是可用陀螺仪
            // （噪声/零偏不可消除），累计 3 秒就标记 state=3，由上层自动关闭头动。
            {
                static double accX = 0, accY = 0, accZ = 0;
                static int    nAcc = 0, bad = 0;
                static ULONGLONG tAcc = 0;
                accX += fabs(gx); accY += fabs(gy); accZ += fabs(gz); nAcc++;
                ULONGLONG tn = GetTickCount64();
                if (nAcc && tn - tAcc > 1000) {
                    double mx = accX / nAcc, my = accY / nAcc, mz = accZ / nAcc;
                    if (mx > 5.0 || my > 5.0 || mz > 5.0) bad++; else bad = 0;
                    if (bad >= 3) self->state = 3;
                    accX = accY = accZ = 0; nAcc = 0; tAcc = tn;
                }
            }

            double an = sqrt(ax * ax + ay * ay + az * az);
            if (an > 0.2) {
                ax /= an; ay /= an; az /= an;
                // 估计重力方向（设备系 → 世界 Y 向上）：把测到的重力旋到 +Y
                double vx = 2 * (qx * qz - qw * qy);
                double vy = 2 * (qw * qx + qy * qz);
                double vz = qw * qw - qx * qx - qy * qy + qz * qz;
                // 目标：加速度计测到的方向应与世界 +Y 对齐（静止时 ≈ (0,1,0)）
                double ex = ay * vz - az * vy;
                double ey = az * vx - ax * vz;
                double ez = ax * vy - ay * vx;
                ix += ex * dt; iy += ey * dt; iz += ez * dt;
                double rgx = gx * 0.01745329252 + Kp * ex + Ki * ix;
                double rgy = gy * 0.01745329252 + Kp * ey + Ki * iy;
                double rgz = gz * 0.01745329252 + Kp * ez + Ki * iz;
                double dqw = 0.5 * (-qx * rgx - qy * rgy - qz * rgz);
                double dqx = 0.5 * ( qw * rgx + qy * rgz - qz * rgy);
                double dqy = 0.5 * ( qw * rgy + qz * rgx - qx * rgz);
                double dqz = 0.5 * ( qw * rgz + qx * rgy - qy * rgx);
                qw += dqw * dt; qx += dqx * dt; qy += dqy * dt; qz += dqz * dt;
                double n = sqrt(qw * qw + qx * qx + qy * qy + qz * qz);
                if (n > 1e-6) { qw /= n; qx /= n; qy /= n; qz /= n; }
            }
            PublishQuat(self, (float)qw, (float)qx, (float)qy, (float)qz);
            self->accel[0] = (float)ax; self->accel[1] = (float)ay; self->accel[2] = (float)az;
            self->gyro[0] = (float)gx; self->gyro[1] = (float)gy; self->gyro[2] = (float)gz;
            InterlockedIncrement(&self->samples);
        }
        CloseHandle(h);
        self->connected = 0;
        DmLog("IMU: 连接断开，准备重连");
    }
    return 0;
}

bool DmImu::Start() {
    run = 1;
    thread = CreateThread(NULL, 0, ImuThread, this, 0, NULL);
    return thread != NULL;
}

void DmImu::Stop() {
    run = 0;
    if (thread) {
        WaitForSingleObject(thread, 3000);
        CloseHandle(thread);
        thread = NULL;
    }
}

float DmImu::SampleRate() const { return 0; }
