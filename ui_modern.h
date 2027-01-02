// ui_modern.h —— 现代 Win11 Fluent 控件美化（双缓冲圆角滑条、现代复选框/单选框、圆角下拉框、原生暗色滚动条）+ GitHub 检查更新
#pragma once

#include <windows.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <winhttp.h>
#include <string>
#include <thread>
#include <vector>

#ifndef WM_APP_UPD_RESULT
#define WM_APP_UPD_RESULT (WM_APP + 88)
#endif

// 依赖 main.cpp 已定义的主题函数（ThBg/ThCard/ThText/ThSub/ThAccent/ThBtn/ThBtnPr/ThBorder）及 g_dark/g_fontUi

// ---------------- Windows 10/11 原生暗色滚动条与控件主题 ----------------
static void UiInitDarkModeSupport() {
    HMODULE hUx = LoadLibraryW(L"uxtheme.dll");
    if (!hUx) return;
    typedef int (WINAPI *PFN_SetPreferredAppMode)(int);
    typedef void (WINAPI *PFN_FlushMenuThemes)();
    auto fnPrefer = (PFN_SetPreferredAppMode)GetProcAddress(hUx, MAKEINTRESOURCEA(135));
    auto fnFlush  = (PFN_FlushMenuThemes)GetProcAddress(hUx, MAKEINTRESOURCEA(136));
    if (fnPrefer) fnPrefer(1); // AllowDark
    if (fnFlush)  fnFlush();
}

static void UiAllowDarkForWindow(HWND h, bool dark) {
    if (!h) return;
    HMODULE hUx = GetModuleHandleW(L"uxtheme.dll");
    if (!hUx) hUx = LoadLibraryW(L"uxtheme.dll");
    if (!hUx) return;
    typedef BOOL (WINAPI *PFN_AllowDark)(HWND, BOOL);
    auto fnAllow = (PFN_AllowDark)GetProcAddress(hUx, MAKEINTRESOURCEA(133));
    if (fnAllow) fnAllow(h, dark ? TRUE : FALSE);
}

// ---------------- 现代圆角下拉框（ComboBox 双缓冲子类绘制） ----------------
static LRESULT CALLBACK ModernComboProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        int W = rc.right - rc.left;
        int H = rc.bottom - rc.top;
        if (W <= 0 || H <= 0) { EndPaint(h, &ps); return 0; }

        HDC dc = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
        HGDIOBJ obmp = SelectObject(dc, bmp);

        HBRUSH cardBr = CreateSolidBrush(ThCard());
        FillRect(dc, &rc, cardBr);
        DeleteObject(cardBr);

        bool focused = (GetFocus() == h) || (SendMessageW(h, CB_GETDROPPEDSTATE, 0, 0) != 0);
        bool enabled = IsWindowEnabled(h) != FALSE;

        COLORREF bgCol = focused ? ThBtnPr() : ThBtn();
        COLORREF bdCol = focused ? ThAccent() : ThBorder();
        COLORREF fgCol = enabled ? ThText() : ThSub();

        HBRUSH bgBr = CreateSolidBrush(bgCol);
        HPEN bdPen  = CreatePen(PS_SOLID, 1, bdCol);
        HGDIOBJ ob = SelectObject(dc, bgBr);
        HGDIOBJ op = SelectObject(dc, bdPen);
        RoundRect(dc, 0, 0, W, H, S(8), S(8));
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(bgBr);
        DeleteObject(bdPen);

        int sel = (int)SendMessageW(h, CB_GETCURSEL, 0, 0);
        wchar_t txt[512] = { 0 };
        if (sel >= 0) {
            LRESULT len = SendMessageW(h, CB_GETLBTEXTLEN, (WPARAM)sel, 0);
            if (len > 0 && len < 511) SendMessageW(h, CB_GETLBTEXT, (WPARAM)sel, (LPARAM)txt);
        } else {
            GetWindowTextW(h, txt, 511);
        }

        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, fgCol);
        HFONT useFont = (HFONT)SendMessageW(h, WM_GETFONT, 0, 0);
        if (!useFont) useFont = g_fontUi;
        HGDIOBJ of = SelectObject(dc, useFont);
        RECT tr = { S(10), 0, W - S(26), H };
        DrawTextW(dc, txt, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, of);

        // 右侧现代下拉 V 形箭头
        int cx = W - S(14);
        int cy = H / 2;
        int aw = S(4);
        int ah = S(2);
        HPEN arPen = CreatePen(PS_SOLID, (S(2) > 1 ? S(2) : 2), focused ? ThAccent() : ThSub());
        HGDIOBJ oa = SelectObject(dc, arPen);
        MoveToEx(dc, cx - aw, cy - ah, NULL);
        LineTo(dc, cx, cy + ah);
        LineTo(dc, cx + aw + 1, cy - ah - 1);
        SelectObject(dc, oa);
        DeleteObject(arPen);

        BitBlt(hdc, 0, 0, W, H, dc, 0, 0, SRCCOPY);
        SelectObject(dc, obmp);
        DeleteObject(bmp);
        DeleteDC(dc);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_SETFOCUS || m == WM_KILLFOCUS || m == WM_ENABLE) {
        InvalidateRect(h, NULL, FALSE);
    }
    return DefSubclassProc(h, m, w, l);
}

