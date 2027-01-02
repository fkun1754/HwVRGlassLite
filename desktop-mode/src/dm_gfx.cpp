// dm_gfx.cpp
#include "dm_gfx.h"
#include "dm_log.h"
#include "../../ar_glasses_hid.h"
#include <dxgi.h>
#include <d3dcompiler.h>
#include <wincodec.h>
#include <stdio.h>
#include <cwctype>

#pragma comment(lib, "d3dcompiler")
#pragma comment(lib, "windowscodecs")

static const char* kHLSL = R"(
cbuffer Frame : register(b0)
{
    row_major float4x4 gVP;
    float4 gTint;     // rgb 染色, a 透明度
    float4 gUv;       // umin, vmin, umax, vmax
    float4 gCur;      // 指针矩形 umin,vmin,umax,vmax（gCurOn>0.5 时生效）
    float4 gRayX;     // 眼的右向量(xyz) + tanHalfX
    float4 gRayY;     // 眼的上向量(xyz) + tanHalfY
    float4 gFwd;      // 眼的前向量(xyz) + 背景模式
    float4 gP;        // 亮度, linearToSrgb(1=FP16线性转sRGB), opaqueSource(1=忽略纹理Alpha), 保留
    float4 gLens;     // 畸变 k1, k2, 1/缩放, 立体视差
    float4 gLens2;    // 官方: k3, k4, k5, d
    float4 gLens3;    // 官方: k0, scale, 模式(1=官方多项式), 保留
    float4 gEye;      // PSBlit: 单眼面板校准(镜像/偏移); PSBg: 当前眼3D世界坐标(xyz) + 时间秒(w)
    float4 gEye2;     // 单眼面板校准: 旋转(弧度), 保留x3
};

struct VSIn { float3 pos : POSITION; float2 uv : TEXCOORD0; };
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

Texture2D gTex : register(t0);
Texture2D gCurTex : register(t1);
SamplerState gSamp : register(s0);

VSOut VSQuad(VSIn i)
{
    VSOut o;
    o.pos = mul(float4(i.pos, 1.0), gVP);
    o.uv = i.uv;
    return o;
}

float4 PSQuad(VSOut i) : SV_TARGET
{
    if (gUv.x < -0.5) return float4(gTint.rgb, gTint.a);   // 纯色矩形（校准图案/面板空间 UI）
    float2 uv = float2(lerp(gUv.x, gUv.z, i.uv.x), lerp(gUv.y, gUv.w, i.uv.y));
    float4 c = gTex.Sample(gSamp, uv);
    if (gP.y > 0.5) {
        // R16G16B16A16_FLOAT（线性 scRGB）→ sRGB，避免暗部/灰阶被压成全黑
        float3 lin = max(c.rgb, 0.0);
        float3 lo = lin * 12.92;
        float3 hi = 1.055 * pow(saturate(lin), 1.0 / 2.4) - 0.055;
        c.rgb = (lin <= 0.0031308) ? lo : hi;
    } else if (gP.w > 0.01) {
        // 5-tap Contrast Adaptive Sharpening (CAS)：提升小字清晰度同时避免白边振铃
        float tw = 1.0, th = 1.0;
        gTex.GetDimensions(tw, th);
        float2 st = float2(1.0 / max(tw, 1.0), 1.0 / max(th, 1.0));
        float3 n = gTex.Sample(gSamp, uv + float2(0.0, -st.y)).rgb;
        float3 s = gTex.Sample(gSamp, uv + float2(0.0,  st.y)).rgb;
        float3 w = gTex.Sample(gSamp, uv + float2(-st.x, 0.0)).rgb;
        float3 e = gTex.Sample(gSamp, uv + float2( st.x, 0.0)).rgb;
        float3 mn = min(c.rgb, min(min(n, s), min(w, e)));
        float3 mx = max(c.rgb, max(max(n, s), max(w, e)));
        float3 amp = saturate(min(mn, 1.0 - mx) / max(mx, 1e-4));
        float3 wt = sqrt(amp) * (-0.16 * saturate(gP.w));
        c.rgb = saturate((c.rgb + (n + s + w + e) * wt) / (1.0 + 4.0 * wt));
    }
    if (gP.z > 0.5) c.a = 1.0;                             // 桌面画面恒不透明，不受 DWM alpha=0 影响
    // 指针已合成进桌面：在桌面 UV 空间里叠加，跟着曲面一起弯
    if (gCur.z > gCur.x && gCur.w > gCur.y &&
        uv.x >= gCur.x && uv.x <= gCur.z && uv.y >= gCur.y && uv.y <= gCur.w) {
        float2 cuv = (uv - gCur.xy) / (gCur.zw - gCur.xy);
        float4 cc = gCurTex.Sample(gSamp, cuv);
        c.rgb = lerp(c.rgb, cc.rgb, cc.a);
        c.a = max(c.a, cc.a);
    }
    c.rgb *= gTint.rgb;
    c.a *= gTint.a;
    return c;
}

struct BgOut { float4 pos : SV_POSITION; float2 ndc : TEXCOORD0; };

BgOut VSBg(uint id : SV_VertexID)
{
    float2 p[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    BgOut o;
    o.pos = float4(p[id], 1.0, 1.0);
    o.ndc = p[id];
    return o;
}

// ---- 镜头畸变补偿：把整只眼的画面当纹理，按径向多项式重采样后再铺到面板 ----
float4 PSBlit(BgOut i) : SV_TARGET
{
    float2 c = i.ndc;                       // -1..1
    float2 s;
    float mask = 1.0;
    if (gLens3.z > 0.5) {
        // 官方 HWVR::HallidayDistortMesh 模型：r² 的五次多项式
        //   q = 面板坐标(米) / d        f = k0 + k1*r2 + k2*r2² + ... + k5*r2⁵
        //   采样点 = f * q / scale
        float kk = 0.0192 / gLens2.w;       // 半面板 0.0192 m / d
        float2 q = c * kk;
        float r2o = dot(q, q);
        mask *= 1.0 - smoothstep(0.985, 1.02, r2o); // 圆外平滑过渡到纯黑，消除边缘涂抹
        float r2c = min(r2o, 1.0);
        float fo = gLens3.x + r2c * (gLens.x + r2c * (gLens.y + r2c * (gLens2.x + r2c * (gLens2.y + r2c * gLens2.z))));
        s = fo * q / gLens3.y * gLens.z;    // gLens.z = 1/额外缩放
    } else {
        float r2 = dot(c, c);
        float f = 1.0 + gLens.x * r2 + gLens.y * r2 * r2;
        s = c * f * gLens.z;                // gLens.z = 1/放大倍数
    }
    float2 q = s;
    if (abs(gEye2.x) > 0.0001) {             // 单眼朝向（官方：右眼相对左眼 180°）
        float ca = cos(gEye2.x), sa = sin(gEye2.x);
        q = float2(q.x * ca - q.y * sa, q.x * sa + q.y * ca);
    }
    if (gEye.x > 0.5) q.x = -q.x;            // 左右镜像
    if (gEye.y > 0.5) q.y = -q.y;            // 上下镜像
    q.x += gEye.z; q.y += gEye.w;            // 像素级微调（归一化）
    float2 uv = float2(q.x * 0.5 + 0.5, 1.0 - (q.y * 0.5 + 0.5));
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || mask <= 0.001) return float4(0, 0, 0, 1);
    float edge = saturate(min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y)) * 80.0);
    float4 col = gTex.Sample(gSamp, uv);
    return float4(col.rgb * (mask * edge), 1.0);
}

// 射线-球面求交：返回 (tNear, tFar)，未命中返回 (-1, -1)
float2 IntersectSphere2(float3 ro, float3 rd, float3 center, float radius)
{
    float3 oc = ro - center;
    float b = dot(oc, rd);
    float c = dot(oc, oc) - radius * radius;
    float disc = b * b - c;
    if (disc < 0.0) return float2(-1.0, -1.0);
    float s = sqrt(disc);
    return float2(-b - s, -b + s);
}

float Hash31(float3 p)
{
    return frac(sin(dot(p, float3(127.1, 311.7, 74.7))) * 43758.5453123);
}

float3 StarLayer(float3 dir, float scale, float threshold, float timeSec, float twinkleAmt, float sharpness)
{
    float3 sp = dir * scale;
    float3 cell = floor(sp);
    float h1 = Hash31(cell);
    if (h1 < threshold) return float3(0.0, 0.0, 0.0);
    float h2 = Hash31(cell + float3(19.19, 7.31, 41.7));
    float h3 = Hash31(cell + float3(53.7, 97.1, 13.3));
    float3 jitter = (float3(h1, h2, h3) - 0.5) * 0.62;
    float3 diff = frac(sp) - 0.5 - jitter;
    float d2 = dot(diff, diff);
    float core = exp(-d2 * sharpness);
    float mag = saturate((h1 - threshold) / max(1.0 - threshold, 1e-4));
    float tw = 1.0 - twinkleAmt + twinkleAmt * sin(timeSec * (1.1 + h2 * 2.1) + h3 * 62.8318);
    float3 tint = lerp(float3(1.00, 0.88, 0.72), float3(0.76, 0.88, 1.00), h2);
    return tint * (core * (0.45 + 0.55 * mag) * tw);
}

