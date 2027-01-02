// dm_6dof.cpp —— 方案 A：直调 VR6DOF.dll 4 槽 vtable + Init 串行防重入 + 持久化 STA 线程 + UCRT IAT/VEH 防护 + BufferCB 帧分流
#define __USE_MINGW_SETJMP_NON_SEH
#include "dm_6dof.h"
#include "dm_log.h"
#include <setupapi.h>
#include <setjmp.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <wctype.h>
#include <vector>

// ---------------------------------------------------------------- 运行期安全防护（IAT + VEH + Init 串行化）
namespace {

static thread_local bool    tls_guardActive      = false;
static thread_local jmp_buf tls_guardJmp;
static thread_local DWORD   tls_lastExcCode      = 0;
static thread_local bool    tls_holdingVr6InitCs = false;

static volatile LONG g_6dofFaulted        = 0;
static volatile LONG g_invalidParamLogged = 0;
static PVOID         g_vehHandle          = NULL;
static volatile LONG g_vehRefCount        = 0;

struct IatPatchRec {
    void** slot;
    void*  orig;
};
static CRITICAL_SECTION         g_patchCs;
static volatile LONG            g_patchCsState = 0; // 0=uninit, 1=initing, 2=ready
static std::vector<IatPatchRec> g_iatPatches;

static void EnsureCsOnce(CRITICAL_SECTION* cs, volatile LONG* state) {
    if (InterlockedCompareExchange(state, 2, 2) == 2) return;
    if (InterlockedCompareExchange(state, 1, 0) == 0) {
        InitializeCriticalSection(cs);
        InterlockedExchange(state, 2);
    } else {
        while (InterlockedCompareExchange(state, 2, 2) != 2) Sleep(0);
    }
}

static void EnsurePatchCs() { EnsureCsOnce(&g_patchCs, &g_patchCsState); }

// 替代 UCRT _invalid_parameter_noinfo_noreturn：避免 __fastfail 直接杀进程
static void __cdecl SafeInvalidParamNoReturn() {
    InterlockedExchange(&g_6dofFaulted, 1);
    if (InterlockedIncrement(&g_invalidParamLogged) <= 3) {
        DmLog("6DoF 安全防护：拦截到 VR6DOF.dll 触发 _invalid_parameter_noinfo_noreturn（已阻止崩溃，自动回退 3DoF）");
    }
    if (tls_guardActive) {
        tls_lastExcCode = 0xE06D6D01u;
        longjmp(tls_guardJmp, 1);
    }
    // 若在 VR6DOF.dll 自建后台线程触发，优雅结束该子线程而非拉垮主进程
    ExitThread(0);
}

static void __cdecl SafeInvalidParamNoInfo() {
    if (InterlockedIncrement(&g_invalidParamLogged) <= 3) {
        DmLog("6DoF 安全防护：拦截到 VR6DOF.dll 触发 _invalid_parameter_noinfo（已安全忽略）");
    }
}

// VEH：仅拦截受保护调用栈上的硬件致命异常（绝不拦截 C++ 异常 0xE06D7363 或调试异常）
static LONG CALLBACK SafeVehHandler(PEXCEPTION_POINTERS ep) {
    if (!tls_guardActive || !ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    bool fatal = (code == EXCEPTION_ACCESS_VIOLATION ||
                  code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                  code == EXCEPTION_PRIV_INSTRUCTION ||
                  code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
                  code == EXCEPTION_ARRAY_BOUNDS_EXCEEDED ||
                  code == EXCEPTION_IN_PAGE_ERROR ||
                  code == 0xE06D6D01u);
    if (!fatal) return EXCEPTION_CONTINUE_SEARCH;

    tls_lastExcCode = code;
    InterlockedExchange(&g_6dofFaulted, 1);
    tls_guardActive = false;
    longjmp(tls_guardJmp, 1);
    return EXCEPTION_CONTINUE_EXECUTION; // unreachable
}

static void AcquireVeh() {
    if (InterlockedIncrement(&g_vehRefCount) == 1) {
        g_vehHandle = AddVectoredExceptionHandler(1, SafeVehHandler);
    }
}

static void ReleaseVeh() {
    if (InterlockedDecrement(&g_vehRefCount) == 0 && g_vehHandle) {
        RemoveVectoredExceptionHandler(g_vehHandle);
        g_vehHandle = NULL;
    }
}

static int PatchModuleIatInvalidParam(HMODULE mod) {
    if (!mod) return 0;
    uint8_t* base = (uint8_t*)mod;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    IMAGE_NT_HEADERS64* nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    IMAGE_DATA_DIRECTORY impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!impDir.VirtualAddress || !impDir.Size) return 0;

    EnsurePatchCs();
    EnterCriticalSection(&g_patchCs);
    int patched = 0;
    IMAGE_IMPORT_DESCRIPTOR* desc = (IMAGE_IMPORT_DESCRIPTOR*)(base + impDir.VirtualAddress);
    for (; desc->Name != 0; desc++) {
        if (!desc->OriginalFirstThunk || !desc->FirstThunk) continue;
        IMAGE_THUNK_DATA64* oft = (IMAGE_THUNK_DATA64*)(base + desc->OriginalFirstThunk);
        IMAGE_THUNK_DATA64* ft  = (IMAGE_THUNK_DATA64*)(base + desc->FirstThunk);
        for (; oft->u1.AddressOfData != 0; oft++, ft++) {
            if (IMAGE_SNAP_BY_ORDINAL64(oft->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME* ibn = (IMAGE_IMPORT_BY_NAME*)(base + oft->u1.AddressOfData);
            const char* fnName = (const char*)ibn->Name;
            void* target = NULL;
            if (strcmp(fnName, "_invalid_parameter_noinfo_noreturn") == 0) {
                target = (void*)&SafeInvalidParamNoReturn;
            } else if (strcmp(fnName, "_invalid_parameter_noinfo") == 0) {
                target = (void*)&SafeInvalidParamNoInfo;
            }
            if (!target) continue;

            void** slot = (void**)&ft->u1.Function;
            if (*slot == target) continue;
            DWORD oldProt = 0;
            if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                g_iatPatches.push_back({ slot, *slot });
                *slot = target;
                DWORD dummy = 0;
                VirtualProtect(slot, sizeof(void*), oldProt, &dummy);
                patched++;
            }
        }
    }
    LeaveCriticalSection(&g_patchCs);
    return patched;
}

static void RestoreAllSafeIatPatches() {
    if (InterlockedCompareExchange(&g_patchCsState, 2, 2) != 2) return;
    EnterCriticalSection(&g_patchCs);
    for (size_t i = g_iatPatches.size(); i > 0; i--) {
        IatPatchRec& rec = g_iatPatches[i - 1];
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(rec.slot, &mbi, sizeof(mbi)) == sizeof(mbi) &&
            mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            DWORD oldProt = 0;
            if (VirtualProtect(rec.slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                *rec.slot = rec.orig;
                DWORD dummy = 0;
                VirtualProtect(rec.slot, sizeof(void*), oldProt, &dummy);
            }
        }
    }
    g_iatPatches.clear();
    LeaveCriticalSection(&g_patchCs);
}

// ---------------------------------------------------------------- Vr6DofPose Init/DeInit 串行化与防重入守卫
// 逆向核验（Hmd.dll 0x180001da0::createHmdDriver）：
//   Hmd.dll::createHmdDriver() 自身也会 LoadLibraryA("VR6DOF.dll") -> GetHwSlamClient() -> vtable[0] Init()。
//   若 Dm6Dof 与 Hmd.dll 并发进入 Vr6DofPose::Init()，双方会同时写同一个静态单例导致 rc=-1 或 0xC0000005；
//   若 Hmd.dll 已初始化完毕而 Dm6Dof 再次调用 Init()，又会重复创建 OvCameraDev 抢占自己已打开的 UVC。
//   通过在 VR6DOF.dll 加载后、Init 前给 Vr6DofPose vtable[0]/[1] 挂轻量串行化守卫，彻底消除双线程竞态与重复初始化。
typedef void* (*PFN_GetHwSlamClient)();
typedef int   (*PFN_Vr6Init)(void* self);
typedef void  (*PFN_Vr6DeInit)(void* self);
typedef HwVr6DofRawBlock* (*PFN_Vr6GetTrackingInfo)(void* self, HwVr6DofRawBlock* out);

static CRITICAL_SECTION g_vr6InitCs;
static volatile LONG    g_vr6InitCsState  = 0;
static PFN_Vr6Init      g_origVr6Init     = NULL;
static PFN_Vr6DeInit    g_origVr6DeInit   = NULL;
static void**           g_vr6InitSlot     = NULL;
static void**           g_vr6DeInitSlot   = NULL;
static bool             g_vr6Inited       = false;
static void*            g_vr6InitedClient = NULL;
static DWORD            g_vr6InitThreadId = 0;

static void EnsureVr6InitCs() { EnsureCsOnce(&g_vr6InitCs, &g_vr6InitCsState); }

// 核验自 VR6DOF.dll 0x27604/0x276a6/0x27c6f/0x27cb5：
//   Vr6DofPose+0x30 = OVIMU*, Vr6DofPose+0x38 = OvCameraDev*
static void QueryVr6ClientSubsystems(void* self, bool* outImu, bool* outCam) {
    if (outImu) *outImu = false;
    if (outCam) *outCam = false;
    if (!self) return;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(self, &mbi, sizeof(mbi)) != sizeof(mbi) ||
        mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
        return;
    }
    const uint8_t* p = (const uint8_t*)self;
    void* imuPtr = NULL;
    void* camPtr = NULL;
    memcpy(&imuPtr, p + 0x30, sizeof(imuPtr));
    memcpy(&camPtr, p + 0x38, sizeof(camPtr));
    if (outImu) *outImu = (imuPtr != NULL);
    if (outCam) *outCam = (camPtr != NULL);
}

static int GuardedVr6Init(void* self) {
    EnsureVr6InitCs();
    EnterCriticalSection(&g_vr6InitCs);
    tls_holdingVr6InitCs = true;

    bool hasImu = false, hasCam = false;
    QueryVr6ClientSubsystems(self, &hasImu, &hasCam);

    if ((g_vr6Inited && g_vr6InitedClient == self) || (hasImu && hasCam)) {
        g_vr6Inited = true;
        g_vr6InitedClient = self;
        DmLog("6DoF：VR6DOF.dll 单例已就绪（复用现有实例，tid=%lu initTid=%lu）",
              (unsigned long)GetCurrentThreadId(), (unsigned long)g_vr6InitThreadId);
        tls_holdingVr6InitCs = false;
        LeaveCriticalSection(&g_vr6InitCs);
        return 0;
    }

    // 若此前外部 Init 半途失败遗留了半初始化子系统（仅 OVIMU 或仅 OvCameraDev），先清理再重初始化
    if ((hasImu != hasCam) && g_origVr6DeInit) {
        DmLog("6DoF：检测到 VR6DOF.dll 半初始化残留（imu=%d cam=%d），先执行 DeInit 清理",
              hasImu ? 1 : 0, hasCam ? 1 : 0);
        g_origVr6DeInit(self);
    }

    int rc = g_origVr6Init ? g_origVr6Init(self) : -1;
    if (rc >= 0) {
        g_vr6Inited = true;
        g_vr6InitedClient = self;
        g_vr6InitThreadId = GetCurrentThreadId();
    }

    tls_holdingVr6InitCs = false;
    LeaveCriticalSection(&g_vr6InitCs);
    return rc;
}

static void GuardedVr6DeInit(void* self) {
    EnsureVr6InitCs();
    EnterCriticalSection(&g_vr6InitCs);
    tls_holdingVr6InitCs = true;
    if (g_origVr6DeInit) {
        g_origVr6DeInit(self);
    }
    if (self == g_vr6InitedClient) {
        g_vr6Inited = false;
        g_vr6InitedClient = NULL;
        g_vr6InitThreadId = 0;
    }
    tls_holdingVr6InitCs = false;
    LeaveCriticalSection(&g_vr6InitCs);
}

static void ReleaseInitCsIfHeldOnTrap() {
    if (tls_holdingVr6InitCs) {
        tls_holdingVr6InitCs = false;
        LeaveCriticalSection(&g_vr6InitCs);
    }
}

// ---------------------------------------------------------------- BufferCB VTable 帧分流
typedef HRESULT (STDMETHODCALLTYPE* PFN_BufferCB)(void* self, double sampleTime, uint8_t* pBuffer, long bufferLen);

static CRITICAL_SECTION   g_tapCs;
static volatile LONG      g_tapCsState    = 0;
static DmRawFrameTapFn    g_tapFn         = NULL;
static void*              g_tapUser       = NULL;
static PFN_BufferCB       g_origBufCB     = NULL;
static void**             g_bufCbSlot     = NULL;
static volatile uint64_t* g_tapCounterPtr = NULL;

static void EnsureTapCs() { EnsureCsOnce(&g_tapCs, &g_tapCsState); }

static HRESULT STDMETHODCALLTYPE HookedBufferCB(void* self, double sampleTime, uint8_t* pBuffer, long bufferLen) {
    HRESULT hr = S_OK;
    PFN_BufferCB orig = g_origBufCB;
    if (orig) {
        hr = orig(self, sampleTime, pBuffer, bufferLen);
    }
    if (pBuffer && bufferLen > 0) {
        if (g_tapCounterPtr) {
            LONGLONG n = InterlockedIncrement64((volatile LONG64*)g_tapCounterPtr);
            if (n == 1) {
                DmLog("6DoF 帧分流：BufferCB 首帧到达 len=%ld", bufferLen);
            }
        }
        DmRawFrameTapFn fn = NULL;
        void* user = NULL;
        if (InterlockedCompareExchange(&g_tapCsState, 2, 2) == 2) {
            EnterCriticalSection(&g_tapCs);
            fn = g_tapFn;
            user = g_tapUser;
            LeaveCriticalSection(&g_tapCs);
        }
        if (fn) {
            fn(pBuffer, bufferLen, user);
        }
    }
    return hr;
}

// 动态扫描 MSVC x64 RTTI 定位 .?AVSampleGrabberCallback@CCameraDS@@ 的 vtable（零硬编码 RVA）
static void** FindRttiVtableX64(HMODULE mod, const char* mangledName, uint32_t* outImgSize = NULL) {
    if (!mod || !mangledName) return NULL;
    uint8_t* base = (uint8_t*)mod;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    IMAGE_NT_HEADERS64* nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return NULL;
    uint32_t imgSize = nt->OptionalHeader.SizeOfImage;
    if (outImgSize) *outImgSize = imgSize;

    size_t nameLen = strlen(mangledName);
    IMAGE_SECTION_HEADER* secs = IMAGE_FIRST_SECTION(nt);
    uint32_t tdRva = 0;

    // 1) 在可读数据段中搜索 TypeDescriptor.name（位于 TypeDescriptor + 0x10）
    for (WORD s = 0; s < nt->FileHeader.NumberOfSections && !tdRva; s++) {
        if (!(secs[s].Characteristics & IMAGE_SCN_MEM_READ)) continue;
        uint32_t va = secs[s].VirtualAddress;
        uint32_t sz = secs[s].Misc.VirtualSize;
        if (va + sz > imgSize || sz <= nameLen + 16) continue;
        for (uint32_t off = 16; off + nameLen < sz; off++) {
            if (memcmp(base + va + off, mangledName, nameLen + 1) == 0) {
                tdRva = va + off - 16;
                break;
            }
        }
    }
    if (!tdRva) return NULL;

    // 2) 搜索 CompleteObjectLocator（signature=1, offset=0, pTypeDescriptor=tdRva, pSelf=colRva）
    uint64_t colVa = 0;
    for (WORD s = 0; s < nt->FileHeader.NumberOfSections && !colVa; s++) {
        if (!(secs[s].Characteristics & IMAGE_SCN_MEM_READ)) continue;
        if (secs[s].Characteristics & IMAGE_SCN_MEM_EXECUTE) continue;
        uint32_t va = secs[s].VirtualAddress;
        uint32_t sz = secs[s].Misc.VirtualSize;
        if (va + sz > imgSize || sz < 24) continue;
        for (uint32_t off = 0; off + 24 <= sz; off += 4) {
            uint32_t colRva = va + off;
            const uint32_t* d = (const uint32_t*)(base + colRva);
            if (d[0] == 1 && d[1] == 0 && d[3] == tdRva && d[5] == colRva) {
                colVa = (uint64_t)(base + colRva);
                break;
            }
        }
    }
    if (!colVa) return NULL;

    // 3) 在只读段中搜索指向 colVa 的 meta-pointer，其后紧邻 vtable[0]
    for (WORD s = 0; s < nt->FileHeader.NumberOfSections; s++) {
        if (!(secs[s].Characteristics & IMAGE_SCN_MEM_READ)) continue;
        if (secs[s].Characteristics & IMAGE_SCN_MEM_EXECUTE) continue;
        uint32_t va = secs[s].VirtualAddress;
        uint32_t sz = secs[s].Misc.VirtualSize;
        if (va + sz > imgSize || sz < 48) continue;
        for (uint32_t off = 0; off + 48 <= sz; off += 8) {
            uint64_t val = *(const uint64_t*)(base + va + off);
            if (val == colVa) {
                void** vt = (void**)(base + va + off + 8);
                // 校验前 5 个虚表槽（IUnknown[3] + SampleCB + BufferCB）均落在模块镜像内
                bool ok = true;
                for (int k = 0; k < 5; k++) {
                    uint8_t* fn = (uint8_t*)vt[k];
                    if (fn < base || fn >= base + imgSize) { ok = false; break; }
                }
                if (ok) return vt;
            }
        }
    }
    return NULL;
}

// ---------------------------------------------------------------- 运行时候选目录（无硬编码个人路径）
static std::vector<std::wstring> BuildVr6DofCandidates() {
    std::vector<std::wstring> v;
    std::wstring exe = DmExeDir();
    // 1) 随客户端安装的驱动目录
    v.push_back(exe + L"\\..\\steamVRDriver\\huaweiVR\\bin\\win64");
    v.push_back(exe + L"\\steamVRDriver\\huaweiVR\\bin\\win64");
    // 2) 注册表记录的客户端或官方助手安装目录
    const wchar_t* lmKeys[] = { L"SOFTWARE\\XGlassDesktop", L"SOFTWARE\\WOW6432Node\\XGlassDesktop",
                                L"SOFTWARE\\HWlite", L"SOFTWARE\\WOW6432Node\\HWlite",
                                L"SOFTWARE\\HwVRGlassLite", L"SOFTWARE\\WOW6432Node\\HwVRGlassLite" };
    for (int k = 0; k < 4; k++) {
        wchar_t buf[MAX_PATH] = {0}; DWORD sz = sizeof(buf);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, lmKeys[k], L"InstallPath", RRF_RT_REG_SZ, NULL, buf, &sz) == ERROR_SUCCESS && buf[0])
            v.push_back(std::wstring(buf) + L"\\steamVRDriver\\huaweiVR\\bin\\win64");
    }
    {
        wchar_t buf[MAX_PATH] = {0}; DWORD sz = sizeof(buf);
        if (RegGetValueW(HKEY_CURRENT_USER, L"SOFTWARE\\HuaweiPCVRAssistant", L"Path", RRF_RT_REG_SZ, NULL, buf, &sz) == ERROR_SUCCESS && buf[0]) {
            v.push_back(std::wstring(buf) + L"\\steamVRDriver\\huaweiVR\\bin\\win64");
            v.push_back(std::wstring(buf) + L"\\pcCastScreen");
        }
    }
    // 3) 所有固定盘常见安装目录
    wchar_t drives[256] = {0};
    DWORD n = GetLogicalDriveStringsW(255, drives);
    for (wchar_t* d = drives; n && *d; d += wcslen(d) + 1) {
        if (GetDriveTypeW(d) != DRIVE_FIXED) continue;
        std::wstring r = d;
        v.push_back(r + L"Program\\HwPCVR Assistant\\steamVRDriver\\huaweiVR\\bin\\win64");
        v.push_back(r + L"Program Files\\HwPCVR Assistant\\steamVRDriver\\huaweiVR\\bin\\win64");
        v.push_back(r + L"Program Files (x86)\\HwPCVR Assistant\\steamVRDriver\\huaweiVR\\bin\\win64");
        v.push_back(r + L"Program\\HwPCVR Assistant\\pcCastScreen");
        v.push_back(r + L"Program Files\\HwPCVR Assistant\\pcCastScreen");
        v.push_back(r + L"Program Files (x86)\\HwPCVR Assistant\\pcCastScreen");
        v.push_back(r + L"Program Files\\HwVRGlassLite\\steamVRDriver\\huaweiVR\\bin\\win64");
        v.push_back(r + L"Program\\HwVRGlassLite\\steamVRDriver\\huaweiVR\\bin\\win64");
    }
    return v;
}

