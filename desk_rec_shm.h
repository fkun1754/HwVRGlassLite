#pragma once
// ============================================================================
//  desk_rec_shm.h —— 桌面模式 ↔ 主程序 跨模式无缝录屏共享内存帧桥
//  主程序 HwVRGlassLite.exe 统一持有一个 ffmpeg + WASAPI 录屏会话，
//  在桌面模式运行期间由 HwVRDesktop.exe 将已裁剪缩放好的 BGRA 帧写入此共享内存，
//  切换到 SteamVR 时自动无缝接管 OpenVR 镜像纹理，整个过程录屏不断流。
// ============================================================================
#include <windows.h>
#include <stdint.h>

static const wchar_t* kDeskRecShmName = L"Local\\HwVRGlassDeskRecShm_v1";
static const uint32_t kDeskRecMaxBytes = 2560u * 2u * 1440u * 4u; // 足够容纳 2560x1440 双眼并排 (29.5MB)

#pragma pack(push, 1)
struct DeskRecShm {
    volatile LONG active;      // 1=主程序正在录屏需要帧，0=空闲（桌面模式零开销）
    volatile LONG seq;         // 序列锁：奇数=写入中，偶数=稳定可读
    uint32_t      eyeW;        // 主程序期望的单眼宽
    uint32_t      eyeH;        // 主程序期望的单眼高
    uint32_t      viewMode;    // 0=单视角(左眼), 1=双视角(左右并排)
    uint32_t      aspectMode;  // 0=16:9, 1=1:1
    uint32_t      fps;         // 目标帧率 (30 / 60)
    uint32_t      frameW;      // 实际写入帧宽 (viewMode? eyeW*2 : eyeW)
    uint32_t      frameH;      // 实际写入帧高 (eyeH)
    uint32_t      reserved;
    uint64_t      tickMs;      // GetTickCount64() 写入时间戳
    uint8_t       bgra[1];     // 紧随其后 kDeskRecMaxBytes 字节 BGRA 像素数据
};
#pragma pack(pop)

static inline size_t DeskRecShmTotalSize() {
    return sizeof(DeskRecShm) + (size_t)kDeskRecMaxBytes;
}