// ---------------- 现代双缓冲圆角滑条（彻底消除拖动残影与闪烁） ----------------
static LRESULT CALLBACK ModernTrackbarProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        int W = rc.right - rc.left;
        int H = rc.bottom - rc.top;
        if (W <= 0 || H <= 0) { EndPaint(h, &ps); return 0; }

        HDC dc = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
        HGDIOBJ obmp = SelectObject(dc, bmp);

        // 用卡片底色完整清屏，彻底杜绝拖拉残影
        HBRUSH bgBr = CreateSolidBrush(ThCard());
        FillRect(dc, &rc, bgBr);
        DeleteObject(bgBr);

        const int pad = S(9);
        int tx0 = pad;
        int tx1 = W - pad;
        if (tx1 < tx0 + 4) tx1 = tx0 + 4;
        int cy = H / 2;
        int th = S(4); if (th < 3) th = 3;

        // 背景细轨道
        HBRUSH trBr = CreateSolidBrush(ThBorder());
        HPEN trPen  = CreatePen(PS_SOLID, 1, ThBorder());
        HGDIOBJ ob = SelectObject(dc, trBr);
        HGDIOBJ op = SelectObject(dc, trPen);
        RoundRect(dc, tx0, cy - th / 2, tx1, cy + th / 2 + 1, th, th);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(trBr);
        DeleteObject(trPen);

        // 当前进度比例
        LRESULT mn = SendMessageW(h, TBM_GETRANGEMIN, 0, 0);
        LRESULT mx = SendMessageW(h, TBM_GETRANGEMAX, 0, 0);
        LRESULT pv = SendMessageW(h, TBM_GETPOS, 0, 0);
        double frac = 0.0;
        if (mx > mn) {
            frac = (double)(pv - mn) / (double)(mx - mn);
            if (frac < 0.0) frac = 0.0;
            if (frac > 1.0) frac = 1.0;
        }
        int cx = tx0 + (int)((tx1 - tx0) * frac + 0.5);

        // 左侧强调色进度填充
        if (cx > tx0 + 2) {
            HBRUSH acBr = CreateSolidBrush(ThAccent());
            HPEN acPen  = CreatePen(PS_SOLID, 1, ThAccent());
            HGDIOBJ ob2 = SelectObject(dc, acBr);
            HGDIOBJ op2 = SelectObject(dc, acPen);
            RoundRect(dc, tx0, cy - th / 2, cx, cy + th / 2 + 1, th, th);
            SelectObject(dc, ob2);
            SelectObject(dc, op2);
            DeleteObject(acBr);
            DeleteObject(acPen);
        }

        // Win11 Fluent 圆形滑块
        bool dragging = (GetCapture() == h);
        bool focused  = (GetFocus() == h);
        int rad = dragging ? S(8) : (focused ? S(7) : S(6));
        HBRUSH oBr = CreateSolidBrush(ThAccent());
        HPEN oPen  = CreatePen(PS_SOLID, 1, ThAccent());
        HGDIOBJ ob3 = SelectObject(dc, oBr);
        HGDIOBJ op3 = SelectObject(dc, oPen);
        Ellipse(dc, cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
        SelectObject(dc, ob3);
        SelectObject(dc, op3);
        DeleteObject(oBr);
        DeleteObject(oPen);

        int irad = dragging ? S(4) : S(3);
        COLORREF innerCol = g_dark ? RGB(240, 246, 255) : RGB(255, 255, 255);
        HBRUSH iBr = CreateSolidBrush(innerCol);
        HPEN iPen  = CreatePen(PS_SOLID, 1, innerCol);
        HGDIOBJ ob4 = SelectObject(dc, iBr);
        HGDIOBJ op4 = SelectObject(dc, iPen);
        Ellipse(dc, cx - irad, cy - irad, cx + irad + 1, cy + irad + 1);
        SelectObject(dc, ob4);
        SelectObject(dc, op4);
        DeleteObject(iBr);
        DeleteObject(iPen);

        BitBlt(hdc, 0, 0, W, H, dc, 0, 0, SRCCOPY);
        SelectObject(dc, obmp);
        DeleteObject(bmp);
        DeleteDC(dc);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_LBUTTONDOWN || m == WM_LBUTTONUP || m == WM_KEYDOWN || m == WM_KEYUP ||
        m == WM_MOUSEWHEEL || m == TBM_SETPOS || m == WM_SETFOCUS || m == WM_KILLFOCUS ||
        (m == WM_MOUSEMOVE && (w & MK_LBUTTON))) {
        LRESULT r = DefSubclassProc(h, m, w, l);
        InvalidateRect(h, NULL, FALSE);
        return r;
    }
    return DefSubclassProc(h, m, w, l);
}

