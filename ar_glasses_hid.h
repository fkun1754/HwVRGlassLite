// ar_glasses_hid.h — Multi-brand AR Glasses Windows HID & Display helper
// Supports:
//   - RayNeo (VID 0x1BBB / 0x3941: Air 1S, Air 2, Air 2S, Air 3S, Air 3S Pro) — live-verified 3D SBS + 170Hz IMU
//   - XREAL  (VID 0x3318: Air, Air 2, Air 2 Pro, Air 2 Ultra, One / One Pro)  — open-source HID 3D SBS + IMU
//   - VITURE (VID 0x35CA: One, One Lite, Pro)                                 — open-source HID 3D SBS + IMU
//   - Rokid  (VID 0x04D2: Air, Max, Max 2)                                    — USB HID detection + SBS display
// All protocols derived from MIT/Apache-2.0 open-source drivers (rayneo-pin, OpenNebula, DroidDeck, XRLinuxDriver).
#pragma once
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <string>
#include <cwctype>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

namespace arglasses {

enum class Brand : int {
    None   = 0,
    RayNeo = 1,
    XReal  = 2,
    Viture = 3,
    Rokid  = 4
};

struct DeviceInfo {
    Brand          brand       = Brand::None;
    uint16_t       vid         = 0;
    uint16_t       pid         = 0;
    const char*    brandName   = "";
    const char*    modelName   = "";
    const char*    serialTag   = "AR_GLASSES_3DOF";
    const wchar_t* displayNameW = L"AR Glasses";
    float          fovTanHalfX = 0.369f;
    float          fovTanHalfY = 0.208f;
    int32_t        edidVendor  = 0x506C;
    int32_t        edidProduct = 0x03D4;
    bool           supportsHid3D  = false;
    bool           supportsHidImu = false;
};

struct DisplayInfo {
    bool found = false;
    bool is3D  = false; // true when current mode is 3840x1080
    int  x = 0, y = 0, w = 0, h = 0, hz = 0;
    std::wstring devName;
    std::wstring monId;
};

struct ImuSample {
    float ax = 0.0f, ay = 9.81f, az = 0.0f; // m/s^2
    float gx = 0.0f, gy = 0.0f,  gz = 0.0f; // deg/s
    float tempC   = 0.0f;
    uint32_t tick = 0;
    float psensor = 0.0f;
    // Optional direct orientation (used by VITURE Euler packets when raw gyro/acc unavailable)
    bool  hasDirectEuler = false;
    float eulerRollDeg   = 0.0f;
    float eulerPitchDeg  = 0.0f;
    float eulerYawDeg    = 0.0f;
};

inline std::wstring ToUpperW(const std::wstring& s) {
    std::wstring r = s;
    for (auto& c : r) c = towupper(c);
    return r;
}

inline bool ParseHex4After(const std::wstring& upperPath, const wchar_t* tag, uint16_t* outVal) {
    size_t pos = upperPath.find(tag);
    if (pos == std::wstring::npos) return false;
    pos += wcslen(tag);
    if (pos + 4 > upperPath.size()) return false;
    uint16_t v = 0;
    for (int i = 0; i < 4; ++i) {
        wchar_t c = upperPath[pos + i];
        v <<= 4;
        if (c >= L'0' && c <= L'9')      v |= (uint16_t)(c - L'0');
        else if (c >= L'A' && c <= L'F') v |= (uint16_t)(c - L'A' + 10);
        else return false;
    }
    if (outVal) *outVal = v;
    return true;
}

inline bool MatchKnownArVidPid(uint16_t vid, uint16_t pid, DeviceInfo* out) {
    DeviceInfo d{};
    d.vid = vid;
    d.pid = pid;

    // 1. RayNeo (TCL / FFalcon)
    if (vid == 0x1BBB || vid == 0x3941) {
        if (pid == 0xAF50 || pid == 0xAF51 || pid == 0xAF52 || pid == 0xAF53 || pid == 0xAF30) {
            d.brand          = Brand::RayNeo;
            d.brandName      = "RayNeo";
            d.modelName      = (pid == 0xAF50) ? "RayNeo Air 1S" : "RayNeo Air";
            d.serialTag      = "RAYNEO_AIR_3DOF";
            d.displayNameW   = (pid == 0xAF50) ? L"RayNeo Air 1S" : L"RayNeo Air";
            d.fovTanHalfX    = 0.369f;
            d.fovTanHalfY    = 0.208f;
            d.edidVendor     = 0x506C; // TCL
            d.edidProduct    = 0x03D4;
            d.supportsHid3D  = true;
            d.supportsHidImu = true;
            if (out) *out = d;
            return true;
        }
    }

    // 2. XREAL (Nreal)
    if (vid == 0x3318) {
        if (pid == 0x0424 || pid == 0x0428 || pid == 0x042B || pid == 0x0426 ||
            pid == 0x0435 || pid == 0x043D || pid == 0x043E) {
            d.brand       = Brand::XReal;
            d.brandName   = "XREAL";
            d.serialTag   = "XREAL_AIR_3DOF";
            d.fovTanHalfX = 0.369f;
            d.fovTanHalfY = 0.208f;
            d.edidVendor  = 0x3A4C; // NRL
            d.edidProduct = (int32_t)pid;
            switch (pid) {
                case 0x0424: d.modelName = "XREAL Air";       d.displayNameW = L"XREAL Air";       break;
                case 0x0428: d.modelName = "XREAL Air 2";     d.displayNameW = L"XREAL Air 2";     break;
                case 0x042B: d.modelName = "XREAL Air 2 Pro"; d.displayNameW = L"XREAL Air 2 Pro"; break;
                case 0x0426: d.modelName = "XREAL Air 2 Ultra"; d.displayNameW = L"XREAL Air 2 Ultra"; break;
                default:     d.modelName = "XREAL One";       d.displayNameW = L"XREAL One";       break;
            }
            const bool isAirSeries = (pid == 0x0424 || pid == 0x0428 || pid == 0x042B || pid == 0x0426);
            d.supportsHid3D  = isAirSeries;
            d.supportsHidImu = isAirSeries;
            if (out) *out = d;
            return true;
        }
    }

    // 3. VITURE
    if (vid == 0x35CA) {
        if (pid == 0x1011 || pid == 0x1013 || pid == 0x1015 || pid == 0x1017 ||
            pid == 0x1019 || pid == 0x101B || pid == 0x101D) {
            d.brand          = Brand::Viture;
            d.brandName      = "VITURE";
            d.serialTag      = "VITURE_XR_3DOF";
            d.fovTanHalfX    = 0.354f;
            d.fovTanHalfY    = 0.199f;
            d.edidVendor     = 0x5A92; // VTR
            d.edidProduct    = (int32_t)pid;
            if (pid == 0x1015) {
                d.modelName = "VITURE One Lite"; d.displayNameW = L"VITURE One Lite";
            } else if (pid == 0x1019 || pid == 0x101B || pid == 0x101D) {
                d.modelName = "VITURE Pro"; d.displayNameW = L"VITURE Pro";
            } else {
                d.modelName = "VITURE One"; d.displayNameW = L"VITURE One";
            }
            d.supportsHid3D  = true;
            d.supportsHidImu = true;
            if (out) *out = d;
            return true;
        }
    }

    // 4. Rokid
    if (vid == 0x04D2) {
        if (pid == 0x162F || pid == 0x2002) {
            d.brand          = Brand::Rokid;
            d.brandName      = "Rokid";
            d.modelName      = (pid == 0x2002) ? "Rokid Max 2" : "Rokid Air/Max";
            d.serialTag      = "ROKID_AR_3DOF";
            d.displayNameW   = (pid == 0x2002) ? L"Rokid Max 2" : L"Rokid Air/Max";
            d.fovTanHalfX    = 0.399f;
            d.fovTanHalfY    = 0.224f;
            d.edidVendor     = 0x4964; // RKD
            d.edidProduct    = (int32_t)pid;
            d.supportsHid3D  = false; // Rokid uses USB vendor control or hardware button
            d.supportsHidImu = false;
            if (out) *out = d;
            return true;
        }
    }

    return false;
}

// Enumerate HID interfaces and find the primary connected AR glasses.
// Priority: RayNeo -> XREAL -> VITURE -> Rokid.
inline bool FindConnectedDevice(DeviceInfo* outInfo = nullptr,
                                std::wstring* outImuPath = nullptr,
                                std::wstring* outCtrlPath = nullptr) {
    if (outImuPath)  outImuPath->clear();
    if (outCtrlPath) outCtrlPath->clear();

    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);
    HDEVINFO set = SetupDiGetClassDevsW(&hidGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return false;

    SP_DEVICE_INTERFACE_DATA ifd;
    ZeroMemory(&ifd, sizeof(ifd));
    ifd.cbSize = sizeof(ifd);

    bool found = false;
    DeviceInfo best{};
    std::wstring bestImu, bestCtrl;

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, NULL, &hidGuid, i, &ifd); ++i) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, NULL, 0, &req, NULL);
        if (req < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        auto* det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, req);
        if (!det) continue;
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        if (SetupDiGetDeviceInterfaceDetailW(set, &ifd, det, req, NULL, NULL)) {
            std::wstring p = ToUpperW(det->DevicePath);
            uint16_t vid = 0, pid = 0;
            DeviceInfo cand{};
            if (ParseHex4After(p, L"VID_", &vid) && ParseHex4After(p, L"PID_", &pid) &&
                MatchKnownArVidPid(vid, pid, &cand)) {
                if (!found || (int)cand.brand < (int)best.brand) {
                    found = true;
                    best = cand;
                    bestImu.clear();
                    bestCtrl.clear();
                }
                if (cand.brand == best.brand && cand.vid == best.vid && cand.pid == best.pid) {
                    if (cand.brand == Brand::RayNeo) {
                        if (bestImu.empty())  bestImu  = det->DevicePath;
                        if (bestCtrl.empty()) bestCtrl = det->DevicePath;
                    } else if (cand.brand == Brand::XReal) {
                        // XREAL Air/Air2: MI_03 = IMU HID, MI_04 = MCU Control HID
                        if (p.find(L"MI_03") != std::wstring::npos) bestImu  = det->DevicePath;
                        if (p.find(L"MI_04") != std::wstring::npos) bestCtrl = det->DevicePath;
                        if (bestImu.empty())  bestImu  = det->DevicePath;
                        if (bestCtrl.empty()) bestCtrl = det->DevicePath;
                    } else if (cand.brand == Brand::Viture) {
                        // VITURE exposes IMU + MCU HID interfaces
                        if (p.find(L"MI_00") != std::wstring::npos && bestCtrl.empty()) bestCtrl = det->DevicePath;
                        if (p.find(L"MI_01") != std::wstring::npos && bestImu.empty())  bestImu  = det->DevicePath;
                        if (bestImu.empty())  bestImu  = det->DevicePath;
                        if (bestCtrl.empty()) bestCtrl = det->DevicePath;
                    } else {
                        if (bestImu.empty())  bestImu  = det->DevicePath;
                        if (bestCtrl.empty()) bestCtrl = det->DevicePath;
                    }
                }
            }
        }
        HeapFree(GetProcessHeap(), 0, det);
    }

    SetupDiDestroyDeviceInfoList(set);
    if (!found) return false;
    if (outInfo)     *outInfo     = best;
    if (outImuPath)  *outImuPath  = bestImu;
    if (outCtrlPath) *outCtrlPath = bestCtrl;
    return true;
}