float4 PSBg(BgOut i) : SV_TARGET
{
    float3 d = normalize(gFwd.xyz + gRayX.xyz * (i.ndc.x * gRayX.w) + gRayY.xyz * (i.ndc.y * gRayY.w));
    float3 eyePos = gEye.xyz;
    float timeSec = gEye.w;
    float br = gP.x;
    int mode = (int)gFwd.w;
    float3 rgb = float3(0.0, 0.0, 0.0);
    if (mode == 9) {
        rgb = float3(0.0, 0.0, 0.0);            // 纯黑 360°（黑底）
    } else if (mode == 2) {
        float u = atan2(d.x, -d.z) / 6.2831853 + 0.5;
        float v = acos(clamp(d.y, -1.0, 1.0)) / 3.14159265;
        rgb = gTex.Sample(gSamp, float2(u, v)).rgb;
    } else if (mode >= 3 && mode <= 8) {
        // 3=360 2D  4=180 2D  5=360 左眼  6=360 右眼  7=180 左眼  8=180 右眼
        bool stereo = (mode >= 5);
        bool half180 = (mode == 4) || (mode >= 7);
        float az = atan2(d.x, -d.z);
        float u;
        if (half180) {
            // 180° 图：背面镜像一份，形成完整 360° 视野
            float a = abs(az);                       // 0..pi
            if (a > 1.5707963) a = 3.14159265 - a;    // |az|>90° 折回去
            u = a / 3.14159265 + 0.5;                 // 0..1
        } else {
            u = az / 6.2831853 + 0.5;
        }
        float v = acos(clamp(d.y, -1.0, 1.0)) / 3.14159265;
        if (stereo) {
            float uu = u * 0.5 + ((mode == 6 || mode == 8) ? 0.5 : 0.0);
            rgb = gTex.Sample(gSamp, float2(uu, v)).rgb;
        } else {
            rgb = gTex.Sample(gSamp, float2(u, v)).rgb;
        }
    } else if (mode == 10) {
        // ---- 内置 3D 明亮云端观景露台（晴朗晨空、流云、远山层峦、石柱回廊、水景倒影与绿植景物） ----
        float3 sunDir = normalize(float3(-0.54, 0.40, -0.74));
        float h = clamp(d.y, -1.0, 1.0);

        // 1) 晴朗偏亮的暖晨天空渐变 + 柔和太阳与光晕
        float3 zenithCol = float3(0.50, 0.72, 0.94);
        float3 midSkyCol = float3(0.76, 0.87, 0.96);
        float3 horizCol  = float3(0.94, 0.92, 0.88);
        float3 lowSkyCol = float3(0.84, 0.87, 0.90);
        float3 sky = (h >= 0.0)
            ? lerp(horizCol, lerp(midSkyCol, zenithCol, pow(saturate(h), 0.72)), pow(saturate(h), 0.48))
            : lerp(horizCol, lowSkyCol, pow(saturate(-h), 0.65));

        float sunDot = saturate(dot(d, sunDir));
        float sunGlow = pow(sunDot, 10.0) * 0.24 + pow(sunDot, 96.0) * 0.42;
        float sunDisc = smoothstep(0.9985, 0.9994, sunDot);
        sky += float3(1.00, 0.94, 0.82) * (sunGlow + sunDisc * 0.55);

        // 2) 多层柔和日光积云（高空缓慢飘动）
        if (d.y > 0.025) {
            float tC1 = 26.0 / max(d.y, 0.03);
            float2 cUV1 = (eyePos.xz + d.xz * tC1) * 0.018 + float2(timeSec * 0.0045, timeSec * 0.0018);
            float cn1 = 0.50 * sin(cUV1.x * 2.1 + cos(cUV1.y * 1.9))
                      + 0.30 * cos(cUV1.x * 4.7 - cUV1.y * 3.8 + 1.1)
                      + 0.20 * sin(cUV1.x * 9.3 + cUV1.y * 8.1);
            float cloud1 = smoothstep(0.18, 0.72, cn1 * 0.5 + 0.5) * smoothstep(0.025, 0.16, d.y) * smoothstep(0.95, 0.35, d.y);

            float tC2 = 44.0 / max(d.y, 0.04);
            float2 cUV2 = (eyePos.xz + d.xz * tC2) * 0.011 + float2(-timeSec * 0.0025, timeSec * 0.0032) + float2(3.7, -2.1);
            float cn2 = 0.55 * cos(cUV2.x * 2.5 + sin(cUV2.y * 2.3))
                      + 0.45 * sin(cUV2.x * 5.4 + cUV2.y * 4.9);
            float cloud2 = smoothstep(0.24, 0.78, cn2 * 0.5 + 0.5) * smoothstep(0.04, 0.22, d.y) * smoothstep(0.96, 0.40, d.y);

            float3 cloudLit = lerp(float3(0.95, 0.96, 0.98), float3(1.00, 0.97, 0.91), pow(sunDot, 2.0) * 0.6);
            float3 cloudShd = float3(0.76, 0.83, 0.91);
            float3 cCol1 = lerp(cloudShd, cloudLit, saturate(0.55 + 0.45 * sunDot + 0.20 * cn1));
            sky = lerp(sky, cloudLit * 0.98, cloud2 * 0.42);
            sky = lerp(sky, cCol1, cloud1 * 0.68);
        }

        // 3) 360° 远景层峦群山与晨雾（远山青蓝 + 中景翠灰 + 阳面微光）
        float az = atan2(d.x, -d.z);
        float ridgeFar = 0.075 + 0.042 * sin(az * 3.0 + 0.6) + 0.024 * cos(az * 7.0 - 1.2)
                       + 0.012 * sin(az * 13.0 + 2.4) + 0.006 * cos(az * 23.0);
        float ridgeMid = 0.042 + 0.028 * cos(az * 4.0 - 0.9) + 0.016 * sin(az * 9.0 + 0.5)
                       + 0.008 * cos(az * 17.0 - 1.7);
        float ridgeNear = 0.018 + 0.014 * sin(az * 5.0 + 1.8) + 0.009 * cos(az * 11.0 + 0.3);

        rgb = sky;
        if (d.y < ridgeFar + 0.008) {
            float mFar = smoothstep(ridgeFar + 0.006, ridgeFar - 0.004, d.y);
            float slopeF = cos(az * 3.0 + 0.6) * 0.5 + 0.5;
            float3 farCol = lerp(float3(0.68, 0.78, 0.88), float3(0.84, 0.88, 0.92), saturate(0.45 + 0.35 * slopeF + 0.25 * sunDot));
            float mistF = smoothstep(-0.02, ridgeFar, d.y);
            rgb = lerp(rgb, lerp(horizCol, farCol, 0.35 + 0.65 * mistF), mFar);
        }
        if (d.y < ridgeMid + 0.006) {
            float mMid = smoothstep(ridgeMid + 0.005, ridgeMid - 0.003, d.y);
            float slopeM = sin(az * 4.0 - 0.9) * 0.5 + 0.5;
            float3 midCol = lerp(float3(0.54, 0.66, 0.74), float3(0.72, 0.79, 0.76), saturate(0.40 + 0.40 * slopeM + 0.20 * sunDot));
            float mistM = smoothstep(-0.01, ridgeMid, d.y);
            rgb = lerp(rgb, lerp(horizCol, midCol, 0.42 + 0.58 * mistM), mMid);
        }
        if (d.y < ridgeNear + 0.005) {
            float mNear = smoothstep(ridgeNear + 0.004, ridgeNear - 0.002, d.y);
            float3 nearCol = lerp(float3(0.44, 0.58, 0.52), float3(0.62, 0.72, 0.60), saturate(0.50 + 0.35 * sunDot));
            rgb = lerp(rgb, lerp(float3(0.82, 0.86, 0.85), nearCol, 0.72), mNear);
        }

        // 4) 3D 立体露台地面（y = -1.65）：暖米石材圆台 + 环绕水景倒影池 + 低矮玻璃石材护栏
        float bestT = 1e9;
        float dyFloor = min(d.y, -0.0005);
        float tFloor = (-1.65 - eyePos.y) / dyFloor;
        if (d.y < -0.001 && tFloor > 0.05) {
            float3 pFloor = eyePos + d * tFloor;
            float2 xz = pFloor.xz;
            float rFloor = length(xz);
            float2 fwXZ = max(fwidth(xz), float2(1e-4, 1e-4));
            float maxFw = max(fwXZ.x, fwXZ.y);
            float fwRF = max(fwidth(rFloor), 1e-4);

            if (rFloor < 8.4) {
                bestT = tFloor;
                // 内圈暖米洞石露台（R <= 5.4m）与外圈石步道（R = 7.4..8.4m）
                float2 tileG = abs(frac(xz * 0.85 - 0.5) - 0.5) / (fwXZ * 0.85);
                float tileLine = (1.0 - saturate(min(tileG.x, tileG.y) - 0.25)) * saturate(1.0 - maxFw * 2.4);
                float stoneTex = 0.5 + 0.25 * sin(xz.x * 3.7 + cos(xz.y * 4.1)) + 0.25 * cos(xz.x * 8.3 - xz.y * 7.9);
                float3 stoneCol = lerp(float3(0.86, 0.84, 0.79), float3(0.92, 0.90, 0.86), stoneTex * 0.65);
                stoneCol = lerp(stoneCol, float3(0.75, 0.72, 0.67), tileLine * 0.35);

                // 露台中心淡雅石材圆环饰纹（R = 2.6m, 5.25m）
                float ringIn = 1.0 - smoothstep(0.025, 0.025 + fwRF * 1.5, abs(rFloor - 2.6));
                float ringRim = 1.0 - smoothstep(0.09, 0.09 + fwRF * 1.5, abs(rFloor - 5.35));
                stoneCol = lerp(stoneCol, float3(0.76, 0.73, 0.66), ringIn * 0.45);
                stoneCol = lerp(stoneCol, float3(0.80, 0.77, 0.72), ringRim * 0.55);

                // 环形静水倒影池（R = 5.45m .. 7.35m）：柔和微波 + 真实反射天空与阳光
                float inPool = smoothstep(5.40, 5.52, rFloor) * smoothstep(7.42, 7.28, rFloor);
                if (inPool > 0.001) {
                    float rip = sin(rFloor * 14.0 - timeSec * 1.4) * 0.008
                              + cos(xz.x * 7.5 + xz.y * 6.2 + timeSec * 1.1) * 0.006;
                    float3 wN = normalize(float3(rip, 1.0, rip * 0.8));
                    float3 reflD = reflect(d, wN);
                    float reflH = saturate(reflD.y);
                    float3 reflSky = lerp(horizCol, zenithCol, pow(reflH, 0.55));
                    float reflSun = pow(saturate(dot(reflD, sunDir)), 48.0) * 0.55;
                    float fresnel = 0.25 + 0.75 * pow(1.0 - saturate(dot(-d, wN)), 3.2);
                    float3 waterDeep = float3(0.46, 0.66, 0.74);
                    float3 waterCol = lerp(waterDeep, reflSky, saturate(fresnel * 0.78 + 0.18)) + float3(1.0, 0.95, 0.84) * reflSun;
                    stoneCol = lerp(stoneCol, waterCol, inPool);
                }

                // 柔和太阳光落影（给左右两处绿植花坛与柱列底部增加接触阴影）
                float shL = exp(-dot(xz - float2(-4.2, -4.5), xz - float2(-4.2, -4.5)) * 0.55);
                float shR = exp(-dot(xz - float2( 4.3, -4.3), xz - float2( 4.3, -4.3)) * 0.55);
                float shBL = exp(-dot(xz - float2(-5.4, 2.2), xz - float2(-5.4, 2.2)) * 0.65);
                float shBR = exp(-dot(xz - float2( 5.4, 2.4), xz - float2( 5.4, 2.4)) * 0.65);
                stoneCol *= (1.0 - saturate(shL + shR + shBL + shBR) * 0.20);

                float edgeFade = smoothstep(8.4, 8.15, rFloor);
                float distF = length(pFloor - eyePos);
                float fogF = exp(-distF * 0.025);
                rgb = lerp(rgb, lerp(horizCol, stoneCol, fogF), edgeFade);
            } else {
                // 露台外的广阔云海/晨雾谷地
                float distF = length(pFloor - eyePos);
                float mist = exp(-distF * 0.032);
                float2 vUV = xz * 0.05 + float2(timeSec * 0.008, 0.0);
                float vCloud = 0.5 + 0.5 * sin(vUV.x * 1.7 + cos(vUV.y * 1.5));
                float3 valleyCol = lerp(float3(0.84, 0.89, 0.93), float3(0.95, 0.94, 0.92), vCloud * 0.55);
                rgb = lerp(horizCol, valleyCol, saturate(mist * 0.55 + 0.35));
            }
        }

        // 5) 3D 立体建筑柱廊与顶环凉棚（R = 7.8m，12 根浅米色建筑立柱 + 顶部采光环梁）
        // 顶部采光环梁（y = 3.1m，R = 7.45..8.15m）
        if (abs(d.y) > 0.001) {
            float tRoof = (3.10 - eyePos.y) / d.y;
            if (tRoof > 0.1 && tRoof < bestT) {
                float3 pR = eyePos + d * tRoof;
                float rR = length(pR.xz);
                if (rR >= 7.35 && rR <= 8.20) {
                    bestT = tRoof;
                    float angR = atan2(pR.x, -pR.z);
                    float slat = smoothstep(0.2, 0.8, 0.5 + 0.5 * cos(angR * 48.0));
                    float3 beamCol = lerp(float3(0.84, 0.81, 0.76), float3(0.93, 0.91, 0.88), slat * 0.45);
                    rgb = lerp(horizCol, beamCol, exp(-tRoof * 0.02));
                }
            }
        }

        // 12 根环形立体石柱（真实射线-圆柱求交，均匀分布在 R = 7.8m，避开正前方视角）
        for (int ci = 0; ci < 12; ci++) {
            float ca = ((float)ci + 0.5) * (6.2831853 / 12.0);
            float2 cCenter = float2(sin(ca) * 7.8, -cos(ca) * 7.8);
            float2 oc = eyePos.xz - cCenter;
            float aC = dot(d.xz, d.xz);
            if (aC > 1e-6) {
                float bC = dot(oc, d.xz);
                float cC = dot(oc, oc) - 0.17 * 0.17;
                float disc = bC * bC - aC * cC;
                if (disc > 0.0) {
                    float tCol = (-bC - sqrt(disc)) / aC;
                    if (tCol > 0.1 && tCol < bestT) {
                        float yCol = eyePos.y + d.y * tCol;
                        if (yCol >= -1.65 && yCol <= 3.10) {
                            bestT = tCol;
                            float3 pC = eyePos + d * tCol;
                            float3 nC = normalize(float3(pC.x - cCenter.x, 0.0, pC.z - cCenter.y));
                            float ndl = saturate(dot(nC, sunDir));
                            float rim = pow(1.0 - saturate(dot(nC, -d)), 2.5);
                            float baseBand = smoothstep(-1.35, -1.55, yCol) + smoothstep(2.85, 3.05, yCol);
                            float3 colSurf = lerp(float3(0.76, 0.77, 0.79), float3(0.95, 0.93, 0.89), 0.35 + 0.65 * ndl);
                            colSurf = lerp(colSurf, float3(0.84, 0.82, 0.78), saturate(baseBand) * 0.45);
                            colSurf += float3(0.08, 0.09, 0.10) * rim;
                            rgb = lerp(horizCol, colSurf, exp(-tCol * 0.022));
                        }
                    }
                }
            }
        }

        // 6) 露台周边 3D 景观绿植盆栽与雕塑景石（位于左右侧视野，不遮挡正中桌面）
        // 4 组景观树冠/灌木 + 石质花盆（真实球体求交，带日光受光面与柔和投影）
        float3 bushPos[6] = {
            float3(-4.2, -0.58, -4.5), float3(-4.55, -0.82, -4.15),
            float3( 4.3, -0.52, -4.3), float3( 4.65, -0.80, -3.95),
            float3(-5.4, -0.68,  2.2), float3( 5.4,  -0.65,  2.4)
        };
        float bushRad[6] = { 0.62, 0.44, 0.66, 0.45, 0.58, 0.60 };
        float3 potPos[4] = {
            float3(-4.2, -1.32, -4.5), float3(4.3, -1.32, -4.3),
            float3(-5.4, -1.35,  2.2), float3(5.4, -1.35,  2.4)
        };

        // 石质圆花盆
        for (int pi = 0; pi < 4; pi++) {
            float2 tsPot = IntersectSphere2(eyePos, d, potPos[pi], 0.42);
            if (tsPot.x > 0.1 && tsPot.x < bestT) {
                float3 pP = eyePos + d * tsPot.x;
                if (pP.y >= -1.65 && pP.y <= -1.02) {
                    bestT = tsPot.x;
                    float3 nP = normalize(pP - potPos[pi]);
                    float ndl = saturate(dot(nP, sunDir));
                    float3 potCol = lerp(float3(0.68, 0.65, 0.60), float3(0.88, 0.85, 0.80), 0.30 + 0.70 * ndl);
                    rgb = lerp(horizCol, potCol, exp(-tsPot.x * 0.025));
                }
            }
        }
        // 柔和层次绿植树冠
        for (int bi = 0; bi < 6; bi++) {
            float2 tsB = IntersectSphere2(eyePos, d, bushPos[bi], bushRad[bi]);
            if (tsB.x > 0.1 && tsB.x < bestT) {
                bestT = tsB.x;
                float3 pB = eyePos + d * tsB.x;
                float3 nB = normalize(pB - bushPos[bi]);
                float leafTex = 0.5 + 0.28 * sin(pB.x * 16.0 + pB.z * 14.0) + 0.22 * cos(pB.y * 18.0 - pB.x * 11.0);
                float ndl = saturate(dot(nB, sunDir) * 0.65 + 0.35);
                float3 shadeLeaf = float3(0.28, 0.46, 0.34);
                float3 litLeaf   = float3(0.56, 0.74, 0.46);
                float3 bCol = lerp(shadeLeaf, litLeaf, saturate(ndl * 0.78 + leafTex * 0.25));
                float rimB = pow(1.0 - saturate(dot(nB, -d)), 2.8);
                bCol += float3(0.16, 0.20, 0.10) * rimB * ndl;
                rgb = lerp(horizCol, bCol, exp(-tsB.x * 0.022));
            }
        }

        // 7) 露台玻璃护栏（R = 7.65m，高度 y = -1.65 .. -0.82m，轻微晴空反光）
        {
            float aG = dot(d.xz, d.xz);
            if (aG > 1e-6) {
                float bG = dot(eyePos.xz, d.xz);
                float cG = dot(eyePos.xz, eyePos.xz) - 7.65 * 7.65;
                float discG = bG * bG - aG * cG;
                if (discG > 0.0) {
                    float tG = (-bG + sqrt(discG)) / aG;
                    if (tG > 0.1 && tG < bestT) {
                        float yG = eyePos.y + d.y * tG;
                        if (yG >= -1.65 && yG <= -0.80) {
                            float railTop = smoothstep(-0.86, -0.80, yG);
                            float3 glassCol = lerp(float3(0.84, 0.91, 0.96), float3(0.76, 0.73, 0.68), railTop);
                            float alphaG = lerp(0.18, 0.85, railTop);
                            rgb = lerp(rgb, glassCol, alphaG);
                        }
                    }
                }
            }
        }
    } else if (mode == 1) {
        // ---- 3D 立体宇宙星空（多层视差星海 + 银河星云 + 立体环状巨行星 + 蔚蓝星球与卫星） ----
        // 1) 深空夜蓝/玄黑渐变 + 斜向银河星云带
        float3 spaceCol = lerp(float3(0.012, 0.017, 0.036), float3(0.004, 0.007, 0.018), saturate(d.y * 0.5 + 0.5));
        float3 galN = normalize(float3(0.32, 0.78, 0.54));
        float galLat = dot(d, galN);
        float band = exp(-galLat * galLat * 10.5);
        float n1 = 0.5 + 0.5 * sin(d.x * 4.3 + d.z * 3.1 + sin(d.y * 5.2) * 0.8);
        float n2 = 0.5 + 0.5 * cos(d.x * 7.7 - d.y * 6.4 + d.z * 5.3);
        float n3 = 0.5 + 0.5 * sin(d.z * 11.5 + d.y * 9.2 - d.x * 8.1);
        float neb = band * (0.45 * n1 + 0.35 * n2 + 0.20 * n3);
        float dust = exp(-galLat * galLat * 46.0) * smoothstep(0.36, 0.84, n2 * 0.6 + n3 * 0.4);
        float3 nebCol = lerp(float3(0.042, 0.068, 0.150), float3(0.072, 0.118, 0.195), n1)
                      + float3(0.058, 0.032, 0.098) * (n2 * band);
        spaceCol += nebCol * neb * 0.52;
        spaceCol *= (1.0 - dust * 0.36);

        // 2) 3D 立体多层视差星海（R = 25m 近景 / R = 80m 中景 / 无穷远星海）
        float2 tsNear = IntersectSphere2(eyePos, d, float3(0.0, 0.0, 0.0), 25.0);
        float3 dirNear = normalize(eyePos + d * max(tsNear.y, 1.0));
        float2 tsMid  = IntersectSphere2(eyePos, d, float3(0.0, 0.0, 0.0), 80.0);
        float3 dirMid  = normalize(eyePos + d * max(tsMid.y, 1.0));

        spaceCol += StarLayer(dirNear, 40.0,  0.966, timeSec, 0.16,  88.0) * 0.82;
        spaceCol += StarLayer(dirMid,  92.0,  0.954, timeSec, 0.12, 118.0) * 0.54;
        spaceCol += StarLayer(d,       180.0, 0.942, timeSec, 0.08, 140.0) * (0.36 + band * 0.26);

        rgb = spaceCol;

        // 统一宇宙主光源方向（前左上方照射，产生清晰立体明暗交界与行星环投影）
        float3 sunDir = normalize(float3(-0.58, 0.46, 0.67));

        // 3) 3D 立体土星风格环状气态巨行星（右上方偏侧，避开正中桌面）
        float3 P1 = float3(6.8, 3.4, -14.5);
        float  R1 = 2.15;
        float3 ringN = normalize(float3(0.22, 0.92, 0.31));
        float2 tsP1 = IntersectSphere2(eyePos, d, P1, R1);
        bool hitP1 = (tsP1.x > 0.0);

        // 倾斜行星环平面求交（内外径 1.35R .. 2.35R）
        bool hitRing = false;
        float tRing = 1e9;
        float3 ringCol = float3(0.0, 0.0, 0.0);
        float ringAlpha = 0.0;
        float rDenom = dot(d, ringN);
        if (abs(rDenom) > 1e-4) {
            float tr = dot(P1 - eyePos, ringN) / rDenom;
            if (tr > 0.0) {
                float3 pr = eyePos + d * tr;
                float rDist = length(pr - P1);
                float rIn = 1.35 * R1;
                float rOut = 2.35 * R1;
                if (rDist >= rIn && rDist <= rOut) {
                    hitRing = true;
                    tRing = tr;
                    float u = (rDist - rIn) / (rOut - rIn);
                    float edgeFade = smoothstep(0.0, 0.05, u) * smoothstep(1.0, 0.94, u);
                    // 卡西尼环缝 + 多层细环纹
                    float cassini = 1.0 - 0.88 * exp(-pow((u - 0.655) / 0.028, 2.0));
                    float ringlets = 0.72 + 0.18 * sin(u * 48.0) + 0.10 * cos(u * 114.0);
                    float3 baseRing = lerp(float3(0.84, 0.77, 0.64), float3(0.66, 0.58, 0.48), u);
                    // 行星本体投射到光环上的真实阴影
                    float3 toP1 = P1 - pr;
                    float projSun = dot(toP1, sunDir);
                    float ringLit = 1.0;
                    if (projSun > 0.0) {
                        float perpD = length(toP1 - sunDir * projSun);
                        ringLit = smoothstep(R1 * 0.94, R1 * 1.05, perpD);
                    }
                    ringCol = baseRing * (0.14 + 0.82 * ringLit);
                    ringAlpha = saturate(edgeFade * cassini * ringlets * 0.76);
                }
            }
        }

        float3 p1Shade = float3(0.0, 0.0, 0.0);
        if (hitP1) {
            float3 pHit = eyePos + d * tsP1.x;
            float3 n = normalize(pHit - P1);
            float lat = dot(n, ringN);
            float turb = 0.032 * sin(dot(n, float3(7.0, 3.0, 9.0)) * 2.5)
                       + 0.016 * cos(dot(n, float3(-5.0, 8.0, 4.0)) * 5.0);
            float bLat = lat + turb;
            float b1 = 0.5 + 0.5 * sin(bLat * 18.0);
            float b2 = 0.5 + 0.5 * cos(bLat * 34.0 + 1.2);
            float3 pCol = lerp(float3(0.70, 0.56, 0.41), float3(0.90, 0.82, 0.66), b1);
            pCol = lerp(pCol, float3(0.60, 0.47, 0.35), b2 * 0.32 * smoothstep(0.1, 0.75, abs(lat)));
            // 光环在行星表面投射的微弱阴影
            float ringSh = 1.0;
            float sdDen = dot(sunDir, ringN);
            if (abs(sdDen) > 1e-4) {
                float tsh = dot(P1 - pHit, ringN) / sdDen;
                if (tsh > 0.0) {
                    float rs = length((pHit + sunDir * tsh) - P1);
                    if (rs >= 1.35 * R1 && rs <= 2.35 * R1) ringSh = 0.72;
                }
            }
            float ndl = saturate(dot(n, sunDir));
            float diff = pow(ndl, 0.85) * ringSh;
            float ndv = saturate(dot(n, -d));
            float fres = pow(1.0 - ndv, 3.2);
            p1Shade = pCol * (0.045 + 0.84 * diff) + float3(0.94, 0.79, 0.54) * fres * (0.10 + 0.34 * ndl);
        }

        // 正确处理行星本体与光环的前后遮挡深度
        if (hitP1) {
            rgb = p1Shade;
            if (hitRing && tRing < tsP1.x) {
                rgb = lerp(rgb, ringCol, ringAlpha);
            }
        } else if (hitRing) {
            rgb = lerp(rgb, ringCol, ringAlpha);
        }

        // 4) 3D 立体蔚蓝星球 + 伴行银灰小卫星（左上方偏侧）
        float3 P2 = float3(-7.4, 2.3, -15.5);
        float  R2 = 1.45;
        float2 tsP2 = IntersectSphere2(eyePos, d, P2, R2);
        bool hitP2 = (tsP2.x > 0.0);

        // 蔚蓝星球外层微弱大气辉光
        if (!hitP2) {
            float3 toP2 = P2 - eyePos;
            float proj2 = dot(toP2, d);
            if (proj2 > 0.0) {
                float perp2 = length(toP2 - d * proj2);
                float halo = exp(-max(perp2 / R2 - 1.0, 0.0) * 14.0) * smoothstep(1.25 * R2, R2, perp2);
                rgb += float3(0.16, 0.44, 0.88) * halo * 0.22;
            }
        } else {
            float3 pHit = eyePos + d * tsP2.x;
            float3 n = normalize(pHit - P2);
            float landN = sin(n.x * 3.8 + n.z * 2.9) * cos(n.y * 4.2 - n.x * 2.1)
                        + 0.45 * sin(n.x * 8.5 - n.y * 6.3 + n.z * 7.1);
            float landMask = smoothstep(0.18, 0.52, landN);
            float3 ocean = lerp(float3(0.05, 0.16, 0.36), float3(0.09, 0.30, 0.56), saturate(0.5 + 0.5 * n.y));
            float3 land  = lerp(float3(0.16, 0.34, 0.30), float3(0.32, 0.42, 0.34), saturate(landN));
            float3 surf  = lerp(ocean, land, landMask * 0.65);
            float cloudN = 0.5 + 0.5 * sin(n.y * 9.5 + sin(n.x * 5.2 + n.z * 4.7) * 1.4)
                         * cos(n.x * 6.1 - n.z * 5.8 + timeSec * 0.015);
            float clouds = smoothstep(0.56, 0.85, cloudN);
            surf = lerp(surf, float3(0.84, 0.90, 0.96), clouds * 0.58);
            float ndl = saturate(dot(n, sunDir));
            float ndv = saturate(dot(n, -d));
            float fres = pow(1.0 - ndv, 2.7);
            float spec = pow(saturate(dot(reflect(-sunDir, n), -d)), 24.0) * (1.0 - landMask) * (1.0 - clouds) * 0.24;
            rgb = surf * (0.04 + 0.82 * ndl) + float3(0.55, 0.78, 1.00) * spec
                + float3(0.24, 0.58, 1.00) * fres * (0.18 + 0.62 * ndl);
        }

        // 伴行 3D 银灰小卫星（深度优先遮挡远景星球）
        float3 P3 = float3(-5.1, 3.5, -13.2);
        float  R3 = 0.36;
        float2 tsP3 = IntersectSphere2(eyePos, d, P3, R3);
        if (tsP3.x > 0.0 && (!hitP2 || tsP3.x < tsP2.x)) {
            float3 pHit = eyePos + d * tsP3.x;
            float3 n = normalize(pHit - P3);
            float m1 = 0.5 + 0.5 * sin(n.x * 9.0 + n.y * 7.0) * cos(n.z * 8.0 - n.x * 5.0);
            float m2 = 0.5 + 0.5 * sin(n.x * 21.0 - n.y * 17.0 + n.z * 19.0);
            float3 moonAlb = lerp(float3(0.46, 0.48, 0.52), float3(0.76, 0.78, 0.82), m1 * 0.70 + m2 * 0.30);
            float ndl = saturate(dot(n, sunDir));
            float ndv = saturate(dot(n, -d));
            float fres = pow(1.0 - ndv, 3.5);
            rgb = moonAlb * (0.045 + 0.85 * ndl) + float3(0.70, 0.76, 0.86) * fres * 0.08 * ndl;
        }
    } else {
        float t = saturate(d.y * 0.5 + 0.5);
        float3 top = float3(0.020, 0.028, 0.055);
        float3 bot = float3(0.135, 0.150, 0.200);
        rgb = lerp(bot, top, pow(t, 1.3));
    }
    return float4(rgb * br, 1.0);
}

