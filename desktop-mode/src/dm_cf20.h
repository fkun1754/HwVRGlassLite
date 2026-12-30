// dm_cf20.h —— 华为 CF20 3DoF 蓝牙手柄原生 C++ 驱动（WinRT 主动 BLE 扫描免配对直连 + Win32 BluetoothApis 兜底）
// 协议（已与开源 CF20-Controller 及官方蓝牙协议核验）：
//   GATT Service UUID : 622f5b2a-60da-4484-929a-69e3a9140258
//   GATT Notify  UUID : ffb4a651-c224-420b-a134-13d3aba313fb
//   20 字节通知帧     : [0] 0xC0|buttons(6bit), [1..8] >4h 四元数(w,x,y,z), [9..11] acc, [12..14] gyro, [15..16] touch(x,y), [17] battery
// 连接方式：
//   1) 优先通过 combase.dll 动态加载 WinRT BLE AdvertisementWatcher（Active 扫描）直接发现未配对的 CF20 广播，
//      调用 BluetoothLEDevice::FromBluetoothAddressAsync 免配对直连并订阅 GATT Notify；
//   2) 若系统不支持 WinRT BLE，自动回退到 SetupAPI + BluetoothApis.dll（需先在 Windows 蓝牙设置中配对）。
#pragma once
#include <windows.h>
#include <stdint.h>
#include <string>
#include <vector>
#include "dm_math.h"
#include "dm_pose.h"
#include "dm_6dof.h"

// 扫描到的周边 BLE 设备快照（供手动配对 / 目标 MAC 绑定 UI 展示）
struct DmCf20BleDev {
    uint64_t    addr        = 0;
    std::string macStr;
    std::string name;
    int16_t     rssi        = -127;
    bool        hasCf20Uuid = false;
    uint64_t    lastSeenMs  = 0;
};

// CF20 原始按键位（pkt[0] & 0x3F）
enum DmCf20RawButtons : uint8_t {
    DM_CF20_BTN_TRIGGER  = 0x01u,
    DM_CF20_BTN_PAD      = 0x02u,
    DM_CF20_BTN_VOL_DOWN = 0x04u,
    DM_CF20_BTN_VOL_UP   = 0x08u,
    DM_CF20_BTN_HOME     = 0x10u,
    DM_CF20_BTN_BACK     = 0x20u,
};

class DmCf20 {
public:
    DmCf20();
    ~DmCf20();

    // 启动后台 BLE 自动扫描/直连线程（零外部依赖，不阻塞主线程）
    bool Start();
    void Stop();

    // 是否已建立 GATT 订阅并在近期收到有效数据帧
    bool IsConnected() const;

    // 以当前头显水平朝向（yaw）与当前手柄姿态作为正前方基准
    void Recenter(const Quat& headRot);
    void Recenter();

    // 可选：设置左右手肘部模型（默认右手 true）
    void SetRightHand(bool rightHand) { rightHand_ = rightHand; }

    // 轮询最新 CF20 状态并填充 DmCtrlRawPose（供 DmHandInteractor 直接驱动激光射线/点击/滚轮）
    // 返回 true 表示手柄在线且数据有效；outVolUp/outVolDown 可选输出音量键当前按下状态
    bool Poll(const DmHeadPose& head,
              DmCtrlRawPose* outCtrl,
              bool* outVolUp = NULL,
              bool* outVolDown = NULL);

    // 供内部 BLE 通知回调调用（线程安全）
    void OnPacket(const uint8_t* data, size_t len);

    // 供内部 WinRT 广播回调上报候选 CF20 MAC（线程安全）
    void OnAdvCandidate(uint64_t btAddr, int16_t rssi, const char* nameUtf8, bool matchedByUuid);

    // 供内部 WinRT 广播回调缓存全部周边 BLE 设备并匹配目标 MAC / CF20（线程安全）
    void OnAdvSeen(uint64_t btAddr, int16_t rssi, const char* nameUtf8, bool hasCf20Uuid, bool nameIsCf20);

