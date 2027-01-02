// dm_scene.cpp
#include "dm_scene.h"
#include "dm_log.h"
#include <math.h>

static const float kPi = 3.14159265358979f;
static inline float Rad(float d) { return d * kPi / 180.0f; }

void DmHeadYawPitchRoll(const Quat& q, float* yaw, float* pitch, float* roll) {
    M4 R = M4FromQuat(q);
    Vec3 f = XformDir(R, Vec3(0, 0, -1));
    Vec3 u = XformDir(R, Vec3(0, 1, 0));
    Vec3 r = XformDir(R, Vec3(1, 0, 0));
    if (yaw) *yaw = atan2f(f.x, -f.z);
    if (pitch) *pitch = asinf(f.y > 1 ? 1.0f : (f.y < -1 ? -1.0f : f.y));
    if (roll) {
        // 把 yaw/pitch 去掉后剩下的滚转；必须把 qRoll 规范到 w>=0 半球并 WrapPi，
        // 避免 q 进入负半球时 atan2f(z, w) 跳到 ±π（乘 2 后在 ±360° 间反复翻转导致画面狂转）
        Quat qYP = QuatFromYawPitchRoll(atan2f(f.x, -f.z), asinf(f.y > 1 ? 1.0f : (f.y < -1 ? -1.0f : f.y)), 0);
        Quat qInv(qYP.w, -qYP.x, -qYP.y, -qYP.z);
        Quat qRoll = QMul(qInv, q);
        if (qRoll.w < 0.0f) { qRoll.w = -qRoll.w; qRoll.x = -qRoll.x; qRoll.y = -qRoll.y; qRoll.z = -qRoll.z; }
        *roll = WrapPi(2.0f * atan2f(qRoll.z, qRoll.w));
    }
    (void)u; (void)r;
}

static DmPose PoseOrbitFacingCenter(const Vec3& headPos, float baseYaw, float basePitch, float roll,
                                    float panX, float panY, float dist, float tiltDeg) {
    float d = (dist > 0.3f) ? dist : 2.0f;
    float totalYaw   = baseYaw + atan2f(panX, d);
    float totalPitch = Clampf(basePitch + atan2f(panY, d) + Rad(tiltDeg), -Rad(70.0f), Rad(70.0f));
    Quat q = QuatFromYawPitchRoll(totalYaw, totalPitch, roll);
    M4 R = M4FromQuat(q);
    DmPose p;
    p.rot = q;
    p.pos = headPos + XformDir(R, Vec3(0, 0, -d));   // 沿球面环绕，窗口法线始终朝向正中心
    return p;
}

static DmPose PoseInFront(const Vec3& headPos, const Quat& headRot, const DmSettings& st) {
    float hy, hp, hr;
    DmHeadYawPitchRoll(headRot, &hy, &hp, &hr);
    if (hp > Rad(60)) hp = Rad(60);
    if (hp < -Rad(60)) hp = -Rad(60);
    return PoseOrbitFacingCenter(headPos, hy, hp, st.keepLevel ? 0.0f : hr,
                                 st.panX, st.panY, st.distance, st.tiltDeg);
}

void DmScene::ResetToHead(const Vec3& headPos, const Quat& headRot) {
    float hy, hp, hr;
    DmHeadYawPitchRoll(headRot, &hy, &hp, &hr);
    yaw = hy; pitch = hp;
    followingMotion = false;
    // 不清平移量：平移由面板/配置控制，归零只负责把窗口摆正
    hoverValid = false;
    shownValid = false;
    transT = 1.0f;
}

void DmScene::Recenter(const Vec3& headPos, const Quat& headRot) {
    float hy, hp, hr;
    DmHeadYawPitchRoll(headRot, &hy, &hp, &hr);
    yaw = hy; pitch = hp;
    followingMotion = false;
    panX = panY = 0;
    hoverValid = false;                       // 下一帧按当前视线重建
    transT = 1.0f;
}

void DmScene::ToggleMode(const Vec3& headPos, const Quat& headRot, const DmSettings& st) {
    fromPose = shown;
    transT = 0.0f;
    if (st.followMode) {
        // 悬停 → 跟随：把屏体朝向对齐到「当前屏幕相对头部」的方向，避免跳变
        Vec3 rel = shown.pos - headPos;
        if (rel.Len() > 0.01f) {
            yaw = atan2f(rel.x, -rel.z);
            pitch = asinf(Clampf(rel.y / rel.Len(), -1, 1));
        }
        hoverValid = false;
        followingMotion = false;
        panX = panY = 0;
    } else {
        // 跟随 → 悬停：以当前显示位姿为锁定基准
        hover = shown;
        hoverValid = true;
    }
}

