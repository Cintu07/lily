// ui_d.inc: the window. sidebar, page headers, painting, mouse, keyboard, edit boxes, dpi and theme.

static const wchar_t* kNavLabel[kNavPages] = {L"General", L"Output", L"History", L"Meetings", L"Annotate", L"Engines", L"Labs"};
static const int kNavIcon[kNavPages] = {IC_SLIDERS, IC_LIST, IC_CLOCK, IC_PEOPLE, IC_FRAME, IC_CHIP, IC_FLASK};
static const wchar_t* kTitles[PG_COUNT] = {L"General", L"Output", L"History", L"Meetings", L"Annotate", L"Engines", L"Labs", L"Welcome"};
static const wchar_t* kSubs[PG_COUNT] = {
    L"Hold the shortcut anywhere and talk. The text lands at your cursor.",
    L"Clean the text up before it is pasted.",
    L"Everything you dictated on this computer.",
    L"Recorded and transcribed on this computer.",
    L"Draw on the screen and talk. lily keeps both.",
    L"Choose how speech becomes text.",
    L"Unfinished. These can change or break.",
    L"",
};
static HBRUSH g_fieldBrush = nullptr;
static bool g_editSync = false;
static WNDPROC g_oldEditProc = nullptr;
static RECT g_listRect{}, g_detailRect{};
static bool g_edShown[IDC_ED_COUNT - IDC_ED_HIST];
static RECT g_edRect[IDC_ED_COUNT - IDC_ED_HIST];

static int g_pendingEditKey = -1; // an edit box that was tabbed to while scrolled out of view, focused once it is on screen
static void PlaceEdit(UINT id, int x, int y, int w, int h) {
    int i = (int)(id - IDC_ED_HIST);
    HWND e = g_ed[i];
    if (!e) return;
    if (g_pop.open || y < g_viewTop || y + h > g_viewBot) {
        // out of view, but still part of the tab order and of what a screen reader sees
        AddHit(RC(x - U(10), y - U(8), x + w + U(10), y + h + U(8)), 8000 + i, HK_EDIT, [e]() { SetFocus(e); }, false);
        static const wchar_t* names2[] = {L"Search history", L"Search labs", L"Script step command", L"API port", L"Try it, type what you might say", L"Summary command"};
        A11y(8000 + i, names2[i], UIA_EditControlTypeId);
        return;
    }
    g_edShown[i] = true;
    if (g_pendingEditKey == 8000 + i) { g_pendingEditKey = -1; SetFocus(e); }
    RECT r{x, y, x + w, y + h};
    if (!IsWindowVisible(e) || memcmp(&r, &g_edRect[i], sizeof r) != 0) {
        SetWindowPos(e, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        g_edRect[i] = r;
    }
    AddHit(RC(x - U(10), y - U(8), x + w + U(10), y + h + U(8)), 8000 + i, HK_EDIT, [e]() { SetFocus(e); }, false);
    static const wchar_t* names[] = {L"Search history", L"Search labs", L"Script step command", L"API port", L"Try it, type what you might say", L"Summary command"};
    A11y(8000 + i, names[i], UIA_EditControlTypeId);
}
static void HideUnusedEdits() {
    for (int i = 0; i < IDC_ED_COUNT - (int)IDC_ED_HIST; i++) {
        if (!g_edShown[i] && g_ed[i] && IsWindowVisible(g_ed[i])) ShowWindow(g_ed[i], SW_HIDE);
        g_edShown[i] = false;
    }
}
static std::wstring EditText(HWND e) {
    int n = GetWindowTextLengthW(e);
    std::wstring s((size_t)n + 1, L'\0');
    GetWindowTextW(e, s.data(), n + 1);
    s.resize((size_t)n);
    return s;
}
static void SetEditText(UINT id, const std::wstring& s) {
    HWND e = EditOf(id);
    if (!e || EditText(e) == s) return;
    g_editSync = true;
    SetWindowTextW(e, s.c_str());
    g_editSync = false;
}
static void SyncEdits() {
    SetEditText(IDC_ED_SCRIPT, g_cfg.scriptCmd);
    SetEditText(IDC_ED_PORT, std::to_wstring(g_cfg.apiPort));
    SetEditText(IDC_ED_TRY, g_tryText);
    SetEditText(IDC_ED_SUMMARY, g_cfg.summaryCmd);
    SetEditText(IDC_ED_HIST, g_histFilter);
    SetEditText(IDC_ED_LABS, g_labFilter);
}
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_KEYDOWN) {
        if (w == VK_TAB) { PostMessageW(g_mainWnd, WM_UI_NEXT, (GetKeyState(VK_SHIFT) & 0x8000) ? 1 : 0, (LPARAM)h); return 0; }
        if (w == VK_ESCAPE) { SetFocus(g_mainWnd); return 0; }
    }
    if (m == WM_CHAR && (w == VK_TAB || w == VK_ESCAPE)) return 0;
    if (m == WM_SETFOCUS || m == WM_KILLFOCUS) { LRESULT r = CallWindowProcW(g_oldEditProc, h, m, w, l); InvalidateRect(h, nullptr, TRUE); return r; }
    if (m == WM_PAINT) {
        // an empty, unfocused box shows its hint. native edits have no hint text without a manifest
        LRESULT r = CallWindowProcW(g_oldEditProc, h, m, w, l);
        const wchar_t* ph = (const wchar_t*)GetWindowLongPtrW(h, GWLP_USERDATA);
        if (ph && GetWindowTextLengthW(h) == 0 && GetFocus() != h) {
            HDC dc = GetDC(h);
            RECT rc{};
            GetClientRect(h, &rc);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, g_P.muted);
            HFONT o = (HFONT)SelectObject(dc, g_fBody);
            DrawTextW(dc, ph, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            SelectObject(dc, o);
            ReleaseDC(h, dc);
        }
        return r;
    }
    return CallWindowProcW(g_oldEditProc, h, m, w, l);
}