cbuffer PassCB : register(b1)
{
    float4 gAtw0;   // atw row 0 (xyz), tanX (w)
    float4 gAtw1;   // atw row 1 (xyz), tanY (w)
    float4 gAtw2;   // atw row 2 (xyz), dx   (w)
    float4 gCam0;   // camR row 0 (xyz), gain (w)
    float4 gCam1;   // camR row 1 (xyz), eyeOffsetU (w)
    float4 gCam2;   // camR row 2 (xyz), mirrorX (w)
    float4 gIntr;   // fx, fy, cx, cy
    float4 gDist;   // k0, k1, k3, k4
    float4 gExtra;  // x = invGamma (1/1.5)
};

// ---- 6DoF 双目透视着色器：3DoF ATW + IPD 重投影 + Bouguet 立体校正 + FTheta 鱼眼采样 + Gamma 1.5 ----
float4 PSPass(BgOut i) : SV_TARGET
{
    float rx = i.ndc.x * gAtw0.w;
    if (gCam2.w > 0.5) rx = -rx;
    float ry = -i.ndc.y * gAtw1.w;
    float3 dNow = float3(rx, ry, 1.0);
    float3 dCap = float3(dot(gAtw0.xyz, dNow), dot(gAtw1.xyz, dNow), dot(gAtw2.xyz, dNow));
    if (dCap.z <= 0.05) return float4(0.0, 0.0, 0.0, 1.0);

    float3 pRect = float3(dCap.x / dCap.z + gAtw2.w, dCap.y / dCap.z, 1.0);
    float3 pc = float3(dot(gCam0.xyz, pRect), dot(gCam1.xyz, pRect), dot(gCam2.xyz, pRect));
    if (pc.z <= 0.05) return float4(0.0, 0.0, 0.0, 1.0);
    float2 p = pc.xy / pc.z;

    float r = length(p);
    float th = min(atan(r), 1.25);
    float t2 = th * th;
    float t3 = th * t2;
    float t5 = t3 * t2;
    float t7 = t5 * t2;
    float t9 = t7 * t2;
    float rd = th + gDist.x * t3 + gDist.y * t5 + gDist.z * t7 + gDist.w * t9;
    float s = (r > 1e-5) ? (rd / r) : 1.0;

    float su = (p.x * s * gIntr.x + gIntr.z) * (1.0 / 640.0);
    float sv = (p.y * s * gIntr.y + gIntr.w) * (1.0 / 480.0);
    if (su <= 0.002 || su >= 0.998 || sv <= 0.002 || sv >= 0.998)
        return float4(0.0, 0.0, 0.0, 1.0);

    float edge = saturate(min(min(su, 1.0 - su), min(sv, 1.0 - sv)) * 40.0);
    float uTex = gCam1.w + clamp(su, 0.001, 0.999) * 0.5;
    float yVal = gTex.Sample(gSamp, float2(uTex, sv)).r;
    float lin = saturate(yVal * gCam0.w);
    float lum = pow(max(lin, 1e-5), gExtra.x) * edge;
    return float4(lum, lum, lum, 1.0);
}
)";

