// rayneo_hid.h — Compatibility wrapper forwarding to multi-brand ar_glasses_hid.h
#pragma once
#include "ar_glasses_hid.h"

namespace rayneo {

using Brand       = arglasses::Brand;
using DeviceInfo  = arglasses::DeviceInfo;
using DisplayInfo = arglasses::DisplayInfo;
using ImuSample   = arglasses::ImuSample;

static constexpr uint16_t kVidRayNeo   = 0x1BBB;
static constexpr uint16_t kPidAir1S    = 0xAF50;
static constexpr uint16_t kVidRayNeoGT = 0x3941;

static constexpr float kFovTanHalfX = 0.369f;
static constexpr float kFovTanHalfY = 0.208f;

inline std::wstring ToUpperW(const std::wstring& s) { return arglasses::ToUpperW(s); }

inline bool FindConnectedDevice(DeviceInfo* outInfo = nullptr,
                                std::wstring* outImuPath = nullptr,
                                std::wstring* outCtrlPath = nullptr) {
    return arglasses::FindConnectedDevice(outInfo, outImuPath, outCtrlPath);
}

inline bool FindHidPath(std::wstring* outPath) {
    return arglasses::FindConnectedDevice(nullptr, outPath, nullptr);
}

inline bool IsConnected() { return arglasses::IsConnected(); }
inline bool HasHuaweiHmdHid() { return arglasses::HasCv10HmdHid(); }

inline HANDLE OpenHid(bool overlapped = false) {
    return arglasses::OpenImuHid(overlapped, nullptr);
}

inline bool SendCmdHandle(HANDLE h, uint8_t cmd, uint8_t val = 0) {
    return arglasses::RayNeoSendCmdHandle(h, cmd, val);
}

inline bool SetMode3D() { return arglasses::SetMode3D(); }
inline bool SetMode2D() { return arglasses::SetMode2D(); }

inline bool ImuStartHandle(HANDLE h) {
    DeviceInfo info{};
    Brand b = arglasses::FindConnectedDevice(&info) ? info.brand : Brand::RayNeo;
    return arglasses::ImuStartHandle(h, b);
}

inline bool ImuStopHandle(HANDLE h) {
    DeviceInfo info{};
    Brand b = arglasses::FindConnectedDevice(&info) ? info.brand : Brand::RayNeo;
    return arglasses::ImuStopHandle(h, b);
}

inline DisplayInfo FindDisplay() { return arglasses::FindDisplay(); }

inline bool Ensure3DDisplay(int timeoutMs = 5500, DisplayInfo* outInfo = nullptr) {
    return arglasses::Ensure3DDisplay(timeoutMs, outInfo);
}

// Fast O(1) header-based multi-brand IMU report parser (zero syscalls in hot 170Hz-1000Hz loop)
inline bool ParseImuReport65(const uint8_t buf[65], ImuSample* out) {
    if (!out) return false;
    if (buf[1] == 0x99 && buf[2] == 0x65) return arglasses::ParseRayNeoImu65(buf, out);
    if (buf[1] == 0xFF && buf[2] == 0xFC) return arglasses::ParseVitureImu65(buf, out);
    if (buf[1] == 0x01 && buf[2] == 0x02) return arglasses::ParseXRealImu65(buf, out);
    return false;
}

} // namespace rayneo
