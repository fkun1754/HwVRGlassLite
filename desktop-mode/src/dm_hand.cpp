// dm_hand.cpp —— 头手交互核心实现：曲面/倾斜屏解析求交、3D 激光与准星、Windows SendInput 派发
#include "dm_hand.h"
#include <math.h>
#include <string.h>

static const float kHandPi = 3.14159265358979323846f;

static inline Vec3 Cross(const Vec3& a, const Vec3& b) {
    return Vec3(a.y * b.z - a.z * b.y,
                a.z * b.x - a.x * b.z,
                a.x * b.y - a.y * b.x);
}

static inline float Dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

// ---------------------------------------------------------------- DmHandInteractor
void DmHandInteractor::ResetState() {
    state_      = DM_IS_IDLE;
    prevTrig_   = false;
    prevGrip_   = false;
    prevRight_  = false;
    hasLastUv_  = false;
    lastScreen_ = -1;
    grabScreen_    = -1;
    pressSec_      = 0.0f;
    clickLocked_   = false;
    scrollVel_     = 0.0f;
    scrollHoldSec_ = 0.0f;
    filtU_.Reset();
    filtV_.Reset();
}

DmRay DmHandInteractor::BuildRay(const DmHeadPose& head, const DmCtrlRawPose ctrls[2], int* outActiveHand) const {
    DmRay r;
    if (outActiveHand) *outActiveHand = -1;
    if (mode_ == DM_HAND_DISABLED) return r;

    if (mode_ == DM_HAND_CONTROLLER || mode_ == DM_HAND_CF20) {
        int primary = domHand_ & 1;
        int other   = primary ^ 1;
        int pick = -1;
        if (ctrls[primary].connected && ctrls[primary].posValid) pick = primary;
        else if (ctrls[other].connected && ctrls[other].posValid) pick = other;
        else if (ctrls[primary].connected) pick = primary;
        else if (ctrls[other].connected) pick = other;

        if (pick >= 0) {
            M4 R = M4FromQuat(ctrls[pick].rot);
            r.origin = ctrls[pick].pos;
            r.dir    = XformDir(R, Vec3(0.0f, 0.0f, -1.0f)).Norm();
            r.valid  = true;
            if (outActiveHand) *outActiveHand = pick;
        }
        return r;
    }

    if (mode_ == DM_HAND_HEAD_GAZE && head.rotValid) {
        M4 R = M4FromQuat(head.rot);
        r.origin = head.pos;
        r.dir    = XformDir(R, Vec3(0.0f, 0.0f, -1.0f)).Norm();
        r.valid  = true;
    }
    return r;
}