struct DmPassCB {
    float atw0[4];
    float atw1[4];
    float atw2[4];
    float cam0[4];
    float cam1[4];
    float cam2[4];
    float intr[4];
    float dist[4];
    float extra[4];
};

struct DmCB {
    float vp[16];
    float tint[4];
    float uv[4];
    float cur[4];
    float rayX[4];
    float rayY[4];
    float fwd[4];
    float p[4];
    float lens[4];
    float lens2[4];
    float lens3[4];
    float eye[4];
    float eye2[4];
};

static DmCB g_cbCache;

static bool Compile(const char* src, const char* entry, const char* target, ID3DBlob** blob, std::string* err) {
    ID3DBlob* e = NULL;
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    HRESULT hr = D3DCompile(src, strlen(src), "dm", NULL, NULL, entry, target, flags, 0, blob, &e);
    if (FAILED(hr)) {
        if (err) {
            *err = "着色器编译失败: ";
            if (e) *err += (const char*)e->GetBufferPointer();
        }
        if (e) e->Release();
        return false;
    }
    if (e) e->Release();
    return true;
}

static bool IsGlassesOutputDesc(const DXGI_OUTPUT_DESC& od) {
    int ow = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
    int oh = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;
    if ((ow == 3200 && oh == 1600) || (ow == 1600 && oh == 3200) ||
        (ow == 3840 && (oh == 1080 || oh == 1200))) return true;
    auto hasToken = [](const wchar_t* s) -> bool {
        if (!s || !s[0]) return false;
        std::wstring u(s);
        for (size_t i = 0; i < u.size(); i++) u[i] = (wchar_t)towupper(u[i]);
        return u.find(L"HUAWEI") != std::wstring::npos ||
               u.find(L"HWV") != std::wstring::npos ||
               u.find(L"AV03") != std::wstring::npos ||
               arglasses::IsArMonitorId(u);
    };
    if (hasToken(od.DeviceName)) return true;
    DISPLAY_DEVICEW dd; ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(od.DeviceName, 0, &dd, 0)) {
        if (hasToken(dd.DeviceString) || hasToken(dd.DeviceID)) return true;
    }
    return false;
}