// 兼容旧调用点（不再需要 NM_CUSTOMDRAW，直接返回默认）
static LRESULT UiDrawModernTrackbar(LPNMCUSTOMDRAW) {
    return CDRF_DODEFAULT;
}

// ---------------- 现代 Win11 Fluent 复选框 / 单选框（消除 Win95 复古方框） ----------------
static LRESULT CALLBACK ModernCheckRadioProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        int W = rc.right - rc.left;
        int H = rc.bottom - rc.top;
        if (W <= 0 || H <= 0) { EndPaint(h, &ps); return 0; }

        HDC dc = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
        HGDIOBJ obmp = SelectObject(dc, bmp);

        HBRUSH bgBr = CreateSolidBrush(ThCard());
        FillRect(dc, &rc, bgBr);
        DeleteObject(bgBr);

        LONG style = GetWindowLongW(h, GWL_STYLE);
        LONG btype = style & BS_TYPEMASK;
        bool isRadio   = (btype == BS_RADIOBUTTON || btype == BS_AUTORADIOBUTTON);
        bool checked   = (SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED);
        bool enabled   = IsWindowEnabled(h) != FALSE;
        bool focused   = (GetFocus() == h);

        int box = S(16);
        int bx  = S(1);
        int by  = (H - box) / 2;

        if (isRadio) {
            COLORREF fill = checked ? ThAccent() : ThBtn();
            COLORREF bdr  = (checked || focused) ? ThAccent() : ThBorder();
            HBRUSH br = CreateSolidBrush(fill);
            HPEN pn   = CreatePen(PS_SOLID, 1, bdr);
            HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pn);
            Ellipse(dc, bx, by, bx + box, by + box);
            SelectObject(dc, ob); SelectObject(dc, op);
            DeleteObject(br); DeleteObject(pn);
            if (checked) {
                int ins = S(5);
                HBRUSH wb = CreateSolidBrush(RGB(255, 255, 255));
                HPEN wp   = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
                HGDIOBJ ob2 = SelectObject(dc, wb), op2 = SelectObject(dc, wp);
                Ellipse(dc, bx + ins, by + ins, bx + box - ins, by + box - ins);
                SelectObject(dc, ob2); SelectObject(dc, op2);
                DeleteObject(wb); DeleteObject(wp);
            }
        } else {
            COLORREF fill = checked ? ThAccent() : ThBtn();
            COLORREF bdr  = (checked || focused) ? ThAccent() : ThBorder();
            HBRUSH br = CreateSolidBrush(fill);
            HPEN pn   = CreatePen(PS_SOLID, 1, bdr);
            HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pn);
            RoundRect(dc, bx, by, bx + box, by + box, S(5), S(5));
            SelectObject(dc, ob); SelectObject(dc, op);
            DeleteObject(br); DeleteObject(pn);
            if (checked) {
                HPEN ck = CreatePen(PS_SOLID, (S(2) > 1 ? S(2) : 2), RGB(255, 255, 255));
                HGDIOBJ oc = SelectObject(dc, ck);
                MoveToEx(dc, bx + S(4), by + S(8), NULL);
                LineTo(dc, bx + S(7), by + S(11));
                LineTo(dc, bx + S(13), by + S(5));
                SelectObject(dc, oc);
                DeleteObject(ck);
            }
        }

        wchar_t txt[256] = { 0 };
        GetWindowTextW(h, txt, 255);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, enabled ? ThText() : ThSub());
        HFONT useFont = (HFONT)SendMessageW(h, WM_GETFONT, 0, 0);
        if (!useFont) useFont = g_fontUi;
        HGDIOBJ of = SelectObject(dc, useFont);
        RECT tr = { bx + box + S(7), 0, W, H };
        DrawTextW(dc, txt, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, of);

        BitBlt(hdc, 0, 0, W, H, dc, 0, 0, SRCCOPY);
        SelectObject(dc, obmp);
        DeleteObject(bmp);
        DeleteDC(dc);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == BM_SETCHECK || m == BM_SETSTATE || m == WM_LBUTTONUP || m == WM_SETFOCUS || m == WM_KILLFOCUS || m == WM_ENABLE) {
        LRESULT r = DefSubclassProc(h, m, w, l);
        InvalidateRect(h, NULL, FALSE);
        return r;
    }
    return DefSubclassProc(h, m, w, l);
}

