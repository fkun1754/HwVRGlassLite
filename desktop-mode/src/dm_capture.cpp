// dm_capture.cpp
#include "dm_capture.h"
#include "dm_log.h"
#include "../../ar_glasses_hid.h"
#include <dxgi1_2.h>
#include <dxgi1_5.h>
#include <stdio.h>
#include <algorithm>
#include <cwctype>

static std::wstring ToUpperStr(std::wstring s) {
    for (size_t i = 0; i < s.size(); i++) s[i] = (wchar_t)towupper(s[i]);
    return s;
}

static bool HasGlassesToken(const std::wstring& s) {
    if (s.empty()) return false;
    std::wstring u = ToUpperStr(s);
    return u.find(L"HUAWEI") != std::wstring::npos
        || u.find(L"HWV") != std::wstring::npos
        || u.find(L"AV03") != std::wstring::npos
        || arglasses::IsArMonitorId(u);
}

// 通过 QueryDisplayConfig 查 GDI 设备名对应的 EDID 友好名与硬件路径
static void QueryDisplayEdidInfo(const std::wstring& gdiDev, std::wstring* friendlyOut, std::wstring* pathOut) {
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || np == 0) return;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), NULL) != ERROR_SUCCESS) return;
    for (UINT32 i = 0; i < np; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME sn; ZeroMemory(&sn, sizeof(sn));
        sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        sn.header.size = sizeof(sn);
        sn.header.adapterId = paths[i].sourceInfo.adapterId;
        sn.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS) continue;
        if (_wcsicmp(sn.viewGdiDeviceName, gdiDev.c_str()) != 0) continue;

        DISPLAYCONFIG_TARGET_DEVICE_NAME tn; ZeroMemory(&tn, sizeof(tn));
        tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tn.header.size = sizeof(tn);
        tn.header.adapterId = paths[i].targetInfo.adapterId;
        tn.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS) {
            if (friendlyOut && tn.monitorFriendlyDeviceName[0]) *friendlyOut = tn.monitorFriendlyDeviceName;
            if (pathOut && tn.monitorDevicePath[0]) *pathOut = tn.monitorDevicePath;
        }
        break;
    }
}

struct MonEnumCtx {
    std::vector<DmMonitorInfo>* out;
    std::wstring excludeDevice;
};

static BOOL CALLBACK MonProc(HMONITOR hm, HDC, LPRECT, LPARAM lp) {
    auto* ctx = (MonEnumCtx*)lp;
    MONITORINFOEXW mi; mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hm, &mi)) return TRUE;

    std::wstring devName = mi.szDevice;
    if (!ctx->excludeDevice.empty() && _wcsicmp(devName.c_str(), ctx->excludeDevice.c_str()) == 0)
        return TRUE;

    // 真实物理像素分辨率（不受进程 DPI 影响）
    uint32_t physW = (uint32_t)(mi.rcMonitor.right - mi.rcMonitor.left);
    uint32_t physH = (uint32_t)(mi.rcMonitor.bottom - mi.rcMonitor.top);
    DEVMODEW dm; ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth > 0 && dm.dmPelsHeight > 0) {
        physW = dm.dmPelsWidth;
        physH = dm.dmPelsHeight;
    }

    // 过滤眼镜屏：分辨率 3200x1600 / 1600x3200，或设备名/硬件 ID 含 HUAWEI / HWV / AV03
    if ((physW == 3200 && physH == 1600) || (physW == 1600 && physH == 3200))
        return TRUE;

    std::wstring devStr, devId;
    DISPLAY_DEVICEW dd; ZeroMemory(&dd, sizeof(dd)); dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0)) {
        devStr = dd.DeviceString;
        devId = dd.DeviceID;
    }
    std::wstring edidName, edidPath;
    QueryDisplayEdidInfo(devName, &edidName, &edidPath);

    if (HasGlassesToken(devName) || HasGlassesToken(devStr) || HasGlassesToken(devId) ||
        HasGlassesToken(edidName) || HasGlassesToken(edidPath))
        return TRUE;

    DmMonitorInfo m;
    m.device = devName;
    m.rect = mi.rcMonitor;
    m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    m.w = physW;
    m.h = physH;
    m.name = !edidName.empty() ? edidName : devStr;
    ctx->out->push_back(m);
    return TRUE;
}

