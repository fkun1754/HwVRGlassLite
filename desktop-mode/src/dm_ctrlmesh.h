// dm_ctrlmesh.h —— 6DoF 手柄 3D 模型加载与 3DoF CF20 小长条程序化网格渲染
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <stdint.h>
#include <string>
#include <vector>
#include "dm_gfx.h"
#include "dm_math.h"

class DmCtrlMesh {
public:
    DmCtrlMesh() = default;
    ~DmCtrlMesh() = default;

    // 从 exeDir 相对路径加载 6DoF 手柄网格与贴图，并构建 3DoF CF20 小长条网格
    bool Init(DmGfx* gfx, const std::wstring& exeDir);
    void Destroy(DmGfx* gfx);

    // handIdx: 0 = 左手, 1 = 右手
    bool Has6DofMesh(int handIdx) const;

    // 在世界坐标 (pos, rot) 绘制手柄：6DoF 贴图模型或 3DoF CF20 小长条（6DoF 缺失时自动回退）
    void DrawController(DmGfx* gfx, int handIdx, bool is3Dof,
                        const Vec3& pos, const Quat& rot, float alpha = 0.96f) const;

private:
    struct MeshPart {
        std::vector<DmVert> verts; // 局部坐标三角表（+X右 +Y上 -Z前，单位米）
        float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
    };

    std::vector<DmVert> mesh6Dof_[2];
    ID3D11ShaderResourceView* tex6Dof_[2] = { NULL, NULL };
    std::vector<DmVert> mesh3Dof_;
    ID3D11ShaderResourceView* tex3Dof_ = NULL;
    std::vector<MeshPart> wand3Dof_;

    // 自带按需创建的深度缓冲（DmGfx 默认无 DSV），保证手柄本体与追踪环自遮挡正确
    mutable ID3D11Texture2D* depthTex_ = NULL;
    mutable ID3D11DepthStencilView* dsv_ = NULL;
    mutable uint32_t depthW_ = 0;
    mutable uint32_t depthH_ = 0;
    ID3D11DepthStencilState* dssDepth_ = NULL;
    mutable std::vector<DmVert> scratch_;
    mutable const DmVert* lastSrcPtr_ = NULL;
    mutable size_t lastSrcCount_ = 0;
    mutable Vec3 lastPos_{};
    mutable Quat lastRot_{};
    mutable bool cacheValid_ = false;
    mutable ID3D11RenderTargetView* lastRtvPtr_ = NULL;
    mutable uint32_t lastRtvW_ = 0;
    mutable uint32_t lastRtvH_ = 0;

    bool EnsureDepthTarget(DmGfx* gfx, uint32_t w, uint32_t h) const;
    void BuildWand3DofMesh();
    static bool LoadMeshBin(const std::wstring& path, std::vector<DmVert>* outVerts);
};