static void UiStyleSingleControl(HWND ctrl, bool dark) {
    if (!ctrl || !IsWindow(ctrl)) return;
    wchar_t cls[64] = { 0 };
    GetClassNameW(ctrl, cls, 64);

    if (_wcsicmp(cls, L"Edit") == 0 || _wcsicmp(cls, L"ListBox") == 0 || _wcsicmp(cls, L"SysListView32") == 0) {
        UiAllowDarkForWindow(ctrl, dark);
        SetWindowTheme(ctrl, dark ? L"DarkMode_Explorer" : L"Explorer", NULL);
        InvalidateRect(ctrl, NULL, TRUE);
    } else if (_wcsicmp(cls, L"ComboBox") == 0) {
        UiAllowDarkForWindow(ctrl, dark);
        SetWindowTheme(ctrl, dark ? L"DarkMode_CFD" : L"CFD", NULL);
        COMBOBOXINFO cbi;
        ZeroMemory(&cbi, sizeof(cbi));
        cbi.cbSize = sizeof(cbi);
        if (GetComboBoxInfo(ctrl, &cbi) && cbi.hwndList) {
            UiAllowDarkForWindow(cbi.hwndList, dark);
            SetWindowTheme(cbi.hwndList, dark ? L"DarkMode_Explorer" : L"Explorer", NULL);
        }
        SetWindowSubclass(ctrl, ModernComboProc, 9001, 0);
        InvalidateRect(ctrl, NULL, TRUE);
    } else if (_wcsicmp(cls, L"msctls_trackbar32") == 0) {
        SetWindowSubclass(ctrl, ModernTrackbarProc, 9002, 0);
        InvalidateRect(ctrl, NULL, FALSE);
    } else if (_wcsicmp(cls, L"Button") == 0) {
        LONG btype = GetWindowLongW(ctrl, GWL_STYLE) & BS_TYPEMASK;
        if (btype == BS_AUTOCHECKBOX || btype == BS_CHECKBOX || btype == BS_AUTORADIOBUTTON || btype == BS_RADIOBUTTON) {
            SetWindowSubclass(ctrl, ModernCheckRadioProc, 9003, 0);
            InvalidateRect(ctrl, NULL, FALSE);
        }
    }
}

static BOOL CALLBACK UiStyleChildEnum(HWND child, LPARAM lp) {
    UiStyleSingleControl(child, lp != 0);
    return TRUE;
}

static void UiApplyModernControls(HWND parent, bool dark) {
    if (!parent || !IsWindow(parent)) return;
    UiAllowDarkForWindow(parent, dark);
    EnumChildWindows(parent, UiStyleChildEnum, (LPARAM)(dark ? 1 : 0));
}

// ---------------- GitHub 异步检查更新 ----------------
struct UpdCheckResult {
    bool ok = false;
    bool hasNewer = false;
    std::wstring latestTag;
    std::wstring releaseUrl;
    std::wstring err;
};