DmHandAction DmHandInteractor::Update(const DmHeadPose& head,
                                      const DmCtrlRawPose& ctrl,
                                      const DmScreenHit& hit,
                                      float dtSec,
                                      bool extConfirmDown,
                                      bool extRightDown) {
    (void)head;
    DmHandAction act;
    if (mode_ == DM_HAND_DISABLED) {
        if (prevTrig_)  act.leftUp  = true;
        if (prevRight_) act.rightUp = true;
        ResetState();
        return act;
    }

    bool ctrlTrig  = false; // 左键由 main.cpp 按自定义映射（默认扳机键）通过 extConfirmDown 传入
    bool ctrlGrip  = ctrl.connected && (ctrl.grip    > 0.65f || (ctrl.buttons & 0x10u) != 0);
    bool ctrlRight = false; // 右键由 main.cpp 按自定义映射（默认 B/Y 键）通过 extRightDown 传入

    bool trigNow  = (mode_ == DM_HAND_CONTROLLER) ? (ctrlTrig  || extConfirmDown) : (ctrlTrig  || extConfirmDown);
    bool rightNow = (mode_ == DM_HAND_CONTROLLER) ? (ctrlRight || extRightDown)   : (ctrlRight || extRightDown);
    bool gripNow  = (mode_ == DM_HAND_CONTROLLER) ? ctrlGrip  : false;

    if (hit.hit && !gripNow) {
        float dtClamped = (dtSec > 0.001f && dtSec < 0.1f) ? dtSec : 0.011f;
        // 切换屏幕时立即重置滤波器，避免跨屏插值拖尾
        if (!hasLastUv_ || lastScreen_ != hit.screenIdx) {
            filtU_.Reset();
            filtV_.Reset();
        }
        // 加强版 2D One-Euro 指针防抖：静止/慢速瞄准时更稳，快速移动时低延迟跟手
        const float minCutoff = (mode_ == DM_HAND_HEAD_GAZE) ? 0.72f : 0.95f;
        const float beta      = (mode_ == DM_HAND_HEAD_GAZE) ? 15.0f : 20.0f;
        float smU = Clampf(filtU_.Filter(hit.u, dtClamped, minCutoff, beta, 1.0f), 0.0f, 1.0f);
        float smV = Clampf(filtV_.Filter(hit.v, dtClamped, minCutoff, beta, 1.0f), 0.0f, 1.0f);

        // 左右键点击防抖锁定：按下时锁死在落点，位移未超过阈值（约 2.2% 屏宽）不触发光标移动，超过阈值后才解锁拖拽
        const float kClickLockRadius = 0.022f;
        const bool leftRise  = (trigNow  && !prevTrig_);
        const bool rightRise = (rightNow && !prevRight_);
        const bool anyBtnNow = (trigNow || rightNow);
        if (leftRise || rightRise) {
            pressSec_    = 0.0f;
            pressU_      = (hasLastUv_ && lastScreen_ == hit.screenIdx) ? lastU_ : smU;
            pressV_      = (hasLastUv_ && lastScreen_ == hit.screenIdx) ? lastV_ : smV;
            clickLocked_ = true;
        }
        float outU = smU;
        float outV = smV;
        if (anyBtnNow && clickLocked_) {
            float dpu = smU - pressU_;
            float dpv = smV - pressV_;
            if ((dpu * dpu + dpv * dpv) < (kClickLockRadius * kClickLockRadius)) {
                outU = pressU_;
                outV = pressV_;
            } else {
                clickLocked_ = false;
            }
        } else if (!anyBtnNow) {
            // 松开瞬间若仍处于锁定态，确保弹起事件落在原锚点，不因松手抖动偏离按钮
            if (clickLocked_) {
                outU = pressU_;
                outV = pressV_;
                clickLocked_ = false;
            }
        }

        // 加强静止微抖死区（约 0.28% 屏幕跨度 ≈ 5.4px @ 1080p）；主动上下滚动时适度放宽死区，避免手部微抖与滚轮争抢命中测试
        bool scrollingNow = (ctrl.connected && fabsf(ctrl.joyY) > 0.20f && !anyBtnNow);
        float duMove = outU - lastU_;
        float dvMove = outV - lastV_;
        float distMove = sqrtf(duMove * duMove + dvMove * dvMove);
        float deadzone = (anyBtnNow && !clickLocked_) ? 0.0008f : (scrollingNow ? 0.0085f : 0.0028f);
        bool moved = (!hasLastUv_ || lastScreen_ != hit.screenIdx ||
                      (!clickLocked_ && distMove > deadzone));
        if (moved) {
            act.moveCursor = true;
            act.screenIdx  = hit.screenIdx;
            act.cursorU    = outU;
            act.cursorV    = outV;
            lastScreen_    = hit.screenIdx;
            lastU_         = outU;
            lastV_         = outV;
            hasLastUv_     = true;
        }

        if (leftRise) {
            act.leftDown = true;
            state_ = DM_IS_PRESSED;
        } else if (trigNow && prevTrig_) {
            pressSec_ += dtClamped;
            state_ = clickLocked_ ? DM_IS_PRESSED : DM_IS_DRAGGING;
        } else if (!trigNow && prevTrig_) {
            act.leftUp = true;
            state_     = DM_IS_HOVER;
        } else {
            state_ = rightNow ? (clickLocked_ ? DM_IS_PRESSED : DM_IS_DRAGGING) : DM_IS_HOVER;
        }

        if (rightRise)               act.rightDown = true;
        if (!rightNow && prevRight_) act.rightUp   = true;

        // 3DoF/6DoF 统一速度低通滤波 + 45ms 丢包保持，消除 BLE/HID 采样抖动导致的滚轮卡顿
        if (ctrl.connected && fabsf(ctrl.joyY) > 0.15f) {
            float sgn = (ctrl.joyY >= 0.0f) ? 1.0f : -1.0f;
            float mag = (fabsf(ctrl.joyY) - 0.15f) / 0.85f;
            float speedMul = (mode_ == DM_HAND_CF20) ? 20.0f : 8.5f;
            float targetVel = sgn * (0.4f * mag + 0.6f * mag * mag) * speedMul;
            float alpha = 1.0f - expf(-dtClamped / 0.045f);
            scrollVel_ += (targetVel - scrollVel_) * alpha;
            scrollHoldSec_ = 0.045f;
        } else if (scrollHoldSec_ > 0.0f) {
            scrollHoldSec_ -= dtClamped;
            if (scrollHoldSec_ < 0.0f) scrollHoldSec_ = 0.0f;
        } else {
            float decay = expf(-dtClamped / 0.030f);
            scrollVel_ *= decay;
            if (fabsf(scrollVel_) < 0.02f) scrollVel_ = 0.0f;
        }
        if (fabsf(scrollVel_) >= 0.02f) {
            act.scrollDelta = scrollVel_ * dtClamped;
        }
    } else {
        scrollVel_ = 0.0f;
        scrollHoldSec_ = 0.0f;
        if (!trigNow && prevTrig_)   act.leftUp  = true;
        if (!rightNow && prevRight_) act.rightUp = true;
        if (!gripNow) state_ = DM_IS_IDLE;
    }

    if (gripNow) {
        if (!prevGrip_) {
            grabRefPos_ = ctrl.pos;
            grabRefRot_ = ctrl.rot;
            grabScreen_ = hit.hit ? hit.screenIdx : -1;
            if (prevTrig_) act.leftUp = true;
        } else {
            if (grabScreen_ < 0 && hit.hit) {
                grabScreen_ = hit.screenIdx;
            }
            act.grabActive   = true;
            act.grabScreen   = grabScreen_;
            act.grabDeltaPos = ctrl.pos - grabRefPos_;
            Quat invRef(grabRefRot_.w, -grabRefRot_.x, -grabRefRot_.y, -grabRefRot_.z);
            act.grabDeltaRot = QNorm(QMul(ctrl.rot, invRef));
            act.grabJoyX     = ctrl.joyX;
            act.grabJoyY     = ctrl.joyY;
            grabRefPos_ = ctrl.pos;
            grabRefRot_ = ctrl.rot;
            state_ = DM_IS_GRABBING;
        }
    } else {
        grabScreen_ = -1;
    }

    prevTrig_  = trigNow;
    prevGrip_  = gripNow;
    prevRight_ = rightNow;
    return act;
}