inline bool IsConnected() {
    return FindConnectedDevice(nullptr, nullptr, nullptr);
}

// Detect CV10 VR headset HID (VID 0x12D1, PID 0x1092 / 0x3A09) so AR mode never hijacks CV10
inline bool HasCv10HmdHid() {
    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);
    HDEVINFO set = SetupDiGetClassDevsW(&hidGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return false;
    SP_DEVICE_INTERFACE_DATA ifd;
    ZeroMemory(&ifd, sizeof(ifd));
    ifd.cbSize = sizeof(ifd);
    bool found = false;
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, NULL, &hidGuid, i, &ifd); ++i) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, NULL, 0, &req, NULL);
        if (req < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        auto* det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, req);
        if (!det) continue;
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (SetupDiGetDeviceInterfaceDetailW(set, &ifd, det, req, NULL, NULL)) {
            std::wstring p = ToUpperW(det->DevicePath);
            if (p.find(L"VID_12D1") != std::wstring::npos &&
                (p.find(L"PID_1092") != std::wstring::npos || p.find(L"PID_3A09") != std::wstring::npos)) {
                found = true;
                HeapFree(GetProcessHeap(), 0, det);
                break;
            }
        }
        HeapFree(GetProcessHeap(), 0, det);
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

inline HANDLE OpenHidPath(const std::wstring& path, bool overlapped = false) {
    if (path.empty()) return INVALID_HANDLE_VALUE;
    return CreateFileW(path.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL, OPEN_EXISTING,
        overlapped ? FILE_FLAG_OVERLAPPED : 0,
        NULL);
}

