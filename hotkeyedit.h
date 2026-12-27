// hotkeyedit.h —— 快捷键编辑（第三级窗口）：点一行 → 监听 → 按键/鼠标/手柄即绑定
#pragma once

#define IDC_HK_LIST    1501
#define IDC_HK_HINT    1502
#define IDC_HK_CLEAR   1503
#define IDC_HK_DEF     1504
#define IDC_HK_CLOSE   1505

static HWND g_hkWnd = NULL;
static int  g_hkSel = -1;
static bool g_hkCapture = false;
static ULONGLONG g_hkLastPad = 0;

static std::wstring HkNameFromVk(int vk) {
    if (vk >= 'A' && vk <= 'Z') { wchar_t b[2] = { (wchar_t)towlower((wint_t)vk), 0 }; return b; }
    if (vk >= '0' && vk <= '9') { wchar_t b[2] = { (wchar_t)vk, 0 }; return b; }
    if (vk >= VK_F1 && vk <= VK_F24) { wchar_t b[8]; swprintf(b, 8, L"f%d", vk - VK_F1 + 1); return b; }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { wchar_t b[8]; swprintf(b, 8, L"num%d", vk - VK_NUMPAD0); return b; }
    switch (vk) {
    case VK_HOME: return L"home";      case VK_END: return L"end";
    case VK_INSERT: return L"insert";  case VK_DELETE: return L"delete";
    case VK_PRIOR: return L"pageup";   case VK_NEXT: return L"pagedown";
    case VK_UP: return L"up";          case VK_DOWN: return L"down";
    case VK_LEFT: return L"left";      case VK_RIGHT: return L"right";
    case VK_SPACE: return L"space";    case VK_TAB: return L"tab";
    case VK_RETURN: return L"enter";   case VK_ESCAPE: return L"esc";
    case VK_BACK: return L"backspace";
    case VK_OEM_PLUS: return L"=";     case VK_OEM_MINUS: return L"-";
    case VK_OEM_1: return L";";        case VK_OEM_2: return L"/";
    case VK_OEM_3: return L"`";        case VK_OEM_4: return L"[";
    case VK_OEM_5: return L"\\";       case VK_OEM_6: return L"]";
    case VK_OEM_7: return L"'";        case VK_OEM_COMMA: return L",";
    case VK_OEM_PERIOD: return L".";
    }
    return L"";
}

static std::wstring HkModsPrefix() {
    std::wstring s;
    if (GetKeyState(VK_CONTROL) & 0x8000) s += L"ctrl+";
    if (GetKeyState(VK_MENU) & 0x8000)    s += L"alt+";
    if (GetKeyState(VK_SHIFT) & 0x8000)   s += L"shift+";
    if ((GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) s += L"win+";
    return s;
}

static void HkRefreshList(HWND h) {
    HWND lb = GetDlgItem(h, IDC_HK_LIST);
    int sel = (int)SendMessageW(lb, LB_GETCURSEL, 0, 0);
    SendMessageW(lb, LB_RESETCONTENT, 0, 0);
    g_dpIni = DpIniPath();
    wchar_t buf[192];
    for (int i = 0; i < kDpActionCount; i++) {
        bool isCustom = false;
        wchar_t cur[128];
        DpEffectiveHotkey(i, cur, 128, &isCustom);
        swprintf(buf, 192, L"%-14ls  %-24ls%s", kDpActions[i].cn, cur,
                 isCustom ? L"" : L"  （默认）");
        SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)buf);
    }
    if (sel >= 0) SendMessageW(lb, LB_SETCURSEL, sel, 0);
}

static void HkSetHint(HWND h, const wchar_t* t) { SetDlgItemTextW(h, IDC_HK_HINT, t); }

static void HkSaveBinding(HWND h, const std::wstring& text) {
    if (g_hkSel < 0 || g_hkSel >= kDpActionCount) return;
    g_dpIni = DpIniPath();
    if (text.empty()) WritePrivateProfileStringW(L"hotkeys", kDpActions[g_hkSel].key, NULL, g_dpIni.c_str());
    else              WritePrivateProfileStringW(L"hotkeys", kDpActions[g_hkSel].key, text.c_str(), g_dpIni.c_str());
    HkRefreshList(h);
    wchar_t b[256];
    swprintf(b, 256, L"%ls  →  %ls", kDpActions[g_hkSel].cn, text.empty() ? L"已清除（回到默认）" : text.c_str());
    HkSetHint(h, b);
    g_hkCapture = false;
}

