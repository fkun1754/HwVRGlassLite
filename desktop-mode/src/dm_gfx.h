// dm_gfx.h —— D3D11 渲染层（桌面四边形、背景、HUD 贴图）
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <string>
#include <vector>
#include "dm_math.h"

struct DmVert {
    float x, y, z;     // 世界坐标
    float u, v;
};

struct DmPassParams {
    float atw[3][3];      // 3DoF ATW 旋转（相机针孔坐标系，列向量约定）
    float camR[3][3];     // 半角立体校正旋转 RC（列向量约定）
    float intr[4];        // fx, fy, cx, cy（640x480 像素坐标）
    float dist[4];        // FTheta 畸变系数 k0, k1, k3, k4
    float tanX, tanY;     // 当前眼视锥半视角 tan 值
    float dx;             // 眼位重投影水平偏移 +(x_eye - x_cam) / z0
    float gain;           // 总亮度增益（AGC × 背景亮度）
    float eyeOffsetU;     // 0.0 = 左摄像头(0..0.5), 0.5 = 右摄像头(0.5..1.0)
    float mirrorX;        // 1.0 = 水平镜像, 0.0 = 正常
    float gamma;          // 画面 Gamma 曲线（官方 GAAVST3 0xf82b1 = 1.5）
};

struct DmGfx {
    ID3D11Device* dev = NULL;
    ID3D11DeviceContext* ctx = NULL;

    ID3D11Texture2D* rtTex = NULL;
    ID3D11RenderTargetView* rtv = NULL;
    uint32_t rtW = 0, rtH = 0;
    bool rtSrgb = false;

    ID3D11VertexShader* vsQuad = NULL;
    ID3D11VertexShader* vsBg = NULL;
    ID3D11PixelShader*  psQuad = NULL;
    ID3D11PixelShader*  psBg = NULL;
    ID3D11PixelShader*  psBlit = NULL;
    ID3D11PixelShader*  psPass = NULL;
    ID3D11InputLayout*  layout = NULL;
    ID3D11Buffer*       cb = NULL;
    ID3D11Buffer*       cbPass = NULL;
    ID3D11Buffer*       vb = NULL;
    ID3D11SamplerState* sampLinear = NULL;
    ID3D11SamplerState* sampAniso = NULL;
    ID3D11SamplerState* sampPoint = NULL;
    ID3D11BlendState*   blendAlpha = NULL;
    ID3D11BlendState*   blendOpaque = NULL;
    ID3D11RasterizerState* raster = NULL;

    // 单眼离屏目标（畸变校正用）
    ID3D11Texture2D* eyeTex = NULL;
    ID3D11RenderTargetView* eyeRtv = NULL;
    ID3D11ShaderResourceView* eyeSrv = NULL;
    uint32_t eyeW = 0, eyeH = 0;

    bool Create(const std::string& shaderSrc, std::string* err);
    bool EnsureTarget(uint32_t w, uint32_t h, bool srgb);
    void Destroy();

    // 每只眼一次：设置 viewport + RT
    void BeginEye(const M4& viewRow, const M4& projRow, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    // 有一只眼的离屏渲染（之后用 BlitEyeToRT 做畸变再贴到 RT）
    bool EnsureEyeTarget(uint32_t w, uint32_t h);
    void BeginEyeOffscreen(const M4& viewRow, const M4& projRow);
    void BlitEyeToRT(uint32_t dstX, uint32_t dstW, uint32_t dstH, const float* k, float d, float scale,
                     int mode, float zoom, float mx, float my, float dx, float dy, float rotRad = 0.0f);
    void SetLens(const float* k, float d, float scale, int mode, float zoom,
                 float mx = 0, float my = 0, float dx = 0, float dy = 0, float rotRad = 0.0f);
    void EndEye();

    // 背景：dirBasis 用眼的旋转（eye→world 的三个轴），eyePos 为当前眼真实 3D 世界坐标
    void DrawBackground(int mode, float brightness, const Vec3& right, const Vec3& up, const Vec3& fwd,
                        float tanX, float tanY, ID3D11ShaderResourceView* pano,
                        const Vec3& eyePos = Vec3(0, 0, 0), float timeSec = 0.0f);
    // 摄像头双目透视背景（GPU 实时鱼眼去畸变 + 立体校正 + IPD 重投影 + 3DoF ATW）
    void DrawPassthrough(ID3D11ShaderResourceView* camSrv, const DmPassParams& params);
    // 贴图四边形（世界坐标顶点）
    void DrawQuad(const DmVert* verts, int n, ID3D11ShaderResourceView* srv, float opacity, bool pointSample);
    // 纯色世界空间几何（射线激光、命中准星等，不依赖纹理）
    void DrawSolid(const DmVert* verts, int n, float r, float g, float b, float a);
    // 设置下一次 DrawQuad 用的 UV 子矩形（SBS 分眼 / 视差微调都在这里）
    void SetUv(float uMin, float vMin, float uMax, float vMax);
    void SetCursorRect(float u0, float v0, float u1, float v1);   // 指针在桌面 UV 里的矩形（0,0,0,0=无）
    void SetCursorTexture(ID3D11ShaderResourceView* srv);
    void SetSurfaceMode(bool opaqueSource, bool linearToSrgb, float sharpness = 0.0f);    // 桌面恒不透明 / 浮点 HDR 转 sRGB / CAS 锐化
    // 面板像素坐标画纯色矩形（校准图案）
    void FillRectPanel(float px, float py, float pw, float ph, float R, float G, float B, float A = 1.0f);

    // 贴图工具
    ID3D11ShaderResourceView* TexFromBGRA(const void* pixels, uint32_t w, uint32_t h, bool pointSample);
    ID3D11ShaderResourceView* TexFromFileWic(const std::wstring& path, std::string* err);
    // 官方 skybox：未压缩 32 位 DDS（BGRA）
    ID3D11ShaderResourceView* TexFromDDS(const std::wstring& path, std::string* err);
    void ReleaseSrv(ID3D11ShaderResourceView* srv);

    void* RTTexture() const { return rtTex; }
private:
    float g_vp[16] = {0};
    float g_uv[4] = {0, 0, 1, 1};
    float g_cur[4] = {0, 0, 0, 0};
    float g_surfOpaque = 0.0f;
    float g_surfLinear = 0.0f;
    float g_surfSharp  = 0.0f;
    ID3D11ShaderResourceView* g_curSrv = NULL;
    void UpdateCB(const M4& vp, const float* tint, const float* uv,
                  const Vec3& rx, float tanX, const Vec3& uy, float tanY, const Vec3& fz, float bgMode);
};