// ---- switching pages -----------------------------------------------------------------------------------
static void SwitchPage(int page) {
    if (g_uiPage == PG_WELCOME && page != PG_WELCOME && !g_cfg.onboarded) { g_cfg.onboarded = true; SaveConfigToFile(); }
    g_uiPage = page;
    g_focusKey = -1;
    A11yStructureChanged();
    g_scroll[page] = 0;
    g_detailScroll = 0;
    ClosePopup();
    if (g_capTarget) EndCapture();
    RefreshSmallCaches();
    if (page == PG_HISTORY) { g_histStamp = FILETIME{}; PollHistFile(); if (g_histSel < 0 && !g_hist.empty()) g_histSel = 0; }
    if (page == PG_MEETINGS) { RefreshMeetings(); if (g_meetSel < 0 && !g_meets.empty()) g_meetSel = 0; }
    g_tryDirty = true;
    SyncEdits();
    if (g_mainWnd) InvalidateRect(g_mainWnd, nullptr, FALSE);
}

// ---- the sidebar --------------------------------------------------------------------------------------
static void DrawSidebar() {
    int SB = U(244);
    int lx = U(24), ly = U(24), ls = U(40);
    RRShadow(UB, UW, UH, lx, ly, lx + ls, ly + ls, U(12), Col(g_P.shadow), g_P.dark ? 0.35f : 0.25f, U(8), U(2));
    RRFill(UB, UW, UH, lx, ly, lx + ls, ly + ls, U(12), Col(g_P.accent));
    BgBlossom(UB, UW, UH, lx + ls / 2.0f, ly + ls / 2.0f, Uf(14.5f), -1.5708f, Rgb{255, 255, 255}, Rgb{255, 226, 238}, Col(g_P.accentPress), 1.0f);
    Tx(L"lily", lx + ls + U(14), ly - U(3), U(120), U(28), g_fBrand, g_P.textHi, DT_LEFT | DT_VCENTER | DT_SINGLELINE, false);
    Tx(L"Local dictation", lx + ls + U(14), ly + U(24), U(140), U(18), g_fCap, g_P.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE, false);
    int navTop = U(112), footTop = UH - U(116);
    int pitch = std::min(U(48), std::max(U(38), (footTop - navTop - U(8)) / kNavPages)), itemH = pitch - U(4);
    for (int i = 0; i < kNavPages; i++) {
        int y = navTop + i * pitch;
        RECT r = RC(U(14), y, SB - U(14), y + itemH);
        int key = 100 + i;
        bool act = g_uiPage == i, hot = Hot(key);
        if (act) {
            RRFill(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(12), Col(g_P.navActive));
            RRFill(UB, UW, UH, r.left + U(2), y + itemH / 2 - U(10), r.left + U(5), y + itemH / 2 + U(10), U(2), Col(g_P.accent));
        } else if (hot) RRFill(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(12), Col(g_P.hover));
        DrawIcon(UB, UW, UH, kNavIcon[i], (float)r.left + Uf(26), (float)y + itemH / 2.0f, Uf(20), Col(act ? g_P.accent : (hot ? g_P.textHi : g_P.muted)));
        Tx(kNavLabel[i], r.left + U(50), y, U(130), itemH, g_fRow, act || hot ? g_P.textHi : g_P.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE, false);
        if (i == PG_MEETINGS && g_meetingRec) BgDisc(UB, UW, UH, (float)r.right - Uf(20), (float)y + itemH / 2.0f, Uf(5), 1.0f, Col(g_P.danger), 1.0f);
        if (g_focusKey == key) FocusRing(r, U(12));
        int pg = i;
        AddHit(r, key, HK_NAV, [pg]() { SwitchPage(pg); });
        A11y(key, kNavLabel[i], UIA_TabItemControlTypeId, act ? 1 : 0);
    }
    // footer
    int fy = UH - U(116);
    PxSpan(UB, UW, UH, fy, U(24), SB - U(24), Col(g_P.border), 1.0f);
    RECT wn = RC(U(14), fy + U(8), SB - U(14), fy + U(46));
    bool hotWn = Hot(200);
    if (hotWn) RRFill(UB, UW, UH, wn.left, wn.top, wn.right, wn.bottom, U(12), Col(g_P.hover));
    DrawIcon(UB, UW, UH, IC_BOOK, (float)wn.left + Uf(26), (float)(wn.top + wn.bottom) / 2, Uf(20), Col(hotWn ? g_P.textHi : g_P.muted));
    Tx(L"What’s new", wn.left + U(50), wn.top, U(130), wn.bottom - wn.top, g_fRow, hotWn ? g_P.textHi : g_P.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE, false);
    if (g_focusKey == 200) FocusRing(wn, U(12));
    AddHit(wn, 200, HK_NAV, []() { OpenUrl(kReleasesUrl); });
    A11y(200, L"What\u2019s new", UIA_HyperlinkControlTypeId);
    std::wstring ver = L"Version " + std::wstring(kVersion);
    Tx(ver, U(26), fy + U(54), U(120), U(20), g_fCap, g_P.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE, false);
    RECT qr = RC(SB - U(14) - U(78), fy + U(50), SB - U(14), fy + U(76));
    bool hq = Hot(201);
    Tx(L"Quit lily", qr.left, qr.top, qr.right - qr.left - U(6), qr.bottom - qr.top, g_fCapB, hq ? g_P.textHi : g_P.muted, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, false);
    if (g_focusKey == 201) FocusRing(qr, U(8));
    AddHit(qr, 201, HK_NAV, []() { PostMessageW(g_hwnd, WM_COMMAND, IDM_EXIT, 0); });
    A11y(201, L"Quit lily", UIA_ButtonControlTypeId);
    RECT ur = RC(U(18), fy + U(78), SB - U(18), fy + U(102));
    bool hu = Hot(202);
    Tx(L"Check for updates", ur.left + U(8), ur.top, ur.right - ur.left - U(8), ur.bottom - ur.top, g_fCap, hu ? g_P.textHi : g_P.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE, false);
    if (g_focusKey == 202) FocusRing(ur, U(8));
    AddHit(ur, 202, HK_NAV, []() { OpenUrl(kReleasesUrl); });
    A11y(202, L"Check for updates", UIA_HyperlinkControlTypeId);
}