static const wchar_t* kHkPadNames[] = {
    L"pad-up", L"pad-down", L"pad-left", L"pad-right",
    L"pad-start", L"pad-back", L"pad-ls", L"pad-rs",
    L"pad-lb", L"pad-rb", L"pad-lt", L"pad-rt",
    L"pad-a", L"pad-b", L"pad-x", L"pad-y"
};
static int HkPadPoll() {
    static void* fn = NULL; static bool tried = false;
    if (!tried) {
        tried = true;
        const wchar_t* names[] = { L"XInput1_4.dll", L"XInput1_3.dll", L"XInput9_1_0.dll" };
        for (int i = 0; i < 3 && !fn; i++) {
            HMODULE m = LoadLibraryW(names[i]);
            if (m) fn = (void*)GetProcAddress(m, "XInputGetState");
        }
    }
    if (!fn) return -1;
    struct GP { WORD b; BYTE lt, rt; SHORT lx, ly, rx, ry; };
    struct ST { DWORD p; GP gp; };
    ST st; memset(&st, 0, sizeof(st));
    typedef DWORD (WINAPI *PFN)(DWORD, ST*);
    if (((PFN)fn)(0, &st) != 0) return -1;
    static const WORD mask[10] = { 1,2,4,8, 0x10,0x20,0x40,0x80, 0x100,0x200 };
    static const WORD face[4] = { 0x1000, 0x2000, 0x4000, 0x8000 };
    for (int i = 0; i < 10; i++) if (st.gp.b & mask[i]) return i;
    for (int i = 0; i < 4; i++) if (st.gp.b & face[i]) return 12 + i;
    if (st.gp.lt > 128) return 10;
    if (st.gp.rt > 128) return 11;
    return -1;
}