static bool ContainsCaseInsensitiveW(const wchar_t* hay, const wchar_t* needle) {
    if (!hay || !needle || !*needle) return false;
    size_t nlen = wcslen(needle);
    for (const wchar_t* p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && towlower(p[i]) == towlower(needle[i])) i++;
        if (i == nlen) return true;
    }
    return false;
}

static inline uint32_t ReadU32(const uint8_t* p, size_t off) {
    uint32_t v = 0; memcpy(&v, p + off, sizeof(v)); return v;
}
static inline uint64_t ReadU64(const uint8_t* p, size_t off) {
    uint64_t v = 0; memcpy(&v, p + off, sizeof(v)); return v;
}
static inline float ReadF32(const uint8_t* p, size_t off) {
    float v = 0.0f; memcpy(&v, p + off, sizeof(v)); return v;
}
static inline bool Finite3(float a, float b, float c) {
    return isfinite(a) && isfinite(b) && isfinite(c);
}
static inline bool Finite4(float a, float b, float c, float d) {
    return isfinite(a) && isfinite(b) && isfinite(c) && isfinite(d);
}

} // namespace

// ---------------------------------------------------------------- Dm6Dof 实现
Dm6Dof::Dm6Dof() {
    InitializeCriticalSection(&apiCs_);
    EnsureTapCs();
    EnsurePatchCs();
    EnsureVr6InitCs();
}