std::vector<DmMonitorInfo> DmEnumMonitors(const std::wstring& excludeDevice) {
    std::vector<DmMonitorInfo> v;
    MonEnumCtx ctx;
    ctx.out = &v;
    ctx.excludeDevice = excludeDevice;
    EnumDisplayMonitors(NULL, NULL, MonProc, (LPARAM)&ctx);
    // 主屏排第一，其余按物理位置从左到右、从上到下排序（与控制面板保持完全一致）
    std::sort(v.begin(), v.end(), [](const DmMonitorInfo& a, const DmMonitorInfo& b) {
        if (a.primary != b.primary) return a.primary;
        if (a.rect.left != b.rect.left) return a.rect.left < b.rect.left;
        if (a.rect.top != b.rect.top) return a.rect.top < b.rect.top;
        return a.device < b.device;
    });
    return v;
}

void DmCapture::Stop() {
    if (dup) { dup->Release(); dup = NULL; }
    if (capStaging) { capStaging->Release(); capStaging = NULL; }
    if (capCtx) { capCtx->Release(); capCtx = NULL; }
    if (capDev) { capDev->Release(); capDev = NULL; }
    capStgW = capStgH = 0;
    if (srv) { srv->Release(); srv = NULL; }
    if (tex) { tex->Release(); tex = NULL; }
    if (curSrv) { curSrv->Release(); curSrv = NULL; }
    curHandle = NULL;
    curVisible = false;
    started = false;
    needRestart = false;
    w = h = 0;
    texFmt = DXGI_FORMAT_UNKNOWN;
}