static int UiCompareSemVer(const std::wstring& a, const std::wstring& b) {
    auto parse = [](const std::wstring& s) {
        std::vector<int> v;
        size_t i = 0;
        while (i < s.size() && (s[i] == L'v' || s[i] == L'V' || s[i] == L' ')) i++;
        while (i < s.size()) {
            int n = 0;
            bool any = false;
            while (i < s.size() && s[i] >= L'0' && s[i] <= L'9') {
                n = n * 10 + (s[i] - L'0');
                any = true;
                i++;
            }
            if (any) v.push_back(n);
            if (i < s.size() && s[i] == L'.') i++;
            else break;
        }
        while (v.size() < 3) v.push_back(0);
        return v;
    };
    auto va = parse(a), vb = parse(b);
    for (size_t i = 0; i < 3; i++) {
        if (va[i] != vb[i]) return va[i] > vb[i] ? 1 : -1;
    }
    return 0;
}

static std::string UiJsonExtractStr(const std::string& json, const char* key) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = json.find(pat);
    if (p == std::string::npos) return "";
    p = json.find(':', p + pat.size());
    if (p == std::string::npos) return "";
    p = json.find('"', p + 1);
    if (p == std::string::npos) return "";
    size_t e = p + 1;
    while (e < json.size() && json[e] != '"') {
        if (json[e] == '\\' && e + 1 < json.size()) e += 2;
        else e++;
    }
    return json.substr(p + 1, e - p - 1);
}

static void UiCheckGithubUpdateAsync(HWND hWnd, const std::wstring& curVer) {
    std::thread([hWnd, curVer]() {
        UpdCheckResult* res = new UpdCheckResult();
        res->releaseUrl = L"https://github.com/fkun1754/XGlassDesktop/releases";

        HINTERNET hSess = WinHttpOpen(L"XGlassDesktop-Updater/1.6",
                                      WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSess) {
            res->err = L"无法初始化网络连接";
            PostMessageW(hWnd, WM_APP_UPD_RESULT, 0, (LPARAM)res);
            return;
        }
        WinHttpSetTimeouts(hSess, 6000, 6000, 8000, 8000);
        HINTERNET hConn = WinHttpConnect(hSess, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
        HINTERNET hReq = hConn ? WinHttpOpenRequest(hConn, L"GET",
                                                    L"/repos/fkun1754/XGlassDesktop/releases/latest",
                                                    NULL, WINHTTP_NO_REFERER,
                                                    WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                    WINHTTP_FLAG_SECURE) : NULL;
        bool sent = false;
        if (hReq) {
            WinHttpAddRequestHeaders(hReq, L"Accept: application/vnd.github+json\r\n", (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
            if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hReq, NULL)) {
                DWORD status = 0, stSz = sizeof(status);
                WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &stSz, WINHTTP_NO_HEADER_INDEX);
                std::string body;
                DWORD avail = 0;
                while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                    std::string chunk(avail, 0);
                    DWORD rd = 0;
                    if (WinHttpReadData(hReq, &chunk[0], avail, &rd) && rd > 0) {
                        body.append(chunk.data(), rd);
                    } else break;
                }
                if (status == 200 && !body.empty()) {
                    std::string tag = UiJsonExtractStr(body, "tag_name");
                    std::string url = UiJsonExtractStr(body, "html_url");
                    if (!tag.empty()) {
                        int wl = MultiByteToWideChar(CP_UTF8, 0, tag.c_str(), (int)tag.size(), NULL, 0);
                        res->latestTag.resize(wl);
                        MultiByteToWideChar(CP_UTF8, 0, tag.c_str(), (int)tag.size(), &res->latestTag[0], wl);
                        if (!url.empty()) {
                            int ul = MultiByteToWideChar(CP_UTF8, 0, url.c_str(), (int)url.size(), NULL, 0);
                            res->releaseUrl.resize(ul);
                            MultiByteToWideChar(CP_UTF8, 0, url.c_str(), (int)url.size(), &res->releaseUrl[0], ul);
                        }
                        res->ok = true;
                        res->hasNewer = (UiCompareSemVer(res->latestTag, curVer) > 0);
                        sent = true;
                    }
                } else {
                    res->err = L"GitHub 接口返回异常（HTTP " + std::to_wstring(status) + L"）";
                }
            }
        }
        if (!sent && res->err.empty()) {
            res->err = L"连接 GitHub 超时或受限，请稍后重试或直接前往 GitHub 查看。";
        }
        if (hReq)  WinHttpCloseHandle(hReq);
        if (hConn) WinHttpCloseHandle(hConn);
        if (hSess) WinHttpCloseHandle(hSess);
        PostMessageW(hWnd, WM_APP_UPD_RESULT, 0, (LPARAM)res);
    }).detach();
}