Dm6Dof::~Dm6Dof() {
    Stop();
    DeleteCriticalSection(&apiCs_);
}

bool Dm6Dof::HasHardware() {
    const wchar_t* enums[2] = { L"USB", L"HID" };
    for (int e = 0; e < 2; e++) {
        HDEVINFO devs = SetupDiGetClassDevsW(NULL, enums[e], NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
        if (devs == INVALID_HANDLE_VALUE) continue;
        SP_DEVINFO_DATA info;
        info.cbSize = sizeof(info);
        bool found = false;
        for (DWORD i = 0; SetupDiEnumDeviceInfo(devs, i, &info); i++) {
            wchar_t id[512] = {0};
            if (SetupDiGetDeviceInstanceIdW(devs, &info, id, 512, NULL)) {
                if (ContainsCaseInsensitiveW(id, L"vid_12d1") &&
                    ContainsCaseInsensitiveW(id, L"pid_3a09")) {
                    found = true;
                    break;
                }
            }
        }
        SetupDiDestroyDeviceInfoList(devs);
        if (found) return true;
    }
    return false;
}

bool Dm6Dof::OwnsCamera() const {
    Dm6DofState s = State();
    if (s == DM_6DOF_STARTING) return true;
    if (s != DM_6DOF_RUNNING)  return false;
    // 保护：若 VR6DOF.dll 就绪超 4 秒仍未收到任何 BufferCB 帧（例如未成功打开 UVC 摄像头），
    // 放弃 UVC 独占声明，允许 DmCam 回退直连 DirectShow 透视，避免透视永久黑屏
    if (tapFrames_ == 0 && runningSinceMs_ > 0) {
        uint64_t now = GetTickCount64();
        if (now > runningSinceMs_ && (now - runningSinceMs_) > 4000) {
            return false;
        }
    }
    return true;
}

void Dm6Dof::SetFrameTapCallback(DmRawFrameTapFn fn, void* user) {
    EnsureTapCs();
    EnterCriticalSection(&g_tapCs);
    g_tapFn = fn;
    g_tapUser = user;
    LeaveCriticalSection(&g_tapCs);
}

bool Dm6Dof::InstallBufferCBTap(HMODULE mod) {
    if (tapInstalled_ || !mod) return tapInstalled_;
    void** vt = FindRttiVtableX64(mod, ".?AVSampleGrabberCallback@CCameraDS@@");
    if (!vt) {
        DmLog("6DoF 帧分流：未定位到 SampleGrabberCallback vtable（透视共存将不可用）");
        return false;
    }
    void** slot = &vt[4]; // ISampleGrabberCB::BufferCB
    if (*slot == (void*)&HookedBufferCB) {
        g_tapCounterPtr = &tapFrames_;
        tapInstalled_ = true;
        return true;
    }
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
        DmLog("6DoF 帧分流：VirtualProtect 失败 err=%lu", (unsigned long)GetLastError());
        return false;
    }
    g_origBufCB = (PFN_BufferCB)(*slot);
    g_bufCbSlot = slot;
    g_tapCounterPtr = &tapFrames_;
    *slot = (void*)&HookedBufferCB;
    DWORD dummy = 0;
    VirtualProtect(slot, sizeof(void*), oldProt, &dummy);
    tapInstalled_ = true;
    DmLog("6DoF 帧分流：已挂钩 SampleGrabberCallback::BufferCB（vtable=%p orig=%p）", (void*)vt, (void*)g_origBufCB);
    return true;
}