inline HANDLE OpenImuHid(bool overlapped = false, DeviceInfo* outInfo = nullptr) {
    std::wstring imuPath;
    if (!FindConnectedDevice(outInfo, &imuPath, nullptr)) return INVALID_HANDLE_VALUE;
    return OpenHidPath(imuPath, overlapped);
}

inline HANDLE OpenCtrlHid(bool overlapped = false, DeviceInfo* outInfo = nullptr) {
    std::wstring ctrlPath;
    if (!FindConnectedDevice(outInfo, nullptr, &ctrlPath)) return INVALID_HANDLE_VALUE;
    return OpenHidPath(ctrlPath, overlapped);
}

// ============================================================================
// Protocol Helpers: CRC16 (VITURE) & CRC32 (XREAL)
// ============================================================================
inline uint16_t Crc16Ccitt(const uint8_t* data, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

inline uint32_t Crc32Std(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

// RayNeo 65-byte report [0x00, 0x66, cmd, val, 0...]
inline bool RayNeoSendCmdHandle(HANDLE h, uint8_t cmd, uint8_t val = 0) {
    if (h == INVALID_HANDLE_VALUE || !h) return false;
    uint8_t buf[65];
    ZeroMemory(buf, sizeof(buf));
    buf[0] = 0x00;
    buf[1] = 0x66;
    buf[2] = cmd;
    buf[3] = val;
    DWORD wr = 0;
    return WriteFile(h, buf, sizeof(buf), &wr, NULL) && wr == sizeof(buf);
}

// VITURE 65-byte report [0x00, 0xFF, 0xFC, crc16_le, len_le, 0..., cmd_le, payload..., 0x03]
inline bool VitureSendCmdHandle(HANDLE h, uint16_t cmdId, uint8_t val) {
    if (h == INVALID_HANDLE_VALUE || !h) return false;
    uint8_t pkt[65];
    ZeroMemory(pkt, sizeof(pkt));
    // Report ID = 0x00; payload starts at pkt[1]
    pkt[1] = 0xFF;
    pkt[2] = 0xFC;
    const uint16_t bodyLen = 19; // standard VITURE MCU command frame body length
    pkt[5] = (uint8_t)(bodyLen & 0xFF);
    pkt[6] = (uint8_t)((bodyLen >> 8) & 0xFF);
    // cmdId at offset 18..19 in packet (pkt[19..20])
    pkt[19] = (uint8_t)(cmdId & 0xFF);
    pkt[20] = (uint8_t)((cmdId >> 8) & 0xFF);
    pkt[21] = val;
    pkt[23] = 0x03; // end-of-frame marker
    uint16_t crc = Crc16Ccitt(pkt + 5, bodyLen);
    pkt[3] = (uint8_t)(crc & 0xFF);
    pkt[4] = (uint8_t)((crc >> 8) & 0xFF);
    DWORD wr = 0;
    return WriteFile(h, pkt, sizeof(pkt), &wr, NULL) && wr == sizeof(pkt);
}

// XREAL Air / Air 2 MCU HID report (0xFD packet with CRC32)
inline bool XRealSendMcuDisplayMode(HANDLE h, bool mode3D) {
    if (h == INVALID_HANDLE_VALUE || !h) return false;
    uint8_t buf[65];
    ZeroMemory(buf, sizeof(buf));
    buf[0] = 0x00; // Report ID
    buf[1] = 0xFD; // XREAL MCU magic
    // [2..5] = CRC32 over [6..6+len-1]
    // [6..7] = length (18 bytes: 8B timestamp + 2B cmdId + 5B reserved + 1B payload)
    const uint16_t len = 18;
    buf[6] = (uint8_t)(len & 0xFF);
    buf[7] = (uint8_t)((len >> 8) & 0xFF);
    // [16..17] = cmdId 0x0008 (W_DISP_MODE)
    buf[16] = 0x08;
    buf[17] = 0x00;
    // [23] = mode (0x03 = 3840x1080 3D SBS 60Hz, 0x01 = 1920x1080 2D 60Hz)
    buf[23] = mode3D ? 0x03 : 0x01;
    uint32_t crc = Crc32Std(buf + 6, len);
    std::memcpy(buf + 2, &crc, 4);
    DWORD wr = 0;
    return WriteFile(h, buf, sizeof(buf), &wr, NULL) && wr == sizeof(buf);
}

inline bool SetMode3D() {
    DeviceInfo info{};
    std::wstring ctrlPath;
    if (!FindConnectedDevice(&info, nullptr, &ctrlPath)) return false;
    if (!info.supportsHid3D) return false;
    HANDLE h = OpenHidPath(ctrlPath, false);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = false;
    switch (info.brand) {
        case Brand::RayNeo: ok = RayNeoSendCmdHandle(h, 0x06, 0x00); break;
        case Brand::Viture: ok = VitureSendCmdHandle(h, 0x0301, 0x01); break;
        case Brand::XReal:  ok = XRealSendMcuDisplayMode(h, true); break;
        default: break;
    }
    CloseHandle(h);
    return ok;
}

inline bool SetMode2D() {
    DeviceInfo info{};
    std::wstring ctrlPath;
    if (!FindConnectedDevice(&info, nullptr, &ctrlPath)) return false;
    if (!info.supportsHid3D) return false;
    HANDLE h = OpenHidPath(ctrlPath, false);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = false;
    switch (info.brand) {
        case Brand::RayNeo: ok = RayNeoSendCmdHandle(h, 0x07, 0x00); break;
        case Brand::Viture: ok = VitureSendCmdHandle(h, 0x0301, 0x00); break;
        case Brand::XReal:  ok = XRealSendMcuDisplayMode(h, false); break;
        default: break;
    }
    CloseHandle(h);
    return ok;
}

inline bool ImuStartHandle(HANDLE h, Brand brand = Brand::RayNeo) {
    if (h == INVALID_HANDLE_VALUE || !h) return false;
    switch (brand) {
        case Brand::RayNeo: {
            bool ok1 = RayNeoSendCmdHandle(h, 0x38, 0x00);
            Sleep(20);
            bool ok2 = RayNeoSendCmdHandle(h, 0x01, 0x00);
            return ok1 && ok2;
        }
        case Brand::Viture:
            return VitureSendCmdHandle(h, 0x0101, 0x01);
        case Brand::XReal: {
            // XREAL Air IMU HID stream enable (0xAA 0xC5 0xD1 0x21 0x42 0x04 0x00 0x19 0x01)
            uint8_t buf[65];
            ZeroMemory(buf, sizeof(buf));
            buf[0] = 0x00;
            buf[1] = 0xAA; buf[2] = 0xC5; buf[3] = 0xD1; buf[4] = 0x21;
            buf[5] = 0x42; buf[6] = 0x04; buf[7] = 0x00; buf[8] = 0x19; buf[9] = 0x01;
            DWORD wr = 0;
            return WriteFile(h, buf, sizeof(buf), &wr, NULL) && wr == sizeof(buf);
        }
        default:
            return false;
    }
}

inline bool ImuStopHandle(HANDLE h, Brand brand = Brand::RayNeo) {
    if (h == INVALID_HANDLE_VALUE || !h) return false;
    switch (brand) {
        case Brand::RayNeo: return RayNeoSendCmdHandle(h, 0x02, 0x00);
        case Brand::Viture: return VitureSendCmdHandle(h, 0x0101, 0x00);
        default: return true;
    }
}

// ============================================================================
// Strict AR Monitor Discovery (never falsely matches portrait/non-AR monitors!)
// ============================================================================
inline bool IsArMonitorId(const std::wstring& idOrName) {
    std::wstring u = ToUpperW(idOrName);
    // RayNeo / TCL
    if (u.find(L"TCL03D") != std::wstring::npos ||
        u.find(L"SMARTGLASSES") != std::wstring::npos ||
        u.find(L"RAYNEO") != std::wstring::npos ||
        u.find(L"FFALCON") != std::wstring::npos) {
        return true;
    }
    // XREAL / Nreal
    if (u.find(L"XREAL") != std::wstring::npos ||
        u.find(L"NREAL") != std::wstring::npos ||
        u.find(L"DISPLAY\\NRL") != std::wstring::npos) {
        return true;
    }
    // VITURE
    if (u.find(L"VITURE") != std::wstring::npos ||
        u.find(L"DISPLAY\\VTR") != std::wstring::npos) {
        return true;
    }
    // Rokid
    if (u.find(L"ROKID") != std::wstring::npos ||
        u.find(L"DISPLAY\\RKD") != std::wstring::npos) {
        return true;
    }
    return false;
}

inline bool IsPlausibleArResolution(int w, int h) {
    // AR glasses operate in 3840x1080 (3D SBS) or 1920x1080 (2D) or 1920x1200 / 3840x1200
    if (w == 3840 && (h == 1080 || h == 1200)) return true;
    if (w == 1920 && (h == 1080 || h == 1200)) return true;
    return false;
}

inline DisplayInfo FindDisplay() {
    DisplayInfo info;
    const bool arHidConnected = IsConnected();
    DISPLAY_DEVICEW dd;
    for (DWORD i = 0; ; ++i) {
        ZeroMemory(&dd, sizeof(dd));
        dd.cb = sizeof(dd);
        if (!EnumDisplayDevicesW(NULL, i, &dd, 0)) break;
        if (!(dd.StateFlags & DISPLAY_DEVICE_ACTIVE)) continue;

        DEVMODEW dm;
        ZeroMemory(&dm, sizeof(dm));
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsExW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm, 0)) continue;

        const int w = (int)dm.dmPelsWidth;
        const int h = (int)dm.dmPelsHeight;
        // CRITICAL: Never match portrait monitors (e.g. 1440x2560) or unrelated resolutions
        if (!IsPlausibleArResolution(w, h)) continue;

        bool match = false;
        std::wstring monId;
        for (DWORD m = 0; ; ++m) {
            DISPLAY_DEVICEW mon;
            ZeroMemory(&mon, sizeof(mon));
            mon.cb = sizeof(mon);
            if (!EnumDisplayDevicesW(dd.DeviceName, m, &mon, 1)) break;
            // CRITICAL: Only inspect ACTIVE monitors on this adapter (skip ghosted/unplugged entries)
            if (!(mon.StateFlags & DISPLAY_DEVICE_ACTIVE)) continue;
            std::wstring combined = std::wstring(mon.DeviceID) + L" " + mon.DeviceString;
            if (IsArMonitorId(combined)) {
                match = true;
                monId = mon.DeviceID;
                break;
            }
        }

        // Fallback: if AR HID is connected and a non-primary monitor is in exact 3840x1080 SBS mode
        if (!match && w == 3840 && h == 1080 && arHidConnected &&
            !(dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE)) {
            match = true;
        }

        if (match) {
            info.found   = true;
            info.x       = dm.dmPosition.x;
            info.y       = dm.dmPosition.y;
            info.w       = w;
            info.h       = h;
            info.hz      = (int)dm.dmDisplayFrequency;
            info.is3D    = (w == 3840 && (h == 1080 || h == 1200));
            info.devName = dd.DeviceName;
            info.monId   = monId;
            return info;
        }
    }
    return info;
}