bool DmGfx::Create(const std::string& shaderSrc, std::string* err) {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL fl;
    D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };

    // 显式枚举 DXGI 适配器：优先匹配挂载眼镜输出的 GPU（兼容 AMD/Intel/NVIDIA 及 Optimus 双显），
    // 未找到眼镜输出时回退到独立显存最大的硬件 GPU，最后回退默认硬件设备。
    IDXGIAdapter1* chosenAd = NULL;
    DXGI_ADAPTER_DESC1 chosenDesc{};
    bool matchedGlasses = false;
    IDXGIFactory1* fac = NULL;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&fac)) && fac) {
        IDXGIAdapter1* bestVramAd = NULL;
        DXGI_ADAPTER_DESC1 bestVramDesc{};
        SIZE_T bestVram = 0;
        for (UINT ai = 0; ; ai++) {
            IDXGIAdapter1* ad = NULL;
            if (fac->EnumAdapters1(ai, &ad) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(ad->GetDesc1(&desc))) { ad->Release(); continue; }
            bool isSoftware = ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) || (desc.VendorId == 0x1414);
            if (!isSoftware && (!bestVramAd || desc.DedicatedVideoMemory > bestVram)) {
                if (bestVramAd) bestVramAd->Release();
                bestVramAd = ad;
                bestVramAd->AddRef();
                bestVramDesc = desc;
                bestVram = desc.DedicatedVideoMemory;
            }
            if (!matchedGlasses && !isSoftware) {
                for (UINT oi = 0; ; oi++) {
                    IDXGIOutput* out = NULL;
                    if (ad->EnumOutputs(oi, &out) == DXGI_ERROR_NOT_FOUND) break;
                    DXGI_OUTPUT_DESC od{};
                    if (SUCCEEDED(out->GetDesc(&od)) && IsGlassesOutputDesc(od)) {
                        chosenAd = ad;
                        chosenAd->AddRef();
                        chosenDesc = desc;
                        matchedGlasses = true;
                    }
                    out->Release();
                    if (matchedGlasses) break;
                }
            }
            ad->Release();
        }
        if (!chosenAd && bestVramAd) {
            chosenAd = bestVramAd;
            chosenDesc = bestVramDesc;
            bestVramAd = NULL;
        }
        if (bestVramAd) bestVramAd->Release();
        fac->Release();
    }

    HRESULT hr = E_FAIL;
    if (chosenAd) {
        hr = D3D11CreateDevice(chosenAd, D3D_DRIVER_TYPE_UNKNOWN, NULL, flags, want, 2,
                               D3D11_SDK_VERSION, &dev, &fl, &ctx);
        if (SUCCEEDED(hr)) {
            DmLog("D3D11 适配器：%S (Vendor=0x%04X VRAM=%lluMB, %s)",
                  chosenDesc.Description, (unsigned)chosenDesc.VendorId,
                  (unsigned long long)(chosenDesc.DedicatedVideoMemory / (1024ull * 1024ull)),
                  matchedGlasses ? "匹配眼镜输出" : "最大显存硬件GPU");
        } else {
            DmLog("D3D11 指定适配器创建失败 hr=0x%08lX，回退默认硬件设备", (unsigned long)hr);
        }
        chosenAd->Release();
    }
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, want, 2,
                               D3D11_SDK_VERSION, &dev, &fl, &ctx);
    }
    if (FAILED(hr)) { if (err) *err = "D3D11CreateDevice 失败"; return false; }
    {
        IDXGIDevice1* dx1 = NULL;
        if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice1), (void**)&dx1)) && dx1) {
            dx1->SetMaximumFrameLatency(2);    // 2 帧缓冲避免单帧微小抖动直接掉半帧
            dx1->Release();
        }
    }

    const char* src = shaderSrc.empty() ? kHLSL : shaderSrc.c_str();
    ID3DBlob* vsb = NULL; ID3DBlob* psb = NULL; ID3DBlob* bgb = NULL; ID3DBlob* pbg = NULL; ID3DBlob* blb = NULL; ID3DBlob* ppb = NULL;
    if (!Compile(src, "VSQuad", "vs_4_0", &vsb, err)) return false;
    if (!Compile(src, "PSQuad", "ps_4_0", &psb, err)) return false;
    if (!Compile(src, "VSBg", "vs_4_0", &bgb, err)) return false;
    if (!Compile(src, "PSBg", "ps_4_0", &pbg, err)) return false;
    if (!Compile(src, "PSBlit", "ps_4_0", &blb, err)) return false;
    if (!Compile(src, "PSPass", "ps_4_0", &ppb, err)) return false;

    dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), NULL, &vsQuad);
    dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), NULL, &psQuad);
    dev->CreateVertexShader(bgb->GetBufferPointer(), bgb->GetBufferSize(), NULL, &vsBg);
    dev->CreatePixelShader(pbg->GetBufferPointer(), pbg->GetBufferSize(), NULL, &psBg);
    dev->CreatePixelShader(blb->GetBufferPointer(), blb->GetBufferSize(), NULL, &psBlit);
    dev->CreatePixelShader(ppb->GetBufferPointer(), ppb->GetBufferSize(), NULL, &psPass);

    D3D11_INPUT_ELEMENT_DESC il[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    dev->CreateInputLayout(il, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &layout);
    vsb->Release(); psb->Release(); bgb->Release(); pbg->Release(); blb->Release(); ppb->Release();

    D3D11_BUFFER_DESC bd; ZeroMemory(&bd, sizeof(bd));
    bd.Usage = D3D11_USAGE_DYNAMIC; bd.ByteWidth = sizeof(DmCB);
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    dev->CreateBuffer(&bd, NULL, &cb);

    bd.ByteWidth = sizeof(DmPassCB);
    dev->CreateBuffer(&bd, NULL, &cbPass);

    bd.ByteWidth = sizeof(DmVert) * 16384;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    dev->CreateBuffer(&bd, NULL, &vb);

    D3D11_SAMPLER_DESC sd; ZeroMemory(&sd, sizeof(sd));
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.MaxAnisotropy = 1;
    sd.MipLODBias = 0.0f;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sd, &sampLinear);
    sd.Filter = D3D11_FILTER_ANISOTROPIC;
    sd.MaxAnisotropy = 8;
    sd.MipLODBias = -0.35f;
    dev->CreateSamplerState(&sd, &sampAniso);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.MaxAnisotropy = 1;
    sd.MipLODBias = 0.0f;
    dev->CreateSamplerState(&sd, &sampPoint);

    D3D11_BLEND_DESC bld; ZeroMemory(&bld, sizeof(bld));
    bld.RenderTarget[0].BlendEnable = TRUE;
    bld.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bld.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bld.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bld.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bld.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev->CreateBlendState(&bld, &blendAlpha);
    bld.RenderTarget[0].BlendEnable = FALSE;
    dev->CreateBlendState(&bld, &blendOpaque);

    D3D11_RASTERIZER_DESC rd; ZeroMemory(&rd, sizeof(rd));
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    dev->CreateRasterizerState(&rd, &raster);
    return true;
}