void Dm6Dof::UninstallBufferCBTap() {
    if (!tapInstalled_) return;
    if (g_bufCbSlot && g_origBufCB) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(g_bufCbSlot, &mbi, sizeof(mbi)) == sizeof(mbi) &&
            mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            DWORD oldProt = 0;
            if (VirtualProtect(g_bufCbSlot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                *g_bufCbSlot = (void*)g_origBufCB;
                DWORD dummy = 0;
                VirtualProtect(g_bufCbSlot, sizeof(void*), oldProt, &dummy);
            }
        }
    }
    g_bufCbSlot = NULL;
    g_origBufCB = NULL;
    g_tapCounterPtr = NULL;
    tapInstalled_ = false;
}

bool Dm6Dof::InstallInitGuard(void** vt) {
    if (initGuardInst_ || !vt || !vt[0] || !vt[1]) return initGuardInst_;
    if (vt[0] == (void*)&GuardedVr6Init) {
        initGuardInst_ = true;
        return true;
    }
    DWORD oldProt = 0;
    if (!VirtualProtect(&vt[0], sizeof(void*) * 2, PAGE_READWRITE, &oldProt)) {
        DmLog("6DoF：安装 Init/DeInit 串行守卫失败 err=%lu", (unsigned long)GetLastError());
        return false;
    }
    g_origVr6Init   = (PFN_Vr6Init)vt[0];
    g_origVr6DeInit = (PFN_Vr6DeInit)vt[1];
    g_vr6InitSlot   = &vt[0];
    g_vr6DeInitSlot = &vt[1];
    vt[0] = (void*)&GuardedVr6Init;
    vt[1] = (void*)&GuardedVr6DeInit;
    DWORD dummy = 0;
    VirtualProtect(&vt[0], sizeof(void*) * 2, oldProt, &dummy);
    initGuardInst_ = true;
    return true;
}