void DmScene::Pan(float dx, float dy, const DmSettings& st) {
    if (!st.followMode && hoverValid) {
        M4 R = M4FromQuat(hover.rot);
        hover.pos = hover.pos + XformDir(R, Vec3(dx, dy, 0));
    } else {
        panX += dx; panY += dy;
        panX = Clampf(panX, -3.0f, 3.0f);
        panY = Clampf(panY, -3.0f, 3.0f);
        (void)0;
    }
}

void DmScene::ChangeDistance(float delta, const DmSettings& st) {
    if (!st.followMode && hoverValid) {
        M4 R = M4FromQuat(hover.rot);
        hover.pos = hover.pos + XformDir(R, Vec3(0, 0, -delta));   // 沿屏体法线
    }
    // 跟随模式下由 main 改 st.distance（配置项）
}

DmPose DmScene::Update(float dt, const Vec3& headPos, const Quat& headRot, const DmSettings& st, bool modeChanged) {
    if (dt < 0.0001f) dt = 0.0001f;
    if (dt > 0.1f) dt = 0.1f;                     // 卡顿钳制

    DmPose target;
    // 配置里的平移量变了（面板按钮）→ 立即采纳；热键平移只改本类的 panX，不受影响
    if (st.distance != lastDist) { lastDist = st.distance; hoverValid = false; }
    if (st.panX != lastPanX || st.panY != lastPanY) {
        panX = st.panX; panY = st.panY;
        lastPanX = st.panX; lastPanY = st.panY;
        hoverValid = false;                 // 悬停模式需要重新摆位
    }

    if (!st.followMode) {
        // 悬停：世界锁定，但调节距离/拖动平移时保持以当前锁定朝向为基准，沿球面环绕且始终朝向正中心
        if (!hoverValid) {
            if (!shownValid) {
                float hy, hp, hr;
                DmHeadYawPitchRoll(headRot, &hy, &hp, &hr);
                yaw = hy; pitch = Clampf(hp, -Rad(60), Rad(60));
            }
            hover = PoseOrbitFacingCenter(headPos, yaw, pitch, 0.0f, panX, panY, st.distance, st.tiltDeg);
            hoverValid = true;
        }
        target = hover;
    } else {
        // 跟随（按你的要求）：跟着 IMU 走，但是**延迟/平滑**地跟（防眩晕）。
        //   死区（deadzone）内不动 → 超出后按指数平滑追，接近时用更小的滞回阈值停住；
        //   追的速度还受 max_speed 限制，快转头时桌面不会甩。
        float hy, hp, hr;
        DmHeadYawPitchRoll(headRot, &hy, &hp, &hr);
        if (!shownValid) { yaw = hy; pitch = hp; panX = st.panX; panY = st.panY; }

        // 偏移 = 视角中心 - 窗口实际中心（含 panX/panY/tiltDeg），
        // 保证头部跟随的触发范围始终严格以视角中心为原点，不会发生整体偏移。
        float dRef = (st.distance > 0.3f) ? st.distance : 2.0f;
        float offYaw   = atan2f(panX, dRef);
        float offPitch = atan2f(panY, dRef) + Rad(st.tiltDeg);
        float actualYaw   = WrapPi(yaw + offYaw);
        float actualPitch = Clampf(pitch + offPitch, -Rad(70.0f), Rad(70.0f));

        float eYaw = WrapPi(hy - actualYaw);
        float ePitch = hp - actualPitch;
        float mag = sqrtf(eYaw * eYaw + ePitch * ePitch);

        float trigDeg = 0.15f;
        float hdDeg   = 0.05f;
        if (st.followRangeDeg <= 0.05f) {
            // 0° 模式：仅保留用于排除静态微抖动的极小触发范围，转头立即平滑跟随、静止无微抖
            trigDeg = 0.15f;
            hdDeg   = 0.05f;
        } else {
            trigDeg = st.followRangeDeg;
            hdDeg   = (st.holdDeg > 0.0f && st.holdDeg < 0.8f) ? st.holdDeg : 0.6f;
            float maxHd = trigDeg * 0.45f;
            if (hdDeg > maxHd) hdDeg = maxHd;
            if (hdDeg < 0.05f) hdDeg = 0.05f;
        }
        float trig = Rad(trigDeg);          // 超过这个范围才跟随
        float hd   = Rad(hdDeg);            // 滞回收敛停止阈值，避免停偏与卡滞

        // 头部角速度（settle>0 时用来判断"停稳了没有"）
        float headRate = 0.0f;
        if (lastHeadValid && dt > 1e-4f) {
            float dY = WrapPi(hy - lastHeadYaw);
            float dP = hp - lastHeadPitch;
            headRate = sqrtf(dY * dY + dP * dP) / dt;
        }
        lastHeadYaw = hy; lastHeadPitch = hp; lastHeadValid = true;

        bool canStart = true;
        if (st.settleSec > 0.001f) {
            float moveRate = Rad(st.moveRateDeg > 1.0f ? st.moveRateDeg : 1.0f);
            if (headRate > moveRate) stillTime = 0.0f;
            else stillTime += dt;
            canStart = (headRate <= moveRate && stillTime >= st.settleSec);
        }

        if (mag > trig && canStart) followingMotion = true;
        if (followingMotion && mag <= hd) followingMotion = false;

        if (followingMotion && mag > 1e-5f) {
            float alpha = 1.0f - expf(-dt / (st.tau > 0.01f ? st.tau : 0.01f));
            float dYaw = eYaw * alpha;
            float dPitch = ePitch * alpha;
            float maxStep = Rad(st.maxFollowDegPerSec) * dt;
            float m2 = sqrtf(dYaw * dYaw + dPitch * dPitch);
            if (m2 > maxStep && m2 > 1e-6f) { float s = maxStep / m2; dYaw *= s; dPitch *= s; }
            yaw = WrapPi(yaw + dYaw);
            pitch += dPitch;
        }
        pitch = Clampf(pitch, -Rad(75), Rad(75));

        target = PoseOrbitFacingCenter(headPos, yaw, pitch, st.keepLevel ? 0.0f : hr,
                                       panX, panY, st.distance, st.tiltDeg);
    }

    // 过渡
    DmPose out = target;
    if (transT < 1.0f && st.transitionSec > 0.01f) {
        transT += dt / st.transitionSec;
        if (transT > 1.0f) transT = 1.0f;
        float s = transT * transT * (3 - 2 * transT);     // smoothstep
        out.pos = fromPose.pos + (target.pos - fromPose.pos) * s;
        out.rot = QSlerp(fromPose.rot, target.rot, s);
    } else {
        transT = 1.0f;
    }
    if (st.keepLevel != 0) {
        float oy = 0.0f, op = 0.0f, orr = 0.0f;
        DmHeadYawPitchRoll(out.rot, &oy, &op, &orr);
        out.rot = QuatFromYawPitchRoll(oy, op, 0.0f);
    }
    shown = out;
    shownValid = true;
    (void)modeChanged;
    return out;
}