// ---- page headers ----------------------------------------------------------------------------------------
static void DrawHeader(int x0, int x1) {
    int p = g_uiPage;
    if (p == PG_WELCOME) return;
    Tx(kTitles[p], x0, U(24), U(360), U(42), g_fTitle, g_P.textHi, DT_LEFT | DT_VCENTER | DT_SINGLELINE, false);
    g_pageTitleA11y = A11yNode{};
    g_pageTitleA11y.key = 7777; g_pageTitleA11y.name = std::wstring(kTitles[p]) + L". " + kSubs[p]; g_pageTitleA11y.role = UIA_TextControlTypeId;
    g_pageTitleA11y.text = true; g_pageTitleA11y.r = RC(x0, U(24), x0 + U(420), U(90));
    int right = x1, subRight = x0 + U(520);
    if (p == PG_HISTORY) {
        std::wstring label = g_cfg.historyDays == 0 ? L"Kept forever" : L"Kept " + Nb(std::to_wstring(g_cfg.historyDays), g_cfg.historyDays == 1 ? L"day" : L"days");
        int w = TextW(g_dc, label, g_fRow) + U(58);
        RECT br = RC(right - w, U(32), right, U(32) + U(38));
        DrawButton(br, label, 0, 4100, [br]() {
            int cur = g_cfg.historyDays == 0 ? 0 : g_cfg.historyDays <= 1 ? 1 : g_cfg.historyDays <= 7 ? 2 : g_cfg.historyDays <= 30 ? 3 : 4;
            OpenPopup(br, Opts({L"Forever", L"1 day", L"7 days", L"30 days", L"90 days"}), cur, [](int i) {
                static const int d[] = {0, 1, 7, 30, 90};
                g_cfg.historyDays = d[std::max(0, std::min(4, i))];
                Changed();
                if (g_cfg.historyDays) PruneHistory(g_cfg.historyDays);
                g_histStamp = FILETIME{};
                PollHistFile();
            });
        }, -1, true);
        DrawIcon(UB, UW, UH, IC_CHEV_DOWN, (float)br.right - Uf(22), (float)(br.top + br.bottom) / 2, Uf(16), Col(g_P.muted));
        subRight = br.left;
    } else if (p == PG_MEETINGS) {
        // the empty state already has a start button in the middle, so the header one waits until there is something to look at
        bool showStart = !g_meets.empty() || g_meetingRec || g_tab[PG_MEETINGS] == 1;
        int segRight = right;
        if (showStart) {
            std::wstring act = g_meetingRec ? L"Stop recording" : L"Start recording";
            int w = ButtonW(act, IC_MIC) + U(4);
            RECT br = RC(right - w, U(30), right, U(30) + U(40));
            DrawButton(br, act, g_meetingRec ? 2 : 1, 4200, []() { if (g_meetingRec) StopMeeting(); else StartMeeting(); }, IC_MIC, true);
            segRight = br.left - U(14);
        }
        subRight = DrawSegments(segRight, U(32), {L"Recordings", L"Settings"}, g_tab[PG_MEETINGS], 4210, [](int i) { g_tab[PG_MEETINGS] = i; g_scroll[PG_MEETINGS] = 0; });
    } else if (p == PG_LABS) {
        int n = 0;
        for (auto& l : g_labs) if (*l.flag) n++;
        int sx = DrawSegments(right, U(32), {L"Discover", L"Turned on · " + std::to_wstring(n)}, g_tab[PG_LABS], 4220, [](int i) { g_tab[PG_LABS] = i; g_scroll[PG_LABS] = 0; });
        RECT fr = RC(sx - U(14) - U(230), U(32), sx - U(14), U(32) + U(36));
        DrawField(fr, GetFocus() == EditOf(IDC_ED_LABS));
        DrawIcon(UB, UW, UH, IC_SEARCH, (float)fr.left + Uf(20), (float)(fr.top + fr.bottom) / 2, Uf(16), Col(g_P.muted));
        // the edit lives in the sticky header, so it is placed with the viewport temporarily opened up
        int ot = g_viewTop;
        g_viewTop = 0;
        PlaceEdit(IDC_ED_LABS, fr.left + U(38), fr.top + U(8), fr.right - fr.left - U(50), U(20));
        g_viewTop = ot;
        subRight = fr.left;
    }
    Tx(kSubs[p], x0, U(66), std::max(U(120), std::min(U(560), subRight - x0 - U(16))), U(22), g_fBody, g_P.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, false);
}