// Wait for AR display enumeration and switch to 3840x1080 3D SBS mode with retry.
inline bool Ensure3DDisplay(int timeoutMs = 5500, DisplayInfo* outInfo = nullptr) {
    DisplayInfo cur = FindDisplay();
    if (cur.found && cur.is3D) {
        if (outInfo) *outInfo = cur;
        return true;
    }
    if (!IsConnected()) {
        if (outInfo) *outInfo = cur;
        return false;
    }

    // If HID is up but DP monitor hasn't finished enumerating yet (common right after replug),
    // wait up to 2500ms for the 2D/3D display to appear before sending the 3D switch command.
    DWORD tStart = GetTickCount();
    while (!cur.found && (int)(GetTickCount() - tStart) < 2500) {
        Sleep(150);
        cur = FindDisplay();
        if (cur.found && cur.is3D) {
            if (outInfo) *outInfo = cur;
            return true;
        }
    }

    SetMode3D();
    DWORD tCmd = GetTickCount();
    bool retried = false;
    while ((int)(GetTickCount() - tStart) < timeoutMs) {
        Sleep(150);
        cur = FindDisplay();
        if (cur.found && cur.is3D) {
            if (outInfo) *outInfo = cur;
            return true;
        }
        // Retry SetMode3D once after 1800ms if still in 2D
        if (!retried && (int)(GetTickCount() - tCmd) >= 1800) {
            retried = true;
            SetMode3D();
        }
    }
    if (outInfo) *outInfo = FindDisplay();
    return false;
}