static LRESULT CALLBACK HotkeyWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        HFONT f = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        HWND lb = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                  WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                                  12, 34, 536, 300, h, (HMENU)IDC_HK_LIST, NULL, NULL);
        SendMessageW(lb, WM_SETFONT, (WPARAM)f, TRUE);
        HWND hi = CreateWindowExW(WS_EX_CLIENTEDGE, L"STATIC",
                                  L"点一行开始监听，然后按下 组合键 / 鼠标键 / 手柄键（Esc 取消，Backspace 清除）",
                                  WS_CHILD | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE,
                                  12, 342, 536, 44, h, (HMENU)IDC_HK_HINT, NULL, NULL);
        SendMessageW(hi, WM_SETFONT, (WPARAM)f, TRUE);
        auto btn = [&](const wchar_t* t, int x, int cx, int id) {
            HWND b = CreateWindowExW(0, L"BUTTON", t, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_OWNERDRAW,
                                     x, 396, cx, 32, h, (HMENU)(INT_PTR)id, NULL, NULL);
            SendMessageW(b, WM_SETFONT, (WPARAM)f, TRUE);
        };
        btn(L"清除绑定", 12, 120, IDC_HK_CLEAR);
        btn(L"恢复默认", 140, 120, IDC_HK_DEF);
        btn(L"关闭", 428, 120, IDC_HK_CLOSE);
        HkRefreshList(h);
        SetTimer(h, 2, 80, NULL);
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)w;
        SetBkMode(dc, OPAQUE);
        SetBkColor(dc, ThBg());
        SetTextColor(dc, ThText());
        return (LRESULT)(g_brBg ? g_brBg : (HBRUSH)(COLOR_WINDOW + 1));
    }
    case WM_CTLCOLORBTN: {
        // 分组框（BS_GROUPBOX）不要背景刷：否则它重绘时会把内部控件涂掉
        LONG st = GetWindowLongW((HWND)l, GWL_STYLE);
        if ((st & BS_TYPEMASK) == BS_GROUPBOX) return (LRESULT)GetStockObject(NULL_BRUSH);
        HDC dc = (HDC)w;
        SetTextColor(dc, ThText());
        SetBkColor(dc, ThBg());
        SetBkMode(dc, OPAQUE);
        return (LRESULT)(g_brBg ? g_brBg : (HBRUSH)(COLOR_WINDOW + 1));
    }
    case WM_DRAWITEM: return DrawFlatButton((const DRAWITEMSTRUCT*)l);
    case WM_COMMAND: {
        int id = LOWORD(w), code = HIWORD(w);
        if (id == IDC_HK_LIST && code == LBN_SELCHANGE) {
            g_hkSel = (int)SendDlgItemMessageW(h, IDC_HK_LIST, LB_GETCURSEL, 0, 0);
            g_hkCapture = true;
            if (g_hkSel >= 0 && g_hkSel < kDpActionCount && wcscmp(kDpActions[g_hkSel].key, L"drag_mod") == 0) {
                HkSetHint(h, L"正在监听修饰键… 请按住修饰键（如 Ctrl+Alt / Alt+Shift）后点鼠标左键或按回车确认");
            } else {
                HkSetHint(h, L"正在监听… 请按下 组合键 / 鼠标键 / 手柄键");
            }
            SetFocus(h);
            return 0;
        }
        if (id == IDC_HK_CLEAR) { HkSaveBinding(h, L""); return 0; }
        if (id == IDC_HK_DEF) {
            for (int i = 0; i < kDpActionCount; i++)
                WritePrivateProfileStringW(L"hotkeys", kDpActions[i].key, NULL, DpIniPath().c_str());
            HkRefreshList(h);
            HkSetHint(h, L"已恢复内置默认热键");
            return 0;
        }
        if (id == IDC_HK_CLOSE) { DestroyWindow(h); return 0; }
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        int vk = (int)w;
        if (!g_hkCapture) break;
        if (vk == VK_ESCAPE) { g_hkCapture = false; HkSetHint(h, L"已取消"); return 0; }
        if (vk == VK_BACK)   { HkSaveBinding(h, L""); return 0; }
        bool isDragMod = (g_hkSel >= 0 && g_hkSel < kDpActionCount && wcscmp(kDpActions[g_hkSel].key, L"drag_mod") == 0);
        if (isDragMod) {
            if (vk == VK_RETURN) {
                std::wstring mods = HkModsPrefix();
                if (!mods.empty() && mods.back() == L'+') mods.pop_back();
                if (!mods.empty()) HkSaveBinding(h, mods);
            }
            return 0;
        }
        if (vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT || vk == VK_LWIN || vk == VK_RWIN) return 0;
        std::wstring name = HkNameFromVk(vk);
        if (name.empty()) return 0;
        HkSaveBinding(h, HkModsPrefix() + name);
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
    case WM_XBUTTONDOWN: {
        if (!g_hkCapture) break;
        bool isDragMod = (g_hkSel >= 0 && g_hkSel < kDpActionCount && wcscmp(kDpActions[g_hkSel].key, L"drag_mod") == 0);
        std::wstring s = HkModsPrefix();
        if (isDragMod) {
            if (!s.empty() && s.back() == L'+') s.pop_back();
            if (!s.empty()) HkSaveBinding(h, s);
            return 0;
        }
        int code = (m == WM_LBUTTONDOWN) ? 1 : (m == WM_RBUTTONDOWN) ? 2 : (m == WM_MBUTTONDOWN) ? 3 : 4;
        wchar_t b[32]; swprintf(b, 32, L"mouse%d", code);
        HkSaveBinding(h, s + b);
        return 0;
    }
    case WM_TIMER: {
        if (!g_hkCapture) return 0;
        int pad = HkPadPoll();
        if (pad >= 0) {
            if (GetTickCount64() - g_hkLastPad < 200) return 0;
            g_hkLastPad = GetTickCount64();
            HkSaveBinding(h, kHkPadNames[pad]);
        }
        return 0;
    }
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: KillTimer(h, 2); g_hkWnd = NULL; g_hkCapture = false; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void OpenHotkeyEditor(HWND owner) {
    if (g_hkWnd && IsWindow(g_hkWnd)) { SetForegroundWindow(g_hkWnd); return; }
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc; memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = HotkeyWndProc; wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW); wc.hbrBackground = g_brBg;
        wc.lpszClassName = L"HwVRGlassLiteHotkey";
        RegisterClassW(&wc); reg = true;
    }
    g_hkWnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"HwVRGlassLiteHotkey", L"自定义快捷键（按键 / 鼠标 / 手柄）",
                              WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                              CW_USEDEFAULT, CW_USEDEFAULT, 568, 480, owner, NULL, GetModuleHandleW(NULL), NULL);
    ShowWindow(g_hkWnd, SW_SHOW);
    CenterWindow(g_hkWnd);
}