// ---------------------------------------------------------------- 解析求交（精确匹配 dm_scene.cpp::ScreenPointLocal）
static bool IntersectSingleScreen(const DmRay& ray, const DmScreenGeom& g, DmScreenHit* outHit) {
    if (!ray.valid) return false;
    const double d = (g.st.distance >= 0.5f) ? (double)g.st.distance : 2.0;
    float hwF = 0.0f, hhF = 0.0f;
    DmComputeScreenHalfSize(g.st, g.aspect, &hwF, &hhF);
    const double halfW = (double)hwF;
    const double halfH = (double)hhF;
    if (halfW < 1e-4 || halfH < 1e-4) return false;

    // 1) 世界射线转到 cylPose 局部系（M4 为行向量约定：local = (world - pos) * R^T）
    M4 R  = M4FromQuat(g.cylPose.rot);
    M4 RT = Transpose(R);
    Vec3 oLocF = XformDir(RT, ray.origin - g.cylPose.pos);
    Vec3 dLocF = XformDir(RT, ray.dir);

    double ox = (double)oLocF.x, oy = (double)oLocF.y, oz = (double)oLocF.z;
    double dx = (double)dLocF.x, dy = (double)dLocF.y, dz = (double)dLocF.z;

    double cPct = (g.st.curvature < 0.0f) ? 0.0 : ((g.st.curvature > 100.0f) ? 1.0 : (double)g.st.curvature * 0.01);
    double rV = (d > 0.5) ? d : 0.5;
    double Rc = (cPct > 0.002) ? (rV / cPct) : rV;

    // 2a) 逆偏航（还原 dm_scene.cpp::ScreenPointLocal 第 3 步）
    double yawC = 0.0, cY = 1.0, sY = 0.0;
    if (cPct > 0.002) {
        yawC = (double)g.arcOffsetMeters / Rc;
        cY = cos(yawC);
        sY = sin(yawC);
        double ozc = Rc - oz;
        double opx =  ox * cY - ozc * sY;
        double opz = Rc - (ox * sY + ozc * cY);
        double dpx =  dx * cY + dz * sY;
        double dpz = -dx * sY + dz * cY;
        ox = opx; oz = opz;
        dx = dpx; dz = dpz;
    } else {
        ox -= (double)g.arcOffsetMeters;
    }

    // 2b) 逆俯仰（还原 dm_scene.cpp::ScreenPointLocal 第 2 步）
    const bool tilted = g.tiltVert && fabs((double)g.yOffsetMeters) > 0.02;
    double phi = 0.0, cPhi = 1.0, sPhi = 0.0;
    if (tilted) {
        phi = (double)g.yOffsetMeters / rV;
        if (phi > 1.05)  phi = 1.05;
        if (phi < -1.05) phi = -1.05;
        cPhi = cos(phi);
        sPhi = sin(phi);

        double ozRel = oz - rV;
        double o0y =  oy * cPhi + ozRel * sPhi;
        double o0z = rV + (-oy * sPhi + ozRel * cPhi);
        double d0y =  dy * cPhi + dz * sPhi;
        double d0z = -dy * sPhi + dz * cPhi;
        oy = o0y; oz = o0z;
        dy = d0y; dz = d0z;
    } else {
        oy -= (double)g.yOffsetMeters;
    }

    // 3) 在自身局部直立曲面/平面 (lx, lyRaw, lz) 中解析求交（arcOffset 已逆偏航归零）
    double bestT = 1e30;
    double bestTX = 0.0, bestTY = 0.0;
    Vec3   bestN0(0.0f, 0.0f, 1.0f);
    bool   found = false;

    if (cPct <= 0.002) {
        if (fabs(dz) > 1e-7) {
            double t = -oz / dz;
            if (t > 0.05 && t < 30.0) {
                double hx = ox + dx * t;
                double hy = oy + dy * t;
                double tX = hx / halfW;
                double tY = hy / halfH;
                if (tX >= -1.0 && tX <= 1.0 && tY >= -1.0 && tY <= 1.0) {
                    bestT = t;
                    bestTX = tX;
                    bestTY = tY;
                    bestN0 = Vec3(0.0f, 0.0f, 1.0f);
                    found = true;
                }
            }
        }
    } else {
        double ozc = oz - Rc;
        double A = dx * dx + dz * dz;
        double B = 2.0 * (ox * dx + ozc * dz);
        double C = ox * ox + ozc * ozc - Rc * Rc;
        double disc = B * B - 4.0 * A * C;
        if (A > 1e-10 && disc >= 0.0) {
            double sq = sqrt(disc);
            double roots[2] = { (-B - sq) / (2.0 * A), (-B + sq) / (2.0 * A) };
            if (roots[0] > roots[1]) { double tmp = roots[0]; roots[0] = roots[1]; roots[1] = tmp; }
            for (int ri = 0; ri < 2; ri++) {
                double t = roots[ri];
                if (t <= 0.05 || t >= 30.0) continue;
                double hx = ox + dx * t;
                double hy = oy + dy * t;
                double hz = oz + dz * t;
                double ang = atan2(hx, Rc - hz);
                double tX = (ang * Rc) / halfW;
                double tY = hy / halfH;
                if (tX >= -1.0 && tX <= 1.0 && tY >= -1.0 && tY <= 1.0) {
                    if (t < bestT) {
                        bestT = t;
                        bestTX = tX;
                        bestTY = tY;
                        bestN0 = Vec3((float)(-sin(ang)), 0.0f, (float)cos(ang));
                        found = true;
                    }
                }
            }
        }
    }

    if (!found) return false;

    // 4) 法线依次按正俯仰 -> 正偏航 -> cylPose.rot 还原回世界空间
    Vec3 nLoc = bestN0;
    if (tilted) {
        double ny = (double)nLoc.y * cPhi - (double)nLoc.z * sPhi;
        double nz = (double)nLoc.y * sPhi + (double)nLoc.z * cPhi;
        nLoc.y = (float)ny;
        nLoc.z = (float)nz;
    }
    if (cPct > 0.002) {
        double nx = (double)nLoc.x * cY - (double)nLoc.z * sY;
        double nz = (double)nLoc.x * sY + (double)nLoc.z * cY;
        nLoc.x = (float)nx;
        nLoc.z = (float)nz;
    }
    Vec3 nWorld = XformDir(R, nLoc).Norm();
    if (Dot(nWorld, ray.dir) > 0.0f) nWorld = nWorld * -1.0f;

    outHit->hit         = true;
    outHit->screenIdx   = g.capSlot;
    outHit->u           = Clampf((float)((bestTX + 1.0) * 0.5), 0.0f, 1.0f);
    outHit->v           = Clampf((float)((1.0 - bestTY) * 0.5), 0.0f, 1.0f);
    outHit->dist        = (float)bestT;
    outHit->worldPos    = ray.origin + ray.dir * (float)bestT;
    outHit->worldNormal = nWorld;
    return true;
}