// ---- text pass -----------------------------------------------------------------------------------------------
static void RenderText() {
    HRGN rg = CreateRectRgn(0, 0, 1, 1);
    SetBkMode(g_dc, TRANSPARENT);
    for (auto& op : g_text) {
        if (op.clip) {
            RECT c = RC(0, g_viewTop, UW, g_viewBot);
            if (op.cr.right > op.cr.left) { c.left = std::max(c.left, op.cr.left); c.right = std::min(c.right, op.cr.right); c.top = std::max(c.top, op.cr.top); c.bottom = std::min(c.bottom, op.cr.bottom); }
            SetRectRgn(rg, c.left, c.top, c.right, c.bottom);
            SelectClipRgn(g_dc, rg);
        } else SelectClipRgn(g_dc, nullptr);
        HFONT o = (HFONT)SelectObject(g_dc, op.f);
        SetTextColor(g_dc, op.c);
        RECT r = op.r;
        DrawTextW(g_dc, op.s.c_str(), -1, &r, op.flags);
        SelectObject(g_dc, o);
    }
    SelectClipRgn(g_dc, nullptr);
    DeleteObject(rg);
    g_text.clear();
}

// ---- the whole frame -------------------------------------------------------------------------------------------
static void BuildRowsForPage() {
    g_rows.clear();
    switch (g_uiPage) {
    case PG_GENERAL: RowsGeneral(); break;
    case PG_OUTPUT: RowsOutput(); break;
    case PG_ANNOTATE: RowsAnnotate(); break;
    case PG_ENGINES: RowsEngines(); break;
    case PG_MEETINGS: if (g_tab[PG_MEETINGS] == 1) RowsMeetingSettings(); break;
    default: break;
    }
}
static void PaintWindow(int w, int h) {
    EnsureBackdrop(w, h);
    if (!g_bgBits) return;
    GdiFlush();
    memcpy(g_bgBits, g_bgStatic.data(), g_bgStatic.size() * sizeof(uint32_t));
    DrawFallingPetals(g_bgW, g_bgH);
    UB = g_bgBits; UW = w; UH = h; g_dc = g_bgDc;
    g_hits.clear();
    g_text.clear();
    g_clipL = 0; g_clipR = 1 << 20; g_clipT = 0; g_clipB = 1 << 20;
    int SB = U(244), x0 = SB + U(36), x1 = w - U(36);
    g_viewTop = U(104);
    g_viewBot = h - U(16);
    if (g_tryDirty && g_uiPage == PG_OUTPUT) { g_tryResult = ApplyPipeline(g_tryText, false); g_tryDirty = false; }
    g_txNoClip = true;
    DrawSidebar();
    DrawHeader(x0, x1);
    g_txNoClip = false;
    BuildRowsForPage();
    g_clipT = g_viewTop; g_clipB = g_viewBot;
    int p = g_uiPage;
    bool rowPage = p == PG_GENERAL || p == PG_OUTPUT || p == PG_ANNOTATE || p == PG_ENGINES || (p == PG_MEETINGS && g_tab[PG_MEETINGS] == 1);
    if (rowPage) {
        int viewH = g_viewBot - g_viewTop;
        g_scroll[p] = std::max(0, std::min(g_scroll[p], std::max(0, g_contentH - viewH)));
        g_contentH = LayoutRows(x0, x1, g_viewTop + U(4) - g_scroll[p], false) + U(20);
        g_scroll[p] = std::max(0, std::min(g_scroll[p], std::max(0, g_contentH - viewH)));
        if (g_contentH > viewH) {
            int trackH = viewH - U(8), thumbH = std::max(U(36), trackH * viewH / g_contentH);
            int ty = g_viewTop + U(4) + (int)((trackH - thumbH) * ((float)g_scroll[p] / (g_contentH - viewH)));
            g_clipT = 0; g_clipB = 1 << 20;
            RRFill(UB, UW, UH, w - U(11), ty, w - U(6), ty + thumbH, U(3), Col(g_P.border2), 0.9f);
        }
    } else if (p == PG_HISTORY) {
        g_listRect = RC(x0, g_viewTop + U(56), x0 + U(320), g_viewBot);
        g_detailRect = RC(x0 + U(336), g_viewTop + U(4), x1, g_viewBot);
        DrawHistoryPage(x0, x1, g_viewTop + U(4), g_viewBot);
    } else if (p == PG_MEETINGS) {
        g_listRect = RC(x0, g_viewTop + U(4), x0 + U(300), g_viewBot);
        g_detailRect = RC(x0 + U(316), g_viewTop + U(4), x1, g_viewBot);
        DrawMeetingsRecordings(x0, x1, g_viewTop + U(4), g_viewBot);
    } else if (p == PG_LABS) {
        int viewH = g_viewBot - g_viewTop;
        g_scroll[p] = std::max(0, std::min(g_scroll[p], std::max(0, g_contentH - viewH)));
        DrawLabsPage(x0, x1, g_viewTop + U(4) - g_scroll[p], g_viewBot);
    } else if (p == PG_WELCOME) {
        g_clipT = 0; g_clipB = 1 << 20;
        g_viewTop = U(8);
        DrawWelcome(SB, w, U(56), g_viewBot);
    }
    g_clipL = 0; g_clipR = 1 << 20; g_clipT = 0; g_clipB = 1 << 20;
    GdiFlush();
    RenderText();
    GdiFlush();
    if (g_pop.open || g_toast.live) {
        DrawPopup();
        DrawToast();
        GdiFlush();
        RenderText();
        GdiFlush();
    }
    HideUnusedEdits();
    PublishA11y();
}