void Dm6Dof::UninstallInitGuard() {
    if (!initGuardInst_) return;
    EnsureVr6InitCs();
    EnterCriticalSection(&g_vr6InitCs);
    if (g_vr6InitSlot && g_origVr6Init) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(g_vr6InitSlot, &mbi, sizeof(mbi)) == sizeof(mbi) &&
            mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            DWORD oldProt = 0;
            if (VirtualProtect(g_vr6InitSlot, sizeof(void*) * 2, PAGE_READWRITE, &oldProt)) {
                *g_vr6InitSlot = (void*)g_origVr6Init;
                if (g_vr6DeInitSlot && g_origVr6DeInit) *g_vr6DeInitSlot = (void*)g_origVr6DeInit;
                DWORD dummy = 0;
                VirtualProtect(g_vr6InitSlot, sizeof(void*) * 2, oldProt, &dummy);
            }
        }
    }
    g_vr6InitSlot   = NULL;
    g_vr6DeInitSlot = NULL;
    g_origVr6Init   = NULL;
    g_origVr6DeInit = NULL;
    initGuardInst_  = false;
    LeaveCriticalSection(&g_vr6InitCs);
}

bool Dm6Dof::Start(bool enableFrameTap) {
    Dm6DofState cur = State();
    if (cur == DM_6DOF_STARTING || cur == DM_6DOF_RUNNING) return true;

    // 清理上一次失败残留的线程/事件句柄
    if (workerThread_) {
        WaitForSingleObject(workerThread_, 2000);
        CloseHandle(workerThread_);
        workerThread_ = NULL;
    }
    if (stopEvt_) {
        CloseHandle(stopEvt_);
        stopEvt_ = NULL;
    }

    // 1) 同步硬件存在性预检：未连接 VID_12D1&PID_3A09 套件时零延迟直接回退 3DoF
    if (!HasHardware()) {
        lastErr_ = "未检测到 6DoF 套件硬件（VID_12D1&PID_3A09），自动使用 3DoF";
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        DmLog("6DoF：%s", lastErr_.c_str());
        return false;
    }

    // 2) 同步探测 VR6DOF.dll 路径
    dllDir_.clear();
    std::vector<std::wstring> cands = BuildVr6DofCandidates();
    for (size_t i = 0; i < cands.size(); i++) {
        std::wstring probe = cands[i] + L"\\VR6DOF.dll";
        if (GetFileAttributesW(probe.c_str()) != INVALID_FILE_ATTRIBUTES) {
            dllDir_ = cands[i];
            break;
        }
    }
    if (dllDir_.empty()) {
        lastErr_ = "未找到 VR6DOF.dll（将使用 3DoF 回退）";
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        DmLog("6DoF：%s", lastErr_.c_str());
        return false;
    }

    // 3) 同步预加载 VR6DOF.dll（不修改全局 SetDllDirectoryW/SetCurrentDirectoryW，避免与 Hmd.dll 竞态），
    //    并在启动任何 Init() 之前立刻装好 IAT 防护 + BufferCB 帧分流 + Init/DeInit 串行守卫！
    //    这样即使紧随其后的 Hmd.dll::createHmdDriver() 调用 VR6DOF.dll::Init()，也会被安全串行化且不漏首帧。
    std::wstring dllPath = dllDir_ + L"\\VR6DOF.dll";
    HMODULE hMod = LoadLibraryExW(dllPath.c_str(), NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!hMod) {
        DWORD err = GetLastError();
        char b[128];
        sprintf(b, "加载 VR6DOF.dll 失败 (err=%lu)", (unsigned long)err);
        lastErr_ = b;
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        DmLog("6DoF：%s", lastErr_.c_str());
        return false;
    }

    AcquireVeh();
    int nPatched = PatchModuleIatInvalidParam(hMod);
    {
        const wchar_t* deps[] = { L"arvr_slam.dll", L"HandlerDLL.dll" };
        for (int i = 0; i < 2; i++) {
            HMODULE hm = GetModuleHandleW(deps[i]);
            if (hm) nPatched += PatchModuleIatInvalidParam(hm);
        }
    }

    PFN_GetHwSlamClient getClient = (PFN_GetHwSlamClient)(void*)GetProcAddress(hMod, "GetHwSlamClient");
    if (!getClient) {
        lastErr_ = "VR6DOF.dll 缺少导出 GetHwSlamClient";
        DmLog("6DoF：%s", lastErr_.c_str());
        RestoreAllSafeIatPatches();
        FreeLibrary(hMod);
        ReleaseVeh();
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        return false;
    }

    enableTap_ = enableFrameTap;
    tapFrames_ = 0;
    runningSinceMs_ = 0;
    pollCount_ = 0;
    lastLoggedFlags_ = 0xFFFFFFFFu;
    lastLoggedCtrl_ = 0xFFFFFFFFu;
    lastPollLogMs_ = 0;
    everGotValidPose_ = false;
    warnedNoTapFrames_ = false;
    lastErr_.clear();
    InterlockedExchange(&stopping_, 0);
    InterlockedExchange(&g_6dofFaulted, 0);

    if (enableTap_) {
        InstallBufferCBTap(hMod);
    }

    void*  volatile cli = NULL;
    void** volatile vt  = NULL;
    volatile bool   getClientTrapped = false;
    volatile int    nPatchedSaved = nPatched;
    tls_lastExcCode = 0;
    if (setjmp(tls_guardJmp) == 0) {
        tls_guardActive = true;
        void* c = getClient();
        cli = c;
        if (c) vt = *(void***)c;
        tls_guardActive = false;
    } else {
        tls_guardActive = false;
        getClientTrapped = true;
    }

    if (getClientTrapped || !cli || !vt || !vt[0] || !vt[1] || !vt[2]) {
        lastErr_ = getClientTrapped ? "GetHwSlamClient 触发异常" : "GetHwSlamClient 返回空对象或无效 vtable";
        DmLog("6DoF：%s", lastErr_.c_str());
        UninstallBufferCBTap();
        if (!getClientTrapped) {
            RestoreAllSafeIatPatches();
            FreeLibrary(hMod);
        }
        ReleaseVeh();
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        return false;
    }

    void*  cliLocal = (void*)cli;
    void** vtLocal  = (void**)vt;
    InstallInitGuard(vtLocal);

    EnterCriticalSection(&apiCs_);
    dll_    = hMod;
    client_ = cliLocal;
    vtable_ = vtLocal;
    LeaveCriticalSection(&apiCs_);

    DmLog("6DoF：已预加载 VR6DOF.dll（base=%p，IAT 防护槽位=%d，tap=%d，Init 串行守卫=%d）",
          (void*)hMod, (int)nPatchedSaved, tapInstalled_ ? 1 : 0, initGuardInst_ ? 1 : 0);

    stopEvt_ = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!stopEvt_) {
        lastErr_ = "创建 6DoF 停止事件失败";
        DmLog("6DoF：%s", lastErr_.c_str());
        UninstallInitGuard();
        UninstallBufferCBTap();
        RestoreAllSafeIatPatches();
        FreeLibrary(hMod);
        ReleaseVeh();
        EnterCriticalSection(&apiCs_);
        dll_ = NULL; client_ = NULL; vtable_ = NULL;
        LeaveCriticalSection(&apiCs_);
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        return false;
    }

    InterlockedExchange(&state_, DM_6DOF_STARTING);
    workerThread_ = CreateThread(NULL, 0, WorkerThreadEntry, this, 0, NULL);
    if (!workerThread_) {
        lastErr_ = "创建 6DoF 工作线程失败";
        DmLog("6DoF：%s", lastErr_.c_str());
        CloseHandle(stopEvt_);
        stopEvt_ = NULL;
        UninstallInitGuard();
        UninstallBufferCBTap();
        RestoreAllSafeIatPatches();
        FreeLibrary(hMod);
        ReleaseVeh();
        EnterCriticalSection(&apiCs_);
        dll_ = NULL; client_ = NULL; vtable_ = NULL;
        LeaveCriticalSection(&apiCs_);
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        return false;
    }

    DmLog("6DoF：已在持久化 STA 工作线程启动 VR6DOF.dll 初始化（目录=%ls）", dllDir_.c_str());
    return true;
}