bool DmCapture::Start(ID3D11Device* d, ID3D11DeviceContext* c, int monitorIndex,
                      const std::wstring& preferDevice,
                      const std::wstring& excludeDev,
                      std::string* err) {
    Stop();
    dev = d; ctx = c;
    excludeDevice = excludeDev;
    auto mons = DmEnumMonitors(excludeDevice);
    monitorCount = (int)mons.size();
    if (mons.empty()) { if (err) *err = "没有找到可投影的显示器（已忽略眼镜屏）"; return false; }

    int chosen = -1;
    if (!preferDevice.empty()) {
        for (size_t i = 0; i < mons.size(); i++) {
            if (_wcsicmp(mons[i].device.c_str(), preferDevice.c_str()) == 0) {
                chosen = (int)i;
                break;
            }
        }
    }
    if (chosen < 0) {
        if (monitorIndex < 0 || monitorIndex >= (int)mons.size()) monitorIndex = 0;
        chosen = monitorIndex;
    }

    index = chosen;
    const DmMonitorInfo& m = mons[chosen];
    device = m.device;
    name = m.name;
    monW = m.w;
    monH = m.h;
    rect = m.rect;

    IDXGIDevice* dxdev = NULL;
    dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxdev);
    if (!dxdev) { if (err) *err = "取 IDXGIDevice 失败"; return false; }
    IDXGIAdapter* ad = NULL;
    dxdev->GetAdapter(&ad);
    dxdev->Release();
    if (!ad) { if (err) *err = "取 IDXGIAdapter 失败"; return false; }
    DXGI_ADAPTER_DESC devAdDesc{};
    ad->GetDesc(&devAdDesc);
    ad->Release();

    // 关键：每次采集都新建 IDXGIFactory1，避免复用进程启动时的旧工厂导致
    // 动态新建/热插拔的虚拟显示器（如 \\.\DISPLAY41）无法在 DXGI 中枚举到。
    IDXGIFactory1* fac = NULL;
    HRESULT hrFac = CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&fac);
    if (FAILED(hrFac) || !fac) {
        if (err) *err = "CreateDXGIFactory1 失败";
        return false;
    }

    IDXGIOutput* target = NULL;
    IDXGIAdapter1* foundAd = NULL;
    bool sameAdapter = false;
    for (UINT ai = 0; !target; ai++) {
        IDXGIAdapter1* a1 = NULL;
        if (fac->EnumAdapters1(ai, &a1) == DXGI_ERROR_NOT_FOUND) break;
        for (UINT oi = 0; ; oi++) {
            IDXGIOutput* o = NULL;
            if (a1->EnumOutputs(oi, &o) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od; o->GetDesc(&od);
            if (!_wcsicmp(od.DeviceName, m.device.c_str())) {
                DXGI_ADAPTER_DESC1 ad1Desc{};
                a1->GetDesc1(&ad1Desc);
                sameAdapter = (ad1Desc.AdapterLuid.LowPart == devAdDesc.AdapterLuid.LowPart &&
                               ad1Desc.AdapterLuid.HighPart == devAdDesc.AdapterLuid.HighPart);
                target = o;
                foundAd = a1;
                foundAd->AddRef();
                break;
            }
            o->Release();
        }
        a1->Release();
    }
    fac->Release();

    ID3D11Device* dupDevice = dev;
    if (target && !sameAdapter && foundAd) {
        D3D_FEATURE_LEVEL fl;
        D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
        HRESULT hrC = D3D11CreateDevice(foundAd, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, want, 2,
                                        D3D11_SDK_VERSION, &capDev, &fl, &capCtx);
        if (SUCCEEDED(hrC) && capDev && capCtx) {
            dupDevice = capDev;
            DmLog("屏幕采集：检测到跨适配器/虚拟屏输出 %S，已启用跨适配器采集路径", m.device.c_str());
        } else {
            DmLog("屏幕采集：跨适配器创建 D3D11 设备失败 hr=0x%08lX", (unsigned long)hrC);
            target->Release(); target = NULL;
        }
    }
    if (foundAd) foundAd->Release();
    if (!target) { if (err) *err = "DXGI 里找不到对应输出"; return false; }

    // 优先使用 DXGI 1.5 DuplicateOutput1 显式请求 B8G8R8A8_UNORM (fmt=87)，
    // 防止 Windows WCG/HDR 显示器返回线性浮点 R16G16B16A16_FLOAT (fmt=10) 导致画面发黑/带宽翻倍。
    HRESULT hr = E_NOINTERFACE;
    IDXGIOutput5* o5 = NULL;
    if (SUCCEEDED(target->QueryInterface(__uuidof(IDXGIOutput5), (void**)&o5)) && o5) {
        const DXGI_FORMAT fmts[1] = { DXGI_FORMAT_B8G8R8A8_UNORM };
        hr = o5->DuplicateOutput1(dupDevice, 0, 1, fmts, &dup);
        o5->Release();
        if (SUCCEEDED(hr)) DmLog("屏幕采集：使用 DuplicateOutput1 (强制 B8G8R8A8_UNORM)");
    }
    if (FAILED(hr) || !dup) {
        IDXGIOutput1* o1 = NULL;
        target->QueryInterface(__uuidof(IDXGIOutput1), (void**)&o1);
        if (!o1) { target->Release(); if (err) *err = "该输出不支持 Duplication"; return false; }
        hr = o1->DuplicateOutput(dupDevice, &dup);
        o1->Release();
    }
    target->Release();
    if (FAILED(hr)) {
        char b[64]; sprintf(b, "DuplicateOutput 失败 hr=0x%08lX", (unsigned long)hr);
        if (err) *err = b;
        lastErr = (int)hr;
        Stop();
        return false;
    }
    started = true;
    DmLog("屏幕采集已启动：[%d/%d] %S (%S) %ux%u", index + 1, monitorCount, m.device.c_str(), m.name.c_str(), m.w, m.h);
    return true;
}