// ---- theme and dpi ------------------------------------------------------------------------------------------------
static void ApplyTitleBar() {
    if (!g_mainWnd) return;
    static HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    typedef HRESULT (WINAPI *DwmSetFn)(HWND, DWORD, LPCVOID, DWORD);
    DwmSetFn setAttr = dwm ? (DwmSetFn)GetProcAddress(dwm, "DwmSetWindowAttribute") : nullptr;
    if (!setAttr) return;
    BOOL dark = g_P.dark ? TRUE : FALSE;
    COLORREF cap = g_P.side, txt = g_P.text;
    setAttr(g_mainWnd, 20, &dark, sizeof(dark));
    setAttr(g_mainWnd, 35, &cap, sizeof(cap));
    setAttr(g_mainWnd, 36, &txt, sizeof(txt));
}
static void RefreshEditLook() {
    if (g_fieldBrush) DeleteObject(g_fieldBrush);
    g_fieldBrush = CreateSolidBrush(g_P.field);
    for (HWND e : g_ed) if (e) SendMessageW(e, WM_SETFONT, (WPARAM)g_fBody, TRUE);
}
static void ApplyTheme() {
    InitPalette(g_cfg.theme);
    g_bgW = 0;
    ApplyTitleBar();
    RefreshEditLook();
    Changed();
    if (g_mainWnd) InvalidateRect(g_mainWnd, nullptr, FALSE);
}
static UINT SystemDpi() {
    if (g_forceUi > 0) return (UINT)lroundf(g_forceUi * 96.0f);
    typedef UINT (WINAPI *Fn)();
    HMODULE u = GetModuleHandleW(L"user32.dll");
    Fn f = u ? (Fn)GetProcAddress(u, "GetDpiForSystem") : nullptr;
    return f ? f() : 96;
}
static UINT WindowDpi(HWND h) {
    if (g_forceUi > 0) return (UINT)lroundf(g_forceUi * 96.0f);
    typedef UINT (WINAPI *Fn)(HWND);
    HMODULE u = GetModuleHandleW(L"user32.dll");
    Fn f = u ? (Fn)GetProcAddress(u, "GetDpiForWindow") : nullptr;
    return f ? f(h) : 96;
}
static void ApplyDpi(UINT dpi) {
    g_ui = std::max(1.0f, dpi / 96.0f);
    MakeFonts();
    RefreshEditLook();
    g_bgW = 0;
}

// ---- file jobs: pick or drop an audio file, get its words -------------------------------------------------------------
struct FileJob { std::wstring path; };
static DWORD WINAPI FileJobProc(LPVOID p) {
    auto* job = (FileJob*)p;
    std::wstring text;
    TranscribeViaSelf(job->path, g_cfg.neuralEngine, text, false);
    if (g_hwnd) PostMessageW(g_hwnd, WM_TRANSCRIBED, 0, (LPARAM)new std::wstring(text));
    delete job;
    return 0;
}
static void TranscribeFileAsync(const std::wstring& path) {
    ShowToast(L"Transcribing… the text will land on your clipboard");
    auto* job = new FileJob{path};
    HANDLE h = CreateThread(nullptr, 0, FileJobProc, job, 0, nullptr);
    if (h) CloseHandle(h); else delete job;
}
static std::wstring PickFile() {
    wchar_t buf[MAX_PATH * 2] = {};
    OPENFILENAMEW o{};
    o.lStructSize = sizeof(o);
    o.hwndOwner = g_mainWnd;
    o.lpstrFile = buf;
    o.nMaxFile = MAX_PATH * 2;
    o.lpstrFilter = L"Audio and video\0*.wav;*.mp3;*.m4a;*.aac;*.flac;*.ogg;*.opus;*.mp4;*.mov;*.mkv;*.webm\0All files\0*.*\0";
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&o) ? std::wstring(buf) : std::wstring();
}
static std::wstring PickFolder() {
    BROWSEINFOW bi{};
    bi.hwndOwner = g_mainWnd;
    bi.lpszTitle = L"Choose where meeting transcripts are saved";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return {};
    wchar_t path[MAX_PATH] = {};
    std::wstring out = SHGetPathFromIDListW(pidl, path) ? path : L"";
    CoTaskMemFree(pidl);
    return out;
}

// ---- keyboard focus ---------------------------------------------------------------------------------------------------
static bool Focusable(const Hit& h) { return h.kind != HK_POP && h.kind != HK_SCRIM && h.kind != HK_ITEM; }
// scrolls a page so the focused row is on screen
static void EnsureVisible(const Hit& h) {
    if (h.kind == HK_NAV || h.kind == HK_TAB || h.kind == HK_LINK || g_uiPage == PG_HISTORY || g_uiPage == PG_MEETINGS) return;
    if (h.r.top < g_viewTop + U(8)) g_scroll[g_uiPage] = std::max(0, g_scroll[g_uiPage] - (g_viewTop + U(8) - (int)h.r.top));
    else if (h.r.bottom > g_viewBot - U(8)) g_scroll[g_uiPage] += (int)h.r.bottom - (g_viewBot - U(8));
}
static void FocusStep(int dir, int fromKey) {
    std::vector<int> order;
    for (auto& h : g_hits) if (Focusable(h)) order.push_back(h.key);
    if (order.empty()) return;
    int cur = -1;
    for (size_t i = 0; i < order.size(); i++) if (order[i] == fromKey) cur = (int)i;
    int next = cur < 0 ? (dir > 0 ? 0 : (int)order.size() - 1) : (cur + dir + (int)order.size()) % (int)order.size();
    int key = order[(size_t)next];
    g_focusKey = key;
    const Hit* h = HitByKey(key);
    if (h && h->kind == HK_EDIT) {
        g_focusKey = -1;
        if (h->hidden) g_pendingEditKey = key; else h->act();
    } else if (g_mainWnd) SetFocus(g_mainWnd);
    A11yFocusChanged();
    if (h) EnsureVisible(*h);
}
static void ScrollBy(int dy) {
    int p = g_uiPage;
    g_scroll[p] = std::max(0, g_scroll[p] + dy);
}

