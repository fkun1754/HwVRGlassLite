// dm_fusion.h —— 6 轴重力+陀螺姿态融合 + 静态零速锁定 ZUPT（桌面 3DoF 专用：禁用磁力计防室内漂移）
//
// 输入（来自官方 Hmd.dll 的 getRawPose）：
//   acc  m/s²   静止时指向【重力方向】（即 -Y 世界向上）
//   gyro rad/s  角速度
//   mag  µT     磁力计（桌面相对 3DoF 不使用，彻底避免开机向右/单向磁力漂移）
//
// 约定：世界系 +X 右、+Y 上、+Z 后（-Z 前），与 dm_math.h 一致。
#pragma once
#include <math.h>

struct DmFusion {
    float qw, qx, qy, qz;   // 姿态四元数（体 → 世界）
    float bx, by, bz;       // 陀螺零偏（rad/s）
    float Kp, Ki;
    float gyroGate;         // 陀螺静止死区（rad/s）
    float stillSec;         // 连续静止计时（秒）
    bool  isStill;          // 当前是否处于静止锁定态
    bool  inited;
    bool  attInited;        // 是否已用首帧重力初始化 Pitch/Roll
    int   frames;
    float bootBiasSum[3];
    int   bootBiasCnt;

    void Init() {
        qw = 1; qx = qy = qz = 0;
        bx = by = bz = 0;
        gyroGate = Rad(1.5f);
        Kp = 1.4f;          // 重力校正强度
        Ki = 0.03f;         // 零偏积分
        stillSec = 0.0f;
        isStill = false;
        inited = true;
        attInited = false;
        frames = 0;
        bootBiasSum[0] = bootBiasSum[1] = bootBiasSum[2] = 0.0f;
        bootBiasCnt = 0;
    }

    static void RotQ(float w, float x, float y, float z, const float v[3], float o[3]) {
        float tx = 2.0f * (y * v[2] - z * v[1]);
        float ty = 2.0f * (z * v[0] - x * v[2]);
        float tz = 2.0f * (x * v[1] - y * v[0]);
        o[0] = v[0] + w * tx + (y * tz - z * ty);
        o[1] = v[1] + w * ty + (z * tx - x * tz);
        o[2] = v[2] + w * tz + (x * ty - y * tx);
    }

    static float Rad(float d) { return d * 3.14159265f / 180.0f; }

    static float ClampBias(float b) {
        const float lim = Rad(3.0f);
        return (b > lim) ? lim : ((b < -lim) ? -lim : b);
    }

