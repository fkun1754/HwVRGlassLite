// dm_ctrlmesh.cpp —— 6DoF 手柄 3D 模型加载与 3DoF CF20 小长条程序化网格渲染
#include "dm_ctrlmesh.h"
#include "dm_log.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

struct DmMeshBinHeader {
    uint32_t magic;      // 0x314D4D44 ("DMM1")
    uint32_t vertCount;  // 三角表顶点数（3 的倍数）
    uint32_t flags;      // 0 = DmVert{float x, y, z, u, v}
    uint32_t reserved;
};

static constexpr uint32_t kDmMeshMagic = 0x314D4D44u;
static constexpr uint32_t kMaxMeshVerts = 200000u;
static constexpr int kMaxChunkVerts = 15000; // 3 的倍数，安全小于 DmGfx::vb 的 16384 上限
static constexpr float kPi = 3.14159265358979323846f;

static bool FileExistsW(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

static DmVert MakeV(float x, float y, float z) {
    DmVert v;
    v.x = x; v.y = y; v.z = z; v.u = 0.0f; v.v = 0.0f;
    return v;
}

static void PushTri(std::vector<DmVert>& out, const DmVert& a, const DmVert& b, const DmVert& c) {
    out.push_back(a);
    out.push_back(b);
    out.push_back(c);
}

static void PushQuad(std::vector<DmVert>& out,
                     const DmVert& a, const DmVert& b, const DmVert& c, const DmVert& d) {
    PushTri(out, a, b, c);
    PushTri(out, a, c, d);
}

// 生成 XZ 平面上的圆角跑道形（stadium）轮廓点（逆时针，绕 +Y）
static void MakeStadiumLoop(float halfW, float zFront, float zRear, int arcSegs,
                            std::vector<std::pair<float, float>>& outPts) {
    outPts.clear();
    float r = halfW;
    float zcF = zFront + r; // 前端半圆心（-Z 方向）
    float zcR = zRear - r;  // 后端半圆心（+Z 方向）
    if (zcF > zcR) {
        float mid = 0.5f * (zFront + zRear);
        zcF = mid;
        zcR = mid;
    }
    // 前端半圆：角度从 0 (+X) 经 -pi/2 (-Z) 到 -pi (-X)
    for (int i = 0; i <= arcSegs; ++i) {
        float ang = -kPi * (float)i / (float)arcSegs;
        outPts.push_back({ cosf(ang) * r, zcF + sinf(ang) * r });
    }
    // 后端半圆：角度从 pi (-X) 经 +pi/2 (+Z) 到 0 (+X)
    for (int i = 0; i <= arcSegs; ++i) {
        float ang = kPi - kPi * (float)i / (float)arcSegs;
        outPts.push_back({ cosf(ang) * r, zcR + sinf(ang) * r });
    }
}

// 在 XZ 平面生成带厚度的小圆柱（顶面 + 侧面），用于触控圆盘与功能按键
static void AddCylinderY(std::vector<DmVert>& topOut, std::vector<DmVert>& sideOut,
                         float cx, float cz, float radius, float yBot, float yTop, int segs) {
    DmVert centerTop = MakeV(cx, yTop, cz);
    for (int i = 0; i < segs; ++i) {
        float a0 = 2.0f * kPi * (float)i / (float)segs;
        float a1 = 2.0f * kPi * (float)(i + 1) / (float)segs;
        float x0 = cx + cosf(a0) * radius, z0 = cz + sinf(a0) * radius;
        float x1 = cx + cosf(a1) * radius, z1 = cz + sinf(a1) * radius;
        PushTri(topOut, centerTop, MakeV(x1, yTop, z1), MakeV(x0, yTop, z0));
        PushQuad(sideOut,
                 MakeV(x0, yBot, z0), MakeV(x1, yBot, z1),
                 MakeV(x1, yTop, z1), MakeV(x0, yTop, z0));
    }
}

// 批量把局部网格按 (pos, R) 变换到世界坐标（行向量约定）
static void TransformMesh(const std::vector<DmVert>& src, const Vec3& pos, const M4& R,
                          std::vector<DmVert>& dst) {
    const size_t n = src.size();
    dst.resize(n);
    const float r00 = R.m[0][0], r01 = R.m[0][1], r02 = R.m[0][2];
    const float r10 = R.m[1][0], r11 = R.m[1][1], r12 = R.m[1][2];
    const float r20 = R.m[2][0], r21 = R.m[2][1], r22 = R.m[2][2];
    const float px = pos.x, py = pos.y, pz = pos.z;
    for (size_t i = 0; i < n; ++i) {
        const DmVert& s = src[i];
        DmVert& d = dst[i];
        d.x = px + s.x * r00 + s.y * r10 + s.z * r20;
        d.y = py + s.x * r01 + s.y * r11 + s.z * r21;
        d.z = pz + s.x * r02 + s.y * r12 + s.z * r22;
        d.u = s.u;
        d.v = s.v;
    }
}

// 将 Unity FBX 导出的 .bin 局部坐标校准到 VR6DOF.dll / SteamVR 官方手柄坐标系
// 核验自官方 driver_huaweiVR_real.dll (0x1800076b0/0x1800080b0/0x1800142d0) 与官方 rendermodel body.obj：
//   - 官方驱动将 VR6DOF.dll 的手柄四元数直通 DriverPose_t::qRotation（无额外局部旋转），
//     body.obj 在局部系中：追踪环位于 XY 平面（顶部 +Y=+0.063m, Z≈0），握柄沿 +Z 延伸至 +0.120m，
//     扳机位于 -Y（-0.051m），按键面板法线朝 +Y/-Z，射线方向沿 -Z。
//   - 变换 R0 = [[-1,0,0],[0,0,-1],[0,-1,0]] (det=+1，保持三角面绕序，即 Ry(180°)·Rx(-90°))
//     + 平移 (0, 0, +0.045m) 将左右手 .bin 与官方 body.obj 对齐至 0.0013mm 误差。
static void Calibrate6DofMeshToVr6Dof(std::vector<DmVert>& verts) {
    for (size_t i = 0; i < verts.size(); ++i) {
        const float ox = verts[i].x;
        const float oy = verts[i].y;
        const float oz = verts[i].z;
        verts[i].x = -ox;
        verts[i].y = -oz;
        verts[i].z = -oy + 0.045f;
    }
}

} // namespace