// ---- the window procedure ----------------------------------------------------------------------------------------------
static void UpdateHover() {
    if (g_mouse.x < 0) { g_hoverKey = -1; return; }
    const Hit* h = HitAt(g_mouse.x, g_mouse.y);
    g_hoverKey = h ? h->key : -1;
    if (g_pop.open) {
        g_pop.hot = -1;
        if (h && h->kind == HK_POP) g_pop.hot = h->key - 9100;
    }
}
static LRESULT CALLBACK MainUiProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CTLCOLOREDIT) {
        HDC dc = (HDC)wp;
        SetTextColor(dc, g_P.textHi);
        SetBkColor(dc, g_P.field);
        SetBkMode(dc, OPAQUE);
        return (LRESULT)(g_fieldBrush ? g_fieldBrush : GetStockObject(WHITE_BRUSH));
    }
    switch (msg) {
    case WM_SETTINGCHANGE: {
        BOOL anim = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0);
        g_reduceMotion = !anim;
        return 0;
    }
    case WM_CREATE: {
        g_mainWnd = hwnd;
        {
            BOOL anim = TRUE;
            SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0);
            g_reduceMotion = !anim;
        }
        ApplyDpi(WindowDpi(hwnd));
        for (UINT id = IDC_ED_HIST; id < IDC_ED_COUNT; id++) {
            HWND e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, hwnd, (HMENU)(uintptr_t)id, g_hInst, nullptr);
            g_ed[id - IDC_ED_HIST] = e;
            if (e) {
                SendMessageW(e, WM_SETFONT, (WPARAM)g_fBody, TRUE);
                SendMessageW(e, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
                static const wchar_t* hints[] = {L"Search history\u2026", L"Search labs\u2026", L"Optional, for example python polish.py", L"17890",
                                                 L"Type what you might say\u2026", L"Optional, for example opencode run"};
                SetWindowLongPtrW(e, GWLP_USERDATA, (LONG_PTR)hints[id - IDC_ED_HIST]);
                WNDPROC old = (WNDPROC)SetWindowLongPtrW(e, GWLP_WNDPROC, (LONG_PTR)EditProc);
                if (!g_oldEditProc) g_oldEditProc = old;
            }
        }
        SetTimer(hwnd, IDT_UIHOVER, 40, nullptr);
        DragAcceptFiles(hwnd, TRUE);
        RefreshSmallCaches();
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC realDc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        PaintWindow(rc.right, rc.bottom);
        if (g_bgBits) BitBlt(realDc, 0, 0, rc.right, rc.bottom, g_bgDc, 0, 0, SRCCOPY);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_GETOBJECT:
        if ((LONG)lp == (LONG)UiaRootObjectId) return UiaReturnRawElementProvider(hwnd, wp, lp, static_cast<IRawElementProviderSimple*>(A11yRootProvider()));
        break;
    case WM_A11Y_ACT: {   // a screen reader invoked, toggled or selected something
        const Hit* h = HitByKey((int)wp);
        if (h && h->act) { auto act = h->act; act(); }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_A11Y_FOCUS:
        g_focusKey = (int)wp;
        if (const Hit* h = HitByKey((int)wp)) EnsureVisible(*h);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_DPICHANGED: {
        ApplyDpi(HIWORD(wp));
        RECT* r = (RECT*)lp;
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_COMMAND: {
        UINT id = LOWORD(wp), code = HIWORD(wp);
        if (code == EN_CHANGE && !g_editSync) {
            HWND e = (HWND)lp;
            std::wstring s = EditText(e);
            switch (id) {
            case IDC_ED_HIST: g_histFilter = s; g_histSel = 0; g_histScroll = 0; RefreshHist(); break;
            case IDC_ED_LABS: g_labFilter = s; break;
            case IDC_ED_SCRIPT: g_cfg.scriptCmd = TrimW(s); Changed(); break;
            case IDC_ED_PORT: { int v = _wtoi(s.c_str()); if (v >= 1024 && v <= 65535) { g_cfg.apiPort = v; Changed(); } break; }
            case IDC_ED_TRY: g_tryText = s; g_tryDirty = true; break;
            case IDC_ED_SUMMARY: g_cfg.summaryCmd = TrimW(s); Changed(); break;
            }
        }
        return 0;
    }
    case WM_CAPTURE_KEY:
        ApplyCapturedKey((int)wp);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_UI_NEXT: {
        HWND from = (HWND)lp;
        int key = -1;
        for (int i = 0; i < IDC_ED_COUNT - (int)IDC_ED_HIST; i++) if (g_ed[i] == from) key = 8000 + i;
        SetFocus(hwnd);
        FocusStep(wp ? -1 : 1, key);
        return 0;
    }
    case WM_TRANSCRIBED: {
        auto* t = (std::wstring*)lp;
        if (t) {
            if (t->empty()) ShowToast(L"Nothing came out. Check the file format, or install ffmpeg for compressed audio.");
            else { WriteClipboardText(*t); ShowToast(L"Transcript copied to the clipboard"); }
            delete t;
        }
        return 0;
    }
    case WM_ACTIVATE:
        // a rebind swallows every key system wide, so it must end the moment this window is left
        if (LOWORD(wp) == WA_INACTIVE) { ClosePopup(); if (g_capTarget) EndCapture(); }
        return 0;
    case WM_APP + 30: { std::wstring f = PickFile(); if (!f.empty()) TranscribeFileAsync(f); return 0; }
    case WM_APP + 31: {
        int i = g_meetSel >= 0 ? g_meetSel : 0;
        if (g_meets.empty()) ShowToast(L"No meetings yet. Record one first.");
        else { WriteClipboardText(SummaryPrompt(ExtractSection(g_meets[(size_t)i].text, L"Transcript"))); ShowToast(L"Prompt copied. Paste it into any assistant."); }
        return 0;
    }
    case WM_APP + 32: {
        std::wstring d = PickFolder();
        if (!d.empty()) { g_cfg.meetingsDir = d; Changed(); RefreshMeetings(); }
        return 0;
    }
    case WM_DROPFILES: {
        HDROP dr = (HDROP)wp;
        wchar_t path[MAX_PATH] = {};
        if (g_cfg.labDrop && DragQueryFileW(dr, 0, path, MAX_PATH)) TranscribeFileAsync(path);
        else if (!g_cfg.labDrop) ShowToast(L"Turn on “Transcribe dropped audio” in Labs first");
        DragFinish(dr);
        return 0;
    }
    case WM_TIMER:
        if (wp == IDT_UIHOVER) {
            static int tick = 0, still = 0;
            static ULONGLONG lastStep = 0;
            static POINT lastPt{-9, -9};
            tick++;
            // the petals only drift while the window is in front. a window left open behind others costs nothing
            bool active = g_offscreenUi || g_headless || GetForegroundWindow() == hwnd || g_toast.live;
            if (!active && tick % 12 != 0) return 0;
            if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
                RECT cr{};
                GetClientRect(hwnd, &cr);
                if (g_petals.empty()) InitPetals(cr.right, cr.bottom);
                if (g_reduceMotion && !g_pop.open && !g_toast.live && !g_capTarget && !g_offscreenUi && tick % 4) return 0; // nothing moves, so only redraw for the pointer
                ULONGLONG nowMs = GetTickCount64();
                float dt = lastStep ? std::min(6.0f, (float)(nowMs - lastStep) / 40.0f) : 1.0f;
                lastStep = nowMs;
                POINT pt{};
                GetCursorPos(&pt);
                still = (pt.x == lastPt.x && pt.y == lastPt.y) ? still + 1 : 0;
                lastPt = pt;
                // a still pointer and no popup: half the frames are enough for slow falling petals
                if (still > 40 && !g_pop.open && !g_toast.live && !g_capTarget && !g_offscreenUi && tick % 2) return 0;
                if (!g_reduceMotion) StepPetals(cr.right, cr.bottom, dt);
                ScreenToClient(hwnd, &pt);
                if (!g_pinMouse) {
                    g_mouse = pt;
                    if (pt.x < 0 || pt.y < 0 || pt.x >= cr.right || pt.y >= cr.bottom) g_mouse = {-1, -1};
                }
                UpdateHover();
                if (tick % 25 == 0 && g_uiPage == PG_HISTORY) PollHistFile();
                if (tick % 50 == 0 && g_uiPage == PG_MEETINGS) RefreshMeetings();
                if (tick % 100 == 0) { g_defaultMic = DefaultCaptureName(); }
                TickToast();
                if (g_capTarget && GetTickCount64() - g_capStarted > 8000) { EndCapture(); ShowToast(L"No key pressed. The shortcut was left as it was."); }
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            const Hit* h = g_mouse.x >= 0 ? HitAt(g_mouse.x, g_mouse.y) : nullptr;
            SetCursor(LoadCursorW(nullptr, (LPCWSTR)(uintptr_t)(h && h->hand ? 32649 : 32512)));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE:
        g_mouse = {(LONG)(short)LOWORD(lp), (LONG)(short)HIWORD(lp)};
        UpdateHover();
        return 0;
    case WM_MOUSELEAVE: g_mouse = {-1, -1}; g_hoverKey = -1; return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        g_mouse = {(LONG)(short)LOWORD(lp), (LONG)(short)HIWORD(lp)};
        UpdateHover();
        const Hit* h = HitAt(g_mouse.x, g_mouse.y);
        g_pressKey = h ? h->key : -1;
        g_focusKey = -1;
        if (!h && g_capTarget) EndCapture();
        SetCapture(hwnd);
        return 0;
    }
    case WM_LBUTTONUP: {
        ReleaseCapture();
        g_mouse = {(LONG)(short)LOWORD(lp), (LONG)(short)HIWORD(lp)};
        const Hit* h = HitAt(g_mouse.x, g_mouse.y);
        int pressed = g_pressKey;
        g_pressKey = -1;
        if (h && h->key == pressed && h->act) {
            auto act = h->act; // the action may rebuild the hit list, so it runs from a copy
            HitKind kind = h->kind;
            act();
            if (g_pop.open && kind != HK_POP && kind != HK_SCRIM) g_pop.hot = -1;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        POINT pt{(LONG)(short)LOWORD(lp), (LONG)(short)HIWORD(lp)};
        ScreenToClient(hwnd, &pt);
        int step = -delta * U(64) / 120;
        if (g_pop.open) {
            int maxScroll = std::max(0, (int)g_pop.items.size() - 9);
            g_pop.scroll = std::max(0, std::min(maxScroll, g_pop.scroll + (delta > 0 ? -1 : 1)));
        } else if ((g_uiPage == PG_HISTORY || (g_uiPage == PG_MEETINGS && g_tab[PG_MEETINGS] == 0)) && PtInRect(&g_listRect, pt)) {
            (g_uiPage == PG_HISTORY ? g_histScroll : g_meetScroll) += step;
        } else if ((g_uiPage == PG_HISTORY || g_uiPage == PG_MEETINGS) && PtInRect(&g_detailRect, pt)) {
            g_detailScroll = std::max(0, g_detailScroll + step);
        } else ScrollBy(step);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN: {
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (g_pop.open) {
            int n = (int)g_pop.items.size();
            if (wp == VK_ESCAPE) ClosePopup();
            else if (wp == VK_DOWN) g_pop.hot = std::min(n - 1, g_pop.hot + 1);
            else if (wp == VK_UP) g_pop.hot = std::max(0, g_pop.hot - 1);
            else if (wp == VK_HOME) g_pop.hot = 0;
            else if (wp == VK_END) g_pop.hot = n - 1;
            else if (wp == VK_RETURN || wp == VK_SPACE) { int i = g_pop.hot; auto pk = g_pop.pick; ClosePopup(); if (pk && i >= 0 && i < n) pk(i); }
            if (g_pop.open) {
                if (g_pop.hot < g_pop.scroll) g_pop.scroll = g_pop.hot;
                if (g_pop.hot >= g_pop.scroll + 9) g_pop.scroll = g_pop.hot - 8;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (wp == VK_TAB) { FocusStep(shift ? -1 : 1, g_focusKey); return 0; }
        if ((wp == VK_RETURN || wp == VK_SPACE) && g_focusKey >= 0) {
            const Hit* h = HitByKey(g_focusKey);
            if (h && h->act) { auto act = h->act; act(); }
            return 0;
        }
        if (wp == VK_ESCAPE) { if (g_capTarget) EndCapture(); g_focusKey = -1; return 0; }
        if ((g_uiPage == PG_HISTORY && !g_hist.empty()) || (g_uiPage == PG_MEETINGS && g_tab[PG_MEETINGS] == 0 && !g_meets.empty())) {
            int& sel = g_uiPage == PG_HISTORY ? g_histSel : g_meetSel;
            int n = g_uiPage == PG_HISTORY ? (int)g_hist.size() : (int)g_meets.size();
            if (wp == VK_DOWN) { sel = std::min(n - 1, sel + 1); g_detailScroll = 0; return 0; }
            if (wp == VK_UP) { sel = std::max(0, sel - 1); g_detailScroll = 0; return 0; }
        }
        if (wp == VK_DOWN) ScrollBy(U(60));
        else if (wp == VK_UP) ScrollBy(-U(60));
        else if (wp == VK_NEXT) ScrollBy(U(400));
        else if (wp == VK_PRIOR) ScrollBy(-U(400));
        else if (wp == VK_HOME) g_scroll[g_uiPage] = 0;
        else if (wp == VK_END) g_scroll[g_uiPage] = 1 << 20;
        return 0;
    }
    case WM_CLOSE:
        if (g_capTarget) EndCapture();
        ClosePopup();
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    case WM_DESTROY:
        UiaReturnRawElementProvider(hwnd, 0, 0, nullptr); // lets automation clients drop their references
        KillTimer(hwnd, IDT_UIHOVER);
        g_mainWnd = nullptr;
        for (auto& e : g_ed) e = nullptr;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void ShowMainWindow() {
    if (g_mainWnd) {
        if (!g_headless) {
            ShowWindow(g_mainWnd, SW_RESTORE);
            SetForegroundWindow(g_mainWnd);
        }
        SwitchPage(g_uiPage);
        return;
    }
    if (!g_cfg.onboarded && !g_offscreenUi && g_uiPage == PG_GENERAL) g_uiPage = PG_WELCOME;
    UINT dpi = SystemDpi();
    g_ui = std::max(1.0f, dpi / 96.0f);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    LONG cw = std::min((LONG)lroundf(1060 * g_ui), (LONG)(work.right - work.left) - (LONG)U(48));
    LONG ch = std::min((LONG)lroundf(700 * g_ui), (LONG)(work.bottom - work.top) - (LONG)U(96));
    RECT wr{0, 0, std::max(cw, (LONG)U(820)), std::max(ch, (LONG)U(520))};
    AdjustWindowRectEx(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, 0);
    g_mainWnd = CreateWindowExW(0, L"LilySettingsWindow", L"lily", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                                g_offscreenUi ? -24000 : CW_USEDEFAULT, g_offscreenUi ? -24000 : CW_USEDEFAULT, wr.right - wr.left, wr.bottom - wr.top,
                                nullptr, nullptr, g_hInst, nullptr);
    if (!g_mainWnd) return;
    ApplyTitleBar();
    SwitchPage(g_uiPage);
    if (g_offscreenUi) ShowWindow(g_mainWnd, SW_SHOWNOACTIVATE); // far outside every monitor, only for rendering
    else if (!g_headless) {
        ShowWindow(g_mainWnd, SW_SHOW);
        SetForegroundWindow(g_mainWnd);
    }
}