    // 获取最近 15s 内发现的全部 BLE 设备（按 hasCf20Uuid 降序、rssi 降序，最多 32 台）
    void GetDiscoveredDevices(std::vector<DmCf20BleDev>* out) const;

    // 将当前 BLE 扫描快照写入 INI（[scan] count / devN_mac / devN_name / devN_rssi / devN_cf20）
    bool WriteScanReportIni(const std::wstring& iniPath) const;

    // 显式指定目标 CF20 MAC（支持 "AA:BB:CC:DD:EE:FF" 或 "AABBCCDDEEFF"，空串清除绑定恢复自动发现）
    void SetTargetMac(const std::string& macHex);

    // 查询当前已连接手柄 MAC（未连接返回空串）与电量（0..100，未连接返回 0）
    std::string ConnectedMac() const;
    uint8_t     Battery() const;

    // 读取最近一帧 CF20 原始按键位与触摸板坐标（供 SteamVR 虚拟 Vive Wand 使用）
    bool GetRawTouchAndButtons(uint8_t* outButtons, uint8_t* outTx, uint8_t* outTy, bool* outTouching) const {
        EnterCriticalSection(&cs_);
        bool ok = (raw_.lastPktMs != 0 && (GetTickCount64() - raw_.lastPktMs) < 3000);
        if (outButtons)  *outButtons  = raw_.rawButtons;
        if (outTx)       *outTx       = raw_.touchX;
        if (outTy)       *outTy       = raw_.touchY;
        if (outTouching) *outTouching = raw_.touching;
        LeaveCriticalSection(&cs_);
        return ok;
    }

private:
    struct RawState {
        Quat     rawQuat;             // CF20 原始四元数（已归一化）
        bool     quatValid  = false;
        uint8_t  rawButtons = 0;      // pkt[0] & 0x3F
        uint8_t  touchX     = 0;      // pkt[15]
        uint8_t  touchY     = 0;      // pkt[16]
        bool     touching   = false;
        uint8_t  battery    = 100;    // pkt[17]（若为 1..100）
        uint64_t lastPktMs  = 0;      // GetTickCount64()
        uint32_t pktCount   = 0;
    };

    mutable CRITICAL_SECTION cs_;
    HANDLE                   thread_      = NULL;
    HANDLE                   stopEvt_     = NULL;
    HANDLE                   foundEvt_    = NULL;
    volatile LONG            running_     = 0;
    volatile LONG            gattActive_  = 0;

    uint64_t                 candAddr_       = 0;    // 最新发现的候选 CF20 BLE 地址
    uint64_t                 knownAddr_      = 0;    // 上次成功连接过的 CF20 BLE 地址
    uint64_t                 targetAddr_     = 0;    // 用户手动绑定的目标 MAC（0 = 自动发现）
    uint64_t                 connectedAddr_  = 0;    // 当前已连接手柄的 MAC
    int16_t                  candRssi_       = -127;
    bool                     forceReconnect_ = false;
    std::vector<DmCf20BleDev> seenDevs_;             // 最近 15s 缓存的周边 BLE 广播设备

    RawState                 raw_{};
    Quat                     originQuat_{};       // CF20 原始系下的归零参考
    bool                     hasOrigin_   = false;
    float                    recenterYaw_ = 0.0f; // 归零时的头显水平 yaw（rad）
    bool                     rightHand_      = true;
    bool                     prevHomeBtn_    = false;
    bool                     prevTouching_   = false;
    float                    prevTouchY_     = 0.0f;
    float                    smoothScrollY_  = 0.0f;
    uint32_t                 prevPktCount_   = 0;
    int                      noMovePkts_     = 0;

    static DWORD WINAPI ThreadEntry(LPVOID param);
    void ThreadMain();
    bool RunWinRtLoop();
    void RunWin32PairedLoop();
};