// ============================================================================
// Multi-Brand IMU Report Parsers
// ============================================================================
inline bool ParseRayNeoImu65(const uint8_t buf[65], ImuSample* out) {
    if (!out) return false;
    if (buf[1] != 0x99 || buf[2] != 0x65) return false;
    out->hasDirectEuler = false;
    std::memcpy(&out->ax,      buf + 5,  4);
    std::memcpy(&out->ay,      buf + 9,  4);
    std::memcpy(&out->az,      buf + 13, 4);
    std::memcpy(&out->gx,      buf + 17, 4);
    std::memcpy(&out->gy,      buf + 21, 4);
    std::memcpy(&out->gz,      buf + 25, 4);
    std::memcpy(&out->tempC,   buf + 29, 4);
    std::memcpy(&out->tick,    buf + 41, 4);
    std::memcpy(&out->psensor, buf + 45, 4);
    return true;
}

inline float ReadBEFloat(const uint8_t* p) {
    uint32_t u = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    float f = 0.0f;
    std::memcpy(&f, &u, 4);
    return f;
}

inline bool ParseVitureImu65(const uint8_t buf[65], ImuSample* out) {
    if (!out) return false;
    // VITURE IMU packet: buf[1]==0xFF, buf[2]==0xFC, Euler floats (roll, pitch, yaw) big-endian at payload+18..29
    if (buf[1] != 0xFF || buf[2] != 0xFC) return false;
    float roll  = ReadBEFloat(buf + 19);
    float pitch = ReadBEFloat(buf + 23);
    float yaw   = ReadBEFloat(buf + 27);
    if (!std::isfinite(roll) || !std::isfinite(pitch) || !std::isfinite(yaw)) return false;
    if (std::fabs(roll) > 360.0f || std::fabs(pitch) > 360.0f || std::fabs(yaw) > 360.0f) return false;
    out->hasDirectEuler = true;
    out->eulerRollDeg   = roll;
    out->eulerPitchDeg  = pitch;
    out->eulerYawDeg    = yaw;
    return true;
}

