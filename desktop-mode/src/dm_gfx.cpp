// dm_gfx.cpp
#include "dm_gfx.h"
#include "dm_log.h"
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
    float4 gEye;      // 单眼面板校准: 镜像X, 镜像Y, 偏移X, 偏移Y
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

float4 PSBg(BgOut i) : SV_TARGET
{
    float3 d = normalize(gFwd.xyz + gRayX.xyz * (i.ndc.x * gRayX.w) + gRayY.xyz * (i.ndc.y * gRayY.w));
    float br = gP.x;
    int mode = (int)gFwd.w;
    float3 rgb;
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
    } else if (mode == 1) {
        float h = clamp(d.y, -1.0, 1.0);
        float3 zenith = float3(0.04, 0.07, 0.15);
        float3 horiz  = float3(0.33, 0.43, 0.60);
        float3 ground = float3(0.045, 0.045, 0.055);
        float t = saturate(h * 1.6);
        float3 sky = lerp(horiz, zenith, pow(t, 0.6));
        // 地平线处两侧取同一颜色，向下用更缓的幂次过渡到地面，衔接不断层
        float hb = saturate(-h * 2.2);
        float3 below = lerp(horiz * 0.92, ground, pow(hb, 0.75));
        rgb = (h >= 0.0) ? sky : below;
        float3 sunDir = normalize(float3(-0.45, 0.55, -0.70));
        float sd = saturate(dot(d, sunDir));
        rgb += float3(1.00, 0.85, 0.60) * pow(sd, 200.0) * 1.5;
        rgb += float3(0.50, 0.55, 0.70) * pow(sd, 6.0) * 0.22;
        // 角向特征：星空 + 地面网格（用于确认背景是否世界锁定/随头旋转）
        if (h > 0.02) {
            float3 sp = d * 200.0;
            float3 cell = floor(sp);
            float3 f = frac(sp) - 0.5;
            float hh = frac(sin(dot(cell, float3(12.9898, 78.233, 37.719))) * 43758.5453);
            if (hh > 0.982 && dot(f, f) < 0.10)
                rgb += float3(0.85, 0.90, 1.00) * saturate(h * 3.0) * 0.9;
        }
        // 下半部分只保留平滑渐变（原来叠加的地面网格已去掉）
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
    if ((ow == 3200 && oh == 1600) || (ow == 1600 && oh == 3200)) return true;
    auto hasToken = [](const wchar_t* s) -> bool {
        if (!s || !s[0]) return false;
        std::wstring u(s);
        for (size_t i = 0; i < u.size(); i++) u[i] = (wchar_t)towupper(u[i]);
        return u.find(L"HUAWEI") != std::wstring::npos ||
               u.find(L"HWV") != std::wstring::npos ||
               u.find(L"AV03") != std::wstring::npos;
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
                           float tanX, float tanY, ID3D11ShaderResourceView* pano) {
    DmCB c;
    memcpy(c.vp, g_vp, sizeof(c.vp));
    c.tint[0] = c.tint[1] = c.tint[2] = c.tint[3] = 1.0f;
    c.uv[0] = 0; c.uv[1] = 0; c.uv[2] = 1; c.uv[3] = 1;
    c.rayX[0] = right.x; c.rayX[1] = right.y; c.rayX[2] = right.z; c.rayX[3] = tanX;
    c.rayY[0] = up.x; c.rayY[1] = up.y; c.rayY[2] = up.z; c.rayY[3] = tanY;
    c.fwd[0] = fwd.x; c.fwd[1] = fwd.y; c.fwd[2] = fwd.z; c.fwd[3] = (float)mode;
    c.p[0] = brightness; c.p[1] = 0; c.p[2] = 0; c.p[3] = 0;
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
