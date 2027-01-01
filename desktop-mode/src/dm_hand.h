// dm_hand.h —— 头手交互层（6DoF 手柄射线 / 头瞄+确认 / 曲面与倾斜屏精准求交 / 3D 激光与准星 / SendInput 派发）
#pragma once
#include <windows.h>
#include <stdint.h>
#include <math.h>
#include <vector>
#include "dm_math.h"
#include "dm_pose.h"
#include "dm_scene.h"
#include "dm_gfx.h"

enum DmHandMode : uint8_t {
    DM_HAND_DISABLED     = 0,
    DM_HAND_CONTROLLER   = 1,  // 6DoF 套件手柄射线（主/副手）
    DM_HAND_HEAD_GAZE    = 2,  // 头手交互（头瞄光标 + 手势捏合）
    DM_HAND_CF20         = 3,  // 3DoF 蓝牙手柄射线（华为 CF20）
};

enum DmInteractState : uint8_t {
    DM_IS_IDLE     = 0,
    DM_IS_HOVER    = 1,  // 射线命中虚拟屏幕/HUD
    DM_IS_PRESSED  = 2,  // 主按键/捏合按下（左键）
    DM_IS_DRAGGING = 3,  // 按住拖拽（拖动窗口/滚动）
    DM_IS_GRABBING = 4,  // 握持键拖拽目标虚拟屏（空间重定位）
};

struct DmRay {
    Vec3 origin;
    Vec3 dir;            // 单位方向向量（世界系）
    bool valid = false;
};

struct DmScreenGeom {
    int        capSlot         = 0;     // 对应 g_caps[] 槽位
    DmSettings st{};                    // 该屏有效配置（含 distance/scale/curvature）
    DmPose     cylPose{};               // 共享圆柱基准位姿
    float      aspect          = 16.0f / 9.0f;
    float      arcOffsetMeters = 0.0f;
    float      totalHalfW      = 0.0f;
    float      yOffsetMeters   = 0.0f;
    bool       tiltVert        = false; // 上下屏刚体俯仰（与 DmBuildScreenMesh 完全一致）
    RECT       winRect         = {0, 0, 0, 0};
};

struct DmScreenHit {
    bool  hit         = false;
    int   screenIdx   = -1; // 命中的虚拟屏索引（对应 DmScreenGeom::capSlot）
    int   geomIdx     = -1; // 命中的 DmScreenGeom 数组索引
    float u           = 0.5f;
    float v           = 0.5f;
    float dist        = 0.0f;
    Vec3  worldPos;
    Vec3  worldNormal;      // 命中点曲面法线（朝向观察者）
};

struct DmHandAction {
    bool  moveCursor  = false;
    int   screenIdx   = -1;
    float cursorU     = 0.5f;
    float cursorV     = 0.5f;
    bool  leftDown    = false;
    bool  leftUp      = false;
    bool  rightDown   = false;
    bool  rightUp     = false;
    float scrollDelta = 0.0f;  // 摇杆 Y 滚动增量（正=向上滚，负=向下滚）
    bool  grabActive  = false; // 空间抓屏（Grip 按住相当于 Ctrl+Alt：移屏 + 摇杆调距离/大小）
    int   grabScreen  = -1;    // 抓屏锁定开始时命中的 screenIdx
    Vec3  grabDeltaPos;
    Quat  grabDeltaRot;
    float grabJoyX    = 0.0f;  // Grip 按住时的摇杆 X（左右推改变屏幕大小）
    float grabJoyY    = 0.0f;  // Grip 按住时的摇杆 Y（前后推改变屏幕距离）
};

class DmHandInteractor {
public:
    void SetMode(DmHandMode mode) {
        if (mode_ != mode) {
            mode_ = mode;
            ResetState();
        }
    }
    void SetDominantHand(int hand) { domHand_ = hand & 1; }
    DmInteractState State() const { return state_; }
    DmHandMode      Mode()  const { return mode_; }
    int             DominantHand() const { return domHand_; }
    void            ResetState();

    // 根据当前头姿 + 双手手柄位姿生成世界系交互射线（同时返回实际激活的手柄索引，-1=头瞄）
    DmRay BuildRay(const DmHeadPose& head, const DmCtrlRawPose ctrls[2], int* outActiveHand = NULL) const;
    // 兼容单手柄重载
    DmRay BuildRay(const DmHeadPose& head, const DmCtrlRawPose& ctrl) const {
        DmCtrlRawPose pair[2];
        pair[domHand_ & 1] = ctrl;
        return BuildRay(head, pair, NULL);
    }