DmScreenHit DmRaycastScreens(const DmRay& ray, const DmScreenGeom* geoms, int count) {
    DmScreenHit best;
    if (!ray.valid || !geoms || count <= 0) return best;
    for (int i = 0; i < count; i++) {
        DmScreenHit cand;
        if (IntersectSingleScreen(ray, geoms[i], &cand)) {
            if (!best.hit || cand.dist < best.dist) {
                best = cand;
                best.geomIdx = i;
            }
        }
    }
    return best;
}

// ---------------------------------------------------------------- 3D 激光束与准星网格
void DmBuildLaserBeam(const Vec3& start, const Vec3& end, const Vec3& eyePos,
                      float radiusStart, float radiusEnd, std::vector<DmVert>* out) {
    if (!out) return;
    out->clear();
    Vec3 seg = end - start;
    if (seg.Len() < 1e-4f) return;
    Vec3 dir = seg.Norm();
    Vec3 mid = (start + end) * 0.5f;
    Vec3 toEye = (eyePos - mid).Norm();
    Vec3 side = Cross(dir, toEye);
    if (side.Len() < 1e-4f) side = Cross(dir, Vec3(0.0f, 1.0f, 0.0f));
    if (side.Len() < 1e-4f) side = Vec3(1.0f, 0.0f, 0.0f);
    side = side.Norm();

    Vec3 p0 = start - side * radiusStart;
    Vec3 p1 = start + side * radiusStart;
    Vec3 p2 = end   - side * radiusEnd;
    Vec3 p3 = end   + side * radiusEnd;

    auto mk = [](const Vec3& p) { DmVert v = { p.x, p.y, p.z, 0.0f, 0.0f }; return v; };
    DmVert v0 = mk(p0), v1 = mk(p1), v2 = mk(p2), v3 = mk(p3);
    out->push_back(v0); out->push_back(v2); out->push_back(v1);
    out->push_back(v1); out->push_back(v2); out->push_back(v3);
}

