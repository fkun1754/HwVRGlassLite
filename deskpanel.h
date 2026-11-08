// deskpanel.h —— 桌面模式控制面板（HwVRGlassLite 内打开）
// 改动直接写 desktop-mode\desktop_mode.ini，桌面模式热重载后立即生效。
#pragma once

#define IDC_DP_SHOW     1201
#define IDC_DP_BG       1202
#define IDC_DP_S3D      1203
#define IDC_DP_FOLLOW   1204
#define IDC_DP_HUDPOS   1205
#define IDC_DP_BGKIND   1206
#define IDC_DP_BGPICK   1207

#define IDC_DP_PAN_L    1210
#define IDC_DP_PAN_R    1211
#define IDC_DP_PAN_U    1212
#define IDC_DP_PAN_D    1213
#define IDC_DP_PAN_C    1214
#define IDC_DP_FOLLOW_RANGE  1215
#define IDC_DP_HUD      1216
#define IDC_DP_AUTOREZERO 1217
#define IDC_DP_SLLBL_BASE 1400   // 滑块上方文字标签

#define IDC_DP_SL_BASE  1300
#define IDC_DP_VAL_BASE 1340

#define IDC_DP_HKEDIT   1234
#define IDC_DP_ZERO     1232
#define IDC_DP_CLOSE    1233

static void OpenHotkeyEditor(HWND owner);

static HWND g_dpWnd = NULL;
static std::wstring g_dpIni;
static bool g_dpLoading = false;
static bool g_dpPending = false;

static std::wstring DpIniPath() { return ExeDir() + L"\\desktop-mode\\desktop_mode.ini"; }

static int DpInt(const wchar_t* sec, const wchar_t* key, int def) {
    return (int)GetPrivateProfileIntW(sec, key, def, g_dpIni.c_str());
}
static double DpFloat(const wchar_t* sec, const wchar_t* key, double def) {
    wchar_t d[32], b[64] = {0};
    swprintf(d, 32, L"%.4f", def);
    GetPrivateProfileStringW(sec, key, d, b, 64, g_dpIni.c_str());
    return _wtof(b);
}
static void DpSetInt(const wchar_t* sec, const wchar_t* key, int v) {
    wchar_t b[32]; swprintf(b, 32, L"%d", v);
    WritePrivateProfileStringW(sec, key, b, g_dpIni.c_str());
}
static void DpSetFloat(const wchar_t* sec, const wchar_t* key, double v) {
    wchar_t b[32]; swprintf(b, 32, L"%.4f", v);
    WritePrivateProfileStringW(sec, key, b, g_dpIni.c_str());
}

// ---------------- 拖条 ----------------
struct DpSliderDef {
    const wchar_t* label;
    const wchar_t* sec;
    const wchar_t* key;
    double lo, hi;
    double def;
    int    div;
    int    x, y;
};
static const DpSliderDef kDpSliders[] = {
    { L"距离(米)",        L"display", L"distance",      0.5,  10.0,   2.00, 100,  26, 262 },
    { L"大小",            L"display", L"scale",         1.0,  10.0,   2.00, 100, 330, 262 },
    { L"不透明度",        L"display", L"opacity",       0.0,   1.0,   1.00, 100,  26, 312 },
    { L"曲面(0-5)",       L"display", L"curvature",     0.0,   5.0,   0.00, 100, 330, 312 },   // 刻度 5 = 曲面值 50
    { L"画面超分(倍)",    L"display", L"superres",      1.0,   2.0,   1.00, 100,  26, 362 },
    { L"跟随触发范围(°)", L"mode",    L"follow_range",  5.0,  60.0,  20.00, 100,  26, 486 },
    { L"跟随延迟(秒)",    L"mode",    L"settle",        0.0,   5.0,   1.00, 100, 330, 486 },
};
static const int kDpSliderCount = (int)(sizeof(kDpSliders) / sizeof(kDpSliders[0]));