// ---------------------------------------------------------------- 网格
// 局部坐标：x 右，y 上，z 朝观察者（pose.pos 已位于观察者正前方 -distance 处，局部中心 z = 0）
void DmComputeScreenHalfSize(const DmSettings& st, float aspect, float* outHalfW, float* outHalfH) {
    // 参考距离 2.0m 时，scale=1.0 对应 54° 舒适水平视场角（约 2.04m 宽）
    // scale ∈ [0.65, 1.45]：0.65 为紧凑悬浮窗（~36°），1.00 为舒适办公（~54°），1.45 为影院巨幕（~73°，不裁边）
    const double kRefDist = 2.0;
    const double kRefFovDeg = 54.0;
    double a = (aspect > 0.1) ? (double)aspect : (16.0 / 9.0);
    double sc = (st.scale > 0.2f) ? (double)st.scale : 1.0;
    double base = kRefDist * tan(kRefFovDeg * 3.14159265358979 / 360.0) * sc;
    double halfW, halfH;
    if (a >= 1.0) {
        halfW = base;
        halfH = base / a;
    } else {
        // 竖屏按高度受控缩放，与横屏并排时高度协调
        halfH = base * 0.72;
        halfW = halfH * a;
    }
    if (outHalfW) *outHalfW = (float)halfW;
    if (outHalfH) *outHalfH = (float)halfH;
}