void DmBuildReticle(const Vec3& pos, const Vec3& normal, float innerR, float outerR,
                    std::vector<DmVert>* outRing, std::vector<DmVert>* outDot) {
    if (outRing) outRing->clear();
    if (outDot)  outDot->clear();

    Vec3 n = normal.Norm();
    Vec3 refUp = (fabsf(n.y) < 0.95f) ? Vec3(0.0f, 1.0f, 0.0f) : Vec3(1.0f, 0.0f, 0.0f);
    Vec3 uAxis = Cross(refUp, n).Norm();
    Vec3 vAxis = Cross(n, uAxis).Norm();
    // 沿法线微抬 4mm，避免与曲面屏贴合过近产生边缘闪烁
    Vec3 center = pos + n * 0.004f;

    auto mk = [](const Vec3& p) { DmVert v = { p.x, p.y, p.z, 0.0f, 0.0f }; return v; };
    const int N = 32;

    if (outRing && outerR > innerR && outerR > 1e-5f) {
        for (int i = 0; i < N; i++) {
            float a0 = (float)i / (float)N * (2.0f * kHandPi);
            float a1 = (float)(i + 1) / (float)N * (2.0f * kHandPi);
            Vec3 d0 = uAxis * cosf(a0) + vAxis * sinf(a0);
            Vec3 d1 = uAxis * cosf(a1) + vAxis * sinf(a1);
            DmVert i0 = mk(center + d0 * innerR);
            DmVert o0 = mk(center + d0 * outerR);
            DmVert i1 = mk(center + d1 * innerR);
            DmVert o1 = mk(center + d1 * outerR);
            outRing->push_back(i0); outRing->push_back(o0); outRing->push_back(i1);
            outRing->push_back(i1); outRing->push_back(o0); outRing->push_back(o1);
        }
    }

    if (outDot && innerR > 1e-5f) {
        float dotR = innerR * 0.45f;
        DmVert vc = mk(center + n * 0.001f);
        const int M = 16;
        for (int i = 0; i < M; i++) {
            float a0 = (float)i / (float)M * (2.0f * kHandPi);
            float a1 = (float)(i + 1) / (float)M * (2.0f * kHandPi);
            Vec3 p0 = center + n * 0.001f + (uAxis * cosf(a0) + vAxis * sinf(a0)) * dotR;
            Vec3 p1 = center + n * 0.001f + (uAxis * cosf(a1) + vAxis * sinf(a1)) * dotR;
            outDot->push_back(vc);
            outDot->push_back(mk(p0));
            outDot->push_back(mk(p1));
        }
    }
}

static void AppendBillboardDisc(const Vec3& center, const Vec3& uAxis, const Vec3& vAxis,
                                float radius, int segs, std::vector<DmVert>* out) {
    if (!out || radius <= 1e-6f) return;
    auto mk = [](const Vec3& p) { DmVert v = { p.x, p.y, p.z, 0.0f, 0.0f }; return v; };
    DmVert vc = mk(center);
    for (int i = 0; i < segs; i++) {
        float a0 = (float)i / (float)segs * (2.0f * kHandPi);
        float a1 = (float)(i + 1) / (float)segs * (2.0f * kHandPi);
        Vec3 p0 = center + (uAxis * cosf(a0) + vAxis * sinf(a0)) * radius;
        Vec3 p1 = center + (uAxis * cosf(a1) + vAxis * sinf(a1)) * radius;
        out->push_back(vc);
        out->push_back(mk(p0));
        out->push_back(mk(p1));
    }
}