bool DmCtrlMesh::LoadMeshBin(const std::wstring& path, std::vector<DmVert>* outVerts) {
    if (!outVerts) return false;
    outVerts->clear();
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;

    DmMeshBinHeader hdr;
    ZeroMemory(&hdr, sizeof(hdr));
    bool ok = (fread(&hdr, sizeof(hdr), 1, f) == 1) &&
              (hdr.magic == kDmMeshMagic) &&
              (hdr.flags == 0u) &&
              (hdr.vertCount >= 3u) &&
              ((hdr.vertCount % 3u) == 0u) &&
              (hdr.vertCount <= kMaxMeshVerts);
    if (ok) {
        outVerts->resize(hdr.vertCount);
        ok = (fread(outVerts->data(), sizeof(DmVert), hdr.vertCount, f) == hdr.vertCount);
    }
    fclose(f);
    if (!ok) {
        outVerts->clear();
        return false;
    }
    return true;
}

void DmCtrlMesh::BuildWand3DofMesh() {
    wand3Dof_.clear();

    // 华为 CF20 3DoF 小长条尺寸：约 11.5cm 长 × 2.2cm 宽 × 1.3cm 厚，指向 -Z
    // 握持原点 (0,0,0) 位于中后段（射线自原点沿 -Z 射出）
    const float zFront = -0.080f;
    const float zRear  =  0.035f;
    const float halfW  =  0.0110f;
    const float halfH  =  0.0065f;
    const float bevel  =  0.0018f;
    const int arcSegs  = 12;

    std::vector<std::pair<float, float>> outerLoop, innerLoop;
    MakeStadiumLoop(halfW, zFront, zRear, arcSegs, outerLoop);
    MakeStadiumLoop(halfW - bevel, zFront + bevel, zRear - bevel, arcSegs, innerLoop);

    const size_t nPts = outerLoop.size();
    const float yTop      =  halfH;
    const float yTopBevel =  halfH - bevel;
    const float yBotBevel = -halfH + bevel;
    const float yBot      = -halfH;
    const float zMid      =  0.5f * (zFront + zRear);

    MeshPart topFace;
    topFace.r = 0.21f; topFace.g = 0.22f; topFace.b = 0.26f; topFace.a = 1.0f;

    MeshPart topRim;
    topRim.r = 0.28f; topRim.g = 0.30f; topRim.b = 0.35f; topRim.a = 1.0f;

    MeshPart sideWall;
    sideWall.r = 0.14f; sideWall.g = 0.15f; sideWall.b = 0.18f; sideWall.a = 1.0f;

    MeshPart bottomPart;
    bottomPart.r = 0.09f; bottomPart.g = 0.10f; bottomPart.b = 0.12f; bottomPart.a = 1.0f;

    DmVert topCenter = MakeV(0.0f, yTop, zMid);
    DmVert botCenter = MakeV(0.0f, yBot, zMid);

    for (size_t i = 0; i < nPts; ++i) {
        size_t j = (i + 1) % nPts;
        float ix0 = innerLoop[i].first, iz0 = innerLoop[i].second;
        float ix1 = innerLoop[j].first, iz1 = innerLoop[j].second;
        float ox0 = outerLoop[i].first, oz0 = outerLoop[i].second;
        float ox1 = outerLoop[j].first, oz1 = outerLoop[j].second;

        // 顶面与底面
        PushTri(topFace.verts, topCenter, MakeV(ix1, yTop, iz1), MakeV(ix0, yTop, iz0));
        PushTri(bottomPart.verts, botCenter, MakeV(ix0, yBot, iz0), MakeV(ix1, yBot, iz1));

        // 顶部 45 度倒角（提亮边缘轮廓）
        PushQuad(topRim.verts,
                 MakeV(ix0, yTop, iz0), MakeV(ix1, yTop, iz1),
                 MakeV(ox1, yTopBevel, oz1), MakeV(ox0, yTopBevel, oz0));

        // 侧面竖壁
        PushQuad(sideWall.verts,
                 MakeV(ox0, yTopBevel, oz0), MakeV(ox1, yTopBevel, oz1),
                 MakeV(ox1, yBotBevel, oz1), MakeV(ox0, yBotBevel, oz0));

        // 底部倒角
        PushQuad(bottomPart.verts,
                 MakeV(ox0, yBotBevel, oz0), MakeV(ox1, yBotBevel, oz1),
                 MakeV(ix1, yBot, iz1), MakeV(ix0, yBot, iz0));
    }

    // 顶部触控圆盘（CF20 标志性浅灰圆形触控板，位于前段偏上）
    MeshPart touchTop, touchRim;
    touchTop.r = 0.34f; touchTop.g = 0.36f; touchTop.b = 0.42f; touchTop.a = 1.0f;
    touchRim.r = 0.24f; touchRim.g = 0.26f; touchRim.b = 0.31f; touchRim.a = 1.0f;
    AddCylinderY(touchTop.verts, touchRim.verts, 0.0f, -0.049f, 0.0086f, yTop - 0.0002f, yTop + 0.0006f, 24);

    // 返回键与主页键（触控盘后方两颗小圆键）
    MeshPart btnTop, btnSide;
    btnTop.r = 0.40f; btnTop.g = 0.43f; btnTop.b = 0.49f; btnTop.a = 1.0f;
    btnSide.r = 0.25f; btnSide.g = 0.27f; btnSide.b = 0.32f; btnSide.a = 1.0f;
    AddCylinderY(btnTop.verts, btnSide.verts, 0.0f, -0.027f, 0.0024f, yTop - 0.0001f, yTop + 0.0007f, 14);
    AddCylinderY(btnTop.verts, btnSide.verts, 0.0f, -0.016f, 0.0024f, yTop - 0.0001f, yTop + 0.0007f, 14);

    // 前端发射口细微高光条（明确标示 -Z 指向）
    MeshPart frontAccent;
    frontAccent.r = 0.38f; frontAccent.g = 0.68f; frontAccent.b = 0.90f; frontAccent.a = 1.0f;
    const float fx = 0.0036f;
    const float fy0 = -0.0014f, fy1 = 0.0014f;
    const float fz = zFront - 0.0002f;
    PushQuad(frontAccent.verts,
             MakeV(-fx, fy0, fz), MakeV(fx, fy0, fz),
             MakeV(fx, fy1, fz), MakeV(-fx, fy1, fz));

    wand3Dof_.push_back(std::move(bottomPart));
    wand3Dof_.push_back(std::move(sideWall));
    wand3Dof_.push_back(std::move(topRim));
    wand3Dof_.push_back(std::move(topFace));
    wand3Dof_.push_back(std::move(touchRim));
    wand3Dof_.push_back(std::move(touchTop));
    wand3Dof_.push_back(std::move(btnSide));
    wand3Dof_.push_back(std::move(btnTop));
    wand3Dof_.push_back(std::move(frontAccent));
}