void DmGfx::Destroy() {
    if (rtv) { rtv->Release(); rtv = NULL; }
    if (rtTex) { rtTex->Release(); rtTex = NULL; }
    if (vsQuad) { vsQuad->Release(); vsQuad = NULL; }
    if (vsBg) { vsBg->Release(); vsBg = NULL; }
    if (psQuad) { psQuad->Release(); psQuad = NULL; }
    if (psBg) { psBg->Release(); psBg = NULL; }
    if (psBlit) { psBlit->Release(); psBlit = NULL; }
    if (psPass) { psPass->Release(); psPass = NULL; }
    if (eyeSrv) { eyeSrv->Release(); eyeSrv = NULL; }
    if (eyeRtv) { eyeRtv->Release(); eyeRtv = NULL; }
    if (eyeTex) { eyeTex->Release(); eyeTex = NULL; }
    if (layout) { layout->Release(); layout = NULL; }
    if (cb) { cb->Release(); cb = NULL; }
    if (cbPass) { cbPass->Release(); cbPass = NULL; }
    if (vb) { vb->Release(); vb = NULL; }
    if (sampLinear) { sampLinear->Release(); sampLinear = NULL; }
    if (sampAniso) { sampAniso->Release(); sampAniso = NULL; }
    if (sampPoint) { sampPoint->Release(); sampPoint = NULL; }
    if (blendAlpha) { blendAlpha->Release(); blendAlpha = NULL; }
    if (blendOpaque) { blendOpaque->Release(); blendOpaque = NULL; }
    if (raster) { raster->Release(); raster = NULL; }
    if (ctx) { ctx->Release(); ctx = NULL; }
    if (dev) { dev->Release(); dev = NULL; }
}

bool DmGfx::EnsureTarget(uint32_t w, uint32_t h, bool srgb) {
    if (rtTex && rtW == w && rtH == h && rtSrgb == srgb) return true;
    if (rtv) { rtv->Release(); rtv = NULL; }
    if (rtTex) { rtTex->Release(); rtTex = NULL; }
    D3D11_TEXTURE2D_DESC td; ZeroMemory(&td, sizeof(td));
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    // ★ 必须和交换链后备缓冲同格式（B8G8R8A8），否则 Present 前那次 CopyResource
    //   会静默失败 → 屏上永远是全黑（渲染目标里却有图，转存出来是好的）。
    td.Format = srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = dev->CreateTexture2D(&td, NULL, &rtTex);
    if (FAILED(hr)) { DmLog("CreateTexture2D(RT) 失败 hr=0x%08lX", (unsigned long)hr); return false; }
    hr = dev->CreateRenderTargetView(rtTex, NULL, &rtv);
    if (FAILED(hr)) { DmLog("CreateRenderTargetView 失败"); return false; }
    rtW = w; rtH = h; rtSrgb = srgb;
    DmLog("渲染目标 %ux%u srgb=%d", w, h, srgb ? 1 : 0);
    return true;
}

void DmGfx::BeginEye(const M4& viewRow, const M4& projRow, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    M4 vp = Mul(viewRow, projRow);
    D3D11_VIEWPORT vp4;
    vp4.TopLeftX = (float)x; vp4.TopLeftY = (float)y;
    vp4.Width = (float)w; vp4.Height = (float)h;
    vp4.MinDepth = 0.0f; vp4.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp4);
    ctx->RSSetScissorRects(0, NULL);
    ctx->RSSetState(raster);
    ID3D11RenderTargetView* rtvs[1] = { rtv };
    ctx->OMSetRenderTargets(1, rtvs, NULL);
    ctx->OMSetBlendState(blendOpaque, NULL, 0xFFFFFFFF);
    ctx->IASetInputLayout(layout);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetSamplers(0, 1, &sampLinear);
    // 存起来，供背景/四边形使用
    memcpy(g_vp, vp.m, sizeof(g_vp));
}

void DmGfx::UpdateCB(const M4& vp, const float* tint, const float* uv,
                     const Vec3& rx, float tanX, const Vec3& uy, float tanY, const Vec3& fz, float bgMode) {
    DmCB c;
    memcpy(c.vp, vp.m, sizeof(c.vp));
    c.tint[0] = tint ? tint[0] : 1.0f;
    c.tint[1] = tint ? tint[1] : 1.0f;
    c.tint[2] = tint ? tint[2] : 1.0f;
    c.tint[3] = tint ? tint[3] : 1.0f;
    c.uv[0] = uv ? uv[0] : 0.0f;
    c.uv[1] = uv ? uv[1] : 0.0f;
    c.uv[2] = uv ? uv[2] : 1.0f;
    c.uv[3] = uv ? uv[3] : 1.0f;
    c.rayX[0] = rx.x; c.rayX[1] = rx.y; c.rayX[2] = rx.z; c.rayX[3] = tanX;
    c.rayY[0] = uy.x; c.rayY[1] = uy.y; c.rayY[2] = uy.z; c.rayY[3] = tanY;
    c.fwd[0] = fz.x; c.fwd[1] = fz.y; c.fwd[2] = fz.z; c.fwd[3] = bgMode;
    c.p[0] = 1.0f; c.p[1] = 0.0f; c.p[2] = 0.0f; c.p[3] = 0.0f;
    c.lens[0] = g_cbCache.lens[0]; c.lens[1] = g_cbCache.lens[1];
    c.lens[2] = g_cbCache.lens[2]; c.lens[3] = g_cbCache.lens[3];
    for (int i = 0; i < 4; i++) c.eye[i] = g_cbCache.eye[i];
    for (int i = 0; i < 4; i++) c.eye2[i] = g_cbCache.eye2[i];
    g_cbCache = c;
    D3D11_MAPPED_SUBRESOURCE ms;
    if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, &c, sizeof(c));
        ctx->Unmap(cb, 0);
    }
}

void DmGfx::SetLens(const float* k, float d, float scale, int mode, float zoom,
                    float mx, float my, float dx, float dy, float rotRad) {
    g_cbCache.lens[0] = k[1];
    g_cbCache.lens[1] = k[2];
    g_cbCache.lens[2] = (zoom > 0.05f) ? (1.0f / zoom) : 1.0f;
    g_cbCache.lens[3] = 0.0f;
    g_cbCache.lens2[0] = k[3];
    g_cbCache.lens2[1] = k[4];
    g_cbCache.lens2[2] = k[5];
    g_cbCache.lens2[3] = (d > 1e-5f) ? d : 0.01807f;
    g_cbCache.lens3[0] = k[0];
    g_cbCache.lens3[1] = (scale > 1e-5f) ? scale : 1.5165f;
    g_cbCache.lens3[2] = (float)mode;
    g_cbCache.lens3[3] = 0.0f;
    g_cbCache.eye[0] = mx; g_cbCache.eye[1] = my;
    g_cbCache.eye[2] = dx; g_cbCache.eye[3] = dy;
    g_cbCache.eye2[0] = rotRad; g_cbCache.eye2[1] = 0; g_cbCache.eye2[2] = 0; g_cbCache.eye2[3] = 0;
    D3D11_MAPPED_SUBRESOURCE ms;
    if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, &g_cbCache, sizeof(g_cbCache));
        ctx->Unmap(cb, 0);
    }
}