bool DmCapture::Acquire() {
    if (!started || !dup) return false;
    // 跳过仅鼠标更新包（LastPresentTime==0），避免拖慢真实桌面帧同步
    for (int tries = 0; tries < 4; tries++) {
        DXGI_OUTDUPL_FRAME_INFO fi;
        ZeroMemory(&fi, sizeof(fi));
        IDXGIResource* res = NULL;
        HRESULT hr = dup->AcquireNextFrame(0, &fi, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) return false;
        if (FAILED(hr)) {
            // 锁屏 / 分辨率变化 / 增删显示器：立即标记需热重建并释放失效 dup，由主循环周期自动恢复
            DmLog("AcquireNextFrame 失败 hr=0x%08lX（%S），标记重建采集", (unsigned long)hr, device.c_str());
            lastErr = (int)hr;
            if (dup) { dup->Release(); dup = NULL; }
            started = false;
            needRestart = true;
            return false;
        }
        if (fi.LastPresentTime.QuadPart == 0 && tex != NULL) {
            if (res) res->Release();
            dup->ReleaseFrame();
            continue;
        }
        if (res) {
            ID3D11Texture2D* src = NULL;
            if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&src))) {
                D3D11_TEXTURE2D_DESC sd;
                src->GetDesc(&sd);
                if (!tex || w != sd.Width || h != sd.Height || texFmt != sd.Format) {
                    if (srv) { srv->Release(); srv = NULL; }
                    if (tex) { tex->Release(); tex = NULL; }
                    UINT fmtSup = 0;
                    bool canMip = SUCCEEDED(dev->CheckFormatSupport(sd.Format, &fmtSup)) &&
                                  ((fmtSup & D3D11_FORMAT_SUPPORT_MIP_AUTOGEN) != 0) &&
                                  ((fmtSup & D3D11_FORMAT_SUPPORT_RENDER_TARGET) != 0);
                    D3D11_TEXTURE2D_DESC td = sd;
                    td.Usage = D3D11_USAGE_DEFAULT;
                    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (canMip ? D3D11_BIND_RENDER_TARGET : 0);
                    td.CPUAccessFlags = 0;
                    td.MiscFlags = canMip ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
                    td.ArraySize = 1;
                    td.MipLevels = canMip ? 0 : 1;
                    if (FAILED(dev->CreateTexture2D(&td, NULL, &tex))) {
                        DmLog("创建采集纹理失败 %ux%u fmt=%d", sd.Width, sd.Height, (int)sd.Format);
                    } else {
                        w = sd.Width; h = sd.Height;
                        monW = w; monH = h;
                        texFmt = td.Format;
                        D3D11_SHADER_RESOURCE_VIEW_DESC vd; ZeroMemory(&vd, sizeof(vd));
                        vd.Format = td.Format;
                        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                        vd.Texture2D.MostDetailedMip = 0;
                        vd.Texture2D.MipLevels = canMip ? (UINT)-1 : 1;
                        dev->CreateShaderResourceView(tex, &vd, &srv);
                        DmLog("采集尺寸 %ux%u fmt=%d mip=%d", w, h, (int)td.Format, canMip ? 1 : 0);
                    }
                }
                if (tex && srv) {
                    if (capDev && capCtx) {
                        // 跨显卡路径：在采集卡上拷到 staging，再上传到渲染卡的 tex
                        if (!capStaging || capStgW != sd.Width || capStgH != sd.Height) {
                            if (capStaging) { capStaging->Release(); capStaging = NULL; }
                            D3D11_TEXTURE2D_DESC stg = sd;
                            stg.Usage = D3D11_USAGE_STAGING;
                            stg.BindFlags = 0;
                            stg.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                            stg.MiscFlags = 0;
                            stg.ArraySize = 1;
                            stg.MipLevels = 1;
                            if (SUCCEEDED(capDev->CreateTexture2D(&stg, NULL, &capStaging))) {
                                capStgW = sd.Width; capStgH = sd.Height;
                            }
                        }
                        if (capStaging) {
                            capCtx->CopyResource(capStaging, src);
                            D3D11_MAPPED_SUBRESOURCE mp;
                            if (SUCCEEDED(capCtx->Map(capStaging, 0, D3D11_MAP_READ, 0, &mp))) {
                                ctx->UpdateSubresource(tex, 0, NULL, mp.pData, mp.RowPitch, 0);
                                capCtx->Unmap(capStaging, 0);
                                ctx->GenerateMips(srv);
                            }
                        }
                    } else {
                        ctx->CopySubresourceRegion(tex, 0, 0, 0, 0, src, 0, NULL);
                        ctx->GenerateMips(srv);
                    }
                }
                src->Release();
            }
            res->Release();
            dup->ReleaseFrame();
            frames++;
            return true;
        }
        dup->ReleaseFrame();
        return false;
    }
    return false;
}