bool DmCtrlMesh::Init(DmGfx* gfx, const std::wstring& exeDir) {
    if (!gfx || !gfx->dev) return false;
    Destroy(gfx);

    BuildWand3DofMesh();

    // 创建深度测试状态（LESS_EQUAL + 写入深度）
    D3D11_DEPTH_STENCIL_DESC dsd;
    ZeroMemory(&dsd, sizeof(dsd));
    dsd.DepthEnable = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    dsd.StencilEnable = FALSE;
    HRESULT hr = gfx->dev->CreateDepthStencilState(&dsd, &dssDepth_);
    if (FAILED(hr)) {
        DmLog("DmCtrlMesh: CreateDepthStencilState 失败 0x%08lX", (unsigned long)hr);
        dssDepth_ = NULL;
    }

    // 相对 exeDir 搜索 models 目录（避免硬编码路径）
    const std::wstring baseDir = exeDir.empty() ? L"." : exeDir;
    const std::wstring candidates[3] = {
        baseDir + L"\\models",
        baseDir + L"\\..\\models",
        baseDir + L"\\..\\desktop-mode\\models",
    };
    const wchar_t* binNames[2] = { L"ctrl_6dof_left.bin", L"ctrl_6dof_right.bin" };
    const wchar_t* texNames[2] = { L"left_handle.jpg",    L"right_handle.jpg" };
    const char* handLabels[2]  = { "left", "right" };

    for (int h = 0; h < 2; ++h) {
        std::wstring foundDir;
        for (int c = 0; c < 3; ++c) {
            if (FileExistsW(candidates[c] + L"\\" + binNames[h])) {
                foundDir = candidates[c];
                break;
            }
        }
        if (foundDir.empty()) {
            DmLog("DmCtrlMesh: 未找到 %s 6DoF 模型文件，将回退到 3DoF 网格", handLabels[h]);
            continue;
        }

        std::wstring binPath = foundDir + L"\\" + binNames[h];
        std::wstring texPath = foundDir + L"\\" + texNames[h];

        if (!LoadMeshBin(binPath, &mesh6Dof_[h])) {
            DmLog("DmCtrlMesh: 读取 %s 6DoF 网格失败", handLabels[h]);
            mesh6Dof_[h].clear();
            continue;
        }
        Calibrate6DofMeshToVr6Dof(mesh6Dof_[h]);

        std::string texErr;
        tex6Dof_[h] = gfx->TexFromFileWic(texPath, &texErr);
        if (!tex6Dof_[h]) {
            DmLog("DmCtrlMesh: 加载 %s 6DoF 贴图失败: %s", handLabels[h], texErr.c_str());
            mesh6Dof_[h].clear();
            continue;
        }

        DmLog("DmCtrlMesh: 已加载 %s 6DoF 模型 (%u verts / %u tris)",
              handLabels[h],
              (unsigned)mesh6Dof_[h].size(),
              (unsigned)(mesh6Dof_[h].size() / 3u));
    }

    // 加载 3DoF CF20 实模（ctrl_3dof.bin + ctrl_3dof.png），缺失时自动回退程序化小长条
    {
        std::wstring foundDir;
        for (int c = 0; c < 3; ++c) {
            if (FileExistsW(candidates[c] + L"\\ctrl_3dof.bin")) {
                foundDir = candidates[c];
                break;
            }
        }
        if (!foundDir.empty()) {
            std::wstring binPath = foundDir + L"\\ctrl_3dof.bin";
            std::wstring texPath = foundDir + L"\\ctrl_3dof.png";
            if (LoadMeshBin(binPath, &mesh3Dof_)) {
                std::string texErr;
                tex3Dof_ = gfx->TexFromFileWic(texPath, &texErr);
                if (!tex3Dof_) {
                    DmLog("DmCtrlMesh: 加载 3DoF 贴图失败: %s，回退程序化网格", texErr.c_str());
                    mesh3Dof_.clear();
                } else {
                    DmLog("DmCtrlMesh: 已加载 3DoF 手柄实模 (%u verts / %u tris)",
                          (unsigned)mesh3Dof_.size(), (unsigned)(mesh3Dof_.size() / 3u));
                }
            }
        }
    }

    return true;
}

