// cf20_autopair.h —— 客户端未配对 3DoF 手柄 (CF20) 时的自动 BLE 扫描与自动配对
// 逻辑：
//   1. 检测 Windows 蓝牙已配对 CF20（SetupAPI BLE 服务/设备接口 + BluetoothFindFirstDevice）或 desktop_mode.ini [cf20] target_mac。
//   2. 若尚未配对且当前未在运行桌面模式 / SteamVR，则在后台启动 WinRT Active BLE Watcher 自动扫描 CF20 广播。
//   3. 扫到 CF20 后自动写入 desktop_mode.ini [cf20] target_mac，并调用 WinRT DeviceInformation.Pairing.PairAsync() 完成系统级配对。
#pragma once
#include <windows.h>
#include <setupapi.h>
#include <bluetoothapis.h>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

namespace cf20_ap {

static const GUID kGuidBtleDev = {
    0x781aee18, 0x7733, 0x4ce4,
    { 0xad, 0xd0, 0x91, 0xf4, 0x1c, 0x67, 0xb5, 0x92 }
};
static const GUID kGuidCf20Svc = {
    0x622f5b2a, 0x60da, 0x4484,
    { 0x92, 0x9a, 0x69, 0xe3, 0xa9, 0x14, 0x02, 0x58 }
};

typedef void* HSTRING;
struct HSTRING_HEADER { union { void* Reserved1; char Reserved2[24]; } Reserved; };
struct EventRegistrationToken { int64_t value; };
enum TrustLevel { BaseTrust = 0, PartialTrust = 1, FullTrust = 2 };

static const GUID kIID_IAgileObject = { 0x94ea2b94, 0xe9cc, 0x49e0, { 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90 } };
static const GUID kIID_IClosable    = { 0x30d5a829, 0x7fa4, 0x4026, { 0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e } };
static const GUID kIID_IAsyncInfo   = { 0x00000036, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID kIID_IWatcher     = { 0xa6ac336f, 0xf3d3, 0x4297, { 0x8d, 0x6c, 0xc8, 0x1e, 0xa6, 0x62, 0x3f, 0x40 } };
static const GUID kIID_IBleDevStat  = { 0xc8cf1a19, 0xf0b6, 0x4bf0, { 0x86, 0x89, 0x41, 0x30, 0x3d, 0xe2, 0xd9, 0xf4 } };
static const GUID kIID_IBleDev2     = { 0x26f062b3, 0x7aee, 0x4d31, { 0xba, 0xba, 0xb1, 0xb9, 0x77, 0x5f, 0x59, 0x16 } };
static const GUID kIID_IDevInfo2    = { 0xf156a638, 0x7997, 0x48d9, { 0xa1, 0x0c, 0x26, 0x9d, 0x46, 0x53, 0x3f, 0x48 } };
static const GUID kIID_IAdvHandler  = { 0x90eb4eca, 0xd465, 0x5ea0, { 0xa6, 0x1c, 0x03, 0x3c, 0x8c, 0x5e, 0xce, 0xf2 } };
static const GUID kIID_OpBleDev     = { 0x9156b79f, 0xc54a, 0x5277, { 0x8f, 0x8b, 0xd2, 0xcc, 0x43, 0xc7, 0xe0, 0x04 } };
static const GUID kIID_OpPairRes    = { 0x7ee7194b, 0x9c8b, 0x5639, { 0xa5, 0x1d, 0x03, 0x6d, 0x08, 0x84, 0x81, 0x79 } };

struct IInspectableRt : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetIids(ULONG*, GUID**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel*) = 0;
};
struct IClosableRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};
struct IAsyncInfoRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_Id(uint32_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Status(int32_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ErrorCode(HRESULT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Cancel() = 0;
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};
template <typename T>
struct IVectorReadRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE GetAt(uint32_t index, T* item) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(uint32_t* size) = 0;
};
template <typename TResult>
struct IAsyncOperationRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE put_Completed(IUnknown* handler) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Completed(IUnknown** handler) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResults(TResult* results) = 0;
};
struct IAdvRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_Flags(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_Flags(IUnknown*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_LocalName(HSTRING*) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_LocalName(HSTRING) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ServiceUuids(IVectorReadRt<GUID>**) = 0;
};
struct IAdvArgsRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_RawSignalStrengthInDBm(int16_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_BluetoothAddress(uint64_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AdvertisementType(int32_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Timestamp(int64_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Advertisement(IAdvRt**) = 0;
};
struct IWatcherRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_MinSamplingInterval(int64_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MaxSamplingInterval(int64_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MinOutOfRangeTimeout(int64_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MaxOutOfRangeTimeout(int64_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Status(int32_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ScanningMode(int32_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ScanningMode(int32_t) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_SignalStrengthFilter(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_SignalStrengthFilter(IUnknown*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AdvertisementFilter(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_AdvertisementFilter(IUnknown*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Start() = 0;
    virtual HRESULT STDMETHODCALLTYPE Stop() = 0;
    virtual HRESULT STDMETHODCALLTYPE add_Received(IUnknown*, EventRegistrationToken*) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_Received(EventRegistrationToken) = 0;
};
struct IBleDevStaticsRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE FromIdAsync(HSTRING, IAsyncOperationRt<IInspectableRt*>**) = 0;
    virtual HRESULT STDMETHODCALLTYPE FromBluetoothAddressAsync(uint64_t, IAsyncOperationRt<IInspectableRt*>**) = 0;
};
struct IDevPairingRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_IsPaired(boolean*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_CanPair(boolean*) = 0;
    virtual HRESULT STDMETHODCALLTYPE PairAsync(IAsyncOperationRt<IInspectableRt*>**) = 0;
};
struct IDevInfo2Rt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_Kind(int32_t*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Pairing(IDevPairingRt**) = 0;
};
struct IBleDev2Rt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_DeviceInformation(IInspectableRt**) = 0;
};

struct RtApi {
    HMODULE combase = NULL;
    typedef HRESULT (WINAPI *PFN_RoInit)(int);
    typedef void    (WINAPI *PFN_RoUninit)(void);
    typedef HRESULT (WINAPI *PFN_RoAct)(HSTRING, IInspectableRt**);
    typedef HRESULT (WINAPI *PFN_RoFact)(HSTRING, REFIID, void**);
    typedef HRESULT (WINAPI *PFN_MkRef)(PCWSTR, UINT32, HSTRING_HEADER*, HSTRING*);
    typedef HRESULT (WINAPI *PFN_DelStr)(HSTRING);
    typedef PCWSTR  (WINAPI *PFN_RawBuf)(HSTRING, UINT32*);
    PFN_RoInit roInit = NULL; PFN_RoUninit roUninit = NULL;
    PFN_RoAct roAct = NULL; PFN_RoFact roFact = NULL;
    PFN_MkRef mkRef = NULL; PFN_DelStr delStr = NULL; PFN_RawBuf rawBuf = NULL;

    bool Load() {
        combase = LoadLibraryW(L"combase.dll");
        if (!combase) return false;
        roInit   = (PFN_RoInit)GetProcAddress(combase, "RoInitialize");
        roUninit = (PFN_RoUninit)GetProcAddress(combase, "RoUninitialize");
        roAct    = (PFN_RoAct)GetProcAddress(combase, "RoActivateInstance");
        roFact   = (PFN_RoFact)GetProcAddress(combase, "RoGetActivationFactory");
        mkRef    = (PFN_MkRef)GetProcAddress(combase, "WindowsCreateStringReference");
        delStr   = (PFN_DelStr)GetProcAddress(combase, "WindowsDeleteString");
        rawBuf   = (PFN_RawBuf)GetProcAddress(combase, "WindowsGetStringRawBuffer");
        return roInit && roUninit && roAct && roFact && mkRef && delStr && rawBuf;
    }
    void Unload() { if (combase) { FreeLibrary(combase); combase = NULL; } }
};

static std::wstring FormatMacW(uint64_t addr) {
    wchar_t b[24];
    swprintf(b, 24, L"%02X:%02X:%02X:%02X:%02X:%02X",
             (unsigned)((addr >> 40) & 0xFFu), (unsigned)((addr >> 32) & 0xFFu),
             (unsigned)((addr >> 24) & 0xFFu), (unsigned)((addr >> 16) & 0xFFu),
             (unsigned)((addr >> 8)  & 0xFFu), (unsigned)(addr & 0xFFu));
    return b;
}

static bool IsCf20NameW(const std::wstring& raw) {
    std::wstring s;
    for (size_t i = 0; i < raw.size(); ++i) s += (wchar_t)towlower(raw[i]);
    if (s.find(L"cf20") != std::wstring::npos) return true;
    if (s.find(L"huawei controller") != std::wstring::npos) return true;
    if (s.find(L"vr controller") != std::wstring::npos) return true;
    if (s.find(L"testmotion") != std::wstring::npos) return true;
    if (s.find(L"huawei") != std::wstring::npos &&
        (s.find(L"vr") != std::wstring::npos || s.find(L"controller") != std::wstring::npos)) return true;
    return false;
}

static bool ExtractMacFromPathW(const std::wstring& path, uint64_t* outAddr) {
    if (!outAddr) return false;
    std::wstring low = path;
    for (size_t i = 0; i < low.size(); ++i) low[i] = (wchar_t)towlower(low[i]);
    auto parse12 = [&](size_t pos) -> bool {
        if (pos + 12 > low.size()) return false;
        uint64_t v = 0;
        for (size_t k = 0; k < 12; ++k) {
            wchar_t c = low[pos + k];
            int d = (c >= L'0' && c <= L'9') ? (c - L'0') : ((c >= L'a' && c <= L'f') ? (10 + c - L'a') : -1);
            if (d < 0) return false;
            v = (v << 4) | (uint64_t)d;
        }
        if (pos + 12 < low.size()) {
            wchar_t nxt = low[pos + 12];
            if ((nxt >= L'0' && nxt <= L'9') || (nxt >= L'a' && nxt <= L'f')) return false;
        }
        if (!v) return false;
        *outAddr = v;
        return true;
    };
    size_t p = low.find(L"dev_");
    if (p != std::wstring::npos && parse12(p + 4)) return true;
    for (size_t i = 0; i + 12 <= low.size(); ++i) {
        if (i == 0 || low[i - 1] == L'_' || low[i - 1] == L'#' || low[i - 1] == L'\\') {
            if (parse12(i)) return true;
        }
    }
    return false;
}

static bool FindPairedCf20InWindows(std::wstring* outMac) {
    auto scanGuid = [&](const GUID& g, bool forceMatch) -> bool {
        HDEVINFO devs = SetupDiGetClassDevsW(&g, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (devs == INVALID_HANDLE_VALUE) return false;
        bool ok = false;
        SP_DEVICE_INTERFACE_DATA did{}; did.cbSize = sizeof(did);
        for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devs, NULL, &g, idx, &did); ++idx) {
            DWORD req = 0;
            SetupDiGetDeviceInterfaceDetailW(devs, &did, NULL, 0, &req, NULL);
            if (!req) continue;
            std::vector<uint8_t> buf(req, 0);
            auto* det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
            det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            SP_DEVINFO_DATA di{}; di.cbSize = sizeof(di);
            if (!SetupDiGetDeviceInterfaceDetailW(devs, &did, det, req, NULL, &di)) continue;
            uint64_t addr = 0;
            if (!ExtractMacFromPathW(det->DevicePath, &addr)) continue;
            wchar_t fn[256] = { 0 };
            if (!SetupDiGetDeviceRegistryPropertyW(devs, &di, SPDRP_FRIENDLYNAME, NULL, (PBYTE)fn, sizeof(fn) - 2, NULL) || !fn[0]) {
                SetupDiGetDeviceRegistryPropertyW(devs, &di, SPDRP_DEVICEDESC, NULL, (PBYTE)fn, sizeof(fn) - 2, NULL);
            }
            if (forceMatch || IsCf20NameW(fn)) {
                if (outMac) *outMac = FormatMacW(addr);
                ok = true;
                break;
            }
        }
        SetupDiDestroyDeviceInfoList(devs);
        return ok;
    };
    if (scanGuid(kGuidCf20Svc, true)) return true;
    if (scanGuid(kGuidBtleDev, false)) return true;

    HMODULE hBth = LoadLibraryW(L"BluetoothApis.dll");
    if (hBth) {
        typedef HBLUETOOTH_DEVICE_FIND (WINAPI *PFN_F1)(const BLUETOOTH_DEVICE_SEARCH_PARAMS*, BLUETOOTH_DEVICE_INFO*);
        typedef BOOL (WINAPI *PFN_FN)(HBLUETOOTH_DEVICE_FIND, BLUETOOTH_DEVICE_INFO*);
        typedef BOOL (WINAPI *PFN_FC)(HBLUETOOTH_DEVICE_FIND);
        auto f1 = (PFN_F1)GetProcAddress(hBth, "BluetoothFindFirstDevice");
        auto fn = (PFN_FN)GetProcAddress(hBth, "BluetoothFindNextDevice");
        auto fc = (PFN_FC)GetProcAddress(hBth, "BluetoothFindDeviceClose");
        bool ok = false;
        if (f1 && fn && fc) {
            BLUETOOTH_DEVICE_SEARCH_PARAMS sp{}; sp.dwSize = sizeof(sp);
            sp.fReturnAuthenticated = TRUE; sp.fReturnRemembered = TRUE; sp.fReturnConnected = TRUE;
            BLUETOOTH_DEVICE_INFO di{}; di.dwSize = sizeof(di);
            HBLUETOOTH_DEVICE_FIND hf = f1(&sp, &di);
            if (hf) {
                do {
                    if (di.Address.ullLong && IsCf20NameW(di.szName)) {
                        if (outMac) *outMac = FormatMacW(di.Address.ullLong);
                        ok = true;
                        break;
                    }
                    ZeroMemory(&di, sizeof(di)); di.dwSize = sizeof(di);
                } while (fn(hf, &di));
                fc(hf);
            }
        }
        FreeLibrary(hBth);
        if (ok) return true;
    }
    return false;
}

class AsyncDoneCb final : public IUnknown {
    LONG ref_ = 1; GUID iid_; HANDLE evt_;
    ~AsyncDoneCb() {}
public:
    AsyncDoneCb(const GUID& iid, HANDLE evt) : iid_(iid), evt_(evt) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, kIID_IAgileObject) || IsEqualGUID(riid, iid_)) {
            *ppv = static_cast<IUnknown*>(this); AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = (ULONG)InterlockedDecrement(&ref_); if (!r) delete this; return r; }
    virtual HRESULT STDMETHODCALLTYPE Invoke(IUnknown*, int32_t) { if (evt_) SetEvent(evt_); return S_OK; }
};

template <typename TRes>
static bool WaitOp(IAsyncOperationRt<TRes>* op, const GUID& iid, HANDLE stopEvt, DWORD ms, TRes* out) {
    if (!op || !out) return false;
    HANDLE done = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!done) return false;
    AsyncDoneCb* cb = new AsyncDoneCb(iid, done);
    bool ok = false;
    if (SUCCEEDED(op->put_Completed(cb))) {
        HANDLE w[2] = { done, stopEvt };
        DWORD wr = WaitForMultipleObjects(stopEvt ? 2 : 1, w, FALSE, ms);
        if (wr == WAIT_OBJECT_0) {
            IAsyncInfoRt* ai = NULL; int32_t st = 0;
            if (SUCCEEDED(op->QueryInterface(kIID_IAsyncInfo, (void**)&ai)) && ai) {
                ai->get_Status(&st); ai->Release();
            }
            if (st == 1) ok = SUCCEEDED(op->GetResults(out));
        } else {
            IAsyncInfoRt* ai = NULL;
            if (SUCCEEDED(op->QueryInterface(kIID_IAsyncInfo, (void**)&ai)) && ai) { ai->Cancel(); ai->Release(); }
        }
    }
    cb->Release();
    CloseHandle(done);
    return ok;
}

struct State {
    CRITICAL_SECTION cs;
    bool csInited = false;
    HANDLE thread = NULL;
    HANDLE stopEvt = NULL;
    HANDLE foundEvt = NULL;
    volatile LONG running = 0;
    volatile LONG paused = 0;
    std::wstring iniPath;
    bool paired = false;
    bool scanning = false;
    std::wstring mac;
    uint64_t candAddr = 0;
};
static State g_st;

class AdvCb final : public IUnknown {
    LONG ref_ = 1; RtApi* rt_;
    ~AdvCb() {}
public:
    explicit AdvCb(RtApi* rt) : rt_(rt) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, kIID_IAgileObject) || IsEqualGUID(riid, kIID_IAdvHandler)) {
            *ppv = static_cast<IUnknown*>(this); AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = (ULONG)InterlockedDecrement(&ref_); if (!r) delete this; return r; }
    virtual HRESULT STDMETHODCALLTYPE Invoke(IUnknown*, IAdvArgsRt* args) {
        if (!args || !rt_) return S_OK;
        uint64_t addr = 0; args->get_BluetoothAddress(&addr);
        if (!addr) return S_OK;
        IAdvRt* adv = NULL;
        if (FAILED(args->get_Advertisement(&adv)) || !adv) return S_OK;
        bool match = false;
        HSTRING hn = NULL;
        if (SUCCEEDED(adv->get_LocalName(&hn)) && hn) {
            UINT32 len = 0; PCWSTR ws = rt_->rawBuf(hn, &len);
            if (ws && len && IsCf20NameW(std::wstring(ws, len))) match = true;
            rt_->delStr(hn);
        }
        if (!match) {
            IVectorReadRt<GUID>* uuids = NULL;
            if (SUCCEEDED(adv->get_ServiceUuids(&uuids)) && uuids) {
                uint32_t cnt = 0;
                if (SUCCEEDED(uuids->get_Size(&cnt))) {
                    for (uint32_t i = 0; i < cnt; ++i) {
                        GUID g{};
                        if (SUCCEEDED(uuids->GetAt(i, &g)) && IsEqualGUID(g, kGuidCf20Svc)) { match = true; break; }
                    }
                }
                uuids->Release();
            }
        }
        adv->Release();
        if (match) {
            EnterCriticalSection(&g_st.cs);
            if (!g_st.paired && g_st.candAddr == 0) {
                g_st.candAddr = addr;
                if (g_st.foundEvt) SetEvent(g_st.foundEvt);
            }
            LeaveCriticalSection(&g_st.cs);
        }
        return S_OK;
    }
};

static void TryWinRtPair(RtApi& rt, uint64_t addr, HANDLE stopEvt) {
    HSTRING_HEADER hh{}; HSTRING hs = NULL;
    const wchar_t* cls = L"Windows.Devices.Bluetooth.BluetoothLEDevice";
    if (FAILED(rt.mkRef(cls, (UINT32)wcslen(cls), &hh, &hs))) return;
    IBleDevStaticsRt* stat = NULL;
    if (FAILED(rt.roFact(hs, kIID_IBleDevStat, (void**)&stat)) || !stat) return;
    IAsyncOperationRt<IInspectableRt*>* opDev = NULL;
    if (SUCCEEDED(stat->FromBluetoothAddressAsync(addr, &opDev)) && opDev) {
        IInspectableRt* bleDev = NULL;
        if (WaitOp(opDev, kIID_OpBleDev, stopEvt, 8000, &bleDev) && bleDev) {
            IBleDev2Rt* d2 = NULL;
            if (SUCCEEDED(bleDev->QueryInterface(kIID_IBleDev2, (void**)&d2)) && d2) {
                IInspectableRt* diRaw = NULL;
                if (SUCCEEDED(d2->get_DeviceInformation(&diRaw)) && diRaw) {
                    IDevInfo2Rt* di2 = NULL;
                    if (SUCCEEDED(diRaw->QueryInterface(kIID_IDevInfo2, (void**)&di2)) && di2) {
                        IDevPairingRt* pair = NULL;
                        if (SUCCEEDED(di2->get_Pairing(&pair)) && pair) {
                            boolean isP = 0, canP = 0;
                            pair->get_IsPaired(&isP);
                            pair->get_CanPair(&canP);
                            if (!isP && canP) {
                                IAsyncOperationRt<IInspectableRt*>* opP = NULL;
                                if (SUCCEEDED(pair->PairAsync(&opP)) && opP) {
                                    IInspectableRt* pres = NULL;
                                    WaitOp(opP, kIID_OpPairRes, stopEvt, 10000, &pres);
                                    if (pres) pres->Release();
                                    opP->Release();
                                }
                            }
                            pair->Release();
                        }
                        di2->Release();
                    }
                    diRaw->Release();
                }
                d2->Release();
            }
            IClosableRt* cl = NULL;
            if (SUCCEEDED(bleDev->QueryInterface(kIID_IClosable, (void**)&cl)) && cl) { cl->Close(); cl->Release(); }
            bleDev->Release();
        }
        opDev->Release();
    }
    stat->Release();
}

static DWORD WINAPI WorkerThread(LPVOID) {
    RtApi rt;
    bool hasRt = rt.Load();
    bool didRo = false;
    if (hasRt) {
        HRESULT hr = rt.roInit(1);
        didRo = (hr == S_OK || hr == S_FALSE);
        if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) { rt.Unload(); hasRt = false; }
    }

    IWatcherRt* watcher = NULL;
    AdvCb* advCb = NULL;
    EventRegistrationToken tok = { 0 };
    bool watcherRunning = false;

    auto stopWatcher = [&]() {
        if (watcher && watcherRunning) { watcher->Stop(); watcherRunning = false; }
        EnterCriticalSection(&g_st.cs); g_st.scanning = false; LeaveCriticalSection(&g_st.cs);
    };

    while (g_st.running) {
        // 1) 检查 ini [cf20] target_mac 或 Windows 已配对列表
        wchar_t cfgMac[64] = { 0 };
        if (!g_st.iniPath.empty()) {
            GetPrivateProfileStringW(L"cf20", L"target_mac", L"", cfgMac, 64, g_st.iniPath.c_str());
        }
        std::wstring winMac;
        bool hasWin = FindPairedCf20InWindows(&winMac);
        if (cfgMac[0] || hasWin) {
            std::wstring finalMac = cfgMac[0] ? std::wstring(cfgMac) : winMac;
            if (!cfgMac[0] && !g_st.iniPath.empty() && !winMac.empty()) {
                WritePrivateProfileStringW(L"cf20", L"target_mac", winMac.c_str(), g_st.iniPath.c_str());
            }
            stopWatcher();
            EnterCriticalSection(&g_st.cs);
            g_st.paired = true;
            g_st.mac = finalMac;
            LeaveCriticalSection(&g_st.cs);
            if (WaitForSingleObject(g_st.stopEvt, 4000) == WAIT_OBJECT_0) break;
            continue;
        }

        EnterCriticalSection(&g_st.cs);
        g_st.paired = false;
        g_st.mac.clear();
        LeaveCriticalSection(&g_st.cs);

        // 2) 若桌面模式或 SteamVR 正在运行，暂停自身扫描，避免争抢蓝牙控制器
        if (InterlockedCompareExchange(&g_st.paused, 0, 0) != 0 || !hasRt) {
            stopWatcher();
            if (WaitForSingleObject(g_st.stopEvt, 2000) == WAIT_OBJECT_0) break;
            continue;
        }

        // 3) 未配对且空闲 -> 自动开启 Active BLE 扫描
        if (!watcher) {
            HSTRING_HEADER hh{}; HSTRING hs = NULL;
            const wchar_t* cls = L"Windows.Devices.Bluetooth.Advertisement.BluetoothLEAdvertisementWatcher";
            if (SUCCEEDED(rt.mkRef(cls, (UINT32)wcslen(cls), &hh, &hs))) {
                IInspectableRt* raw = NULL;
                if (SUCCEEDED(rt.roAct(hs, &raw)) && raw) {
                    raw->QueryInterface(kIID_IWatcher, (void**)&watcher);
                    raw->Release();
                }
            }
            if (watcher) {
                watcher->put_ScanningMode(1);
                advCb = new AdvCb(&rt);
                if (FAILED(watcher->add_Received(advCb, &tok))) {
                    advCb->Release(); advCb = NULL;
                    watcher->Release(); watcher = NULL;
                }
            }
        }
        if (watcher && !watcherRunning) {
            if (SUCCEEDED(watcher->Start())) {
                watcherRunning = true;
                EnterCriticalSection(&g_st.cs); g_st.scanning = true; LeaveCriticalSection(&g_st.cs);
            }
        }

        HANDLE w[2] = { g_st.stopEvt, g_st.foundEvt };
        DWORD wr = WaitForMultipleObjects(2, w, FALSE, 2500);
        if (wr == WAIT_OBJECT_0 || !g_st.running) break;

        uint64_t foundAddr = 0;
        EnterCriticalSection(&g_st.cs);
        foundAddr = g_st.candAddr;
        g_st.candAddr = 0;
        LeaveCriticalSection(&g_st.cs);

        if (foundAddr != 0) {
            stopWatcher();
            std::wstring macW = FormatMacW(foundAddr);
            if (!g_st.iniPath.empty()) {
                WritePrivateProfileStringW(L"cf20", L"target_mac", macW.c_str(), g_st.iniPath.c_str());
            }
            TryWinRtPair(rt, foundAddr, g_st.stopEvt);
            EnterCriticalSection(&g_st.cs);
            g_st.paired = true;
            g_st.mac = macW;
            LeaveCriticalSection(&g_st.cs);
        }
    }

    stopWatcher();
    if (watcher) {
        if (advCb) { watcher->remove_Received(tok); advCb->Release(); }
        watcher->Release();
    }
    if (didRo) rt.roUninit();
    if (hasRt) rt.Unload();
    return 0;
}

} // namespace cf20_ap

static void Cf20AutoPairStart(const std::wstring& desktopIniPath) {
    if (!cf20_ap::g_st.csInited) {
        InitializeCriticalSection(&cf20_ap::g_st.cs);
        cf20_ap::g_st.csInited = true;
    }
    if (InterlockedCompareExchange(&cf20_ap::g_st.running, 1, 0) != 0) return;
    cf20_ap::g_st.iniPath = desktopIniPath;
    cf20_ap::g_st.stopEvt  = CreateEventW(NULL, TRUE, FALSE, NULL);
    cf20_ap::g_st.foundEvt = CreateEventW(NULL, FALSE, FALSE, NULL);
    cf20_ap::g_st.thread   = CreateThread(NULL, 0, cf20_ap::WorkerThread, NULL, 0, NULL);
}

static void Cf20AutoPairStop() {
    if (InterlockedExchange(&cf20_ap::g_st.running, 0) == 0) return;
    if (cf20_ap::g_st.stopEvt) SetEvent(cf20_ap::g_st.stopEvt);
    if (cf20_ap::g_st.thread) {
        WaitForSingleObject(cf20_ap::g_st.thread, 3000);
        CloseHandle(cf20_ap::g_st.thread);
        cf20_ap::g_st.thread = NULL;
    }
    if (cf20_ap::g_st.stopEvt)  { CloseHandle(cf20_ap::g_st.stopEvt);  cf20_ap::g_st.stopEvt  = NULL; }
    if (cf20_ap::g_st.foundEvt) { CloseHandle(cf20_ap::g_st.foundEvt); cf20_ap::g_st.foundEvt = NULL; }
}

static void Cf20AutoPairSetPaused(bool paused) {
    InterlockedExchange(&cf20_ap::g_st.paused, paused ? 1 : 0);
}

static void Cf20AutoPairGetStatus(bool* outPaired, bool* outScanning, std::wstring* outMac) {
    if (!cf20_ap::g_st.csInited) {
        if (outPaired) *outPaired = false;
        if (outScanning) *outScanning = false;
        if (outMac) outMac->clear();
        return;
    }
    EnterCriticalSection(&cf20_ap::g_st.cs);
    if (outPaired) *outPaired = cf20_ap::g_st.paired;
    if (outScanning) *outScanning = cf20_ap::g_st.scanning;
    if (outMac) *outMac = cf20_ap::g_st.mac;
    LeaveCriticalSection(&cf20_ap::g_st.cs);
}