// ---------------- 快捷键动作 ----------------
struct DpAction { const wchar_t* key; const wchar_t* cn; const wchar_t* def; };
static const DpAction kDpActions[] = {
    { L"recenter",     L"桌面回中",        L"ctrl+alt+home" },
    { L"pan_up",       L"桌面上移",        L"ctrl+alt+up" },
    { L"pan_down",     L"桌面下移",        L"ctrl+alt+down" },
    { L"pan_left",     L"桌面左移",        L"ctrl+alt+left" },
    { L"pan_right",    L"桌面右移",        L"ctrl+alt+right" },
    { L"zoom_in",      L"桌面放大",        L"ctrl+alt+=" },
    { L"zoom_out",     L"桌面缩小",        L"ctrl+alt+-" },
    { L"curv_up",      L"曲面增强",        L"ctrl+alt+pageup" },
    { L"curv_down",    L"曲面减弱",        L"ctrl+alt+pagedown" },
    { L"dist_far",     L"桌面变远",        L"ctrl+alt+]" },
    { L"dist_near",    L"桌面变近",        L"ctrl+alt+[" },
    { L"s3d_cycle",    L"3D 模式循环切换", L"ctrl+alt+3" },
    { L"toggle_hover", L"跟随/悬停切换",   L"ctrl+alt+f" },
    { L"toggle_hud",   L"监控面板开关",    L"ctrl+alt+h" },
    { L"opacity_up",   L"不透明度增加",    L"ctrl+alt+o" },
    { L"opacity_down", L"不透明度减少",    L"ctrl+alt+shift+o" },
    { L"toggle_screen",L"显示/隐藏桌面",   L"ctrl+alt+d" },
    { L"bg_cycle",     L"背景切换",        L"" },
    { L"rezero",       L"定位重置",        L"ctrl+alt+z" },
    { L"exit",         L"退出程序",        L"ctrl+alt+q" },
};
static const int kDpActionCount = (int)(sizeof(kDpActions) / sizeof(kDpActions[0]));

static void DpEffectiveHotkey(int i, wchar_t* out, int n, bool* isCustom) {
    wchar_t b[128] = {0};
    GetPrivateProfileStringW(L"hotkeys", kDpActions[i].key, L"", b, 128, g_dpIni.c_str());
    if (b[0]) { wcsncpy(out, b, n - 1); out[n - 1] = 0; if (isCustom) *isCustom = true; }
    else      { wcsncpy(out, kDpActions[i].def, n - 1); out[n - 1] = 0; if (isCustom) *isCustom = false; }
}

static void DpHotkeySummary(std::wstring* out) {
    int custom = 0;
    std::wstring first;
    for (int i = 0; i < kDpActionCount; i++) {
        bool isCustom = false;
        wchar_t b[128];
        DpEffectiveHotkey(i, b, 128, &isCustom);
        if (isCustom) custom++;
        if (first.empty() && b[0]) { first = kDpActions[i].cn; first += L" = "; first += b; }
    }
    wchar_t n[192];
    if (custom == 0) swprintf(n, 192, L"全部 %d 项为内置默认热键   例：%ls", kDpActionCount, first.c_str());
    else             swprintf(n, 192, L"已自定义 %d / %d 项（其余为默认）", custom, kDpActionCount);
    *out = n;
}

// 「跟随头部」才显示"跟随触发范围/跟随延迟"两个滑条（kDpSliders 索引 5、6）
static void DpRefreshFollowSliders(HWND h) {
    int follow = (int)SendDlgItemMessageW(h, IDC_DP_FOLLOW, CB_GETCURSEL, 0, 0);
    int cmd = (follow == 0) ? SW_SHOW : SW_HIDE;
    for (int i = 5; i <= 6 && i < kDpSliderCount; i++) {
        HWND a = GetDlgItem(h, IDC_DP_SL_BASE + i);
        HWND b = GetDlgItem(h, IDC_DP_VAL_BASE + i);
        HWND c = GetDlgItem(h, IDC_DP_SLLBL_BASE + i);
        if (a) ShowWindow(a, cmd);
        if (b) ShowWindow(b, cmd);
        if (c) ShowWindow(c, cmd);
    }
}