void DmBuildDotWithShadow(const Vec3& pos, const Vec3& normal, float dotR,
                          std::vector<DmVert>* outShadowOuter,
                          std::vector<DmVert>* outShadowInner,
                          std::vector<DmVert>* outDot) {
    if (outShadowOuter) outShadowOuter->clear();
    if (outShadowInner) outShadowInner->clear();
    if (outDot)         outDot->clear();
    if (dotR <= 1e-5f)  return;

    Vec3 n = normal.Norm();
    Vec3 refUp = (fabsf(n.y) < 0.95f) ? Vec3(0.0f, 1.0f, 0.0f) : Vec3(1.0f, 0.0f, 0.0f);
    Vec3 uAxis = Cross(refUp, n).Norm();
    Vec3 vAxis = Cross(n, uAxis).Norm();
    // 沿法线微抬，三层依次错开 0.6mm 避免 Z-fighting，阴影微向右下方偏移
    Vec3 cOuter = pos + n * 0.0036f + uAxis * (dotR * 0.22f) - vAxis * (dotR * 0.26f);
    Vec3 cInner = pos + n * 0.0042f + uAxis * (dotR * 0.12f) - vAxis * (dotR * 0.14f);
    Vec3 cDot   = pos + n * 0.0049f;

    AppendBillboardDisc(cOuter, uAxis, vAxis, dotR * 2.05f, 24, outShadowOuter);
    AppendBillboardDisc(cInner, uAxis, vAxis, dotR * 1.42f, 24, outShadowInner);
    AppendBillboardDisc(cDot,   uAxis, vAxis, dotR,         24, outDot);
}

void DmBuildHandSkeleton(const Vec3 joints[21], const Vec3& eyePos,
                         std::vector<DmVert>* outBones,
                         std::vector<DmVert>* outJoints,
                         std::vector<DmVert>* outTips) {
    if (outBones)  outBones->clear();
    if (outJoints) outJoints->clear();
    if (outTips)   outTips->clear();
    if (!joints) return;

    // 标准 21 关节连接拓扑（MediaPipe / OpenXR 21-point hand skeleton）
    static const int kEdges[20][2] = {
        {0, 1}, {1, 2}, {2, 3}, {3, 4},       // 拇指
        {0, 5}, {5, 6}, {6, 7}, {7, 8},       // 食指
        {0, 9}, {9, 10}, {10, 11}, {11, 12},  // 中指
        {0, 13}, {13, 14}, {14, 15}, {15, 16},// 无名指
        {0, 17}, {17, 18}, {18, 19}, {19, 20} // 小指
    };
    // 额外连一条掌弓横线 (5-9-13-17) 让手掌轮廓更清晰
    static const int kPalmEdges[3][2] = { {5, 9}, {9, 13}, {13, 17} };

    if (outBones) {
        auto appendSeg = [&](const Vec3& a, const Vec3& b, float rA, float rB) {
            std::vector<DmVert> tmp;
            DmBuildLaserBeam(a, b, eyePos, rA, rB, &tmp);
            outBones->insert(outBones->end(), tmp.begin(), tmp.end());
        };
        for (int i = 0; i < 20; i++) {
            int ia = kEdges[i][0], ib = kEdges[i][1];
            float rA = (ia == 0) ? 0.0042f : 0.0032f;
            float rB = (ib == 4 || ib == 8 || ib == 12 || ib == 16 || ib == 20) ? 0.0022f : 0.0030f;
            appendSeg(joints[ia], joints[ib], rA, rB);
        }
        for (int i = 0; i < 3; i++) {
            appendSeg(joints[kPalmEdges[i][0]], joints[kPalmEdges[i][1]], 0.0026f, 0.0026f);
        }
    }

    for (int i = 0; i < 21; i++) {
        Vec3 toEye = eyePos - joints[i];
        float len = toEye.Len();
        Vec3 n = (len > 1e-4f) ? (toEye * (1.0f / len)) : Vec3(0.0f, 0.0f, 1.0f);
        Vec3 refUp = (fabsf(n.y) < 0.95f) ? Vec3(0.0f, 1.0f, 0.0f) : Vec3(1.0f, 0.0f, 0.0f);
        Vec3 uAxis = Cross(refUp, n).Norm();
        Vec3 vAxis = Cross(n, uAxis).Norm();
        bool isTip = (i == 4 || i == 8 || i == 12 || i == 16 || i == 20);
        float r = (i == 0) ? 0.0068f : (isTip ? 0.0052f : 0.0044f);
        if (isTip && outTips) {
            AppendBillboardDisc(joints[i], uAxis, vAxis, r, 12, outTips);
        } else if (outJoints) {
            AppendBillboardDisc(joints[i], uAxis, vAxis, r, 12, outJoints);
        }
    }
}