static void ScreenPointLocal(float tX, float tY, const DmSettings& st, float aspect,
                             float arcOffsetMeters, float totalHalfWForCurv, float yOffsetMeters,
                             Vec3* out, bool tiltVert = false) {
    double d = (st.distance >= 0.5f) ? (double)st.distance : 2.0;
    float hwF = 0, hhF = 0;
    DmComputeScreenHalfSize(st, aspect, &hwF, &hhF);
    double halfW = hwF, halfH = hhF;
    (void)totalHalfWForCurv;

    double lxRaw = halfW * (double)tX;
    double lyRaw = halfH * (double)tY;
    double rV = (d > 0.5) ? d : 0.5;

    // 1) 在屏幕自身局部系 (lx, lyRaw, lz) 中生成完全对称、无形变的直立曲面/平面面板
    double cPct = (st.curvature < 0.0f) ? 0.0 : ((st.curvature > 100.0f) ? 1.0 : (double)st.curvature * 0.01);
    double lx = lxRaw;
    double lz = 0.0;
    double Rc = rV;
    if (cPct > 0.002) {
        Rc = rV / cPct;
        double a = lxRaw / Rc;
        lx = Rc * sin(a);
        lz = Rc * (1.0 - cos(a));     // 正 Z 朝向观察者
    }

    // 2) 上下整圈屏幕绕观察者中心 (0, 0, rV) 做纯刚体俯仰旋转：
    //    正视该屏时与主屏几何完全等价，彻底消除四角上翘/梯形形变与侧倾；
    //    中间水平一圈 (tiltVert=false) 保持完全竖直对齐。
    double px = lx;
    double py = (double)yOffsetMeters + lyRaw;
    double pz = lz;
    if (tiltVert && fabs((double)yOffsetMeters) > 0.02) {
        double phi = (double)yOffsetMeters / rV;
        if (phi > 1.05) phi = 1.05;
        if (phi < -1.05) phi = -1.05;
        double cPhi = cos(phi);
        double sPhi = sin(phi);
        double zRel = lz - rV;
        py = lyRaw * cPhi - zRel * sPhi;
        pz = rV + lyRaw * sPhi + zRel * cPhi;
    }

    // 3) 再按水平弧长 arcOffsetMeters 绕圆柱中心轴 (0, y, Rc) 做纯刚体偏航旋转（平面模式直接平移 X）
    //    当 tiltVert=false 时，此步与同心圆柱公式数学上完全恒等；
    //    当 tiltVert=true 时，上下整圈任意水平位置的副屏都无侧倾、无形变地朝向视角中心。
    double x = px + (double)arcOffsetMeters;
    double y = py;
    double z = pz;
    if (cPct > 0.002) {
        double yawC = (double)arcOffsetMeters / Rc;
        double cY = cos(yawC);
        double sY = sin(yawC);
        double zc = Rc - pz;
        x = px * cY + zc * sY;
        z = Rc - (zc * cY - px * sY);
    }

    out->x = (float)x;
    out->y = (float)y;
    out->z = (float)z;
}

void DmBuildScreenMesh(const DmSettings& st, const DmPose& pose, float aspect,
                       std::vector<DmVert>* out, float arcOffsetMeters,
                       float totalHalfWForCurv, float yOffsetMeters, bool tiltVert) {
    out->clear();
    const int N = 64;
    M4 R = M4FromQuat(pose.rot);
    Vec3 grid[2][N + 1];
    for (int i = 0; i <= N; i++) {
        float tX = -1.0f + 2.0f * (float)i / (float)N;
        for (int j = 0; j < 2; j++) {
            float tY = (j == 0) ? 1.0f : -1.0f;
            Vec3 local;
            ScreenPointLocal(tX, tY, st, aspect, arcOffsetMeters, totalHalfWForCurv, yOffsetMeters, &local, tiltVert);
            grid[j][i] = pose.pos + XformDir(R, local);
        }
    }
    for (int i = 0; i < N; i++) {
        float u0 = (float)i / (float)N, u1 = (float)(i + 1) / (float)N;
        DmVert a = { grid[0][i].x, grid[0][i].y, grid[0][i].z,       u0, 0.0f };
        DmVert b = { grid[0][i + 1].x, grid[0][i + 1].y, grid[0][i + 1].z, u1, 0.0f };
        DmVert c = { grid[1][i].x, grid[1][i].y, grid[1][i].z,       u0, 1.0f };
        DmVert dd= { grid[1][i + 1].x, grid[1][i + 1].y, grid[1][i + 1].z, u1, 1.0f };
        out->push_back(a); out->push_back(c); out->push_back(b);
        out->push_back(b); out->push_back(c); out->push_back(dd);
    }
}