// 显示刻度 → ini 实际值的倍数（曲面显示 0-5，存 0-50）
static double DpSliderMul(int i) {
    return !_wcsicmp(kDpSliders[i].key, L"curvature") ? 10.0 : 1.0;
}
static double DpSliderValue(HWND h, int i) {
    int pos = (int)SendDlgItemMessageW(h, IDC_DP_SL_BASE + i, TBM_GETPOS, 0, 0);
    const DpSliderDef& d = kDpSliders[i];
    return d.lo + (double)pos / d.div;
}
static void DpSliderText(int i, double v, wchar_t* out, int n) {
    (void)i;
    swprintf(out, n, L"%.1f", v);      // 所有参数统一一位小数
}
static void DpRefreshValueLabels(HWND h) {
    wchar_t b[32];
    for (int i = 0; i < kDpSliderCount; i++) {
        DpSliderText(i, DpSliderValue(h, i), b, 32);
        SetDlgItemTextW(h, IDC_DP_VAL_BASE + i, b);
    }
}
static void DpWriteAllSliders(HWND h) {
    for (int i = 0; i < kDpSliderCount; i++) {
        double v = DpSliderValue(h, i);
        const DpSliderDef& d = kDpSliders[i];
        if (v < d.lo) v = d.lo;
        if (v > d.hi) v = d.hi;
        DpSetFloat(d.sec, d.key, v * DpSliderMul(i));
    }
}