// ---------------------------------------------------------------- Windows SendInput 派发
DmHandInputDispatcher::DmHandInputDispatcher() {
    InitializeCriticalSection(&wheelCs_);
    wheelCsInit_ = true;
}

DmHandInputDispatcher::~DmHandInputDispatcher() {
    StopWheelThread();
    if (wheelCsInit_) {
        DeleteCriticalSection(&wheelCs_);
        wheelCsInit_ = false;
    }
}

void DmHandInputDispatcher::EnsureWheelThread() {
    if (wheelThread_) return;
    wheelStop_ = 0;
    if (!wheelEvent_) wheelEvent_ = CreateEventW(NULL, FALSE, FALSE, NULL);
    wheelThread_ = CreateThread(NULL, 0, WheelThreadEntry, this, 0, NULL);
}

void DmHandInputDispatcher::StopWheelThread() {
    if (wheelThread_) {
        InterlockedExchange(&wheelStop_, 1);
        if (wheelEvent_) SetEvent(wheelEvent_);
        WaitForSingleObject(wheelThread_, 500);
        CloseHandle(wheelThread_);
        wheelThread_ = NULL;
    }
    if (wheelEvent_) {
        CloseHandle(wheelEvent_);
        wheelEvent_ = NULL;
    }
}

DWORD WINAPI DmHandInputDispatcher::WheelThreadEntry(LPVOID param) {
    ((DmHandInputDispatcher*)param)->WheelThreadLoop();
    return 0;
}

void DmHandInputDispatcher::WheelThreadLoop() {
    // 独立异步滚轮线程：脱离 90Hz 渲染主线程，用高精度定时以均匀小步长输出 WM_MOUSEWHEEL，彻底消除浏览器/系统滚动卡顿
    HANDLE timer = CreateWaitableTimerW(NULL, FALSE, NULL);
    LARGE_INTEGER due;
    due.QuadPart = -100000LL; // 10ms 周期（相对时间，100ns 单位）
    while (!InterlockedCompareExchange(&wheelStop_, 0, 0)) {
        float take = 0.0f;
        EnterCriticalSection(&wheelCs_);
        if (fabsf(wheelPending_) >= 8.0f) {
            // 每次 10ms 最多吐出平滑步长（8..48），避免突发大跳变打断浏览器平滑滚动插值
            float mag = fabsf(wheelPending_);
            float stepF = (mag > 48.0f) ? 48.0f : mag;
            take = (wheelPending_ >= 0.0f) ? stepF : -stepF;
            wheelPending_ -= take;
        } else {
            wheelPending_ *= 0.80f;
            if (fabsf(wheelPending_) < 1.0f) wheelPending_ = 0.0f;
        }
        LeaveCriticalSection(&wheelCs_);

        if (fabsf(take) >= 1.0f) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dwFlags = MOUSEEVENTF_WHEEL;
            in.mi.mouseData = (DWORD)(LONG)lroundf(take);
            SendInput(1, &in, sizeof(INPUT));
            if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
                WaitForSingleObject(timer, 12);
            } else {
                Sleep(10);
            }
        } else {
            if (wheelEvent_) WaitForSingleObject(wheelEvent_, 50);
            else Sleep(10);
        }
    }
    if (timer) CloseHandle(timer);
}

void DmHandInputDispatcher::Reset() {
    if (wheelCsInit_) {
        EnterCriticalSection(&wheelCs_);
        wheelPending_ = 0.0f;
        LeaveCriticalSection(&wheelCs_);
    }
    leftHeld_ = false;
    rightHeld_ = false;
    lastAbsX_ = -1;
    lastAbsY_ = -1;
}