    // 喂入射线-虚拟屏求交结果，产出键鼠与空间抓屏动作（内置 2D One-Euro 防抖 + 静止死区 + 点击防飘移锁定）
    // extConfirm/extRight 供头瞄模式接入确认键（手势捏合或 Ctrl+Alt+Space/Enter）
    DmHandAction Update(const DmHeadPose& head,
                        const DmCtrlRawPose& ctrl,
                        const DmScreenHit& hit,
                        float dtSec,
                        bool extConfirmDown = false,
                        bool extRightDown = false);

private:
    struct OneEuro1D {
        bool  init = false;
        float xPrev = 0.0f;
        float dxPrev = 0.0f;
        void Reset() { init = false; xPrev = 0.0f; dxPrev = 0.0f; }
        float Filter(float x, float dt, float minCutoff, float beta, float dCutoff) {
            if (!init || dt <= 1e-5f) { init = true; xPrev = x; dxPrev = 0.0f; return x; }
            auto alpha = [&](float cutoff) {
                float tau = 1.0f / (2.0f * 3.14159265f * cutoff);
                return 1.0f / (1.0f + tau / dt);
            };
            float dx = (x - xPrev) / dt;
            float aD = alpha(dCutoff);
            float dxHat = dxPrev + aD * (dx - dxPrev);
            float cutoff = minCutoff + beta * fabsf(dxHat);
            float aX = alpha(cutoff);
            float xHat = xPrev + aX * (x - xPrev);
            xPrev = xHat;
            dxPrev = dxHat;
            return xHat;
        }
    };

    DmHandMode      mode_        = DM_HAND_DISABLED;
    DmInteractState state_       = DM_IS_IDLE;
    int             domHand_     = 1;
    bool            prevTrig_    = false;
    bool            prevGrip_    = false;
    bool            prevRight_   = false;
    bool            hasLastUv_   = false;
    int             lastScreen_  = -1;
    float           lastU_       = 0.5f;
    float           lastV_       = 0.5f;
    OneEuro1D       filtU_{};
    OneEuro1D       filtV_{};
    float           pressSec_    = 0.0f;
    float           pressU_      = 0.0f;
    float           pressV_      = 0.0f;
    bool            clickLocked_   = false;
    float           scrollVel_     = 0.0f;
    float           scrollHoldSec_ = 0.0f;
    int             grabScreen_    = -1;
    Vec3            grabRefPos_{};
    Quat            grabRefRot_{};
};

// ---------------- 射线-曲面/倾斜屏精确求交 ----------------
DmScreenHit DmRaycastScreens(const DmRay& ray, const DmScreenGeom* geoms, int count);

// ---------------- 3D 激光射线与准星网格生成 ----------------
// 生成面向当前眼睛的 3D 激光束丝带网格（世界坐标）
void DmBuildLaserBeam(const Vec3& start, const Vec3& end, const Vec3& eyePos,
                      float radiusStart, float radiusEnd, std::vector<DmVert>* out);

// 生成贴合曲面法线的 3D 环形准星与中心点（世界坐标）
void DmBuildReticle(const Vec3& pos, const Vec3& normal, float innerR, float outerR,
                    std::vector<DmVert>* outRing, std::vector<DmVert>* outDot = NULL);

// 生成贴合曲面法线的「小白点 + 双层柔和阴影」准星（供头瞄模式使用）
void DmBuildDotWithShadow(const Vec3& pos, const Vec3& normal, float dotR,
                          std::vector<DmVert>* outShadowOuter,
                          std::vector<DmVert>* outShadowInner,
                          std::vector<DmVert>* outDot);

// 生成 21 关键点 3D 手部骨架（骨骼丝带 + 关节点球面圆盘，面向当前眼睛）
void DmBuildHandSkeleton(const Vec3 joints[21], const Vec3& eyePos,
                         std::vector<DmVert>* outBones,
                         std::vector<DmVert>* outJoints,
                         std::vector<DmVert>* outTips = NULL);

// ---------------- Windows SendInput 键鼠派发 ----------------
class DmHandInputDispatcher {
public:
    DmHandInputDispatcher();
    ~DmHandInputDispatcher();
    void Reset();
    // 确保退出或切换模式时释放可能仍按住的鼠标按键
    void ReleaseHeldButtons();
    // 将 DmHandAction 转为 Windows SendInput（严格限制在目标显示器矩形内，避开眼镜屏）
    void Dispatch(const DmHandAction& act,
                  const DmScreenGeom* geoms, int geomCount,
                  const RECT& glassesRect, bool glassesRectValid);

private:
    static DWORD WINAPI WheelThreadEntry(LPVOID param);
    void WheelThreadLoop();
    void EnsureWheelThread();
    void StopWheelThread();

    bool             leftHeld_    = false;
    bool             rightHeld_   = false;
    LONG             lastAbsX_    = -1;
    LONG             lastAbsY_    = -1;

    CRITICAL_SECTION wheelCs_{};
    bool             wheelCsInit_ = false;
    HANDLE           wheelThread_ = NULL;
    HANDLE           wheelEvent_  = NULL;
    volatile LONG    wheelStop_   = 0;
    float            wheelPending_= 0.0f;
};