DWORD WINAPI Dm6Dof::WorkerThreadEntry(LPVOID param) {
    ((Dm6Dof*)param)->WorkerThreadMain();
    return 0;
}

void Dm6Dof::WorkerThreadMain() {
    // DirectShow（CCameraDS::OpenCamera）依赖 STA COM 公寓存活且持续泵消息：
    // 绝不可在 Init() 返回后立即 CoUninitialize() 并退出线程，否则 DirectShow FilterGraph 失效导致 0 帧！
    HRESULT hrCo = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool coInit = SUCCEEDED(hrCo);

    EnterCriticalSection(&apiCs_);
    HMODULE hMod = dll_;
    void*   cli  = client_;
    void**  vt   = vtable_;
    LeaveCriticalSection(&apiCs_);

    if (!hMod || !cli || !vt || !vt[0]) {
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        if (coInit) CoUninitialize();
        return;
    }

    int initRc = -1;
    bool trapped = false;
    tls_lastExcCode = 0;
    if (setjmp(tls_guardJmp) == 0) {
        tls_guardActive = true;
        PFN_Vr6Init fnInit = (PFN_Vr6Init)vt[0]; // 经由 GuardedVr6Init 串行化
        initRc = fnInit(cli);
        tls_guardActive = false;
    } else {
        tls_guardActive = false;
        ReleaseInitCsIfHeldOnTrap();
        trapped = true;
    }

    // Init() 期间若动态加载了 arvr_slam.dll / HandlerDLL.dll，补齐 IAT 防护
    {
        const wchar_t* deps[] = { L"arvr_slam.dll", L"HandlerDLL.dll" };
        for (int i = 0; i < 2; i++) {
            HMODULE hm = GetModuleHandleW(deps[i]);
            if (hm) PatchModuleIatInvalidParam(hm);
        }
    }

    if (trapped || InterlockedCompareExchange(&g_6dofFaulted, 0, 0) != 0) {
        char b[128];
        sprintf(b, "VR6DOF.dll Init 触发异常 (code=0x%08lX)，已安全回退 3DoF", (unsigned long)tls_lastExcCode);
        lastErr_ = b;
        DmLog("6DoF：%s", lastErr_.c_str());
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        if (coInit) CoUninitialize();
        return;
    }

    if (initRc < 0) {
        char b[128];
        sprintf(b, "VR6DOF.dll Init 返回失败 (rc=%d)，将自动回退 3DoF", initRc);
        lastErr_ = b;
        DmLog("6DoF：%s", lastErr_.c_str());
        SetFrameTapCallback(NULL, NULL);
        UninstallBufferCBTap();
        UninstallInitGuard();
        EnterCriticalSection(&apiCs_);
        HMODULE modToFree = dll_;
        dll_ = NULL; client_ = NULL; vtable_ = NULL;
        LeaveCriticalSection(&apiCs_);
        if (modToFree) {
            RestoreAllSafeIatPatches();
            FreeLibrary(modToFree);
            ReleaseVeh();
        }
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        if (coInit) CoUninitialize();
        return;
    }

    if (!InterlockedCompareExchange(&stopping_, 0, 0)) {
        runningSinceMs_ = GetTickCount64();
        InterlockedExchange(&state_, DM_6DOF_RUNNING);
        DmLog("6DoF：VR6DOF.dll 就绪（client=%p vtable=%p tap=%d initTid=%lu workerTid=%lu）",
              cli, (void*)vt, tapInstalled_ ? 1 : 0,
              (unsigned long)g_vr6InitThreadId, (unsigned long)GetCurrentThreadId());

        // 保持 STA 公寓存活并泵消息，直到 Stop() 触发 stopEvt_
        while (!InterlockedCompareExchange(&stopping_, 0, 0)) {
            DWORD w = MsgWaitForMultipleObjects(1, &stopEvt_, FALSE, 250, QS_ALLINPUT);
            if (w == WAIT_OBJECT_0) break;
            if (w == WAIT_OBJECT_0 + 1) {
                MSG msg;
                while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
        }
    } else {
        DmLog("6DoF：初始化完成时收到停止信号，立即在同线程释放");
    }

    // 若本 STA 线程是执行原始 Init() 的线程，必须在本线程内执行 DeInit()（避免跨线程释放 DirectShow COM）
    if (g_vr6InitThreadId == GetCurrentThreadId() &&
        g_vr6Inited && cli && vt && vt[1] &&
        InterlockedCompareExchange(&g_6dofFaulted, 0, 0) == 0) {
        if (setjmp(tls_guardJmp) == 0) {
            tls_guardActive = true;
            ((PFN_Vr6DeInit)vt[1])(cli);
            tls_guardActive = false;
        } else {
            tls_guardActive = false;
            ReleaseInitCsIfHeldOnTrap();
            DmLog("6DoF：WorkerThread DeInit 触发异常，已安全忽略");
        }
    }

    if (coInit) CoUninitialize();
}

void Dm6Dof::Stop() {
    Dm6DofState s = State();
    if (s == DM_6DOF_STOPPED && !workerThread_ && !dll_ && !stopEvt_) return;

    // 先断开帧分流外部回调，防止 DeInit 期间向已停用的 DmCam 投递帧
    SetFrameTapCallback(NULL, NULL);
    InterlockedExchange(&stopping_, 1);
    if (stopEvt_) SetEvent(stopEvt_);

    if (workerThread_) {
        WaitForSingleObject(workerThread_, 5000);
        CloseHandle(workerThread_);
        workerThread_ = NULL;
    }
    if (stopEvt_) {
        CloseHandle(stopEvt_);
        stopEvt_ = NULL;
    }

    UninstallBufferCBTap();

    EnterCriticalSection(&apiCs_);
    HMODULE hMod = dll_;
    void*   cli  = client_;
    void**  vt   = vtable_;
    dll_ = NULL; client_ = NULL; vtable_ = NULL;
    LeaveCriticalSection(&apiCs_);

    // 若原始 Init() 是由外部（如主线程 Hmd.dll::createHmdDriver）执行的，此处在 Stop 线程补做 DeInit 释放 UVC
    bool faulted = (InterlockedCompareExchange(&g_6dofFaulted, 0, 0) != 0);
    if (!faulted && g_vr6Inited && cli && vt && vt[1]) {
        if (setjmp(tls_guardJmp) == 0) {
            tls_guardActive = true;
            ((PFN_Vr6DeInit)vt[1])(cli);
            tls_guardActive = false;
        } else {
            tls_guardActive = false;
            ReleaseInitCsIfHeldOnTrap();
            DmLog("6DoF：Stop DeInit 触发异常，已安全忽略");
        }
    }

    UninstallInitGuard();

    if (hMod) {
        // 若曾发生异常崩溃，保守保留模块映射以防 VR6DOF.dll 孤儿后台线程踩空页
        if (!faulted) {
            RestoreAllSafeIatPatches();
            FreeLibrary(hMod);
        }
        ReleaseVeh();
    }

    runningSinceMs_ = 0;
    InterlockedExchange(&state_, DM_6DOF_STOPPED);
    DmLog("6DoF：已停止并释放 VR6DOF.dll（分流帧数=%llu，轮询次数=%llu）",
          (unsigned long long)tapFrames_, (unsigned long long)pollCount_);
}

bool Dm6Dof::ParseRawBlock(const HwVr6DofRawBlock& blk, Dm6DofSample* out) {
    if (!out) return false;
    *out = Dm6DofSample{};
    const uint8_t* p = blk.bytes;

    // ---------------- HMD (bytes 0x00..0x37, 56B) ----------------
    uint32_t hmdFlags = ReadU32(p, 0x00);
    out->rawFlags   = hmdFlags;
    out->timestamp  = ReadU64(p, 0x08);
    out->frameIndex = ReadU64(p, 0x10);

    float qx = ReadF32(p, 0x18);
    float qy = ReadF32(p, 0x1C);
    float qz = ReadF32(p, 0x20);
    float qw = ReadF32(p, 0x24);
    float px = ReadF32(p, 0x28);
    float py = ReadF32(p, 0x2C);
    float pz = ReadF32(p, 0x30);

    // 逆向核验（VR6DOF.dll 0x2a34c/0x2a37d）：
    //   bit0 (0x01) = 6DoF 位姿有效；
    //   bit1 (0x02) = RoomSetupStatus（无安全边界数据时正常追踪也置 1，即 flags=0x03），并非重定位中！
    bool hmdFlagValid = (hmdFlags & 0x01u) != 0;
    out->relocalizing = !hmdFlagValid;

    if (hmdFlagValid && Finite4(qx, qy, qz, qw)) {
        float qn2 = qx * qx + qy * qy + qz * qz + qw * qw;
        if (qn2 > 0.25f && qn2 < 4.0f) {
            out->headRot = QNorm(Quat(qw, qx, qy, qz));
            out->headRotOk = true;
        }
    }
    if (out->headRotOk && Finite3(px, py, pz)) {
        // 合法空间限幅：排除未锁定/异常飞点（> 20m）
        float pLen2 = px * px + py * py + pz * pz;
        if (pLen2 < 400.0f) {
            out->headPos = Vec3(px, py, pz);
            out->headPosOk = true;
        }
    }

    // ---------------- Controllers (Left @ 0x38, Right @ 0xA8; 112B = 0x70 each) ----------------
    for (int hand = 0; hand < 2; hand++) {
        const size_t base = 0x38u + (size_t)hand * 0x70u;
        DmCtrlRawPose& c = out->ctrl[hand];

        uint32_t cFlags = ReadU32(p, base + 0x00);
        uint64_t rawBtn = ReadU64(p, base + 0x08);
        float joyX = ReadF32(p, base + 0x10);
        float joyY = ReadF32(p, base + 0x14);
        float trig = ReadF32(p, base + 0x18);
        float grip = ReadF32(p, base + 0x1C);
        uint8_t bat = p[base + 0x20];

        float cqx = ReadF32(p, base + 0x24);
        float cqy = ReadF32(p, base + 0x28);
        float cqz = ReadF32(p, base + 0x2C);
        float cqw = ReadF32(p, base + 0x30);
        float cpx = ReadF32(p, base + 0x34);
        float cpy = ReadF32(p, base + 0x38);
        float cpz = ReadF32(p, base + 0x3C);

        c.connected = (cFlags & 0x10u) != 0;
        if (!c.connected) continue;

        c.joyX    = isfinite(joyX) ? Clampf(joyX, -1.0f, 1.0f) : 0.0f;
        c.joyY    = isfinite(joyY) ? Clampf(joyY, -1.0f, 1.0f) : 0.0f;
        c.trigger = isfinite(trig) ? Clampf(trig,  0.0f, 1.0f) : 0.0f;
        c.grip    = isfinite(grip) ? Clampf(grip,  0.0f, 1.0f) : 0.0f;
        c.battery = (bat <= 100u) ? bat : 100u;

        // 归一化按键位掩码（核验自 VR6DOF.dll 0x29260 与 driver_huaweiVR.dll 0x13600）
        uint32_t normBtn = 0;
        if (hand == 1) {
            if (rawBtn & 0x0200ULL) normBtn |= DM_BTN_PRIMARY;    // Right A Click
            if (rawBtn & 0x0800ULL) normBtn |= DM_BTN_SECONDARY;  // Right B Click
            if (rawBtn & 0x0002ULL) normBtn |= DM_BTN_MENU;       // Right System/Menu
        } else {
            if (rawBtn & 0x2000ULL) normBtn |= DM_BTN_PRIMARY;    // Left X Click
            if (rawBtn & 0x8000ULL) normBtn |= DM_BTN_SECONDARY;  // Left Y Click
            if (rawBtn & 0x0001ULL) normBtn |= DM_BTN_MENU;       // Left Menu
        }
        if (rawBtn & (1ULL << 33)) normBtn |= DM_BTN_RECENTER;    // Home Recenter
        if (rawBtn & 0x0004ULL)    normBtn |= DM_BTN_GRIP;        // Grip Click
        if (rawBtn & (1ULL << 34)) normBtn |= DM_BTN_TRIGGER;     // Trigger Click
        if (rawBtn & ((1ULL << 27) | (1ULL << 28))) normBtn |= DM_BTN_JOY_CLICK;
        c.buttons = normBtn;

        bool cPoseFlag = (cFlags & 0x01u) != 0;
        if (cPoseFlag && Finite4(cqx, cqy, cqz, cqw) && Finite3(cpx, cpy, cpz)) {
            float cn2 = cqx * cqx + cqy * cqy + cqz * cqz + cqw * cqw;
            float cp2 = cpx * cpx + cpy * cpy + cpz * cpz;
            if (cn2 > 0.25f && cn2 < 4.0f && cp2 < 400.0f) {
                c.rot = QNorm(Quat(cqw, cqx, cqy, cqz));
                c.pos = Vec3(cpx, cpy, cpz);
                c.posValid = true;
            }
        }
    }
    return out->headRotOk || out->ctrl[0].connected || out->ctrl[1].connected;
}

bool Dm6Dof::Poll(Dm6DofSample* out) {
    if (!out || State() != DM_6DOF_RUNNING) return false;
    if (InterlockedCompareExchange(&g_6dofFaulted, 0, 0) != 0) {
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        return false;
    }

    EnterCriticalSection(&apiCs_);
    void*  cli = client_;
    void** vt  = vtable_;
    if (!cli || !vt || !vt[2]) {
        LeaveCriticalSection(&apiCs_);
        return false;
    }

    HwVr6DofRawBlock raw;
    ZeroMemory(&raw, sizeof(raw));
    bool trapped = false;
    tls_lastExcCode = 0;
    if (setjmp(tls_guardJmp) == 0) {
        tls_guardActive = true;
        PFN_Vr6GetTrackingInfo fnGet = (PFN_Vr6GetTrackingInfo)vt[2];
        fnGet(cli, &raw);
        tls_guardActive = false;
    } else {
        tls_guardActive = false;
        trapped = true;
    }
    LeaveCriticalSection(&apiCs_);

    if (trapped || InterlockedCompareExchange(&g_6dofFaulted, 0, 0) != 0) {
        DmLog("6DoF：GetTrackingInfo 触发异常 (code=0x%08lX)，降级回退 3DoF", (unsigned long)tls_lastExcCode);
        InterlockedExchange(&state_, DM_6DOF_FAILED);
        return false;
    }

    bool ok = ParseRawBlock(raw, out);
    pollCount_++;

    // 高信噪比日志：仅记录首帧、首次 6DoF 锁定、以及左右手柄连接状态变化（避免高频刷屏）
    uint64_t nowMs = GetTickCount64();
    uint32_t ctrlMask = (out->ctrl[0].connected ? 1u : 0u) | (out->ctrl[1].connected ? 2u : 0u);
    bool firstValid = (!everGotValidPose_ && out->headPosOk);
    if (firstValid) everGotValidPose_ = true;

    bool shouldLog = (pollCount_ == 1) || firstValid || (ctrlMask != lastLoggedCtrl_);
    if (shouldLog) {
        lastLoggedFlags_ = out->rawFlags;
        lastLoggedCtrl_  = ctrlMask;
        lastPollLogMs_   = nowMs;
        DmLog("6DoF 状态：ok=%d rotOk=%d posOk=%d ctrl=[L:%d R:%d] tap=%llu",
              ok ? 1 : 0, out->headRotOk ? 1 : 0, out->headPosOk ? 1 : 0,
              out->ctrl[0].connected ? 1 : 0, out->ctrl[1].connected ? 1 : 0,
              (unsigned long long)tapFrames_);
    }

    if (!warnedNoTapFrames_ && runningSinceMs_ > 0 && tapFrames_ == 0 &&
        nowMs > runningSinceMs_ && (nowMs - runningSinceMs_) > 4000) {
        warnedNoTapFrames_ = true;
        DmLog("6DoF 警告：VR6DOF.dll 就绪已超 4 秒仍未收到 BufferCB 摄像头帧（OwnsCamera 已自动放行透视直连回退）");
    }

    return ok;
}