void DmBuildFlatQuad(const DmPose& pose, float w, float h, std::vector<DmVert>* out) {
    out->clear();
    M4 R = M4FromQuat(pose.rot);
    Vec3 hw = XformDir(R, Vec3(w * 0.5f, 0, 0));
    Vec3 hh = XformDir(R, Vec3(0, h * 0.5f, 0));
    Vec3 p00 = pose.pos - hw + hh;   // 左上
    Vec3 p10 = pose.pos + hw + hh;
    Vec3 p01 = pose.pos - hw - hh;
    Vec3 p11 = pose.pos + hw - hh;
    DmVert v00 = { p00.x, p00.y, p00.z, 0, 0 };
    DmVert v10 = { p10.x, p10.y, p10.z, 1, 0 };
    DmVert v01 = { p01.x, p01.y, p01.z, 0, 1 };
    DmVert v11 = { p11.x, p11.y, p11.z, 1, 1 };
    out->push_back(v00); out->push_back(v01); out->push_back(v10);
    out->push_back(v10); out->push_back(v01); out->push_back(v11);
}

void DmBuildCursorQuad(const DmSettings& st, const DmPose& pose, float aspect,
                       float u, float v, float sizeX, float sizeY, std::vector<DmVert>* out) {
    out->clear();
    M4 R = M4FromQuat(pose.rot);
    float tX = u * 2.0f - 1.0f;
    float tY = 1.0f - v * 2.0f;
    Vec3 local;
    ScreenPointLocal(tX, tY, st, aspect, 0.0f, 0.0f, 0.0f, &local);
    Vec3 center = pose.pos + XformDir(R, local);
    // 切线（沿曲面）
    Vec3 l2;
    ScreenPointLocal(tX + 0.002f, tY, st, aspect, 0.0f, 0.0f, 0.0f, &l2);
    Vec3 tangent = (pose.pos + XformDir(R, l2)) - center;
    if (tangent.Len() < 1e-6f) tangent = Vec3(1, 0, 0);
    tangent = tangent.Norm();
    Vec3 upLocal = XformDir(R, Vec3(0, 1, 0));
    Vec3 nrm = Vec3(tangent.y * upLocal.z - tangent.z * upLocal.y,
                    tangent.z * upLocal.x - tangent.x * upLocal.z,
                    tangent.x * upLocal.y - tangent.y * upLocal.x).Norm();
    if (nrm.Len() < 0.01f) nrm = Vec3(0, 0, -1);
    Vec3 up = Vec3(nrm.y * tangent.z - nrm.z * tangent.y,
                   nrm.z * tangent.x - nrm.x * tangent.z,
                   nrm.x * tangent.y - nrm.y * tangent.x).Norm();
    Vec3 hx = tangent * (sizeX * 0.5f);
    Vec3 hy = up * (sizeY * 0.5f);
    // Windows 约定：热点就是图标左上角，图标从热点【向右下】展开。
    // （之前把热点当成左边中点，指针整体往下偏了半个图标高）
    Vec3 p00 = center;                       // 左上 = 热点
    Vec3 p10 = center + hx * 2;              // 右上
    Vec3 p01 = center - hy * 2;              // 左下
    Vec3 p11 = center + hx * 2 - hy * 2;     // 右下
    DmVert v00 = { p00.x, p00.y, p00.z, 0, 0 };
    DmVert v10 = { p10.x, p10.y, p10.z, 1, 0 };
    DmVert v01 = { p01.x, p01.y, p01.z, 0, 1 };
    DmVert v11 = { p11.x, p11.y, p11.z, 1, 1 };
    out->push_back(v00); out->push_back(v01); out->push_back(v10);
    out->push_back(v10); out->push_back(v01); out->push_back(v11);
}
