// dm_log.h —— 桌面模式日志（写到 exe 同目录 desktop_mode.log）
// 进程内单实例共享 FILE* + 临界区防多线程/多编译单元交错；启动时若 >256KB 自动轮转到 desktop_mode.prev.log。
#pragma once
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string>

struct DmLogState {
    CRITICAL_SECTION cs;
    FILE*            fp      = NULL;
    bool             inited  = false;
    bool             verbose = false;
};

inline DmLogState& DmLogGetState() {
    static DmLogState s;
    static volatile LONG csInit = 0;
    if (InterlockedCompareExchange(&csInit, 1, 0) == 0) {
        InitializeCriticalSection(&s.cs);
        InterlockedExchange(&csInit, 2);
    } else {
        while (InterlockedCompareExchange(&csInit, 2, 2) != 2) Sleep(0);
    }
    return s;
}

inline std::wstring DmExeDir() {
    wchar_t buf[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, buf, MAX_PATH);
    wchar_t* p = wcsrchr(buf, L'\\');
    if (p) *p = 0;
    return std::wstring(buf);
}

inline void DmLogInitLocked(DmLogState& s) {
    if (s.inited) return;
    s.inited = true;
    std::wstring p = DmExeDir() + L"\\desktop_mode.log";
    // 启动体积上限 256 KB：超限则轮转保留一份 desktop_mode.prev.log，避免日志无限膨胀
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) {
        ULONGLONG sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | (ULONGLONG)fad.nFileSizeLow;
        if (sz > 262144ULL) {
            std::wstring prev = DmExeDir() + L"\\desktop_mode.prev.log";
            MoveFileExW(p.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    }
    s.fp = _wfopen(p.c_str(), L"ab");
    if (s.fp) {
        SYSTEMTIME st; GetLocalTime(&st);
        fprintf(s.fp, "=== %04d-%02d-%02d %02d:%02d:%02d ===\n",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        fflush(s.fp);
    }
}

inline void DmLogInit() {
    DmLogState& s = DmLogGetState();
    EnterCriticalSection(&s.cs);
    DmLogInitLocked(s);
    LeaveCriticalSection(&s.cs);
}

inline void DmLogSetVerbose(bool v) {
    DmLogGetState().verbose = v;
}

inline void DmLog(const char* fmt, ...) {
    DmLogState& s = DmLogGetState();
    EnterCriticalSection(&s.cs);
    DmLogInitLocked(s);
    if (s.fp) {
        SYSTEMTIME st; GetLocalTime(&st);
        fprintf(s.fp, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list ap; va_start(ap, fmt);
        vfprintf(s.fp, fmt, ap);
        va_end(ap);
        fputc('\n', s.fp);
        fflush(s.fp);
    }
    LeaveCriticalSection(&s.cs);
}

inline void DmLogV(const char* fmt, ...) {
    DmLogState& s = DmLogGetState();
    if (!s.verbose) return;
    EnterCriticalSection(&s.cs);
    DmLogInitLocked(s);
    if (s.fp) {
        SYSTEMTIME st; GetLocalTime(&st);
        fprintf(s.fp, "[%02d:%02d:%02d.%03d] (v) ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list ap; va_start(ap, fmt);
        vfprintf(s.fp, fmt, ap);
        va_end(ap);
        fputc('\n', s.fp);
        fflush(s.fp);
    }
    LeaveCriticalSection(&s.cs);
}