void DmCtrlMesh::Destroy(DmGfx* gfx) {
    for (int h = 0; h < 2; ++h) {
        mesh6Dof_[h].clear();
        if (tex6Dof_[h]) {
            if (gfx) gfx->ReleaseSrv(tex6Dof_[h]);
            else tex6Dof_[h]->Release();
            tex6Dof_[h] = NULL;
        }
    }
    mesh3Dof_.clear();
    if (tex3Dof_) {
        if (gfx) gfx->ReleaseSrv(tex3Dof_);
        else tex3Dof_->Release();
        tex3Dof_ = NULL;
    }
    wand3Dof_.clear();
    scratch_.clear();
    cacheValid_ = false;
    lastSrcPtr_ = NULL;
    lastSrcCount_ = 0;
    lastRtvPtr_ = NULL;
    lastRtvW_ = 0;
    lastRtvH_ = 0;
    if (dsv_) { dsv_->Release(); dsv_ = NULL; }
    if (depthTex_) { depthTex_->Release(); depthTex_ = NULL; }
    depthW_ = 0;
    depthH_ = 0;
    if (dssDepth_) { dssDepth_->Release(); dssDepth_ = NULL; }
}

bool DmCtrlMesh::Has6DofMesh(int handIdx) const {
    if (handIdx < 0 || handIdx > 1) return false;
    return !mesh6Dof_[handIdx].empty() && (tex6Dof_[handIdx] != NULL);
}