inline int32_t ReadS24LE(const uint8_t* p) {
    int32_t v = (int32_t)p[0] | ((int32_t)p[1] << 8) | ((int32_t)p[2] << 16);
    if (v & 0x800000) v |= 0xFF000000;
    return v;
}

inline bool ParseXRealImu65(const uint8_t buf[65], ImuSample* out) {
    if (!out) return false;
    // XREAL Air / Air 2 IMU packet: buf[1]==0x01, buf[2]==0x02 (ICM-20602 24-bit signed gyro & accel)
    if (buf[1] != 0x01 || buf[2] != 0x02) return false;
    uint16_t gyroMul = 0, gyroDiv = 1, accMul = 0, accDiv = 1;
    std::memcpy(&gyroMul, buf + 17, 2);
    std::memcpy(&gyroDiv, buf + 19, 2);
    std::memcpy(&accMul,  buf + 33, 2);
    std::memcpy(&accDiv,  buf + 35, 2);
    if (gyroDiv == 0 || accDiv == 0) return false;

    const float gScale = (float)gyroMul / (float)gyroDiv;
    const float aScale = ((float)accMul / (float)accDiv) * 9.80665f;
    // XREAL sensor frame -> OpenVR HMD frame (+X right, +Y up, +Z toward face)
    out->hasDirectEuler = false;
    out->gx = -(float)ReadS24LE(buf + 23) * gScale;
    out->gy =  (float)ReadS24LE(buf + 26) * gScale;
    out->gz = -(float)ReadS24LE(buf + 29) * gScale;
    out->ax = -(float)ReadS24LE(buf + 39) * aScale;
    out->ay =  (float)ReadS24LE(buf + 42) * aScale;
    out->az = -(float)ReadS24LE(buf + 45) * aScale;
    return true;
}

inline bool ParseImuReport65(const uint8_t buf[65], Brand brand, ImuSample* out) {
    switch (brand) {
        case Brand::RayNeo: return ParseRayNeoImu65(buf, out);
        case Brand::Viture: return ParseVitureImu65(buf, out);
        case Brand::XReal:  return ParseXRealImu65(buf, out);
        default:            return ParseRayNeoImu65(buf, out);
    }
}

} // namespace arglasses