    void Update(const float acc[3], const float g[3], const float /*mag*/[3], float dt) {
        if (!inited) Init();
        if (dt <= 0.0f || dt > 0.5f) return;
        if (!isfinite(acc[0]) || !isfinite(acc[1]) || !isfinite(acc[2]) ||
            !isfinite(g[0])   || !isfinite(g[1])   || !isfinite(g[2])) return;
        float gRawMag = sqrtf(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
        if (gRawMag > 25.0f) return; // 丢弃损坏的 HID 尖峰包（>1430°/s）

        // Hmd.dll 原始加速度静止时指向 +Y（比力方向 = 世界向上），切勿取反，否则 q 倒置且运动时与陀螺仪反向打架导致画面越转越斜
        float aUp[3] = { acc[0], acc[1], acc[2] };
        float na = sqrtf(aUp[0] * aUp[0] + aUp[1] * aUp[1] + aUp[2] * aUp[2]);
        if (na < 1e-3f) return;
        aUp[0] /= na; aUp[1] /= na; aUp[2] /= na;

        // 首帧直接用重力向量一步对齐 Pitch / Roll（yaw=0），避免开机前几秒缓慢收敛造成视觉漂移
        if (!attInited) {
            attInited = true;
            // 求最短旋转四元数 q 将体坐标 aUp 旋转到世界坐标 (0, 1, 0)
            float dot = aUp[1];
            if (dot > 0.9999f) {
                qw = 1.0f; qx = qy = qz = 0.0f;
            } else if (dot < -0.9995f) {
                qw = 0.0f; qx = 1.0f; qy = 0.0f; qz = 0.0f;
            } else {
                // cross(aUp, (0,1,0)) = (-aUp[2], 0, aUp[0])
                float cx = -aUp[2], cy = 0.0f, cz = aUp[0];
                float w = 1.0f + dot;
                float n = sqrtf(w * w + cx * cx + cy * cy + cz * cz);
                if (n > 1e-6f) { qw = w / n; qx = cx / n; qy = cy / n; qz = cz / n; }
            }
            frames = 1;
            return;
        }

        // 启动前 45 帧（~0.5 秒）快速采集静止陀螺零偏均值，严格限制在真正静止时才采集，避免把缓慢转头误学成零偏导致持续自转
        if (frames <= 45) {
            if (gRawMag < Rad(2.0f) && fabsf(na - 9.81f) < 0.45f) {
                bootBiasSum[0] += g[0];
                bootBiasSum[1] += g[1];
                bootBiasSum[2] += g[2];
                bootBiasCnt++;
                bx = ClampBias(bootBiasSum[0] / (float)bootBiasCnt);
                by = ClampBias(bootBiasSum[1] / (float)bootBiasCnt);
                bz = ClampBias(bootBiasSum[2] / (float)bootBiasCnt);
            }
        }

        float rawGx = g[0] - bx;
        float rawGy = g[1] - by;
        float rawGz = g[2] - bz;
        float rate = sqrtf(rawGx * rawGx + rawGy * rawGy + rawGz * rawGz);

        // 静态检测（ZUPT）：头显静止时锁定偏航并持续微调陀螺零偏
        const float stillThr = (gyroGate > Rad(1.2f)) ? gyroGate : Rad(1.4f);
        const float exitThr  = stillThr * 1.45f;
        bool accStable = (fabsf(na - 9.81f) < 0.45f);
        if (frames > 45) {
            if (!isStill) {
                if (rate < stillThr && accStable) {
                    stillSec += dt;
                    if (stillSec >= 0.22f) isStill = true;
                } else {
                    stillSec = 0.0f;
                }
            } else {
                if (rate > exitThr || !accStable) {
                    isStill = false;
                    stillSec = 0.0f;
                }
            }
        } else {
            isStill = false;
            stillSec = 0.0f;
        }

        // 计算体坐标系下的重力误差 e = aUp × upB（其世界系分量恒垂直于 +Y，纯 Pitch/Roll 修正，绝不引起水平 Yaw 漂移）
        float upB[3];
        float one[3] = { 0, 1, 0 };
        RotQ(qw, -qx, -qy, -qz, one, upB);
        float ex = aUp[1] * upB[2] - aUp[2] * upB[1];
        float ey = aUp[2] * upB[0] - aUp[0] * upB[2];
        float ez = aUp[0] * upB[1] - aUp[1] * upB[0];

        if (isStill) {
            // 静止锁定态：仅在原始角速度处于物理零偏范围内时微调零偏并限幅，防止慢动污染零偏导致自转
            if (gRawMag < Rad(3.0f)) {
                const float biasAlpha = (dt < 0.05f) ? (dt * 0.15f) : 0.008f;
                bx = ClampBias(bx + (g[0] - bx) * biasAlpha);
                by = ClampBias(by + (g[1] - by) * biasAlpha);
                bz = ClampBias(bz + (g[2] - bz) * biasAlpha);
            }

            const float kStill = 1.8f;
            float gx = kStill * ex, gy = kStill * ey, gz = kStill * ez;
            float hd = 0.5f * dt;
            float q0 = qw, q1 = qx, q2 = qy, q3 = qz;
            float n0 = q0 + hd * (-q1 * gx - q2 * gy - q3 * gz);
            float n1 = q1 + hd * ( q0 * gx + q2 * gz - q3 * gy);
            float n2 = q2 + hd * ( q0 * gy - q1 * gz + q3 * gx);
            float n3 = q3 + hd * ( q0 * gz + q1 * gy - q2 * gx);
            float nn = sqrtf(n0 * n0 + n1 * n1 + n2 * n2 + n3 * n3);
            if (nn > 1e-6f) {
                if (n0 < 0.0f) { n0 = -n0; n1 = -n1; n2 = -n2; n3 = -n3; }
                qw = n0 / nn; qx = n1 / nn; qy = n2 / nn; qz = n3 / nn;
            }
            frames++;
            return;
        }

        // 软死区：消除临界角速度微抖，保持连续过渡
        float gx = rawGx, gy = rawGy, gz = rawGz;
        if (gyroGate > 1e-5f && rate < gyroGate) {
            float s = rate / gyroGate;
            s = s * s;
            gx *= s; gy *= s; gz *= s;
        }

        // 自适应重力增益：线加速度平稳时强力锁定水平面，剧烈甩头/冲击时减弱以防瞬时假倾斜
        float accDev = fabsf(na - 9.81f);
        float kpEff = (accDev < 0.8f) ? 2.2f : ((accDev < 2.0f) ? Kp : 0.35f);

        // 零偏积分（仅在非剧烈运动且加速度平稳时，严格限幅在物理零偏范围内）
        if (rate < Rad(40.0f) && accDev < 1.2f) {
            bx = ClampBias(bx - Ki * ex * dt);
            by = ClampBias(by - Ki * ey * dt);
            bz = ClampBias(bz - Ki * ez * dt);
        }

        gx = gx + kpEff * ex;
        gy = gy + kpEff * ey;
        gz = gz + kpEff * ez;

        // q' = 0.5 * q ⊗ (0, g)
        float hd = 0.5f * dt;
        float q0 = qw, q1 = qx, q2 = qy, q3 = qz;
        float n0 = q0 + hd * (-q1 * gx - q2 * gy - q3 * gz);
        float n1 = q1 + hd * ( q0 * gx + q2 * gz - q3 * gy);
        float n2 = q2 + hd * ( q0 * gy - q1 * gz + q3 * gx);
        float n3 = q3 + hd * ( q0 * gz + q1 * gy - q2 * gx);
        float nn = sqrtf(n0 * n0 + n1 * n1 + n2 * n2 + n3 * n3);
        if (nn < 1e-6f) return;
        if (n0 < 0.0f) { n0 = -n0; n1 = -n1; n2 = -n2; n3 = -n3; }
        qw = n0 / nn; qx = n1 / nn; qy = n2 / nn; qz = n3 / nn;
        frames++;
    }

    void EulerDeg(float* yaw, float* pitch, float* roll) const {
        float sinp = 2.0f * (qw * qx - qy * qz);
        if (sinp > 1.0f) sinp = 1.0f;
        if (sinp < -1.0f) sinp = -1.0f;
        *pitch = asinf(sinp) * 57.29578f;
        *roll  = atan2f(2.0f * (qw * qz + qx * qy), 1.0f - 2.0f * (qx * qx + qz * qz)) * 57.29578f;
        *yaw   = atan2f(2.0f * (qw * qy + qx * qz), 1.0f - 2.0f * (qx * qx + qy * qy)) * 57.29578f;
    }
};