bool DmCtrlMesh::EnsureDepthTarget(DmGfx* gfx, uint32_t w, uint32_t h) const {
    if (!gfx || !gfx->dev || w == 0 || h == 0) return false;
    if (depthTex_ && dsv_ && depthW_ == w && depthH_ == h) return true;

    if (dsv_) { dsv_->Release(); dsv_ = NULL; }
    if (depthTex_) { depthTex_->Release(); depthTex_ = NULL; }
    depthW_ = 0;
    depthH_ = 0;

    D3D11_TEXTURE2D_DESC td;
    ZeroMemory(&td, sizeof(td));
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_D32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;

    HRESULT hr = gfx->dev->CreateTexture2D(&td, NULL, &depthTex_);
    if (FAILED(hr) || !depthTex_) return false;

    hr = gfx->dev->CreateDepthStencilView(depthTex_, NULL, &dsv_);
    if (FAILED(hr) || !dsv_) {
        depthTex_->Release();
        depthTex_ = NULL;
        return false;
    }

    depthW_ = w;
    depthH_ = h;
    return true;
}

void DmCtrlMesh::DrawController(DmGfx* gfx, int handIdx, bool is3Dof,
                                const Vec3& pos, const Quat& rot, float alpha) const {
    if (!gfx || !gfx->ctx || !gfx->dev) return;
    const float a = Clampf(alpha, 0.0f, 1.0f);
    if (a <= 0.001f) return;

    const int h = (handIdx == 0) ? 0 : 1;
    const bool draw6Dof = (!is3Dof) && Has6DofMesh(h);
    const bool draw3DofModel = is3Dof && !mesh3Dof_.empty() && (tex3Dof_ != NULL);
    if (!draw6Dof && !draw3DofModel && wand3Dof_.empty()) return;

    // 保存当前渲染目标与深度状态，并在本次绘制期间临时绑定自带 DSV
    ID3D11RenderTargetView* curRtv = NULL;
    ID3D11DepthStencilView* origDsv = NULL;
    ID3D11DepthStencilState* origDss = NULL;
    UINT origStencilRef = 0;
    gfx->ctx->OMGetRenderTargets(1, &curRtv, &origDsv);
    gfx->ctx->OMGetDepthStencilState(&origDss, &origStencilRef);

    bool boundCustomDepth = false;
    if (curRtv && dssDepth_) {
        uint32_t rtW = lastRtvW_, rtH = lastRtvH_;
        if (curRtv != lastRtvPtr_ || rtW == 0 || rtH == 0) {
            ID3D11Resource* res = NULL;
            curRtv->GetResource(&res);
            if (res) {
                ID3D11Texture2D* tex = NULL;
                if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex)) && tex) {
                    D3D11_TEXTURE2D_DESC td;
                    tex->GetDesc(&td);
                    rtW = td.Width;
                    rtH = td.Height;
                    lastRtvPtr_ = curRtv;
                    lastRtvW_ = rtW;
                    lastRtvH_ = rtH;
                    tex->Release();
                }
                res->Release();
            }
        }
        if (rtW > 0 && rtH > 0 && EnsureDepthTarget(gfx, rtW, rtH) && dsv_) {
            gfx->ctx->ClearDepthStencilView(dsv_, D3D11_CLEAR_DEPTH, 1.0f, 0);
            gfx->ctx->OMSetRenderTargets(1, &curRtv, dsv_);
            gfx->ctx->OMSetDepthStencilState(dssDepth_, 0);
            boundCustomDepth = true;
        }
    }

    const M4 R = M4FromQuat(QNorm(rot));
    gfx->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    if (draw6Dof || draw3DofModel) {
        // 重置桌面绘制残留的 UV 子矩形 / 光标叠加 / HDR 与 CAS 参数
        gfx->SetUv(0.0f, 0.0f, 1.0f, 1.0f);
        gfx->SetCursorRect(0.0f, 0.0f, 0.0f, 0.0f);
        gfx->SetSurfaceMode(true, false, 0.0f);

        const std::vector<DmVert>& srcMesh = draw6Dof ? mesh6Dof_[h] : mesh3Dof_;
        ID3D11ShaderResourceView* srcTex   = draw6Dof ? tex6Dof_[h]  : tex3Dof_;
        const bool samePose = cacheValid_ && lastSrcPtr_ == srcMesh.data() && lastSrcCount_ == srcMesh.size() &&
                              fabsf(lastPos_.x - pos.x) < 1e-5f && fabsf(lastPos_.y - pos.y) < 1e-5f && fabsf(lastPos_.z - pos.z) < 1e-5f &&
                              fabsf(lastRot_.w - rot.w) < 1e-5f && fabsf(lastRot_.x - rot.x) < 1e-5f &&
                              fabsf(lastRot_.y - rot.y) < 1e-5f && fabsf(lastRot_.z - rot.z) < 1e-5f;
        if (!samePose) {
            TransformMesh(srcMesh, pos, R, scratch_);
            lastSrcPtr_ = srcMesh.data();
            lastSrcCount_ = srcMesh.size();
            lastPos_ = pos;
            lastRot_ = rot;
            cacheValid_ = true;
        }
        const int total = (int)scratch_.size();
        for (int off = 0; off < total; off += kMaxChunkVerts) {
            int cnt = total - off;
            if (cnt > kMaxChunkVerts) cnt = kMaxChunkVerts;
            gfx->DrawQuad(scratch_.data() + off, cnt, srcTex, a, false);
        }
    } else {
        for (size_t pi = 0; pi < wand3Dof_.size(); ++pi) {
            const MeshPart& part = wand3Dof_[pi];
            if (part.verts.empty()) continue;
            TransformMesh(part.verts, pos, R, scratch_);
            const int total = (int)scratch_.size();
            for (int off = 0; off < total; off += kMaxChunkVerts) {
                int cnt = total - off;
                if (cnt > kMaxChunkVerts) cnt = kMaxChunkVerts;
                gfx->DrawSolid(scratch_.data() + off, cnt,
                               part.r, part.g, part.b, part.a * a);
            }
        }
    }

    if (boundCustomDepth) {
        gfx->ctx->OMSetRenderTargets(1, &curRtv, origDsv);
        gfx->ctx->OMSetDepthStencilState(origDss, origStencilRef);
    }
    if (curRtv) curRtv->Release();
    if (origDsv) origDsv->Release();
    if (origDss) origDss->Release();
}