void DmCapture::UpdateCursor(ID3D11Device* d, bool forceShape) {
    CURSORINFO ci; ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING)) { curVisible = false; return; }
    POINT p;
    bool inRect = GetCursorPos(&p) &&
                  (p.x >= rect.left && p.x < rect.right && p.y >= rect.top && p.y < rect.bottom);
    if (inRect) {
        curU = (float)(p.x - rect.left) / (float)(rect.right - rect.left);
        curV = (float)(p.y - rect.top) / (float)(rect.bottom - rect.top);
        curVisible = true;
    } else {
        curVisible = false;
        if (!forceShape) return;
    }

    if (ci.hCursor == curHandle && curSrv) return;
    // 画一次光标
    ICONINFO ii;
    if (!GetIconInfo(ci.hCursor, &ii)) return;
    uint32_t origW = 32, origH = 32;
    {
        BITMAP bm;
        if (ii.hbmColor && GetObject(ii.hbmColor, sizeof(bm), &bm)) { origW = (uint32_t)bm.bmWidth; origH = (uint32_t)bm.bmHeight; }
        else if (ii.hbmMask && GetObject(ii.hbmMask, sizeof(bm), &bm)) { origW = (uint32_t)bm.bmWidth; origH = (uint32_t)(bm.bmHeight / 2); }
        if (origW == 0 || origH == 0) { origW = 32; origH = 32; }
    }
    const int S = 64;
    curHotX = (uint32_t)((ii.xHotspot * S) / origW);
    curHotY = (uint32_t)((ii.yHotspot * S) / origH);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    BITMAPV5HEADER bh; ZeroMemory(&bh, sizeof(bh));
    bh.bV5Size = sizeof(bh);
    bh.bV5Width = S; bh.bV5Height = -S;
    bh.bV5Planes = 1; bh.bV5BitCount = 32; bh.bV5Compression = BI_BITFIELDS;
    bh.bV5RedMask = 0x00FF0000; bh.bV5GreenMask = 0x0000FF00; bh.bV5BlueMask = 0x000000FF; bh.bV5AlphaMask = 0xFF000000;
    HDC screen = GetDC(NULL);
    void* bits = NULL;
    HBITMAP dib = CreateDIBSection(screen, (BITMAPINFO*)&bh, DIB_RGB_COLORS, &bits, NULL, 0);
    HDC mem = CreateCompatibleDC(screen);
    HGDIOBJ old = SelectObject(mem, dib);
    memset(bits, 0, S * S * 4);
    if (!DrawIconEx(mem, 0, 0, ci.hCursor, S, S, 0, NULL, DI_NORMAL))
        DrawIconEx(mem, 0, 0, ci.hCursor, 32, 32, 0, NULL, DI_NORMAL);
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(NULL, screen);
    // 用 alpha 判断是否有内容；很多光标 alpha 全 0（老式 AND/XOR 光标）
    BYTE* px = (BYTE*)bits;
    bool anyAlpha = false;
    for (int i = 0; i < S * S; i++) if (px[i * 4 + 3]) { anyAlpha = true; break; }
    if (!anyAlpha)
        for (int i = 0; i < S * S; i++) {
            // 亮度当 alpha：黑底白字的 XOR 蒙版
            int lum = (px[i * 4] + px[i * 4 + 1] + px[i * 4 + 2]) / 3;
            px[i * 4 + 3] = (BYTE)(lum > 8 ? 255 : 0);
        }
    if (curSrv) { curSrv->Release(); curSrv = NULL; }
    D3D11_TEXTURE2D_DESC td; ZeroMemory(&td, sizeof(td));
    td.Width = S; td.Height = S; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd; ZeroMemory(&sd, sizeof(sd));
    sd.pSysMem = bits; sd.SysMemPitch = S * 4;
    ID3D11Texture2D* t = NULL;
    if (SUCCEEDED(d->CreateTexture2D(&td, &sd, &t))) {
        D3D11_SHADER_RESOURCE_VIEW_DESC vd; ZeroMemory(&vd, sizeof(vd));
        vd.Format = td.Format; vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; vd.Texture2D.MipLevels = 1;
        d->CreateShaderResourceView(t, &vd, &curSrv);
        t->Release();
        curW = curH = S;
        curHandle = ci.hCursor;
        curAspect = 1.0f;
    }
    DeleteObject(dib);
}
