// dm_cf20.cpp —— 华为 CF20 3DoF BLE 手柄原生实现
// 主路径：动态加载 combase.dll WinRT COM ABI（Active BLE 扫描 + FromBluetoothAddressAsync 免配对 GATT 直连）
// 兜底路径：Win32 SetupAPI + 动态加载 BluetoothApis.dll（已配对设备）
// 零 C++/WinRT 头文件依赖、零额外非系统 DLL，纯 MinGW-w64 g++ 可编译。
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A000000
#endif

#include "dm_cf20.h"
#include "dm_log.h"
#include <setupapi.h>
#include <bluetoothapis.h>
#include <bluetoothleapis.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <algorithm>
#include <vector>
#include <string>

// ================================================================ 公共 GUID 与 CF20 UUID
// Windows BLE 设备接口 GUID：{781aee18-7733-4ce4-add0-91f41c67b592}
static const GUID kGuidBtleDeviceInterface = {
    0x781aee18, 0x7733, 0x4ce4,
    { 0xad, 0xd0, 0x91, 0xf4, 0x1c, 0x67, 0xb5, 0x92 }
};

// CF20 自定义 GATT Service UUID：622f5b2a-60da-4484-929a-69e3a9140258
static const GUID kCf20ServiceGuid = {
    0x622f5b2a, 0x60da, 0x4484,
    { 0x92, 0x9a, 0x69, 0xe3, 0xa9, 0x14, 0x02, 0x58 }
};

// CF20 自定义 GATT Notify Characteristic UUID：ffb4a651-c224-420b-a134-13d3aba313fb
static const GUID kCf20NotifyGuid = {
    0xffb4a651, 0xc224, 0x420b,
    { 0xa1, 0x34, 0x13, 0xd3, 0xab, 0xa3, 0x13, 0xfb }
};

// ================================================================ WinRT COM ABI 最小自包含定义
// 以下所有 IID 与 vtable 槽位均按 Windows 10.0.22621.0 SDK winrt/*.h 精确核对。
namespace cf20_rt {

typedef void* HSTRING;
struct HSTRING_HEADER {
    union {
        void* Reserved1;
        char  Reserved2[24];
    } Reserved;
};

struct EventRegistrationToken {
    int64_t value;
};

enum TrustLevel {
    BaseTrust    = 0,
    PartialTrust = 1,
    FullTrust    = 2
};

enum AsyncStatus {
    AsyncStarted   = 0,
    AsyncCompleted = 1,
    AsyncCanceled  = 2,
    AsyncError     = 3
};

// 通用基础接口 IID
static const GUID kIID_IInspectable = {
    0xAF86E2E0, 0xB12D, 0x4c6a, { 0x9C, 0x5A, 0xD7, 0xAA, 0x65, 0x10, 0x1E, 0x90 }
};
static const GUID kIID_IAgileObject = {
    0x94ea2b94, 0xe9cc, 0x49e0, { 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90 }
};
static const GUID kIID_IClosable = {
    0x30d5a829, 0x7fa4, 0x4026, { 0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e }
};
static const GUID kIID_IAsyncInfo = {
    0x00000036, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 }
};
static const GUID kIID_IBufferByteAccess = {
    0x905a0fef, 0xbc53, 0x11df, { 0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda }
};

// BLE Advertisement & GATT 接口 IID
static const GUID kIID_IBluetoothLEAdvertisementWatcher = {
    0xa6ac336f, 0xf3d3, 0x4297, { 0x8d, 0x6c, 0xc8, 0x1e, 0xa6, 0x62, 0x3f, 0x40 }
};
static const GUID kIID_IBluetoothLEDeviceStatics = {
    0xc8cf1a19, 0xf0b6, 0x4bf0, { 0x86, 0x89, 0x41, 0x30, 0x3d, 0xe2, 0xd9, 0xf4 }
};
static const GUID kIID_IBluetoothLEDevice3 = {
    0xaee9e493, 0x44ac, 0x40dc, { 0xaf, 0x33, 0xb2, 0xc1, 0x3c, 0x01, 0xca, 0x46 }
};
static const GUID kIID_IGattDeviceService3 = {
    0xb293a950, 0x0c53, 0x437c, { 0xa9, 0xb3, 0x5c, 0x32, 0x10, 0xc6, 0xe5, 0x69 }
};

// 参数化事件/异步回调 IID（PIID）
// ITypedEventHandler<BluetoothLEAdvertisementWatcher*, BluetoothLEAdvertisementReceivedEventArgs*>
static const GUID kIID_AdvReceivedHandler = {
    0x90eb4eca, 0xd465, 0x5ea0, { 0xa6, 0x1c, 0x03, 0x3c, 0x8c, 0x5e, 0xce, 0xf2 }
};
// ITypedEventHandler<GattCharacteristic*, GattValueChangedEventArgs*>
static const GUID kIID_GattValueChangedHandler = {
    0xc1f420f6, 0x6292, 0x5760, { 0xa2, 0xc9, 0x9d, 0xdf, 0x98, 0x68, 0x3c, 0xfc }
};
// IAsyncOperationCompletedHandler<BluetoothLEDevice*>
static const GUID kIID_AsyncOpDone_BleDevice = {
    0x9156b79f, 0xc54a, 0x5277, { 0x8f, 0x8b, 0xd2, 0xcc, 0x43, 0xc7, 0xe0, 0x04 }
};
// IAsyncOperationCompletedHandler<GattDeviceServicesResult*>
static const GUID kIID_AsyncOpDone_GattServices = {
    0x74ab0892, 0xa631, 0x5d6c, { 0xb1, 0xb4, 0xbd, 0x2e, 0x1a, 0x74, 0x1a, 0x9b }
};
// IAsyncOperationCompletedHandler<GattCharacteristicsResult*>
static const GUID kIID_AsyncOpDone_GattChars = {
    0xd6a15475, 0x1e72, 0x5c56, { 0x98, 0xe8, 0x88, 0xf4, 0xbc, 0x3e, 0x03, 0x13 }
};
// IAsyncOperationCompletedHandler<GattCommunicationStatus>
static const GUID kIID_AsyncOpDone_GattStatus = {
    0x2154117a, 0x978d, 0x59db, { 0x99, 0xcf, 0x6b, 0x69, 0x0c, 0xb3, 0x38, 0x9b }
};

struct IInspectableRt : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetIids(ULONG* iidCount, GUID** iids) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* className) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* trustLevel) = 0;
};

struct IClosableRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};

struct IAsyncInfoRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_Id(uint32_t* id) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Status(int32_t* status) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ErrorCode(HRESULT* errorCode) = 0;
    virtual HRESULT STDMETHODCALLTYPE Cancel() = 0;
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};