// ---------------- 背景图片列表（按文件名显示，可多张） ----------------
static std::vector<std::wstring> DpPanoList() {
    wchar_t buf[8192] = {0};
    GetPrivateProfileStringW(L"background", L"pano_list", L"", buf, 8192, g_dpIni.c_str());
    std::vector<std::wstring> out;
    std::wstring cur;
    for (const wchar_t* p = buf; *p; p++) {
        if (*p == L'|') { if (!cur.empty()) out.push_back(cur); cur.clear(); }
        else cur += *p;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}
static void DpSetPanoList(const std::vector<std::wstring>& v) {
    std::wstring s;
    for (size_t i = 0; i < v.size(); i++) { if (i) s += L"|"; s += v[i]; }
    WritePrivateProfileStringW(L"background", L"pano_list", s.c_str(), g_dpIni.c_str());
}
static std::wstring DpBaseName(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    return (p == std::wstring::npos) ? path : path.substr(p + 1);
}

static HWND g_dpBgCombo = NULL;

static void DpFillBgCombo(HWND h) {
    if (!g_dpBgCombo) return;
    SendMessageW(g_dpBgCombo, CB_RESETCONTENT, 0, 0);
    SendMessageW(g_dpBgCombo, CB_ADDSTRING, 0, (LPARAM)L"渐变天空");
    SendMessageW(g_dpBgCombo, CB_ADDSTRING, 0, (LPARAM)L"官方 360° 全景");
    SendMessageW(g_dpBgCombo, CB_ADDSTRING, 0, (LPARAM)L"黑色背景（360° 黑图）");
    std::vector<std::wstring> list = DpPanoList();
    for (size_t i = 0; i < list.size(); i++)
        SendMessageW(g_dpBgCombo, CB_ADDSTRING, 0, (LPARAM)DpBaseName(list[i]).c_str());

    int venv = DpInt(L"background", L"venv", 1);
    int bgMode = DpInt(L"background", L"mode", 1);
    wchar_t curPath[MAX_PATH] = {0};
    GetPrivateProfileStringW(L"background", L"panorama", L"", curPath, MAX_PATH, g_dpIni.c_str());
    int sel = 0;
    if (bgMode == 2) sel = 2;
    else if (bgMode == 0 && venv == 3 && wcsstr(curPath, L"black360") != NULL) sel = 2;
    else if (bgMode == 1) sel = 0;
    else if (venv == 3) sel = 1;
    else if (venv == 2) {
        sel = 0;
        for (size_t i = 0; i < list.size(); i++) if (list[i] == curPath) { sel = 3 + (int)i; break; }
    }
    SendMessageW(g_dpBgCombo, CB_SETCURSEL, sel, 0);
    (void)h;
}

static void DpPickBackground(HWND owner) {
    wchar_t file[MAX_PATH] = {0};
    OPENFILENAMEW ofn; ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"图片 (*.jpg;*.png;*.bmp)\0*.jpg;*.jpeg;*.png;*.bmp\0所有文件\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return;

    std::vector<std::wstring> list = DpPanoList();
    bool exists = false;
    for (size_t i = 0; i < list.size(); i++) if (list[i] == file) exists = true;
    if (!exists) list.push_back(file);
    DpSetPanoList(list);
    DpSetInt(L"background", L"mode", 0);
    DpSetInt(L"background", L"venv", 2);
    WritePrivateProfileStringW(L"background", L"panorama", file, g_dpIni.c_str());
    DpFillBgCombo(owner);
}


// ---------------- 桌面平移（面板按钮 / 按住重复） ----------------
static void DpPanStep(int id) {
    double step = 0.05;   // 距离固定 2 米，平移步长固定
    double px = DpFloat(L"display", L"pan_x", 0.0), py = DpFloat(L"display", L"pan_y", 0.0);
    if (id == IDC_DP_PAN_L) px -= step;
    else if (id == IDC_DP_PAN_R) px += step;
    else if (id == IDC_DP_PAN_U) py += step;
    else if (id == IDC_DP_PAN_D) py -= step;
    else { px = 0.0; py = 0.0; }
    if (px < -3.0) px = -3.0; if (px > 3.0) px = 3.0;
    if (py < -3.0) py = -3.0; if (py > 3.0) py = 3.0;
    DpSetFloat(L"display", L"pan_x", px);
    DpSetFloat(L"display", L"pan_y", py);
}

// 鼠标按住平移按钮时命中哪个按钮（-1 = 没有）
static int DpHitPanButton(HWND h) {
    static const int ids[5] = { IDC_DP_PAN_L, IDC_DP_PAN_R, IDC_DP_PAN_U, IDC_DP_PAN_D, IDC_DP_PAN_C };
    POINT p; GetCursorPos(&p); ScreenToClient(h, &p);
    for (int i = 0; i < 5; i++) {
        HWND b = GetDlgItem(h, ids[i]);
        if (!b) continue;
        RECT r; GetWindowRect(b, &r); MapWindowPoints(NULL, h, (POINT*)&r, 2);
        if (p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom) return ids[i];
    }
    return -1;
}

// ---------------- 窗口过程 ----------------
static LRESULT CALLBACK DeskPanelProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        HFONT f  = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        HFONT fb = CreateFontW(-14, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        g_dpIni = DpIniPath();
        g_dpLoading = true;

        auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD st, int x, int y, int cx, int cy, int id) -> HWND {
            HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | st, x, y, cx, cy, h,
                                     (HMENU)(INT_PTR)id, NULL, NULL);
            if (c) SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
            return c;
        };

        HWND b1 = mk(L"BUTTON", L"桌面显示", BS_GROUPBOX, 12, 8, 616, 404, 0);
        HWND b2 = mk(L"BUTTON", L"头部跟随", BS_GROUPBOX, 12, 424, 616, 168, 0);
        HWND b3 = mk(L"BUTTON", L"快捷键", BS_GROUPBOX, 12, 604, 616, 92, 0);
        SendMessageW(b1, WM_SETFONT, (WPARAM)fb, TRUE);
        SendMessageW(b2, WM_SETFONT, (WPARAM)fb, TRUE);
        SendMessageW(b3, WM_SETFONT, (WPARAM)fb, TRUE);

        HWND chkShow = mk(L"BUTTON", L"显示桌面", BS_AUTOCHECKBOX, 26, 32, 130, 22, IDC_DP_SHOW);
        HWND chkHud = mk(L"BUTTON", L"监控窗口", BS_AUTOCHECKBOX, 176, 32, 130, 22, IDC_DP_HUD);

        mk(L"STATIC", L"背景", SS_LEFT, 26, 60, 40, 20, 0);
        g_dpBgCombo = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 66, 56, 150, 300, IDC_DP_BG);

        HWND cbKind = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 222, 56, 130, 200, IDC_DP_BGKIND);
        SendMessageW(cbKind, CB_ADDSTRING, 0, (LPARAM)L"360° 2D");
        SendMessageW(cbKind, CB_ADDSTRING, 0, (LPARAM)L"180° 2D");
        SendMessageW(cbKind, CB_ADDSTRING, 0, (LPARAM)L"360° 立体(左右)");
        SendMessageW(cbKind, CB_ADDSTRING, 0, (LPARAM)L"180° 立体(左右)");

        mk(L"BUTTON", L"导入图片…", BS_PUSHBUTTON | BS_OWNERDRAW, 360, 54, 110, 26, IDC_DP_BGPICK);

        mk(L"STATIC", L"3D 模式", SS_LEFT, 26, 90, 60, 20, 0);
        HWND cbS3d = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 92, 86, 150, 200, IDC_DP_S3D);
        SendMessageW(cbS3d, CB_ADDSTRING, 0, (LPARAM)L"2D（两眼同画面）");
        SendMessageW(cbS3d, CB_ADDSTRING, 0, (LPARAM)L"左右并排（半宽）");
        SendMessageW(cbS3d, CB_ADDSTRING, 0, (LPARAM)L"左右并排（全宽）");
        SendMessageW(cbS3d, CB_ADDSTRING, 0, (LPARAM)L"上下并排");

        mk(L"STATIC", L"窗口位置", SS_LEFT, 26, 452, 76, 20, 0);
        HWND cbFollow = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 104, 448, 170, 200, IDC_DP_FOLLOW);
        SendMessageW(cbFollow, CB_ADDSTRING, 0, (LPARAM)L"跟随头部");
        SendMessageW(cbFollow, CB_ADDSTRING, 0, (LPARAM)L"悬停（固定空间）");


        mk(L"STATIC", L"桌面平移", SS_LEFT, 26, 146, 60, 20, 0);
        // 十字形：上 / 左·回中·右 / 下
        mk(L"BUTTON", L"↑",   BS_PUSHBUTTON | BS_OWNERDRAW, 118, 164, 44, 26, IDC_DP_PAN_U);
        mk(L"BUTTON", L"←",   BS_PUSHBUTTON | BS_OWNERDRAW,  72, 194, 44, 26, IDC_DP_PAN_L);
        mk(L"BUTTON", L"回中", BS_PUSHBUTTON | BS_OWNERDRAW, 118, 194, 44, 26, IDC_DP_PAN_C);
        mk(L"BUTTON", L"→",   BS_PUSHBUTTON | BS_OWNERDRAW, 164, 194, 44, 26, IDC_DP_PAN_R);
        mk(L"BUTTON", L"↓",   BS_PUSHBUTTON | BS_OWNERDRAW, 118, 224, 44, 26, IDC_DP_PAN_D);

        for (int i = 0; i < kDpSliderCount; i++) {
            const DpSliderDef& d = kDpSliders[i];
            mk(L"STATIC", d.label, SS_LEFT, d.x, d.y, 200, 20, IDC_DP_SLLBL_BASE + i);
            HWND tb = mk(L"msctls_trackbar32", L"", TBS_HORZ | TBS_NOTICKS,
                         d.x, d.y + 20, 230, 26, IDC_DP_SL_BASE + i);
            SendMessageW(tb, TBM_SETRANGE, TRUE, MAKELPARAM(0, (int)((d.hi - d.lo) * d.div)));
            // 点击轨道/方向键只走 1 个单位（默认是量程的 1/5，一跳太多）
            SendMessageW(tb, TBM_SETPAGESIZE, 0, d.div);        // 点击轨道 = 1 个单位
            SendMessageW(tb, TBM_SETLINESIZE, 0, d.div / 10);   // 滚轮/方向键 = 0.1 个单位
            double v = DpFloat(d.sec, d.key, d.def) / DpSliderMul(i);
            if (v < d.lo) v = d.lo;
            if (v > d.hi) v = d.hi;
            SendMessageW(tb, TBM_SETPOS, TRUE, (int)((v - d.lo) * d.div + 0.5));
            mk(L"STATIC", L"", SS_RIGHT, d.x + 238, d.y, 46, 20, IDC_DP_VAL_BASE + i);
        }

        std::wstring sum; DpHotkeySummary(&sum);
        mk(L"STATIC", sum.c_str(), SS_LEFT, 26, 630, 396, 20, 0);
        mk(L"BUTTON", L"自定义快捷键…", BS_PUSHBUTTON | BS_OWNERDRAW, 436, 624, 178, 32, IDC_DP_HKEDIT);

        mk(L"BUTTON", L"定位重置（当前朝向=正前方）", BS_PUSHBUTTON | BS_OWNERDRAW, 12, 708, 260, 32, IDC_DP_ZERO);
        // 自动重置定位开关：放在"定位重置"按钮旁边
        HWND chkAutoRezero = mk(L"BUTTON", L"快速摇头触发重置", BS_AUTOCHECKBOX, 292, 714, 240, 22, IDC_DP_AUTOREZERO);
        mk(L"BUTTON", L"关闭", BS_PUSHBUTTON | BS_OWNERDRAW, 506, 708, 110, 32, IDC_DP_CLOSE);

        // 初值
        SendMessageW(chkShow, BM_SETCHECK, DpFloat(L"display", L"opacity", 1.0) > 0.01 ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(chkHud, BM_SETCHECK, DpInt(L"hud", L"panel", 1) ? BST_CHECKED : BST_UNCHECKED, 0);
        DpFillBgCombo(h);
        SendMessageW(cbKind, CB_SETCURSEL, DpInt(L"background", L"pano_kind", 0), 0);
        SendMessageW(cbS3d, CB_SETCURSEL, DpInt(L"s3d", L"mode", 0), 0);
        SendMessageW(cbFollow, CB_SETCURSEL, DpInt(L"mode", L"follow", 1) ? 0 : 1, 0);
        SendMessageW(chkAutoRezero, BM_SETCHECK, DpInt(L"imu", L"auto_rezero", 1) ? BST_CHECKED : BST_UNCHECKED, 0);
        DpRefreshFollowSliders(h);

        DpRefreshValueLabels(h);
        g_dpLoading = false;
        SetTimer(h, 1, 300, NULL);
        SetTimer(h, 2, 70, NULL);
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
        LONG st = GetWindowLongW((HWND)l, GWL_STYLE);
        if ((st & BS_TYPEMASK) == BS_GROUPBOX) return (LRESULT)GetStockObject(NULL_BRUSH);
        HDC dc = (HDC)w;
        SetTextColor(dc, ThText());
        SetBkColor(dc, ThBg());
        SetBkMode(dc, OPAQUE);
        return (LRESULT)(g_brBg ? g_brBg : (HBRUSH)(COLOR_WINDOW + 1));
    }
    case WM_DRAWITEM:
        return DrawFlatButton((const DRAWITEMSTRUCT*)l);
    case WM_HSCROLL:
        if (g_dpLoading) return 0;
        DpRefreshValueLabels(h);
        g_dpPending = true;
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(w);
        if (g_dpLoading) return 0;
        switch (id) {
        case IDC_DP_SHOW:
            DpSetFloat(L"display", L"opacity",
                       SendDlgItemMessageW(h, IDC_DP_SHOW, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1.0 : 0.0);
            break;
        case IDC_DP_AUTOREZERO:
            DpSetInt(L"imu", L"auto_rezero",
                     SendDlgItemMessageW(h, IDC_DP_AUTOREZERO, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0);
            break;
        case IDC_DP_HUD: {
            // 监控窗口显隐：写 [hud] panel，桌面模式热重载后立即生效
            int on = SendDlgItemMessageW(h, IDC_DP_HUD, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0;
            DpSetInt(L"hud", L"panel", on);
            DpSetInt(L"hud", L"keys", on);
            break;
        }
        case IDC_DP_BG: {
            int s = (int)SendDlgItemMessageW(h, IDC_DP_BG, CB_GETCURSEL, 0, 0);
            if (s == 0)      { DpSetInt(L"background", L"mode", 1); }                       // 渐变天空
            else if (s == 1) { DpSetInt(L"background", L"mode", 0); DpSetInt(L"background", L"venv", 3); }
            else if (s == 2) {                                                              // 黑色背景：用自带的 360° 黑图
            DpSetInt(L"background", L"mode", 0);
            DpSetInt(L"background", L"venv", 3);                                        // 3 = 360° 2D 全景
            DpSetInt(L"background", L"pano_kind", 0);
            std::wstring blk = ExeDir() + L"\\background\\black360.png";
            WritePrivateProfileStringW(L"background", L"panorama", blk.c_str(), g_dpIni.c_str());
        }
            else {
                std::vector<std::wstring> list = DpPanoList();
                int i = s - 3;
                if (i >= 0 && i < (int)list.size()) {
                    DpSetInt(L"background", L"mode", 0);
                    DpSetInt(L"background", L"venv", 2);
                    WritePrivateProfileStringW(L"background", L"panorama", list[i].c_str(), g_dpIni.c_str());
                }
            }
            break;
        }
        case IDC_DP_BGKIND:
            DpSetInt(L"background", L"pano_kind", (int)SendDlgItemMessageW(h, IDC_DP_BGKIND, CB_GETCURSEL, 0, 0));
            break;
        case IDC_DP_BGPICK: DpPickBackground(h); break;
        case IDC_DP_S3D:
            DpSetInt(L"s3d", L"mode", (int)SendDlgItemMessageW(h, IDC_DP_S3D, CB_GETCURSEL, 0, 0));
            break;
        case IDC_DP_FOLLOW:
            DpSetInt(L"mode", L"follow", (int)SendDlgItemMessageW(h, IDC_DP_FOLLOW, CB_GETCURSEL, 0, 0) == 0 ? 1 : 0);
            DpRefreshFollowSliders(h);
            break;
        case IDC_DP_HUDPOS:
            DpSetInt(L"hud", L"pos", (int)SendDlgItemMessageW(h, IDC_DP_HUDPOS, CB_GETCURSEL, 0, 0));
            break;
        case IDC_DP_PAN_L: case IDC_DP_PAN_R: case IDC_DP_PAN_U: case IDC_DP_PAN_D: case IDC_DP_PAN_C:
            DpPanStep(id);
            break;
        case IDC_DP_HKEDIT: OpenHotkeyEditor(h); break;
        case IDC_DP_ZERO:
            WritePrivateProfileStringW(L"debug", L"cmd", L"rezero", g_dpIni.c_str());
            break;
        case IDC_DP_CLOSE: DestroyWindow(h); break;
        }
        return 0;
    }
    case WM_TIMER:
        if (w == 2) {                    // 按住平移按钮 → 连续触发
            if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) {
                int hit = DpHitPanButton(h);
                if (hit > 0) { DpPanStep(hit); return 0; }
            }
            return 0;
        }
        if (!g_dpPending) return 0;
        g_dpPending = false;
        DpWriteAllSliders(h);
        return 0;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        KillTimer(h, 2);
        g_dpBgCombo = NULL;
        g_dpWnd = NULL;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void OpenDesktopPanel(HWND owner) {
    if (g_dpWnd && IsWindow(g_dpWnd)) { SetForegroundWindow(g_dpWnd); return; }
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc; memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = DeskPanelProc; wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW); wc.hbrBackground = g_brBg;
        wc.lpszClassName = L"HwVRGlassLiteDeskPanel";
        RegisterClassW(&wc); reg = true;
    }
    const int W = 640, H = 776;
    g_dpWnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"HwVRGlassLiteDeskPanel", L"桌面模式控制面板",
                              WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                              CW_USEDEFAULT, CW_USEDEFAULT, W, H, owner, NULL, GetModuleHandleW(NULL), NULL);
    ShowWindow(g_dpWnd, SW_SHOW);
    CenterWindow(g_dpWnd);
}