bool DmGfx::EnsureEyeTarget(uint32_t w, uint32_t h) {
    if (eyeTex && eyeW == w && eyeH == h) return true;
    if (eyeSrv) { eyeSrv->Release(); eyeSrv = NULL; }
    if (eyeRtv) { eyeRtv->Release(); eyeRtv = NULL; }
    if (eyeTex) { eyeTex->Release(); eyeTex = NULL; }
    D3D11_TEXTURE2D_DESC td; ZeroMemory(&td, sizeof(td));
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = rtSrgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = dev->CreateTexture2D(&td, NULL, &eyeTex);
    if (FAILED(hr)) { DmLog("CreateTexture2D(eye) 失败 0x%08lX", (unsigned long)hr); return false; }
    if (FAILED(dev->CreateRenderTargetView(eyeTex, NULL, &eyeRtv))) return false;
    if (FAILED(dev->CreateShaderResourceView(eyeTex, NULL, &eyeSrv))) return false;
    eyeW = w; eyeH = h;
    return true;
}

void DmGfx::BeginEyeOffscreen(const M4& viewRow, const M4& projRow) {
    M4 vp = Mul(viewRow, projRow);
    D3D11_VIEWPORT v;
    v.TopLeftX = 0; v.TopLeftY = 0;
    v.Width = (float)eyeW; v.Height = (float)eyeH;
    v.MinDepth = 0.0f; v.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &v);
    ctx->RSSetScissorRects(0, NULL);
    ctx->RSSetState(raster);
    ID3D11RenderTargetView* rtvs[1] = { eyeRtv };
    ctx->OMSetRenderTargets(1, rtvs, NULL);
    ctx->OMSetBlendState(blendOpaque, NULL, 0xFFFFFFFF);
    ctx->IASetInputLayout(layout);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetSamplers(0, 1, &sampLinear);
    memcpy(g_vp, vp.m, sizeof(g_vp));
}

void DmGfx::BlitEyeToRT(uint32_t dstX, uint32_t dstW, uint32_t dstH, const float* k, float d, float scale,
                        int mode, float zoom, float mx, float my, float dx, float dy, float rotRad) {
    if (!eyeSrv || !rtv) return;
    D3D11_VIEWPORT v;
    v.TopLeftX = (float)dstX; v.TopLeftY = 0.0f;
    v.Width = (float)dstW; v.Height = (float)dstH;   // 目标半屏尺寸（不是超采样后的纹理尺寸）
    v.MinDepth = 0.0f; v.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &v);
    ID3D11RenderTargetView* rtvs[1] = { rtv };
    ctx->OMSetRenderTargets(1, rtvs, NULL);
    ctx->OMSetBlendState(blendOpaque, NULL, 0xFFFFFFFF);
    ctx->IASetInputLayout(NULL);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vsBg, NULL, 0);
    ctx->PSSetShader(psBlit, NULL, 0);
    ctx->VSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetSamplers(0, 1, &sampLinear);
    SetLens(k, d, scale, mode, zoom, mx, my, dx, dy, rotRad);
    ID3D11ShaderResourceView* srvs[1] = { eyeSrv };
    ctx->PSSetShaderResources(0, 1, srvs);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none[1] = { NULL };
    ctx->PSSetShaderResources(0, 1, none);
}

void DmGfx::DrawBackground(int mode, float brightness, const Vec3& right, const Vec3& up, const Vec3& fwd,
                           float tanX, float tanY, ID3D11ShaderResourceView* pano,
                           const Vec3& eyePos, float timeSec) {
    DmCB c;
    ZeroMemory(&c, sizeof(c));
    memcpy(c.vp, g_vp, sizeof(c.vp));
    c.tint[0] = c.tint[1] = c.tint[2] = c.tint[3] = 1.0f;
    c.uv[0] = 0; c.uv[1] = 0; c.uv[2] = 1; c.uv[3] = 1;
    c.rayX[0] = right.x; c.rayX[1] = right.y; c.rayX[2] = right.z; c.rayX[3] = tanX;
    c.rayY[0] = up.x; c.rayY[1] = up.y; c.rayY[2] = up.z; c.rayY[3] = tanY;
    c.fwd[0] = fwd.x; c.fwd[1] = fwd.y; c.fwd[2] = fwd.z; c.fwd[3] = (float)mode;
    c.p[0] = brightness; c.p[1] = 0; c.p[2] = 0; c.p[3] = 0;
    c.eye[0] = eyePos.x; c.eye[1] = eyePos.y; c.eye[2] = eyePos.z; c.eye[3] = timeSec;
    D3D11_MAPPED_SUBRESOURCE ms;
    if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, &c, sizeof(c));
        ctx->Unmap(cb, 0);
    }
    ctx->IASetInputLayout(NULL);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vsBg, NULL, 0);
    ctx->PSSetShader(psBg, NULL, 0);
    if (pano) ctx->PSSetShaderResources(0, 1, &pano);
    ctx->OMSetBlendState(blendOpaque, NULL, 0xFFFFFFFF);
    ctx->Draw(3, 0);
    ctx->IASetInputLayout(layout);
}

void DmGfx::DrawPassthrough(ID3D11ShaderResourceView* camSrv, const DmPassParams& params) {
    if (!camSrv || !psPass || !cbPass) return;
    DmPassCB c;
    c.atw0[0] = params.atw[0][0];  c.atw0[1] = params.atw[0][1];  c.atw0[2] = params.atw[0][2];  c.atw0[3] = params.tanX;
    c.atw1[0] = params.atw[1][0];  c.atw1[1] = params.atw[1][1];  c.atw1[2] = params.atw[1][2];  c.atw1[3] = params.tanY;
    c.atw2[0] = params.atw[2][0];  c.atw2[1] = params.atw[2][1];  c.atw2[2] = params.atw[2][2];  c.atw2[3] = params.dx;
    c.cam0[0] = params.camR[0][0]; c.cam0[1] = params.camR[0][1]; c.cam0[2] = params.camR[0][2]; c.cam0[3] = params.gain;
    c.cam1[0] = params.camR[1][0]; c.cam1[1] = params.camR[1][1]; c.cam1[2] = params.camR[1][2]; c.cam1[3] = params.eyeOffsetU;
    c.cam2[0] = params.camR[2][0]; c.cam2[1] = params.camR[2][1]; c.cam2[2] = params.camR[2][2]; c.cam2[3] = params.mirrorX;
    memcpy(c.intr, params.intr, sizeof(c.intr));
    memcpy(c.dist, params.dist, sizeof(c.dist));
    float gm = (params.gamma > 0.1f && params.gamma < 5.0f) ? params.gamma : 1.5f;
    c.extra[0] = 1.0f / gm; c.extra[1] = 0.0f; c.extra[2] = 0.0f; c.extra[3] = 0.0f;

    D3D11_MAPPED_SUBRESOURCE ms;
    if (SUCCEEDED(ctx->Map(cbPass, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, &c, sizeof(c));
        ctx->Unmap(cbPass, 0);
    }
    ctx->IASetInputLayout(NULL);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vsBg, NULL, 0);
    ctx->PSSetShader(psPass, NULL, 0);
    ctx->PSSetConstantBuffers(1, 1, &cbPass);
    ctx->PSSetShaderResources(0, 1, &camSrv);
    ctx->PSSetSamplers(0, 1, &sampLinear);
    ctx->OMSetBlendState(blendOpaque, NULL, 0xFFFFFFFF);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none[1] = { NULL };
    ctx->PSSetShaderResources(0, 1, none);
    ctx->IASetInputLayout(layout);
}