struct IBufferRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_Capacity(uint32_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Length(uint32_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_Length(uint32_t value) = 0;
};

struct IBufferByteAccessRt : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Buffer(uint8_t** value) = 0;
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

struct IBluetoothLEAdvertisementRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_Flags(IUnknown** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_Flags(IUnknown* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_LocalName(HSTRING* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_LocalName(HSTRING value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ServiceUuids(IVectorReadRt<GUID>** value) = 0;
};

struct IBluetoothLEAdvertisementReceivedEventArgsRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_RawSignalStrengthInDBm(int16_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_BluetoothAddress(uint64_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AdvertisementType(int32_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Timestamp(int64_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Advertisement(IBluetoothLEAdvertisementRt** value) = 0;
};

struct IBluetoothLEAdvertisementWatcherRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_MinSamplingInterval(int64_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MaxSamplingInterval(int64_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MinOutOfRangeTimeout(int64_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MaxOutOfRangeTimeout(int64_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Status(int32_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ScanningMode(int32_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ScanningMode(int32_t value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_SignalStrengthFilter(IUnknown** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_SignalStrengthFilter(IUnknown* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AdvertisementFilter(IUnknown** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_AdvertisementFilter(IUnknown* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE Start() = 0;
    virtual HRESULT STDMETHODCALLTYPE Stop() = 0;
    virtual HRESULT STDMETHODCALLTYPE add_Received(IUnknown* handler, EventRegistrationToken* token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_Received(EventRegistrationToken token) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_Stopped(IUnknown* handler, EventRegistrationToken* token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_Stopped(EventRegistrationToken token) = 0;
};

struct IGattDeviceServicesResultRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_Status(int32_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ProtocolError(IUnknown** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Services(IVectorReadRt<IInspectableRt*>** value) = 0;
};

struct IBluetoothLEDeviceStaticsRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE FromIdAsync(HSTRING deviceId, IAsyncOperationRt<IInspectableRt*>** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE FromBluetoothAddressAsync(uint64_t addr, IAsyncOperationRt<IInspectableRt*>** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceSelector(HSTRING* selector) = 0;
};

struct IBluetoothLEDevice3Rt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_DeviceAccessInformation(IUnknown** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE RequestAccessAsync(IUnknown** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGattServicesAsync(IAsyncOperationRt<IGattDeviceServicesResultRt*>** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGattServicesWithCacheModeAsync(int32_t cacheMode, IAsyncOperationRt<IGattDeviceServicesResultRt*>** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGattServicesForUuidAsync(GUID serviceUuid, IAsyncOperationRt<IGattDeviceServicesResultRt*>** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGattServicesForUuidWithCacheModeAsync(GUID serviceUuid, int32_t cacheMode, IAsyncOperationRt<IGattDeviceServicesResultRt*>** op) = 0;
};

struct IGattCharacteristicsResultRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_Status(int32_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ProtocolError(IUnknown** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Characteristics(IVectorReadRt<IInspectableRt*>** value) = 0;
};

struct IGattDeviceService3Rt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_DeviceAccessInformation(IUnknown** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Session(IUnknown** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_SharingMode(int32_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE RequestAccessAsync(IUnknown** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE OpenAsync(int32_t sharingMode, IUnknown** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCharacteristicsAsync(IAsyncOperationRt<IGattCharacteristicsResultRt*>** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCharacteristicsWithCacheModeAsync(int32_t cacheMode, IAsyncOperationRt<IGattCharacteristicsResultRt*>** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCharacteristicsForUuidAsync(GUID charUuid, IAsyncOperationRt<IGattCharacteristicsResultRt*>** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCharacteristicsForUuidWithCacheModeAsync(GUID charUuid, int32_t cacheMode, IAsyncOperationRt<IGattCharacteristicsResultRt*>** op) = 0;
};

struct IGattValueChangedEventArgsRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE get_CharacteristicValue(IBufferRt** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Timestamp(int64_t* value) = 0;
};

struct IGattCharacteristicRt : public IInspectableRt {
    virtual HRESULT STDMETHODCALLTYPE GetDescriptors(GUID descriptorUuid, IUnknown** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_CharacteristicProperties(uint32_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ProtectionLevel(int32_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ProtectionLevel(int32_t value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_UserDescription(HSTRING* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Uuid(GUID* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AttributeHandle(uint16_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_PresentationFormats(IUnknown** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE ReadValueAsync(IUnknown** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE ReadValueWithCacheModeAsync(int32_t cacheMode, IUnknown** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE WriteValueAsync(IBufferRt* value, IUnknown** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE WriteValueWithOptionAsync(IBufferRt* value, int32_t writeOption, IUnknown** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE ReadClientCharacteristicConfigurationDescriptorAsync(IUnknown** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE WriteClientCharacteristicConfigurationDescriptorAsync(int32_t cccdValue, IAsyncOperationRt<int32_t>** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_ValueChanged(IUnknown* handler, EventRegistrationToken* token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_ValueChanged(EventRegistrationToken token) = 0;
};

// 动态加载 combase.dll WinRT 导出
typedef HRESULT (WINAPI *PFN_RoInitialize)(int32_t initType);
typedef void    (WINAPI *PFN_RoUninitialize)();
typedef HRESULT (WINAPI *PFN_RoActivateInstance)(HSTRING activatableClassId, IInspectableRt** instance);
typedef HRESULT (WINAPI *PFN_RoGetActivationFactory)(HSTRING activatableClassId, REFIID iid, void** factory);
typedef HRESULT (WINAPI *PFN_WindowsCreateStringReference)(const wchar_t* src, uint32_t len, HSTRING_HEADER* hdr, HSTRING* str);
typedef const wchar_t* (WINAPI *PFN_WindowsGetStringRawBuffer)(HSTRING str, uint32_t* len);
typedef HRESULT (WINAPI *PFN_WindowsDeleteString)(HSTRING str);

struct WinRtApi {
    HMODULE                          dll        = NULL;
    PFN_RoInitialize                 roInit     = NULL;
    PFN_RoUninitialize               roUninit   = NULL;
    PFN_RoActivateInstance           roActivate = NULL;
    PFN_RoGetActivationFactory       roFactory  = NULL;
    PFN_WindowsCreateStringReference createRef  = NULL;
    PFN_WindowsGetStringRawBuffer    getRawBuf  = NULL;
    PFN_WindowsDeleteString          deleteStr  = NULL;

    bool Load() {
        if (dll) return true;
        dll = LoadLibraryW(L"combase.dll");
        if (!dll) return false;
        roInit     = reinterpret_cast<PFN_RoInitialize>(reinterpret_cast<void*>(GetProcAddress(dll, "RoInitialize")));
        roUninit   = reinterpret_cast<PFN_RoUninitialize>(reinterpret_cast<void*>(GetProcAddress(dll, "RoUninitialize")));
        roActivate = reinterpret_cast<PFN_RoActivateInstance>(reinterpret_cast<void*>(GetProcAddress(dll, "RoActivateInstance")));
        roFactory  = reinterpret_cast<PFN_RoGetActivationFactory>(reinterpret_cast<void*>(GetProcAddress(dll, "RoGetActivationFactory")));
        createRef  = reinterpret_cast<PFN_WindowsCreateStringReference>(reinterpret_cast<void*>(GetProcAddress(dll, "WindowsCreateStringReference")));
        getRawBuf  = reinterpret_cast<PFN_WindowsGetStringRawBuffer>(reinterpret_cast<void*>(GetProcAddress(dll, "WindowsGetStringRawBuffer")));
        deleteStr  = reinterpret_cast<PFN_WindowsDeleteString>(reinterpret_cast<void*>(GetProcAddress(dll, "WindowsDeleteString")));
        if (!roInit || !roUninit || !roActivate || !roFactory || !createRef || !getRawBuf || !deleteStr) {
            FreeLibrary(dll);
            dll = NULL;
            return false;
        }
        return true;
    }

    void Unload() {
        if (dll) { FreeLibrary(dll); dll = NULL; }
        roInit = NULL; roUninit = NULL; roActivate = NULL;
        roFactory = NULL; createRef = NULL; getRawBuf = NULL; deleteStr = NULL;
    }

    HRESULT MakeStrRef(const wchar_t* s, HSTRING_HEADER* hdr, HSTRING* out) const {
        return createRef(s, (uint32_t)wcslen(s), hdr, out);
    }
};

static inline void SafeRelease(IUnknown* p) {
    if (p) p->Release();
}

static inline void CloseAndRelease(IUnknown* p) {
    if (!p) return;
    IClosableRt* cl = NULL;
    if (SUCCEEDED(p->QueryInterface(kIID_IClosable, (void**)&cl)) && cl) {
        cl->Close();
        cl->Release();
    }
    p->Release();
}

// 通用异步完成回调（实现 IAsyncOperationCompletedHandler<T> + IAgileObject）
// 注意：严禁声明 virtual 析构函数！GCC/MinGW-w64 会把 virtual dtor 塞入 vtable[3..4] 导致 COM Invoke() 槽位错位。
class AsyncWaitHandler final : public IUnknown {
    LONG   ref_ = 1;
    GUID   iid_;
    HANDLE evt_ = NULL;
    volatile LONG doneStatus_ = -1;
    ~AsyncWaitHandler() {}
public:
    AsyncWaitHandler(const GUID& handlerIid, HANDLE evt) : iid_(handlerIid), evt_(evt) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, kIID_IAgileObject) || IsEqualGUID(riid, iid_)) {
            *ppv = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    virtual HRESULT STDMETHODCALLTYPE Invoke(IUnknown* /*asyncInfo*/, int32_t status) {
        InterlockedExchange(&doneStatus_, (LONG)status);
        if (evt_) SetEvent(evt_);
        return S_OK;
    }
    int32_t Status() const { return (int32_t)doneStatus_; }
};

template <typename TResult>
static HRESULT WaitAsyncOp(IAsyncOperationRt<TResult>* op,
                           const GUID& completedHandlerIid,
                           HANDLE stopEvt,
                           DWORD timeoutMs,
                           TResult* outResult) {
    if (!op || !outResult) return E_POINTER;
    HANDLE doneEvt = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!doneEvt) return E_OUTOFMEMORY;

    AsyncWaitHandler* handler = new AsyncWaitHandler(completedHandlerIid, doneEvt);
    HRESULT hr = op->put_Completed(handler);
    if (SUCCEEDED(hr)) {
        HANDLE waits[2] = { doneEvt, stopEvt };
        DWORD nWait = stopEvt ? 2 : 1;
        DWORD wr = WaitForMultipleObjects(nWait, waits, FALSE, timeoutMs);
        if (wr == WAIT_OBJECT_0) {
            int32_t st = handler->Status();
            if (st == AsyncCompleted) {
                hr = op->GetResults(outResult);
            } else {
                IAsyncInfoRt* info = NULL;
                HRESULT opErr = E_FAIL;
                if (SUCCEEDED(op->QueryInterface(kIID_IAsyncInfo, (void**)&info)) && info) {
                    info->get_ErrorCode(&opErr);
                    info->Release();
                }
                hr = FAILED(opErr) ? opErr : E_FAIL;
            }
        } else {
            IAsyncInfoRt* info = NULL;
            if (SUCCEEDED(op->QueryInterface(kIID_IAsyncInfo, (void**)&info)) && info) {
                info->Cancel();
                info->Release();
            }
            hr = (wr == WAIT_OBJECT_0 + 1) ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        }
    }

    handler->Release();
    CloseHandle(doneEvt);
    return hr;
}

// 名称标准化并判断是否匹配 CF20 广播
static bool IsCf20LocalName(const std::string& raw) {
    // 去掉首尾空白并转小写
    size_t a = 0, b = raw.size();
    while (a < b && isspace((unsigned char)raw[a])) ++a;
    while (b > a && isspace((unsigned char)raw[b - 1])) --b;
    if (a >= b) return false;
    std::string s;
    s.reserve(b - a);
    for (size_t i = a; i < b; ++i) s.push_back((char)tolower((unsigned char)raw[i]));

    // 来自 CF20-Controller protocol.py (NAMES) 与官方 BleControllerTransport.java：
    //   "huawei cf20", "cf20", "huawei controller", "testmotion", "vr controller", "cv10"
    if (s.rfind("huawei cf20", 0) == 0) return true;
    if (s.rfind("cf20", 0) == 0) return true;
    if (s.rfind("huawei controller", 0) == 0) return true;
    if (s.rfind("testmotion", 0) == 0) return true;
    if (s.find("cf20") != std::string::npos) return true;
    if (s.find("vr controller") != std::string::npos) return true;
    if (s.rfind("cv10", 0) == 0) return true;
    if (s.find("huawei") != std::string::npos &&
        (s.find("vr") != std::string::npos || s.find("controller") != std::string::npos)) return true;
    return false;
}

static std::string WideToUtf8(const wchar_t* ws, uint32_t wlen) {
    if (!ws || wlen == 0) return std::string();
    int need = WideCharToMultiByte(CP_UTF8, 0, ws, (int)wlen, NULL, 0, NULL, NULL);
    if (need <= 0) return std::string();
    std::string out((size_t)need, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, (int)wlen, &out[0], need, NULL, NULL);
    return out;
}

// 广播接收回调：ITypedEventHandler<BluetoothLEAdvertisementWatcher*, BluetoothLEAdvertisementReceivedEventArgs*>
class AdvReceivedHandler final : public IUnknown {
    LONG            ref_   = 1;
    DmCf20*         owner_ = NULL;
    const WinRtApi* rt_    = NULL;
    ~AdvReceivedHandler() {}
public:
    AdvReceivedHandler(DmCf20* owner, const WinRtApi* rt) : owner_(owner), rt_(rt) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, kIID_IAgileObject) || IsEqualGUID(riid, kIID_AdvReceivedHandler)) {
            *ppv = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    virtual HRESULT STDMETHODCALLTYPE Invoke(IUnknown* /*sender*/, IBluetoothLEAdvertisementReceivedEventArgsRt* args) {
        if (!owner_ || !rt_ || !args) return S_OK;
        uint64_t addr = 0;
        int16_t rssi = -127;
        args->get_BluetoothAddress(&addr);
        args->get_RawSignalStrengthInDBm(&rssi);
        if (addr == 0) return S_OK;

        IBluetoothLEAdvertisementRt* adv = NULL;
        if (FAILED(args->get_Advertisement(&adv)) || !adv) return S_OK;

        std::string nameUtf8;
        HSTRING hName = NULL;
        if (SUCCEEDED(adv->get_LocalName(&hName)) && hName) {
            uint32_t wlen = 0;
            const wchar_t* ws = rt_->getRawBuf(hName, &wlen);
            nameUtf8 = WideToUtf8(ws, wlen);
            rt_->deleteStr(hName);
        }

        bool uuidMatch = false;
        IVectorReadRt<GUID>* uuids = NULL;
        if (SUCCEEDED(adv->get_ServiceUuids(&uuids)) && uuids) {
            uint32_t cnt = 0;
            if (SUCCEEDED(uuids->get_Size(&cnt))) {
                for (uint32_t i = 0; i < cnt; ++i) {
                    GUID g{};
                    if (SUCCEEDED(uuids->GetAt(i, &g)) && IsEqualGUID(g, kCf20ServiceGuid)) {
                        uuidMatch = true;
                        break;
                    }
                }
            }
            uuids->Release();
        }
        adv->Release();

        owner_->OnAdvSeen(addr, rssi, nameUtf8.c_str(), uuidMatch, IsCf20LocalName(nameUtf8));
        return S_OK;
    }
};

// GATT 通知回调：ITypedEventHandler<GattCharacteristic*, GattValueChangedEventArgs*>
class GattValueChangedHandler final : public IUnknown {
    LONG    ref_   = 1;
    DmCf20* owner_ = NULL;
    ~GattValueChangedHandler() {}
public:
    explicit GattValueChangedHandler(DmCf20* owner) : owner_(owner) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, kIID_IAgileObject) || IsEqualGUID(riid, kIID_GattValueChangedHandler)) {
            *ppv = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    virtual HRESULT STDMETHODCALLTYPE Invoke(IUnknown* /*sender*/, IGattValueChangedEventArgsRt* args) {
        if (!owner_ || !args) return S_OK;
        IBufferRt* buf = NULL;
        if (FAILED(args->get_CharacteristicValue(&buf)) || !buf) return S_OK;

        uint32_t len = 0;
        if (SUCCEEDED(buf->get_Length(&len)) && len > 0) {
            IBufferByteAccessRt* access = NULL;
            if (SUCCEEDED(buf->QueryInterface(kIID_IBufferByteAccess, (void**)&access)) && access) {
                uint8_t* ptr = NULL;
                if (SUCCEEDED(access->Buffer(&ptr)) && ptr) {
                    owner_->OnPacket(ptr, (size_t)len);
                }
                access->Release();
            }
        }
        buf->Release();
        return S_OK;
    }
};

static void FormatBtAddr(uint64_t addr, char out[20]) {
    snprintf(out, 20, "%02X:%02X:%02X:%02X:%02X:%02X",
             (unsigned)((addr >> 40) & 0xFFu), (unsigned)((addr >> 32) & 0xFFu),
             (unsigned)((addr >> 24) & 0xFFu), (unsigned)((addr >> 16) & 0xFFu),
             (unsigned)((addr >>  8) & 0xFFu), (unsigned)( addr        & 0xFFu));
}

// 维护单次 WinRT GATT 连接与 Notify 订阅会话
struct WinRtGattSession {
    IInspectableRt*          bleDev   = NULL;
    IInspectableRt*          gattSvc  = NULL;
    IGattCharacteristicRt*   gattChr  = NULL;
    GattValueChangedHandler* valCb    = NULL;
    EventRegistrationToken   valToken = { 0 };
    bool                     hasToken = false;

    bool Connect(const WinRtApi& rt, uint64_t btAddr, DmCf20* owner, HANDLE stopEvt) {
        Close();
        char mac[20];
        FormatBtAddr(btAddr, mac);

        // 1) 获取 BluetoothLEDevice 激活工厂
        HSTRING_HEADER hh{};
        HSTRING hsClass = NULL;
        HRESULT hr = rt.MakeStrRef(L"Windows.Devices.Bluetooth.BluetoothLEDevice", &hh, &hsClass);
        if (FAILED(hr)) return false;

        IBluetoothLEDeviceStaticsRt* devStatics = NULL;
        hr = rt.roFactory(hsClass, kIID_IBluetoothLEDeviceStatics, (void**)&devStatics);
        if (FAILED(hr) || !devStatics) {
            DmLog("CF20: WinRT BluetoothLEDevice factory 失败 (hr=0x%08lX)", (unsigned long)hr);
            return false;
        }

        // 2) 免配对直连 FromBluetoothAddressAsync(btAddr)
        IAsyncOperationRt<IInspectableRt*>* devOp = NULL;
        hr = devStatics->FromBluetoothAddressAsync(btAddr, &devOp);
        devStatics->Release();
        if (FAILED(hr) || !devOp) {
            DmLog("CF20: FromBluetoothAddressAsync(%s) 调用失败 (hr=0x%08lX)", mac, (unsigned long)hr);
            return false;
        }

        hr = WaitAsyncOp(devOp, kIID_AsyncOpDone_BleDevice, stopEvt, 10000, &bleDev);
        SafeRelease(devOp);
        if (FAILED(hr) || !bleDev) {
            DmLog("CF20: 连接 %s 失败或超时 (hr=0x%08lX)", mac, (unsigned long)hr);
            Close();
            return false;
        }

        // 3) 查询 CF20 GATT 服务（Uncached=1，避免 Windows 缓存陈旧服务表）
        IBluetoothLEDevice3Rt* dev3 = NULL;
        hr = bleDev->QueryInterface(kIID_IBluetoothLEDevice3, (void**)&dev3);
        if (FAILED(hr) || !dev3) {
            DmLog("CF20: 设备不支持 IBluetoothLEDevice3 (hr=0x%08lX)", (unsigned long)hr);
            Close();
            return false;
        }

        IAsyncOperationRt<IGattDeviceServicesResultRt*>* svcOp = NULL;
        hr = dev3->GetGattServicesForUuidWithCacheModeAsync(kCf20ServiceGuid, 1 /*Uncached*/, &svcOp);
        dev3->Release();
        if (FAILED(hr) || !svcOp) {
            DmLog("CF20: GetGattServicesForUuid 失败 (hr=0x%08lX)", (unsigned long)hr);
            Close();
            return false;
        }

        IGattDeviceServicesResultRt* svcRes = NULL;
        hr = WaitAsyncOp(svcOp, kIID_AsyncOpDone_GattServices, stopEvt, 10000, &svcRes);
        SafeRelease(svcOp);
        if (FAILED(hr) || !svcRes) {
            DmLog("CF20: 等待 GATT 服务发现失败 (hr=0x%08lX)", (unsigned long)hr);
            Close();
            return false;
        }

        int32_t commStatus = -1;
        svcRes->get_Status(&commStatus);
        IVectorReadRt<IInspectableRt*>* svcList = NULL;
        if (commStatus == 0 /*Success*/ && SUCCEEDED(svcRes->get_Services(&svcList)) && svcList) {
            uint32_t n = 0;
            if (SUCCEEDED(svcList->get_Size(&n)) && n > 0) {
                svcList->GetAt(0, &gattSvc);
            }
            svcList->Release();
        }
        svcRes->Release();

        if (!gattSvc) {
            DmLog("CF20: %s 未暴露 CF20 GATT 服务 (status=%d)", mac, (int)commStatus);
            Close();
            return false;
        }

        // 4) 查询 Notify 特征（Uncached=1）
        IGattDeviceService3Rt* svc3 = NULL;
        hr = gattSvc->QueryInterface(kIID_IGattDeviceService3, (void**)&svc3);
        if (FAILED(hr) || !svc3) {
            Close();
            return false;
        }

        IAsyncOperationRt<IGattCharacteristicsResultRt*>* chrOp = NULL;
        hr = svc3->GetCharacteristicsForUuidWithCacheModeAsync(kCf20NotifyGuid, 1 /*Uncached*/, &chrOp);
        svc3->Release();
        if (FAILED(hr) || !chrOp) {
            Close();
            return false;
        }

        IGattCharacteristicsResultRt* chrRes = NULL;
        hr = WaitAsyncOp(chrOp, kIID_AsyncOpDone_GattChars, stopEvt, 10000, &chrRes);
        SafeRelease(chrOp);
        if (FAILED(hr) || !chrRes) {
            Close();
            return false;
        }

        commStatus = -1;
        chrRes->get_Status(&commStatus);
        IVectorReadRt<IInspectableRt*>* chrList = NULL;
        if (commStatus == 0 && SUCCEEDED(chrRes->get_Characteristics(&chrList)) && chrList) {
            uint32_t n = 0;
            if (SUCCEEDED(chrList->get_Size(&n)) && n > 0) {
                IInspectableRt* rawChr = NULL;
                if (SUCCEEDED(chrList->GetAt(0, &rawChr)) && rawChr) {
                    // IGattCharacteristic IID = {59cb50c1-5934-4f68-a198-eb864fa44e6b}
                    static const GUID kIID_IGattChar = {
                        0x59cb50c1, 0x5934, 0x4f68, { 0xa1, 0x98, 0xeb, 0x86, 0x4f, 0xa4, 0x4e, 0x6b }
                    };
                    rawChr->QueryInterface(kIID_IGattChar, (void**)&gattChr);
                    rawChr->Release();
                }
            }
            chrList->Release();
        }
        chrRes->Release();

        if (!gattChr) {
            DmLog("CF20: %s 缺少 Notify 特征 (status=%d)", mac, (int)commStatus);
            Close();
            return false;
        }

        // 5) 先注册 ValueChanged 回调，再写 CCCD 开启 Notify(=1)
        valCb = new GattValueChangedHandler(owner);
        hr = gattChr->add_ValueChanged(valCb, &valToken);
        if (FAILED(hr)) {
            DmLog("CF20: add_ValueChanged 失败 (hr=0x%08lX)", (unsigned long)hr);
            Close();
            return false;
        }
        hasToken = true;

        IAsyncOperationRt<int32_t>* cccdOp = NULL;
        hr = gattChr->WriteClientCharacteristicConfigurationDescriptorAsync(1 /*Notify*/, &cccdOp);
        if (FAILED(hr) || !cccdOp) {
            DmLog("CF20: 写 CCCD 调用失败 (hr=0x%08lX)", (unsigned long)hr);
            Close();
            return false;
        }

        int32_t cccdStatus = -1;
        hr = WaitAsyncOp(cccdOp, kIID_AsyncOpDone_GattStatus, stopEvt, 8000, &cccdStatus);
        SafeRelease(cccdOp);
        if (FAILED(hr) || cccdStatus != 0 /*Success*/) {
            DmLog("CF20: 写 CCCD 未成功 (hr=0x%08lX status=%d)", (unsigned long)hr, (int)cccdStatus);
            Close();
            return false;
        }

        DmLog("CF20: WinRT 免配对 GATT 已连接并订阅 Notify (%s)", mac);
        return true;
    }

    void Close() {
        if (gattChr && hasToken) {
            gattChr->remove_ValueChanged(valToken);
            hasToken = false;
        }
        SafeRelease(valCb);
        valCb = NULL;
        SafeRelease(gattChr);
        gattChr = NULL;
        CloseAndRelease(gattSvc);
        gattSvc = NULL;
        CloseAndRelease(bleDev);
        bleDev = NULL;
    }
};

} // namespace cf20_rt

// ================================================================ Win32 BluetoothApis.dll 兜底路径
typedef HRESULT (WINAPI *PFN_GattGetServices)(
    HANDLE, USHORT, PBTH_LE_GATT_SERVICE, USHORT*, ULONG);
typedef HRESULT (WINAPI *PFN_GattGetCharacteristics)(
    HANDLE, PBTH_LE_GATT_SERVICE, USHORT, PBTH_LE_GATT_CHARACTERISTIC, USHORT*, ULONG);
typedef HRESULT (WINAPI *PFN_GattGetDescriptors)(
    HANDLE, PBTH_LE_GATT_CHARACTERISTIC, USHORT, PBTH_LE_GATT_DESCRIPTOR, USHORT*, ULONG);
typedef HRESULT (WINAPI *PFN_GattSetDescriptorValue)(
    HANDLE, PBTH_LE_GATT_DESCRIPTOR, PBTH_LE_GATT_DESCRIPTOR_VALUE, ULONG);
typedef HRESULT (WINAPI *PFN_GattRegisterEvent)(
    HANDLE, BTH_LE_GATT_EVENT_TYPE, PVOID, PFNBLUETOOTH_GATT_EVENT_CALLBACK, PVOID, BLUETOOTH_GATT_EVENT_HANDLE*, ULONG);
typedef HRESULT (WINAPI *PFN_GattUnregisterEvent)(
    BLUETOOTH_GATT_EVENT_HANDLE, ULONG);

struct BtleApi {
    HMODULE                    dll      = NULL;
    PFN_GattGetServices        getSvc   = NULL;
    PFN_GattGetCharacteristics getChr   = NULL;
    PFN_GattGetDescriptors     getDesc  = NULL;
    PFN_GattSetDescriptorValue setDesc  = NULL;
    PFN_GattRegisterEvent      regEvt   = NULL;
    PFN_GattUnregisterEvent    unregEvt = NULL;

    bool Load() {
        if (dll) return true;
        dll = LoadLibraryW(L"BluetoothApis.dll");
        if (!dll) return false;
        getSvc   = reinterpret_cast<PFN_GattGetServices>(reinterpret_cast<void*>(GetProcAddress(dll, "BluetoothGATTGetServices")));
        getChr   = reinterpret_cast<PFN_GattGetCharacteristics>(reinterpret_cast<void*>(GetProcAddress(dll, "BluetoothGATTGetCharacteristics")));
        getDesc  = reinterpret_cast<PFN_GattGetDescriptors>(reinterpret_cast<void*>(GetProcAddress(dll, "BluetoothGATTGetDescriptors")));
        setDesc  = reinterpret_cast<PFN_GattSetDescriptorValue>(reinterpret_cast<void*>(GetProcAddress(dll, "BluetoothGATTSetDescriptorValue")));
        regEvt   = reinterpret_cast<PFN_GattRegisterEvent>(reinterpret_cast<void*>(GetProcAddress(dll, "BluetoothGATTRegisterEvent")));
        unregEvt = reinterpret_cast<PFN_GattUnregisterEvent>(reinterpret_cast<void*>(GetProcAddress(dll, "BluetoothGATTUnregisterEvent")));
        if (!getSvc || !getChr || !getDesc || !setDesc || !regEvt || !unregEvt) {
            FreeLibrary(dll);
            dll = NULL;
            return false;
        }
        return true;
    }

    void Unload() {
        if (dll) { FreeLibrary(dll); dll = NULL; }
        getSvc = NULL; getChr = NULL; getDesc = NULL;
        setDesc = NULL; regEvt = NULL; unregEvt = NULL;
    }
};

static bool BthUuidMatchesGuid(const BTH_LE_UUID& u, const GUID& g) {
    if (u.IsShortUuid) return false;
    return memcmp(&u.Value.LongUuid, &g, sizeof(GUID)) == 0;
}

static bool IsCccdDescriptor(const BTH_LE_GATT_DESCRIPTOR& d) {
    if (d.DescriptorType == ClientCharacteristicConfiguration) return true;
    if (d.DescriptorUuid.IsShortUuid && d.DescriptorUuid.Value.ShortUuid == 0x2902) return true;
    return false;
}

static std::vector<std::wstring> EnumDeviceInterfacePaths(const GUID& ifaceGuid) {
    std::vector<std::wstring> out;
    HDEVINFO devs = SetupDiGetClassDevsW(&ifaceGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devs == INVALID_HANDLE_VALUE) return out;

    SP_DEVICE_INTERFACE_DATA did{};
    did.cbSize = sizeof(did);
    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devs, NULL, &ifaceGuid, idx, &did); ++idx) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailW(devs, &did, NULL, 0, &req, NULL);
        if (req < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        std::vector<uint8_t> buf(req);
        SP_DEVICE_INTERFACE_DETAIL_DATA_W* det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)buf.data();
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (SetupDiGetDeviceInterfaceDetailW(devs, &did, det, req, NULL, NULL)) {
            out.emplace_back(det->DevicePath);
        }
    }
    SetupDiDestroyDeviceInfoList(devs);
    return out;
}

static VOID CALLBACK Cf20GattCallback(BTH_LE_GATT_EVENT_TYPE eventType,
                                      PVOID eventOutParameter,
                                      PVOID context) {
    if (eventType != CharacteristicValueChangedEvent || !eventOutParameter || !context) return;
    PBLUETOOTH_GATT_VALUE_CHANGED_EVENT ev = (PBLUETOOTH_GATT_VALUE_CHANGED_EVENT)eventOutParameter;
    if (!ev->CharacteristicValue || ev->CharacteristicValue->DataSize == 0) return;
    DmCf20* self = (DmCf20*)context;
    self->OnPacket(ev->CharacteristicValue->Data, (size_t)ev->CharacteristicValue->DataSize);
}

struct Cf20PairedSession {
    HANDLE                      hDev   = INVALID_HANDLE_VALUE;
    BLUETOOTH_GATT_EVENT_HANDLE hEvent = NULL;

    bool OpenAndSubscribe(const BtleApi& api, const std::wstring& devPath, DmCf20* owner) {
        Close(api);
        HANDLE h = CreateFileW(devPath.c_str(),
                               GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) return false;

        USHORT svcCount = 0;
        HRESULT hr = api.getSvc(h, 0, NULL, &svcCount, BLUETOOTH_GATT_FLAG_NONE);
        if (svcCount == 0 || (hr != HRESULT_FROM_WIN32(ERROR_MORE_DATA) && FAILED(hr))) {
            CloseHandle(h);
            return false;
        }
        std::vector<BTH_LE_GATT_SERVICE> svcs(svcCount);
        USHORT svcActual = 0;
        hr = api.getSvc(h, svcCount, svcs.data(), &svcActual, BLUETOOTH_GATT_FLAG_NONE);
        if (FAILED(hr) || svcActual == 0) {
            CloseHandle(h);
            return false;
        }

        BTH_LE_GATT_SERVICE targetSvc{};
        bool foundSvc = false;
        for (USHORT i = 0; i < svcActual; ++i) {
            if (BthUuidMatchesGuid(svcs[i].ServiceUuid, kCf20ServiceGuid)) {
                targetSvc = svcs[i];
                foundSvc = true;
                break;
            }
        }
        if (!foundSvc) {
            CloseHandle(h);
            return false;
        }

        USHORT chrCount = 0;
        hr = api.getChr(h, &targetSvc, 0, NULL, &chrCount, BLUETOOTH_GATT_FLAG_NONE);
        if (chrCount == 0 || (hr != HRESULT_FROM_WIN32(ERROR_MORE_DATA) && FAILED(hr))) {
            CloseHandle(h);
            return false;
        }
        std::vector<BTH_LE_GATT_CHARACTERISTIC> chrs(chrCount);
        USHORT chrActual = 0;
        hr = api.getChr(h, &targetSvc, chrCount, chrs.data(), &chrActual, BLUETOOTH_GATT_FLAG_NONE);
        if (FAILED(hr) || chrActual == 0) {
            CloseHandle(h);
            return false;
        }

        BTH_LE_GATT_CHARACTERISTIC targetChr{};
        bool foundChr = false;
        for (USHORT i = 0; i < chrActual; ++i) {
            if (BthUuidMatchesGuid(chrs[i].CharacteristicUuid, kCf20NotifyGuid)) {
                targetChr = chrs[i];
                foundChr = true;
                break;
            }
        }
        if (!foundChr || !targetChr.IsNotifiable) {
            CloseHandle(h);
            return false;
        }

        USHORT descCount = 0;
        hr = api.getDesc(h, &targetChr, 0, NULL, &descCount, BLUETOOTH_GATT_FLAG_NONE);
        if (descCount > 0 && (hr == HRESULT_FROM_WIN32(ERROR_MORE_DATA) || SUCCEEDED(hr))) {
            std::vector<BTH_LE_GATT_DESCRIPTOR> descs(descCount);
            USHORT descActual = 0;
            if (SUCCEEDED(api.getDesc(h, &targetChr, descCount, descs.data(), &descActual, BLUETOOTH_GATT_FLAG_NONE))) {
                for (USHORT i = 0; i < descActual; ++i) {
                    if (IsCccdDescriptor(descs[i])) {
                        BTH_LE_GATT_DESCRIPTOR_VALUE val{};
                        val.DescriptorType = ClientCharacteristicConfiguration;
                        val.ClientCharacteristicConfiguration.IsSubscribeToNotification = TRUE;
                        val.ClientCharacteristicConfiguration.IsSubscribeToIndication = FALSE;
                        api.setDesc(h, &descs[i], &val, BLUETOOTH_GATT_FLAG_NONE);
                        break;
                    }
                }
            }
        }

        BLUETOOTH_GATT_VALUE_CHANGED_EVENT_REGISTRATION reg{};
        reg.NumCharacteristics = 1;
        reg.Characteristics[0] = targetChr;
        BLUETOOTH_GATT_EVENT_HANDLE evtHandle = NULL;
        hr = api.regEvt(h, CharacteristicValueChangedEvent, &reg, Cf20GattCallback, owner, &evtHandle, BLUETOOTH_GATT_FLAG_NONE);
        if (FAILED(hr) || !evtHandle) {
            CloseHandle(h);
            return false;
        }

        hDev = h;
        hEvent = evtHandle;
        return true;
    }

    void Close(const BtleApi& api) {
        if (hEvent && api.unregEvt) {
            api.unregEvt(hEvent, BLUETOOTH_GATT_FLAG_NONE);
            hEvent = NULL;
        }
        if (hDev != INVALID_HANDLE_VALUE) {
            CloseHandle(hDev);
            hDev = INVALID_HANDLE_VALUE;
        }
    }
};

// ================================================================ 四元数与坐标系工具
static inline int16_t ReadBE16(const uint8_t* p) {
    return (int16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline Quat QConj(const Quat& q) {
    return Quat(q.w, -q.x, -q.y, -q.z);
}

// 相对旋转：qRel = conj(origin) * attitude（与 CF20-Controller protocol.py::relative 一致）
static inline Quat Cf20Relative(const Quat& att, const Quat& origin) {
    return QNorm(QMul(QConj(origin), att));
}

// 轴系转换：CF20 (back/right/up) -> OpenVR (+X右, +Y上, +Z后/-Z前)，det=+1 保持右手系
// 实测修正：旧映射 (w, y, -z, -x) 导致左右偏航反向；改为 (w, y, z, x) 翻转 Yaw、保留 Pitch，同时保持 Roll 右手系直觉
static inline Quat Cf20ToOpenVR(const Quat& q) {
    return QNorm(Quat(q.w, q.y, q.z, q.x));
}

// ================================================================ DmCf20 生命周期
DmCf20::DmCf20() {
    InitializeCriticalSection(&cs_);
}

DmCf20::~DmCf20() {
    Stop();
    DeleteCriticalSection(&cs_);
}

bool DmCf20::Start() {
    if (InterlockedCompareExchange(&running_, 1, 0) != 0) return true;
    stopEvt_  = CreateEventW(NULL, TRUE, FALSE, NULL);
    foundEvt_ = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!stopEvt_ || !foundEvt_) {
        if (stopEvt_)  { CloseHandle(stopEvt_);  stopEvt_  = NULL; }
        if (foundEvt_) { CloseHandle(foundEvt_); foundEvt_ = NULL; }
        InterlockedExchange(&running_, 0);
        return false;
    }
    thread_ = CreateThread(NULL, 0, ThreadEntry, this, 0, NULL);
    if (!thread_) {
        CloseHandle(stopEvt_);  stopEvt_  = NULL;
        CloseHandle(foundEvt_); foundEvt_ = NULL;
        InterlockedExchange(&running_, 0);
        return false;
    }
    DmLog("CF20: 后台 BLE 主动扫描线程已启动（免配对直连，按下 CF20 按键唤醒即可自动连接）");
    return true;
}

void DmCf20::Stop() {
    if (InterlockedExchange(&running_, 0) == 0 && !thread_) return;
    if (stopEvt_) SetEvent(stopEvt_);
    if (thread_) {
        WaitForSingleObject(thread_, 5000);
        CloseHandle(thread_);
        thread_ = NULL;
    }
    if (stopEvt_)  { CloseHandle(stopEvt_);  stopEvt_  = NULL; }
    if (foundEvt_) { CloseHandle(foundEvt_); foundEvt_ = NULL; }
    InterlockedExchange(&gattActive_, 0);
}

bool DmCf20::IsConnected() const {
    if (gattActive_ == 0) return false;
    uint64_t lastMs = 0;
    EnterCriticalSection(&cs_);
    lastMs = raw_.lastPktMs;
    LeaveCriticalSection(&cs_);
    if (lastMs == 0) return false;
    return (GetTickCount64() - lastMs) <= 3000ULL;
}

void DmCf20::Recenter(const Quat& headRot) {
    float yaw = 0.0f;
    YawPitchFromQuat(headRot, &yaw, NULL);
    EnterCriticalSection(&cs_);
    recenterYaw_ = yaw;
    if (raw_.quatValid) {
        originQuat_ = raw_.rawQuat;
        hasOrigin_ = true;
    } else {
        hasOrigin_ = false;
    }
    LeaveCriticalSection(&cs_);
}

void DmCf20::Recenter() {
    EnterCriticalSection(&cs_);
    if (raw_.quatValid) {
        originQuat_ = raw_.rawQuat;
        hasOrigin_ = true;
    } else {
        hasOrigin_ = false;
    }
    LeaveCriticalSection(&cs_);
}

static bool ParseBtAddrHex(const std::string& hex, uint64_t* outAddr) {
    if (!outAddr) return false;
    *outAddr = 0;
    uint64_t val = 0;
    int nibbles = 0;
    for (size_t i = 0; i < hex.size(); ++i) {
        unsigned char c = (unsigned char)hex[i];
        if (c == ':' || c == '-' || isspace(c)) continue;
        int d = -1;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = 10 + (c - 'a');
        else if (c >= 'A' && c <= 'F') d = 10 + (c - 'A');
        else return false;
        if (nibbles >= 12) return false;
        val = (val << 4) | (uint64_t)d;
        ++nibbles;
    }
    if (nibbles != 12 || val == 0) return false;
    *outAddr = val;
    return true;
}

static std::string SanitizeIniVal(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\r' || c == '\n') out.push_back(' ');
        else out.push_back(c);
    }
    return out;
}

void DmCf20::OnAdvSeen(uint64_t btAddr, int16_t rssi, const char* nameUtf8, bool hasCf20Uuid, bool nameIsCf20) {
    if (!running_ || btAddr == 0) return;

    const uint64_t nowMs = GetTickCount64();
    char mac[20];
    cf20_rt::FormatBtAddr(btAddr, mac);
    const std::string nameStr = (nameUtf8 && nameUtf8[0]) ? std::string(nameUtf8) : std::string();

    bool shouldCandidate = false;
    bool shouldLogCand = false;
    bool matchedUuid = hasCf20Uuid;
    std::string bestName = nameStr;

    EnterCriticalSection(&cs_);
    // 1) 清理超过 15s 未见的旧记录
    seenDevs_.erase(
        std::remove_if(seenDevs_.begin(), seenDevs_.end(),
                       [nowMs](const DmCf20BleDev& d) { return (nowMs - d.lastSeenMs) > 15000ULL; }),
        seenDevs_.end());

    // 2) 更新或插入该 BLE 设备（保留扫描响应与主广播各自携带的 name / uuid）
    DmCf20BleDev* found = NULL;
    for (size_t i = 0; i < seenDevs_.size(); ++i) {
        if (seenDevs_[i].addr == btAddr) {
            found = &seenDevs_[i];
            break;
        }
    }
    if (found) {
        found->rssi = rssi;
        found->lastSeenMs = nowMs;
        if (!nameStr.empty()) found->name = nameStr;
        if (hasCf20Uuid) found->hasCf20Uuid = true;
        bestName = found->name;
        matchedUuid = found->hasCf20Uuid;
    } else {
        if (seenDevs_.size() >= 64) {
            // 淘汰最弱且非 CF20 的旧条目
            size_t dropIdx = 0;
            for (size_t i = 1; i < seenDevs_.size(); ++i) {
                const DmCf20BleDev& a = seenDevs_[dropIdx];
                const DmCf20BleDev& b = seenDevs_[i];
                if ((a.hasCf20Uuid && !b.hasCf20Uuid) ||
                    (a.hasCf20Uuid == b.hasCf20Uuid && b.rssi < a.rssi)) {
                    dropIdx = i;
                }
            }
            seenDevs_.erase(seenDevs_.begin() + (ptrdiff_t)dropIdx);
        }
        DmCf20BleDev d;
        d.addr        = btAddr;
        d.macStr      = mac;
        d.name        = nameStr;
        d.rssi        = rssi;
        d.hasCf20Uuid = hasCf20Uuid;
        d.lastSeenMs  = nowMs;
        seenDevs_.push_back(d);
    }

    // 3) 若当前未连接，判断是否触发连接候选
    if (gattActive_ == 0) {
        if (targetAddr_ != 0) {
            shouldCandidate = (btAddr == targetAddr_);
        } else {
            shouldCandidate = (matchedUuid || nameIsCf20 || cf20_rt::IsCf20LocalName(bestName));
        }
        if (shouldCandidate) {
            if (candAddr_ != btAddr) shouldLogCand = true;
            candAddr_ = btAddr;
            candRssi_ = rssi;
        }
    }
    LeaveCriticalSection(&cs_);

    if (shouldLogCand) {
        DmLog("CF20: 扫描到候选广播 mac=%s rssi=%d name=\"%s\" byUuid=%d",
              mac, (int)rssi, !bestName.empty() ? bestName.c_str() : "(empty)", matchedUuid ? 1 : 0);
    }
    if (shouldCandidate && foundEvt_) SetEvent(foundEvt_);
}

void DmCf20::GetDiscoveredDevices(std::vector<DmCf20BleDev>* out) const {
    if (!out) return;
    out->clear();
    const uint64_t nowMs = GetTickCount64();

    EnterCriticalSection(&cs_);
    out->reserve(seenDevs_.size());
    for (size_t i = 0; i < seenDevs_.size(); ++i) {
        if ((nowMs - seenDevs_[i].lastSeenMs) <= 15000ULL) {
            out->push_back(seenDevs_[i]);
        }
    }
    LeaveCriticalSection(&cs_);

    std::sort(out->begin(), out->end(), [](const DmCf20BleDev& a, const DmCf20BleDev& b) {
        if (a.hasCf20Uuid != b.hasCf20Uuid) return a.hasCf20Uuid > b.hasCf20Uuid;
        if (a.rssi != b.rssi) return a.rssi > b.rssi;
        if (a.name.empty() != b.name.empty()) return !a.name.empty();
        return a.addr < b.addr;
    });
    if (out->size() > 32) out->resize(32);
}

bool DmCf20::WriteScanReportIni(const std::wstring& iniPath) const {
    if (iniPath.empty()) return false;
    std::vector<DmCf20BleDev> devs;
    GetDiscoveredDevices(&devs);

    FILE* fp = _wfopen(iniPath.c_str(), L"wb");
    if (!fp) return false;
    fprintf(fp, "[scan]\r\ncount=%u\r\n", (unsigned)devs.size());
    for (size_t i = 0; i < devs.size(); ++i) {
        const DmCf20BleDev& d = devs[i];
        std::string safeName = SanitizeIniVal(d.name);
        fprintf(fp, "dev%u_mac=%s\r\n",  (unsigned)i, d.macStr.c_str());
        fprintf(fp, "dev%u_name=%s\r\n", (unsigned)i, safeName.c_str());
        fprintf(fp, "dev%u_rssi=%d\r\n", (unsigned)i, (int)d.rssi);
        fprintf(fp, "dev%u_cf20=%d\r\n", (unsigned)i, d.hasCf20Uuid ? 1 : 0);
    }
    fclose(fp);
    return true;
}

void DmCf20::SetTargetMac(const std::string& macHex) {
    uint64_t parsed = 0;
    bool hasTarget = ParseBtAddrHex(macHex, &parsed);
    bool changed = false;

    EnterCriticalSection(&cs_);
    if (targetAddr_ != parsed) {
        targetAddr_ = parsed;
        changed = true;
        if (parsed != 0) {
            candAddr_ = parsed;
            if (connectedAddr_ != 0 && connectedAddr_ != parsed) {
                forceReconnect_ = true;
            }
        }
    }
    LeaveCriticalSection(&cs_);

    if (changed) {
        if (hasTarget) {
            char mac[20];
            cf20_rt::FormatBtAddr(parsed, mac);
            DmLog("CF20: 已设置目标绑定 MAC=%s", mac);
        } else {
            DmLog("CF20: 已清除目标绑定 MAC，恢复自动发现");
        }
        if (foundEvt_) SetEvent(foundEvt_);
    }
}

std::string DmCf20::ConnectedMac() const {
    if (!IsConnected()) return std::string();
    uint64_t addr = 0;
    EnterCriticalSection(&cs_);
    addr = connectedAddr_;
    LeaveCriticalSection(&cs_);
    if (addr == 0) return std::string();
    char mac[20];
    cf20_rt::FormatBtAddr(addr, mac);
    return std::string(mac);
}

uint8_t DmCf20::Battery() const {
    if (!IsConnected()) return 0;
    uint8_t bat = 0;
    EnterCriticalSection(&cs_);
    bat = raw_.battery;
    LeaveCriticalSection(&cs_);
    return bat;
}

void DmCf20::OnAdvCandidate(uint64_t btAddr, int16_t rssi, const char* nameUtf8, bool matchedByUuid) {
    OnAdvSeen(btAddr, rssi, nameUtf8, matchedByUuid, true);
}

// ================================================================ 20 字节协议解码
void DmCf20::OnPacket(const uint8_t* data, size_t len) {
    if (!data || len != 20) return;
    if ((data[0] & 0xC0u) != 0xC0u) return;

    const uint8_t btns = data[0] & 0x3Fu;
    const float qw = (float)ReadBE16(data + 1);
    const float qx = (float)ReadBE16(data + 3);
    const float qy = (float)ReadBE16(data + 5);
    const float qz = (float)ReadBE16(data + 7);
    const float qlen = sqrtf(qw * qw + qx * qx + qy * qy + qz * qz);

    Quat q;
    bool qOk = false;
    if (qlen >= 16384.0f) {
        q = Quat(qw / qlen, qx / qlen, qy / qlen, qz / qlen);
        qOk = true;
    }

    const uint8_t tx = data[15];
    const uint8_t ty = data[16];
    const bool touching = (tx != 0 || ty != 0);
    const uint8_t bat = data[17];
    const uint64_t nowMs = GetTickCount64();

    EnterCriticalSection(&cs_);
    bool firstPkt = (raw_.pktCount == 0);
    raw_.rawButtons = btns;
    if (qOk) {
        raw_.rawQuat = q;
        raw_.quatValid = true;
        if (!hasOrigin_) {
            originQuat_ = q;
            hasOrigin_ = true;
        }
    }
    raw_.touchX = tx;
    raw_.touchY = ty;
    raw_.touching = touching;
    if (bat >= 1 && bat <= 100) raw_.battery = bat;
    raw_.lastPktMs = nowMs;
    raw_.pktCount++;
    LeaveCriticalSection(&cs_);

    if (firstPkt) {
        DmLog("CF20: 已收到有效输入数据帧 (battery=%u%%)", (unsigned)bat);
    }
}

// ================================================================ 轮询输出 DmCtrlRawPose
bool DmCf20::Poll(const DmHeadPose& head,
                  DmCtrlRawPose* outCtrl,
                  bool* outVolUp,
                  bool* outVolDown) {
    if (outVolUp) *outVolUp = false;
    if (outVolDown) *outVolDown = false;
    if (!outCtrl) return false;

    *outCtrl = DmCtrlRawPose{};
    if (gattActive_ == 0) return false;

    RawState st;
    Quat origin;
    bool hasOrigin = false;
    float recYaw = 0.0f;

    EnterCriticalSection(&cs_);
    st = raw_;
    origin = originQuat_;
    hasOrigin = hasOrigin_;
    recYaw = recenterYaw_;
    LeaveCriticalSection(&cs_);

    const uint64_t nowMs = GetTickCount64();
    if (st.lastPktMs == 0 || (nowMs - st.lastPktMs) > 3000ULL) {
        return false;
    }

    const bool homeNow = (st.rawButtons & DM_CF20_BTN_HOME) != 0;
    if (homeNow && !prevHomeBtn_ && st.quatValid) {
        Recenter(head.rot);
        EnterCriticalSection(&cs_);
        origin = originQuat_;
        hasOrigin = hasOrigin_;
        recYaw = recenterYaw_;
        LeaveCriticalSection(&cs_);
    }
    prevHomeBtn_ = homeNow;

    Quat qWorld = Quat();
    if (st.quatValid && hasOrigin) {
        Quat qRel   = Cf20Relative(st.rawQuat, origin);
        Quat qSteam = Cf20ToOpenVR(qRel);
        Quat qYaw   = QuatFromYawPitchRoll(recYaw, 0.0f, 0.0f);
        qWorld = QNorm(QMul(qYaw, qSteam));
    } else if (head.rotValid) {
        qWorld = head.rot;
    }
    // 3DoF 手柄整体（模型与激光射线同步）绕局部 +X 轴向上抬起 30°
    {
        const float halfRad = 15.0f * (3.14159265358979323846f / 180.0f);
        const Quat qPitchUp(cosf(halfRad), sinf(halfRad), 0.0f, 0.0f);
        qWorld = QNorm(QMul(qWorld, qPitchUp));
    }

    float curHeadYaw = recYaw;
    if (head.rotValid) {
        YawPitchFromQuat(head.rot, &curHeadYaw, NULL);
    }
    const M4 mHeadYaw = M4FromQuat(QuatFromYawPitchRoll(curHeadYaw, 0.0f, 0.0f));
    const Vec3 elbowOffset(rightHand_ ? 0.11f : -0.11f, -0.22f, -0.32f);
    const Vec3 worldPos = head.pos + XformDir(mHeadYaw, elbowOffset);

    float jx = 0.0f, jy = 0.0f;
    const bool newPkt = (st.pktCount != prevPktCount_);
    prevPktCount_ = st.pktCount;
    if (st.touching) {
        jx = Clampf(((float)st.touchX - 132.0f) / 122.0f, -1.0f, 1.0f);
        float curY = (float)st.touchY;
        if (prevTouching_) {
            // 仅在收到新 BLE 包时计算相对滑动增量；允许 1~2 包零位移平滑过渡，避免匀速滑动时骤停卡顿
            if (newPkt) {
                float dy = prevTouchY_ - curY; // 向上滑 (touchY 变小) -> 向上滚
                if (fabsf(dy) > 0.35f && fabsf(dy) < 120.0f) {
                    noMovePkts_ = 0;
                    smoothScrollY_ = smoothScrollY_ * 0.35f + Clampf(dy * 0.50f, -1.0f, 1.0f) * 0.65f;
                } else {
                    noMovePkts_++;
                    smoothScrollY_ *= (noMovePkts_ <= 2) ? 0.94f : 0.72f;
                }
                prevTouchY_ = curY;
            } else {
                smoothScrollY_ *= 0.985f;
            }
        } else {
            smoothScrollY_ = 0.0f;
            noMovePkts_ = 0;
            prevTouchY_ = curY;
        }
        prevTouching_ = true;
        if (fabsf(smoothScrollY_) > 0.03f) {
            // 抬升有效输出以越过 dm_hand.cpp 的 0.15 摇杆死区，同时保持按住不动时不抖动
            const float sgn = (smoothScrollY_ >= 0.0f) ? 1.0f : -1.0f;
            jy = sgn * Clampf(0.24f + 0.76f * fabsf(smoothScrollY_), 0.0f, 1.0f);
        }
    } else {
        prevTouching_ = false;
        noMovePkts_ = 0;
        smoothScrollY_ *= 0.84f;
        if (fabsf(smoothScrollY_) < 0.03f) smoothScrollY_ = 0.0f;
        if (smoothScrollY_ != 0.0f) {
            const float sgn = (smoothScrollY_ >= 0.0f) ? 1.0f : -1.0f;
            jy = sgn * Clampf(0.24f + 0.76f * fabsf(smoothScrollY_), 0.0f, 1.0f);
        }
    }

    uint32_t normBtn = 0;
    const bool trigDown = (st.rawButtons & DM_CF20_BTN_TRIGGER) != 0;
    const bool padDown  = (st.rawButtons & DM_CF20_BTN_PAD) != 0;
    const bool backDown = (st.rawButtons & DM_CF20_BTN_BACK) != 0;
    const bool volUp    = (st.rawButtons & DM_CF20_BTN_VOL_UP) != 0;
    const bool volDown  = (st.rawButtons & DM_CF20_BTN_VOL_DOWN) != 0;

    if (trigDown) normBtn |= DM_BTN_TRIGGER;
    if (padDown)  normBtn |= DM_BTN_PRIMARY;
    if (backDown) normBtn |= DM_BTN_SECONDARY;
    if (homeNow)  normBtn |= DM_BTN_RECENTER;

    outCtrl->connected = true;
    outCtrl->posValid  = true;
    outCtrl->rot       = qWorld;
    outCtrl->pos       = worldPos;
    outCtrl->trigger   = trigDown ? 1.0f : 0.0f;
    outCtrl->grip      = 0.0f;
    outCtrl->joyX      = jx;
    outCtrl->joyY      = jy;
    outCtrl->buttons   = normBtn;
    outCtrl->battery   = st.battery;

    if (outVolUp)   *outVolUp   = volUp;
    if (outVolDown) *outVolDown = volDown;
    return true;
}

// 从 Windows BLE 设备接口路径（如 \\?\bthle#dev_f9a31f6e356b#... 或 bthledevice#{uuid}_dev_vid&..._<12hex>）提取 48 位 MAC
static bool ExtractBleMacFromPath(const std::wstring& path, uint64_t* outAddr) {
    if (!outAddr) return false;
    *outAddr = 0;
    std::wstring low = path;
    for (size_t i = 0; i < low.size(); ++i) low[i] = (wchar_t)towlower(low[i]);

    auto parse12 = [&](size_t pos) -> bool {
        if (pos + 12 > low.size()) return false;
        uint64_t val = 0;
        for (size_t k = 0; k < 12; ++k) {
            wchar_t c = low[pos + k];
            int d = -1;
            if (c >= L'0' && c <= L'9') d = c - L'0';
            else if (c >= L'a' && c <= L'f') d = 10 + (c - L'a');
            else return false;
            val = (val << 4) | (uint64_t)d;
        }
        if (pos + 12 < low.size()) {
            wchar_t nxt = low[pos + 12];
            if ((nxt >= L'0' && nxt <= L'9') || (nxt >= L'a' && nxt <= L'f')) return false;
        }
        if (val == 0) return false;
        *outAddr = val;
        return true;
    };

    size_t p = low.find(L"dev_");
    if (p != std::wstring::npos && parse12(p + 4)) return true;

    // 部分 Windows BLE GATT 服务路径把 12 位 MAC 放在下划线之后（如 _f9a31f6e356b# 或 _f9a31f6e356b\）
    for (size_t i = 0; i + 12 <= low.size(); ++i) {
        if (i == 0 || low[i - 1] == L'_' || low[i - 1] == L'#' || low[i - 1] == L'\\') {
            if (parse12(i)) return true;
        }
    }
    return false;
}

static void SeedPairedBtleInterfaces(DmCf20* owner, const GUID& ifaceGuid, bool forceCf20Uuid) {
    if (!owner) return;
    HDEVINFO devs = SetupDiGetClassDevsW(&ifaceGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devs == INVALID_HANDLE_VALUE) return;

    SP_DEVICE_INTERFACE_DATA did{};
    did.cbSize = sizeof(did);
    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devs, NULL, &ifaceGuid, idx, &did); ++idx) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailW(devs, &did, NULL, 0, &req, NULL);
        if (req == 0) continue;
        std::vector<uint8_t> buf(req, 0);
        SP_DEVICE_INTERFACE_DETAIL_DATA_W* det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA devInfo{};
        devInfo.cbSize = sizeof(devInfo);
        if (!SetupDiGetDeviceInterfaceDetailW(devs, &did, det, req, NULL, &devInfo)) continue;

        std::wstring path(det->DevicePath);
        uint64_t addr = 0;
        if (!ExtractBleMacFromPath(path, &addr)) continue;

        wchar_t fname[256] = { 0 };
        if (!SetupDiGetDeviceRegistryPropertyW(devs, &devInfo, SPDRP_FRIENDLYNAME, NULL,
                                               (PBYTE)fname, sizeof(fname) - sizeof(wchar_t), NULL) || !fname[0]) {
            SetupDiGetDeviceRegistryPropertyW(devs, &devInfo, SPDRP_DEVICEDESC, NULL,
                                              (PBYTE)fname, sizeof(fname) - sizeof(wchar_t), NULL);
        }
        std::string nameUtf8 = cf20_rt::WideToUtf8(fname, (uint32_t)wcslen(fname));
        bool isCf20 = forceCf20Uuid || cf20_rt::IsCf20LocalName(nameUtf8);
        if (isCf20) {
            if (nameUtf8.empty()) nameUtf8 = "HUAWEI CF20 (Paired)";
            owner->OnAdvSeen(addr, (int16_t)-45, nameUtf8.c_str(), forceCf20Uuid, true);
        }
    }
    SetupDiDestroyDeviceInfoList(devs);
}

// 动态枚举系统已配对/已记住的蓝牙设备，补充到 seenDevs_（解决已配对 CF20 不再主动广播时在列表不可见或无法连接的问题）
static void SeedPairedBluetoothDevices(DmCf20* owner) {
    if (!owner) return;
    // 1) 优先枚举 Windows BLE 设备接口（精确捕获纯 BLE 已配对的 CF20，即使名称被系统改写或已停止广播）
    SeedPairedBtleInterfaces(owner, kCf20ServiceGuid, true);
    SeedPairedBtleInterfaces(owner, kGuidBtleDeviceInterface, false);

    // 2) 兼容枚举 Classic/双模蓝牙设备记录
    HMODULE hBth = LoadLibraryW(L"BluetoothApis.dll");
    if (!hBth) return;

    typedef HBLUETOOTH_DEVICE_FIND (WINAPI *PFN_FindFirst)(const BLUETOOTH_DEVICE_SEARCH_PARAMS*, BLUETOOTH_DEVICE_INFO*);
    typedef BOOL (WINAPI *PFN_FindNext)(HBLUETOOTH_DEVICE_FIND, BLUETOOTH_DEVICE_INFO*);
    typedef BOOL (WINAPI *PFN_FindClose)(HBLUETOOTH_DEVICE_FIND);

    PFN_FindFirst fnFirst = reinterpret_cast<PFN_FindFirst>(reinterpret_cast<void*>(GetProcAddress(hBth, "BluetoothFindFirstDevice")));
    PFN_FindNext  fnNext  = reinterpret_cast<PFN_FindNext>(reinterpret_cast<void*>(GetProcAddress(hBth, "BluetoothFindNextDevice")));
    PFN_FindClose fnClose = reinterpret_cast<PFN_FindClose>(reinterpret_cast<void*>(GetProcAddress(hBth, "BluetoothFindDeviceClose")));

    if (fnFirst && fnNext && fnClose) {
        BLUETOOTH_DEVICE_SEARCH_PARAMS sp{};
        sp.dwSize               = sizeof(sp);
        sp.fReturnAuthenticated = TRUE;
        sp.fReturnRemembered    = TRUE;
        sp.fReturnConnected     = TRUE;
        sp.fReturnUnknown       = FALSE;
        sp.fIssueInquiry        = FALSE;
        sp.cTimeoutMultiplier   = 0;

        BLUETOOTH_DEVICE_INFO di{};
        di.dwSize = sizeof(di);
        HBLUETOOTH_DEVICE_FIND hFind = fnFirst(&sp, &di);
        if (hFind) {
            do {
                uint64_t addr = di.Address.ullLong;
                if (addr != 0) {
                    std::string nameUtf8 = cf20_rt::WideToUtf8(di.szName, (uint32_t)wcslen(di.szName));
                    bool isCf20 = cf20_rt::IsCf20LocalName(nameUtf8);
                    // 仅补充 CF20 候选或当前已连接的配对设备，避免列表被大量历史离线耳机刷屏
                    if (isCf20 || di.fConnected) {
                        int16_t rssi = di.fConnected ? (int16_t)-48 : (int16_t)-88;
                        owner->OnAdvSeen(addr, rssi, nameUtf8.c_str(), false, isCf20);
                    }
                }
                memset(&di, 0, sizeof(di));
                di.dwSize = sizeof(di);
            } while (fnNext(hFind, &di));
            fnClose(hFind);
        }
    }
    FreeLibrary(hBth);
}

// ================================================================ 后台线程：WinRT 主动扫描主循环 + Win32 兜底
DWORD WINAPI DmCf20::ThreadEntry(LPVOID param) {
    ((DmCf20*)param)->ThreadMain();
    return 0;
}

bool DmCf20::RunWinRtLoop() {
    using namespace cf20_rt;
    WinRtApi rt;
    if (!rt.Load()) {
        DmLog("CF20: combase.dll 不可用，回退 Win32 BluetoothApis");
        return false;
    }

    HRESULT hrInit = rt.roInit(1 /*RO_INIT_MULTITHREADED*/);
    bool didRoInit = (hrInit == S_OK || hrInit == S_FALSE);
    if (FAILED(hrInit) && hrInit != RPC_E_CHANGED_MODE) {
        DmLog("CF20: RoInitialize(MTA) 失败 (hr=0x%08lX)，回退 Win32 BluetoothApis", (unsigned long)hrInit);
        rt.Unload();
        return false;
    }

    // 激活 BluetoothLEAdvertisementWatcher
    HSTRING_HEADER hh{};
    HSTRING hsWatcher = NULL;
    HRESULT hr = rt.MakeStrRef(L"Windows.Devices.Bluetooth.Advertisement.BluetoothLEAdvertisementWatcher", &hh, &hsWatcher);
    IInspectableRt* rawWatcher = NULL;
    if (SUCCEEDED(hr)) {
        hr = rt.roActivate(hsWatcher, &rawWatcher);
    }
    IBluetoothLEAdvertisementWatcherRt* watcher = NULL;
    if (SUCCEEDED(hr) && rawWatcher) {
        hr = rawWatcher->QueryInterface(kIID_IBluetoothLEAdvertisementWatcher, (void**)&watcher);
        rawWatcher->Release();
    }
    if (FAILED(hr) || !watcher) {
        DmLog("CF20: WinRT BluetoothLEAdvertisementWatcher 创建失败 (hr=0x%08lX)，回退 Win32 BluetoothApis", (unsigned long)hr);
        if (didRoInit) rt.roUninit();
        rt.Unload();
        return false;
    }

    watcher->put_ScanningMode(1 /*BluetoothLEScanningMode_Active*/);
    AdvReceivedHandler* advCb = new AdvReceivedHandler(this, &rt);
    EventRegistrationToken advToken = { 0 };
    hr = watcher->add_Received(advCb, &advToken);
    if (FAILED(hr)) {
        DmLog("CF20: Watcher::add_Received 失败 (hr=0x%08lX)", (unsigned long)hr);
        advCb->Release();
        watcher->Release();
        if (didRoInit) rt.roUninit();
        rt.Unload();
        return false;
    }

    hr = watcher->Start();
    if (FAILED(hr)) {
        DmLog("CF20: Watcher::Start 失败 (hr=0x%08lX)，可能未开启蓝牙或无蓝牙适配器", (unsigned long)hr);
        watcher->remove_Received(advToken);
        advCb->Release();
        watcher->Release();
        if (didRoInit) rt.roUninit();
        rt.Unload();
        return false;
    }
    bool watcherRunning = true;
    DmLog("CF20: WinRT Active BLE Watcher 已启动 (hr=0x%08lX)", (unsigned long)hr);
    SeedPairedBluetoothDevices(this);
    uint64_t lastPairedSeedMs = GetTickCount64();

    WinRtGattSession sess;
    uint64_t connectStartMs = 0;

    while (running_) {
        if (!sess.bleDev) {
            if (!watcherRunning) {
                if (SUCCEEDED(watcher->Start())) {
                    watcherRunning = true;
                    DmLog("CF20: 已恢复 WinRT Active BLE 扫描");
                }
            }
            const uint64_t nowSeedMs = GetTickCount64();
            if ((nowSeedMs - lastPairedSeedMs) >= 10000ULL) {
                SeedPairedBluetoothDevices(this);
                lastPairedSeedMs = nowSeedMs;
            }

            HANDLE waits[2] = { stopEvt_, foundEvt_ };
            DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 3000);
            if (wr == WAIT_OBJECT_0 || !running_) break;

            uint64_t targetAddr = 0;
            EnterCriticalSection(&cs_);
            targetAddr = candAddr_;
            candAddr_ = 0;
            // 若用户手动绑定了目标 MAC，即使未收到广播也每 ~3s 直接尝试 FromBluetoothAddressAsync 直连
            if (targetAddr == 0 && targetAddr_ != 0 && wr == WAIT_TIMEOUT) {
                targetAddr = targetAddr_;
            }
            forceReconnect_ = false;
            LeaveCriticalSection(&cs_);

            if (targetAddr == 0) continue;

            // 暂停广播扫描再直连，避免部分蓝牙芯片扫描+连接并发丢包
            if (watcherRunning) {
                watcher->Stop();
                watcherRunning = false;
            }

            EnterCriticalSection(&cs_);
            raw_.lastPktMs = 0;
            raw_.pktCount = 0;
            hasOrigin_ = false;
            LeaveCriticalSection(&cs_);

            if (sess.Connect(rt, targetAddr, this, stopEvt_)) {
                EnterCriticalSection(&cs_);
                knownAddr_ = targetAddr;
                connectedAddr_ = targetAddr;
                LeaveCriticalSection(&cs_);
                connectStartMs = GetTickCount64();
                InterlockedExchange(&gattActive_, 1);
            } else {
                EnterCriticalSection(&cs_);
                connectedAddr_ = 0;
                LeaveCriticalSection(&cs_);
                InterlockedExchange(&gattActive_, 0);
                WaitForSingleObject(stopEvt_, 1500);
            }
        } else {
            HANDLE waits[2] = { stopEvt_, foundEvt_ };
            DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 1000);
            if (wr == WAIT_OBJECT_0 || !running_) break;

            uint64_t lastMs = 0;
            uint32_t pkts = 0;
            bool forceReconn = false;
            EnterCriticalSection(&cs_);
            lastMs = raw_.lastPktMs;
            pkts = raw_.pktCount;
            forceReconn = forceReconnect_;
            forceReconnect_ = false;
            LeaveCriticalSection(&cs_);

            const uint64_t nowMs = GetTickCount64();
            bool shouldDrop = false;
            if (forceReconn) {
                DmLog("CF20: 目标绑定 MAC 已变更，断开当前会话并重新连接");
                shouldDrop = true;
            } else if (pkts > 0 && lastMs > 0 && (nowMs - lastMs) > 6000ULL) {
                DmLog("CF20: 超过 6s 未收到数据（手柄休眠或断开），释放 GATT 并恢复扫描");
                shouldDrop = true;
            } else if (pkts == 0 && connectStartMs > 0 && (nowMs - connectStartMs) > 12000ULL) {
                DmLog("CF20: 已订阅但 12s 内无有效数据，释放 GATT 并恢复扫描");
                shouldDrop = true;
            }

            if (shouldDrop) {
                EnterCriticalSection(&cs_);
                connectedAddr_ = 0;
                LeaveCriticalSection(&cs_);
                InterlockedExchange(&gattActive_, 0);
                sess.Close();
                if (!forceReconn) WaitForSingleObject(stopEvt_, 1000);
            }
        }
    }

    EnterCriticalSection(&cs_);
    connectedAddr_ = 0;
    LeaveCriticalSection(&cs_);
    InterlockedExchange(&gattActive_, 0);
    sess.Close();
    if (watcherRunning) watcher->Stop();
    watcher->remove_Received(advToken);
    advCb->Release();
    watcher->Release();
    if (didRoInit) rt.roUninit();
    rt.Unload();
    return true;
}

void DmCf20::RunWin32PairedLoop() {
    BtleApi api;
    if (!api.Load()) {
        DmLog("CF20: 当前系统未找到 BluetoothApis.dll，BLE 手柄支持不可用");
        return;
    }

    Cf20PairedSession sess;
    bool loggedWaitHint = false;

    while (running_) {
        if (sess.hDev == INVALID_HANDLE_VALUE) {
            std::vector<std::wstring> paths = EnumDeviceInterfacePaths(kCf20ServiceGuid);
            if (paths.empty()) {
                paths = EnumDeviceInterfacePaths(kGuidBtleDeviceInterface);
            }

            bool subscribed = false;
            for (size_t i = 0; i < paths.size() && running_; ++i) {
                if (sess.OpenAndSubscribe(api, paths[i], this)) {
                    subscribed = true;
                    break;
                }
            }

            if (subscribed) {
                EnterCriticalSection(&cs_);
                raw_.lastPktMs = 0;
                raw_.pktCount = 0;
                hasOrigin_ = false;
                LeaveCriticalSection(&cs_);
                InterlockedExchange(&gattActive_, 1);
                loggedWaitHint = false;
                DmLog("CF20: Win32 已订阅已配对 BLE GATT 通知，等待手柄唤醒数据");
            } else {
                InterlockedExchange(&gattActive_, 0);
                if (!loggedWaitHint) {
                    DmLog("CF20: 未发现已配对的 CF20 BLE 手柄，后台每 2s 自动重检");
                    loggedWaitHint = true;
                }
                WaitForSingleObject(stopEvt_, 2000);
            }
        } else {
            DWORD wr = WaitForSingleObject(stopEvt_, 1000);
            if (wr == WAIT_OBJECT_0 || !running_) break;

            uint64_t lastMs = 0;
            uint32_t pkts = 0;
            EnterCriticalSection(&cs_);
            lastMs = raw_.lastPktMs;
            pkts = raw_.pktCount;
            LeaveCriticalSection(&cs_);

            const uint64_t nowMs = GetTickCount64();
            if (pkts > 0 && lastMs > 0 && (nowMs - lastMs) > 6000ULL) {
                DmLog("CF20: 超过 6s 未收到数据，释放 Win32 GATT 并等待重连");
                InterlockedExchange(&gattActive_, 0);
                sess.Close(api);
                WaitForSingleObject(stopEvt_, 1500);
            }
        }
    }

    InterlockedExchange(&gattActive_, 0);
    sess.Close(api);
    api.Unload();
}

void DmCf20::ThreadMain() {
    if (!RunWinRtLoop() && running_) {
        RunWin32PairedLoop();
    }
}