void DmHandInputDispatcher::ReleaseHeldButtons() {
    INPUT inputs[2];
    int n = 0;
    if (leftHeld_) {
        ZeroMemory(&inputs[n], sizeof(INPUT));
        inputs[n].type = INPUT_MOUSE;
        inputs[n].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        n++;
        leftHeld_ = false;
    }
    if (rightHeld_) {
        ZeroMemory(&inputs[n], sizeof(INPUT));
        inputs[n].type = INPUT_MOUSE;
        inputs[n].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
        n++;
        rightHeld_ = false;
    }
    if (n > 0) SendInput((UINT)n, inputs, sizeof(INPUT));
    if (wheelCsInit_) {
        EnterCriticalSection(&wheelCs_);
        wheelPending_ = 0.0f;
        LeaveCriticalSection(&wheelCs_);
    }
}

void DmHandInputDispatcher::Dispatch(const DmHandAction& act,
                                     const DmScreenGeom* geoms, int geomCount,
                                     const RECT& glassesRect, bool glassesRectValid) {
    INPUT batch[4];
    int count = 0;

    if (act.moveCursor && geoms && geomCount > 0 && act.screenIdx >= 0) {
        const DmScreenGeom* target = NULL;
        for (int i = 0; i < geomCount; i++) {
            if (geoms[i].capSlot == act.screenIdx) { target = &geoms[i]; break; }
        }
        if (target && target->winRect.right > target->winRect.left &&
            target->winRect.bottom > target->winRect.top) {
            const RECT& r = target->winRect;
            float u = Clampf(act.cursorU, 0.0f, 1.0f);
            float v = Clampf(act.cursorV, 0.0f, 1.0f);
            LONG px = r.left + (LONG)lroundf(u * (float)(r.right - r.left - 1));
            LONG py = r.top  + (LONG)lroundf(v * (float)(r.bottom - r.top - 1));
            if (px < r.left + 1) px = r.left + 1;
            if (px > r.right - 2) px = r.right - 2;
            if (py < r.top + 1) py = r.top + 1;
            if (py > r.bottom - 2) py = r.bottom - 2;

            // 严格避开眼镜显示器矩形，防止鼠标落入眼镜扩展屏
            bool inGlasses = glassesRectValid &&
                             px >= glassesRect.left && px < glassesRect.right &&
                             py >= glassesRect.top  && py < glassesRect.bottom;
            if (!inGlasses) {
                int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
                int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
                int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
                int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
                if (vw > 1 && vh > 1) {
                    LONG absX = (LONG)(((double)(px - vx) + 0.5) * 65535.0 / (double)vw);
                    LONG absY = (LONG)(((double)(py - vy) + 0.5) * 65535.0 / (double)vh);
                    if (absX < 0) absX = 0; else if (absX > 65535) absX = 65535;
                    if (absY < 0) absY = 0; else if (absY > 65535) absY = 65535;

                    if (absX != lastAbsX_ || absY != lastAbsY_) {
                        lastAbsX_ = absX;
                        lastAbsY_ = absY;
                        ZeroMemory(&batch[count], sizeof(INPUT));
                        batch[count].type = INPUT_MOUSE;
                        batch[count].mi.dx = absX;
                        batch[count].mi.dy = absY;
                        batch[count].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
                        count++;
                    }
                }
            }
        }
    }

    if (act.leftDown && !leftHeld_) {
        ZeroMemory(&batch[count], sizeof(INPUT));
        batch[count].type = INPUT_MOUSE;
        batch[count].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        count++;
        leftHeld_ = true;
    } else if (act.leftUp && leftHeld_) {
        ZeroMemory(&batch[count], sizeof(INPUT));
        batch[count].type = INPUT_MOUSE;
        batch[count].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        count++;
        leftHeld_ = false;
    }

    if (act.rightDown && !rightHeld_) {
        ZeroMemory(&batch[count], sizeof(INPUT));
        batch[count].type = INPUT_MOUSE;
        batch[count].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
        count++;
        rightHeld_ = true;
    } else if (act.rightUp && rightHeld_) {
        ZeroMemory(&batch[count], sizeof(INPUT));
        batch[count].type = INPUT_MOUSE;
        batch[count].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
        count++;
        rightHeld_ = false;
    }

    if (count > 0) {
        SendInput((UINT)count, batch, sizeof(INPUT));
    }

    // 滚轮事件交由独立异步线程以 10ms 均匀节拍发送，绝不阻塞 90Hz 渲染循环
    if (fabsf(act.scrollDelta) > 1e-4f) {
        EnsureWheelThread();
        EnterCriticalSection(&wheelCs_);
        wheelPending_ += act.scrollDelta * (float)WHEEL_DELTA;
        if (wheelPending_ > 480.0f) wheelPending_ = 480.0f;
        else if (wheelPending_ < -480.0f) wheelPending_ = -480.0f;
        LeaveCriticalSection(&wheelCs_);
        if (wheelEvent_) SetEvent(wheelEvent_);
    }
}