// 面板像素坐标画纯色矩形（直接写 RT，用于校准图案）
void DmGfx::FillRectPanel(float px, float py, float pw, float ph, float R, float G, float B, float A) {
    if (!rtv || rtW == 0 || rtH == 0) return;
    D3D11_VIEWPORT v;
    v.TopLeftX = 0; v.TopLeftY = 0; v.Width = (float)rtW; v.Height = (float)rtH;
    v.MinDepth = 0.0f; v.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &v);
    ID3D11RenderTargetView* rtvs[1] = { rtv };
    ctx->OMSetRenderTargets(1, rtvs, NULL);
    ctx->OMSetBlendState(blendOpaque, NULL, 0xFFFFFFFF);
    ctx->IASetInputLayout(layout);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vsQuad, NULL, 0);
    ctx->PSSetShader(psQuad, NULL, 0);
    ctx->PSSetSamplers(0, 1, &sampPoint);
    float nx0 = px / (float)rtW * 2.0f - 1.0f;
    float nx1 = (px + pw) / (float)rtW * 2.0f - 1.0f;
    float ny0 = 1.0f - py / (float)rtH * 2.0f;
    float ny1 = 1.0f - (py + ph) / (float)rtH * 2.0f;
    DmVert v6[6] = {
        { nx0, ny0, 0, 0, 0 }, { nx1, ny1, 0, 1, 1 }, { nx1, ny0, 0, 1, 0 },
        { nx0, ny0, 0, 0, 0 }, { nx0, ny1, 0, 0, 1 }, { nx1, ny1, 0, 1, 1 },
    };
    D3D11_MAPPED_SUBRESOURCE ms;
    if (FAILED(ctx->Map(vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
    memcpy(ms.pData, v6, sizeof(v6));
    ctx->Unmap(vb, 0);
    UINT stride = sizeof(DmVert), off = 0;
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
    DmCB c;
    ZeroMemory(&c, sizeof(c));
    const float ident[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
    memcpy(c.vp, ident, sizeof(ident));
    c.tint[0] = R; c.tint[1] = G; c.tint[2] = B; c.tint[3] = A;
    c.uv[0] = -1.0f; c.uv[1] = -1.0f; c.uv[2] = -1.0f; c.uv[3] = -1.0f;
    if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, &c, sizeof(c));
        ctx->Unmap(cb, 0);
    }
    ctx->Draw(6, 0);
}

void DmGfx::DrawQuad(const DmVert* verts, int n, ID3D11ShaderResourceView* srv, float opacity, bool pointSample) {
    if (!srv || n <= 0) return;
    D3D11_MAPPED_SUBRESOURCE ms;
    if (FAILED(ctx->Map(vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
    memcpy(ms.pData, verts, sizeof(DmVert) * n);
    ctx->Unmap(vb, 0);
    UINT stride = sizeof(DmVert), offset = 0;
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetInputLayout(layout);
    ctx->VSSetShader(vsQuad, NULL, 0);
    ctx->PSSetShader(psQuad, NULL, 0);
    ctx->PSSetShaderResources(0, 1, &srv);
    ID3D11SamplerState* useSamp = pointSample ? sampPoint : ((g_surfOpaque > 0.5f && sampAniso) ? sampAniso : sampLinear);
    ctx->PSSetSamplers(0, 1, &useSamp);
    ctx->OMSetBlendState(blendAlpha, NULL, 0xFFFFFFFF);
    // 染色/UV 由调用者在 BeginEye 之后设置（见 SetQuadParams）
    const float tint[4] = { 1, 1, 1, opacity };
    const float uv[4] = { g_uv[0], g_uv[1], g_uv[2], g_uv[3] };
    const bool useCur = (g_curSrv != NULL && g_cur[2] > g_cur[0] && g_cur[3] > g_cur[1]);
    if (useCur) { ID3D11ShaderResourceView* cs = g_curSrv; ctx->PSSetShaderResources(1, 1, &cs); }
    DmCB c;
    memcpy(c.vp, g_vp, sizeof(c.vp));
    memcpy(c.tint, tint, sizeof(tint));
    memcpy(c.uv, uv, sizeof(uv));
    const float cur[4] = { useCur ? g_cur[0] : 0.0f, useCur ? g_cur[1] : 0.0f,
                           useCur ? g_cur[2] : 0.0f, useCur ? g_cur[3] : 0.0f };
    memcpy(c.cur, cur, sizeof(cur));
    c.rayX[0] = c.rayX[1] = c.rayX[2] = c.rayX[3] = 0;
    c.rayY[0] = c.rayY[1] = c.rayY[2] = c.rayY[3] = 0;
    c.fwd[0] = c.fwd[1] = c.fwd[2] = c.fwd[3] = 0;
    c.p[0] = 1; c.p[1] = g_surfLinear; c.p[2] = g_surfOpaque; c.p[3] = g_surfSharp;
    if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, &c, sizeof(c));
        ctx->Unmap(cb, 0);
    }
    ctx->Draw((UINT)n, 0);
}

void DmGfx::DrawSolid(const DmVert* verts, int n, float r, float g, float b, float a) {
    if (!verts || n <= 0) return;
    if (n > 16384) n = 16384;
    D3D11_MAPPED_SUBRESOURCE ms;
    if (FAILED(ctx->Map(vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
    memcpy(ms.pData, verts, sizeof(DmVert) * n);
    ctx->Unmap(vb, 0);
    UINT stride = sizeof(DmVert), offset = 0;
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetInputLayout(layout);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vsQuad, NULL, 0);
    ctx->PSSetShader(psQuad, NULL, 0);
    ctx->OMSetBlendState(blendAlpha, NULL, 0xFFFFFFFF);
    DmCB c;
    ZeroMemory(&c, sizeof(c));
    memcpy(c.vp, g_vp, sizeof(c.vp));
    c.tint[0] = r; c.tint[1] = g; c.tint[2] = b; c.tint[3] = a;
    c.uv[0] = -1.0f; c.uv[1] = -1.0f; c.uv[2] = -1.0f; c.uv[3] = -1.0f;
    c.p[0] = 1.0f;
    if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, &c, sizeof(c));
        ctx->Unmap(cb, 0);
    }
    ctx->Draw((UINT)n, 0);
}

void DmGfx::EndEye() {
    ctx->OMSetRenderTargets(0, NULL, NULL);
}

void DmGfx::SetCursorTexture(ID3D11ShaderResourceView* srv) { g_curSrv = srv; }

void DmGfx::SetSurfaceMode(bool opaqueSource, bool linearToSrgb, float sharpness) {
    g_surfOpaque = opaqueSource ? 1.0f : 0.0f;
    g_surfLinear = linearToSrgb ? 1.0f : 0.0f;
    g_surfSharp  = sharpness;
}

void DmGfx::SetCursorRect(float u0, float v0, float u1, float v1) {
    g_cur[0] = u0; g_cur[1] = v0; g_cur[2] = u1; g_cur[3] = v1;
}

void DmGfx::SetUv(float uMin, float vMin, float uMax, float vMax) {
    g_uv[0] = uMin; g_uv[1] = vMin; g_uv[2] = uMax; g_uv[3] = vMax;
}

ID3D11ShaderResourceView* DmGfx::TexFromBGRA(const void* pixels, uint32_t w, uint32_t h, bool pointSample) {
    (void)pointSample;
    D3D11_TEXTURE2D_DESC td; ZeroMemory(&td, sizeof(td));
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd; ZeroMemory(&sd, sizeof(sd));
    sd.pSysMem = pixels;
    sd.SysMemPitch = w * 4;
    ID3D11Texture2D* tex = NULL;
    if (FAILED(dev->CreateTexture2D(&td, &sd, &tex))) return NULL;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd; ZeroMemory(&vd, sizeof(vd));
    vd.Format = td.Format;
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    vd.Texture2D.MipLevels = 1;
    ID3D11ShaderResourceView* srv = NULL;
    dev->CreateShaderResourceView(tex, &vd, &srv);
    tex->Release();
    return srv;
}

void DmGfx::ReleaseSrv(ID3D11ShaderResourceView* srv) {
    if (srv) srv->Release();
}

ID3D11ShaderResourceView* DmGfx::TexFromDDS(const std::wstring& path, std::string* err) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) { if (err) *err = "DDS 打不开"; return NULL; }
    unsigned char hdr[128] = {0};
    if (fread(hdr, 1, 128, f) != 128 || memcmp(hdr, "DDS ", 4) != 0) {
        fclose(f); if (err) *err = "不是 DDS"; return NULL;
    }
    unsigned int hh = *(unsigned int*)(hdr + 12);
    unsigned int ww = *(unsigned int*)(hdr + 16);
    unsigned int pfFlags = *(unsigned int*)(hdr + 80);
    unsigned int fourCC = *(unsigned int*)(hdr + 84);
    unsigned int bpp = *(unsigned int*)(hdr + 88);
    unsigned int aMask = *(unsigned int*)(hdr + 104);
    if (fourCC != 0 || bpp != 32 || ww == 0 || hh == 0) {
        fclose(f); if (err) *err = "只支持未压缩 32 位 DDS"; return NULL;
    }
    size_t bytes = (size_t)ww * hh * 4;
    std::vector<unsigned char> pix(bytes);
    size_t got = fread(pix.data(), 1, bytes, f);
    fclose(f);
    if (got != bytes) { if (err) *err = "DDS 数据不足"; return NULL; }

    D3D11_TEXTURE2D_DESC td;
    ZeroMemory(&td, sizeof(td));
    td.Width = ww; td.Height = hh; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = (aMask == 0xff000000u) ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_B8G8R8X8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.pSysMem = pix.data();
    sd.SysMemPitch = ww * 4;
    ID3D11Texture2D* tex = NULL;
    HRESULT hr = dev->CreateTexture2D(&td, &sd, &tex);
    if (FAILED(hr)) { if (err) *err = "CreateTexture2D(DDS) 失败"; return NULL; }
    ID3D11ShaderResourceView* srv = NULL;
    hr = dev->CreateShaderResourceView(tex, NULL, &srv);
    tex->Release();
    if (FAILED(hr)) { if (err) *err = "CreateSRV(DDS) 失败"; return NULL; }
    return srv;
}

ID3D11ShaderResourceView* DmGfx::TexFromFileWic(const std::wstring& path, std::string* err) {
    IWICImagingFactory* f = NULL;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IWICImagingFactory, (void**)&f);
    if (FAILED(hr)) { if (err) *err = "WIC 初始化失败"; return NULL; }
    IWICBitmapDecoder* dec = NULL;
    hr = f->CreateDecoderFromFilename(path.c_str(), NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec);
    if (FAILED(hr)) { f->Release(); if (err) *err = "打不开图片（WIC）"; return NULL; }
    IWICBitmapFrameDecode* fr = NULL;
    dec->GetFrame(0, &fr);
    IWICFormatConverter* cv = NULL;
    f->CreateFormatConverter(&cv);
    if (fr && cv) cv->Initialize(fr, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom);
    UINT w = 0, h = 0;
    if (cv) cv->GetSize(&w, &h);
    ID3D11ShaderResourceView* srv = NULL;
    if (w && h) {
        std::vector<BYTE> buf((size_t)w * h * 4);
        if (SUCCEEDED(cv->CopyPixels(NULL, w * 4, (UINT)buf.size(), buf.data())))
            srv = TexFromBGRA(buf.data(), w, h, false);
        DmLog("全景图载入 %ux%u %s", w, h, srv ? "OK" : "失败");
    }
    if (cv) cv->Release();
    if (fr) fr->Release();
    if (dec) dec->Release();
    f->Release();
    return srv;
}
