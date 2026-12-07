// ui_b.inc: the settings window kit. every screen is a list of rows that is rebuilt each frame, so what is
// on screen always matches the settings. rows lay out into cards, cards draw with soft shadows, and the
// widgets register hit areas that the mouse and the keyboard share.

// ---- interaction state ---------------------------------------------------------------------------------
static int g_hoverKey = -1, g_pressKey = -1, g_focusKey = -1;
static int g_tab[PG_COUNT] = {};
static int g_scroll[PG_COUNT] = {};
static int g_contentH = 0, g_viewTop = 0, g_viewBot = 0;
static bool g_adv[PG_COUNT] = {false, false, false, false, true, false, false, false}; // annotate opens with its explanation showing
static std::map<int, float> g_anim;
static int g_capTarget = 0; // which shortcut the next key press rebinds: 1 primary, 2 second, 3 terminal, 4 paste last, 5 meeting, 6 annotate
static std::wstring g_tryText = L"um so i think we should uh meet at three no wait four and email john dot smith at gmail dot com";
static std::wstring g_tryResult;
static bool g_tryDirty = true;
static POINT g_mouse = {-1, -1};
static bool g_pinMouse = false; // the render mode pins the pointer to show a hover state
static bool g_reduceMotion = false; // windows is set to show no animations: petals hold still and switches snap
static void PlaceEdit(UINT id, int x, int y, int w, int h);
static void SwitchPage(int page);
static HWND g_ed[IDC_ED_COUNT - IDC_ED_HIST];
static HWND EditOf(UINT id) { return g_ed[id - IDC_ED_HIST]; }

// what a screen reader is told about something on the screen
struct A11yNode { int key = 0; std::wstring name, help; int role = 0; int state = -1; RECT r{}; bool text = false; };
static A11yNode g_pageTitleA11y;
static void PublishA11y();
static void A11yFocusChanged();
static void A11yStructureChanged();
enum HitKind { HK_NAV, HK_ROW, HK_BTN, HK_TAB, HK_CHIP, HK_ITEM, HK_ADV, HK_EDIT, HK_LINK, HK_POP, HK_SCRIM, HK_THUMB };
// hidden hits are rows scrolled out of view. the mouse ignores them, but tab and screen readers still reach them
struct Hit { RECT r; int key; HitKind kind; std::function<void()> act; bool hand; std::wstring name, help; int role = 0; int state = -1; bool hidden = false; };
static std::vector<Hit> g_hits;
static void AddHit(const RECT& r, int key, HitKind kind, std::function<void()> act, bool hand = true) {
    RECT c = r;
    bool outside = false;
    if (kind != HK_NAV && kind != HK_TAB && kind != HK_LINK && kind != HK_POP && kind != HK_SCRIM) {
        outside = c.bottom <= g_viewTop || c.top >= g_viewBot;
        if (!outside) {
            c.top = std::max(c.top, (LONG)g_viewTop);
            c.bottom = std::min(c.bottom, (LONG)g_viewBot);
        }
    }
    g_hits.push_back({c, key, kind, std::move(act), hand, std::wstring(), std::wstring(), 0, -1, outside});
}
// names the hit area that was just added with this key. role is a UIA control type, state is 1 or 0 for on and off, -1 for none
static void A11y(int key, const std::wstring& name, int role, int state = -1, const std::wstring& help = L"") {
    for (size_t i = g_hits.size(); i-- > 0;)
        if (g_hits[i].key == key) { g_hits[i].name = name; g_hits[i].role = role; g_hits[i].state = state; g_hits[i].help = help; return; }
}
static const Hit* HitAt(int x, int y) {
    for (size_t i = g_hits.size(); i-- > 0;)
        if (!g_hits[i].hidden && x >= g_hits[i].r.left && x < g_hits[i].r.right && y >= g_hits[i].r.top && y < g_hits[i].r.bottom) return &g_hits[i];
    return nullptr;
}
static const Hit* HitByKey(int key) {
    for (auto& h : g_hits) if (h.key == key) return &h;
    return nullptr;
}
static inline bool Hot(int key) { return g_hoverKey == key; }
static inline bool Pressed(int key) { return g_pressKey == key && g_hoverKey == key; }

// the frame being drawn
static uint32_t* UB = nullptr;
static int UW = 0, UH = 0;
static HDC g_dc = nullptr;
static inline RECT RC(int l, int t, int r, int b) { RECT x{l, t, r, b}; return x; }

// ---- toast with undo ---------------------------------------------------------------------------------------
struct Toast { std::wstring msg, label; std::function<void()> action, expire; ULONGLONG until = 0; bool live = false; };
static Toast g_toast;
static void ShowToast(const std::wstring& msg, const std::wstring& label = L"", std::function<void()> action = nullptr,
                      std::function<void()> expire = nullptr) {
    if (g_toast.live && g_toast.expire) g_toast.expire(); // a newer toast settles the older one
    g_toast = Toast{msg, label, std::move(action), std::move(expire), GetTickCount64() + 6500, true};
}
static void TickToast() {
    if (g_toast.live && GetTickCount64() > g_toast.until) {
        auto e = g_toast.expire;
        g_toast.live = false;
        if (e) e();
    }
}

// ---- dropdown popup ----------------------------------------------------------------------------------------
struct Popup { bool open = false; std::vector<std::wstring> items; int sel = -1, hot = -1, scroll = 0; RECT anchor{}; std::function<void(int)> pick; };
static Popup g_pop;
static void OpenPopup(const RECT& anchor, std::vector<std::wstring> items, int sel, std::function<void(int)> pick) {
    g_pop = Popup{};
    g_pop.open = true;
    g_pop.items = std::move(items);
    g_pop.sel = sel;
    g_pop.hot = sel;
    g_pop.anchor = anchor;
    g_pop.pick = std::move(pick);
    int vis = 9;
    if (sel >= vis) g_pop.scroll = std::min(sel - vis / 2, (int)g_pop.items.size() - vis);
    if (g_pop.scroll < 0) g_pop.scroll = 0;
    if (g_mainWnd) SetFocus(g_mainWnd);
    A11yStructureChanged();
}
static void ClosePopup() { g_pop.open = false; A11yStructureChanged(); }

// ---- widgets -------------------------------------------------------------------------------------------------
static void FocusRing(const RECT& r, int radius) {
    RRRing(UB, UW, UH, r.left - U(3), r.top - U(3), r.right + U(3), r.bottom + U(3), radius + U(3), std::max(2.0f, Uf(2)), Col(g_P.accent));
}
static void DrawField(const RECT& r, bool focused) {
    RRFill(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(10), Col(g_P.field));
    RRRing(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(10), focused ? std::max(2.0f, Uf(2)) : 1.0f, Col(focused ? g_P.accent : g_P.border2));
}
static void DrawToggle(int x1, int cy, float t, bool hot, int key) {
    int w = U(44), h = U(24), x0 = x1 - w, y0 = cy - h / 2;
    Rgb off = Col(g_P.trackOff), on = Col(g_P.accent);
    Rgb track = LerpRgb(off, on, t);
    if (hot) track = LerpRgb(track, Col(g_P.dark ? RGB(255, 255, 255) : RGB(255, 255, 255)), 0.10f);
    RRFill(UB, UW, UH, x0, y0, x1, y0 + h, h / 2, track);
    float kr = Uf(9.0f), kx = x0 + Uf(12.0f) + t * (w - Uf(24.0f));
    BgDisc(UB, UW, UH, kx, (float)cy + Uf(1), kr + 0.5f, 2.0f, Col(g_P.shadow), g_P.dark ? 0.35f : 0.28f);
    BgDisc(UB, UW, UH, kx, (float)cy, kr, 1.0f, Col(g_P.knob), 1.0f);
    (void)key;
}
// a rounded button. variant 0 secondary, 1 primary, 2 danger, 3 quiet
static int ButtonW(const std::wstring& label, int icon) { return TextW(g_dc, label, g_fRow) + U(28) + (icon >= 0 ? U(24) : 0); }
static void DrawButton(const RECT& r, const std::wstring& label, int variant, int key, std::function<void()> act, int icon = -1, bool sticky = false) {
    bool hot = Hot(key), press = Pressed(key);
    Rgb fill, ring, ink;
    if (variant == 1) {
        fill = Col(press ? g_P.accentPress : (hot ? g_P.accentHi : g_P.accent));
        if (hot && !press && !g_P.dark) fill = Col(g_P.accentPress);
        ring = fill; ink = Col(g_P.onAccent);
    } else if (variant == 2) {
        fill = Col(press ? g_P.btnPress : (hot ? g_P.dangerBg : g_P.btn));
        ring = Col(g_P.danger); ink = Col(g_P.danger);
    } else if (variant == 3) {
        fill = Col(press ? g_P.btnPress : (hot ? g_P.hover : g_P.card));
        ring = fill; ink = Col(g_P.muted);
        if (hot) ink = Col(g_P.textHi);
    } else {
        fill = Col(press ? g_P.btnPress : (hot ? g_P.btnHover : g_P.btn));
        ring = Col(g_P.border2); ink = Col(g_P.textHi);
    }
    if (variant == 3) { if (hot || press) RRFill(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(10), fill); }
    else {
        RRFill(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(10), fill);
        RRRing(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(10), 1.0f, ring);
    }
    int cy = (r.top + r.bottom) / 2, tw = TextW(g_dc, label, g_fRow), iw = icon >= 0 ? U(24) : 0;
    int tx = (r.left + r.right) / 2 - (tw + iw) / 2;
    if (icon >= 0) DrawIcon(UB, UW, UH, icon, (float)tx + Uf(9), (float)cy, Uf(18), ink);
    Tx(label, tx + iw, r.top, tw + U(4), r.bottom - r.top, g_fRow, RGB(ink.r, ink.g, ink.b), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (g_focusKey == key) FocusRing(r, U(10));
    AddHit(r, key, sticky ? HK_LINK : HK_BTN, std::move(act));
    A11y(key, label, UIA_ButtonControlTypeId);
}
static int KeycapW(const std::wstring& s) { return TextW(g_dc, s, g_fCapB) + U(20); }
static void DrawKeycap(int x1, int cy, const std::wstring& s, bool active) {
    int w = KeycapW(s), h = U(28), x0 = x1 - w, y0 = cy - h / 2;
    RRFill(UB, UW, UH, x0, y0, x1, y0 + h + U(2), U(8), Col(g_P.border2));      // the lower edge reads as the key's thickness
    RRFill(UB, UW, UH, x0, y0, x1, y0 + h, U(8), Col(active ? g_P.navActive : g_P.card));
    RRRing(UB, UW, UH, x0, y0, x1, y0 + h, U(8), active ? std::max(2.0f, Uf(2)) : 1.0f, Col(active ? g_P.accent : g_P.border2));
    Tx(s, x0, y0, w, h, g_fCapB, g_P.textHi, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}
static void DrawChevron(int xr, int cy, bool hot) {
    DrawIcon(UB, UW, UH, IC_CHEV_DOWN, (float)xr - Uf(8), (float)cy, Uf(16), Col(hot ? g_P.textHi : g_P.muted));
}
static void DrawStatusDot(int cx, int cy, bool ok) {
    BgDisc(UB, UW, UH, (float)cx, (float)cy, Uf(5), 1.0f, Col(ok ? g_P.okFg : g_P.gold), 1.0f);
}
// a segmented control, the selected segment is raised
static int DrawSegments(int x1, int y, const std::vector<std::wstring>& labels, int sel, int keyBase, std::function<void(int)> pick) {
    int h = U(36), pad = U(4);
    std::vector<int> ws;
    int total = pad * 2;
    for (auto& l : labels) { ws.push_back(TextW(g_dc, l, g_fRow) + U(28)); total += ws.back(); }
    int x0 = x1 - total;
    RRFill(UB, UW, UH, x0, y, x1, y + h, U(12), Col(g_P.btn));
    RRRing(UB, UW, UH, x0, y, x1, y + h, U(12), 1.0f, Col(g_P.border));
    int x = x0 + pad;
    for (size_t i = 0; i < labels.size(); i++) {
        RECT r = RC(x, y + pad, x + ws[i], y + h - pad);
        bool on = (int)i == sel, hot = Hot(keyBase + (int)i);
        if (on) {
            RRFill(UB, UW, UH, r.left, r.top + U(1), r.right, r.bottom + U(1), U(9), Col(g_P.shadow), g_P.dark ? 0.35f : 0.22f);
            RRFill(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(9), Col(g_P.card));
            RRRing(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(9), 1.0f, Col(g_P.border2));
        } else if (hot) RRFill(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(9), Col(g_P.hover));
        Tx(labels[i], r.left, r.top, r.right - r.left, r.bottom - r.top, g_fRow, on ? g_P.textHi : g_P.muted, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (g_focusKey == keyBase + (int)i) FocusRing(r, U(9));
        int idx = (int)i;
        AddHit(RC(r.left, y, r.right, y + h), keyBase + idx, HK_TAB, [pick, idx]() { pick(idx); });
        A11y(keyBase + idx, labels[i], UIA_TabItemControlTypeId, on ? 1 : 0);
        x += ws[i];
    }
    return x0;
}
static void DrawCard(int x0, int y0, int x1, int y1) {
    RRShadow(UB, UW, UH, x0, y0, x1, y1, U(16), Col(g_P.shadow), g_P.dark ? 0.30f : 0.20f, U(12), U(3));
    RRFill(UB, UW, UH, x0, y0, x1, y1, U(16), Col(g_P.card));
    RRRing(UB, UW, UH, x0, y0, x1, y1, U(16), 1.0f, Col(g_P.border));
}

// ---- rows ---------------------------------------------------------------------------------------------------------
enum RowKind { RK_SECTION, RK_TOGGLE, RK_CHOICE, RK_KEYCAP, RK_BUTTONS, RK_EDIT, RK_INFO, RK_ADV, RK_STATUS, RK_GAP, RK_TRY };
struct Btn { std::wstring label; std::function<void()> fn; int variant = 0; int icon = -1; };
struct Row {
    RowKind kind = RK_INFO;
    int icon = IC_NONE;
    std::wstring title, sub, right;
    std::function<bool()> getB;
    std::function<void(bool)> setB;
    std::vector<std::wstring> opts;
    std::function<int()> getI;
    std::function<void(int)> setI;
    std::vector<std::wstring> caps;   // keycap labels
    int capId = 0;                    // which shortcut the keycap row rebinds
    std::function<void()> onClick;
    std::vector<Btn> btns;
    UINT editId = 0;
    int statusOk = -1;                // RK_STATUS: 1 ok, 0 missing
    bool* collapsed = nullptr;
    bool disabled = false;
};
static std::vector<Row> g_rows;
static Row& Add(RowKind k, int icon = IC_NONE, const std::wstring& title = L"", const std::wstring& sub = L"") {
    g_rows.emplace_back();
    Row& r = g_rows.back();
    r.kind = k; r.icon = icon; r.title = title; r.sub = sub;
    return r;
}
static void Section(const std::wstring& title, const std::wstring& right = L"") { Add(RK_SECTION, IC_NONE, title).right = right; }
static void Gap() { Add(RK_GAP); }

// every settings change goes through here: save now, then run what the change needs
static void Changed() {
    SaveConfigToFile();
    g_tryDirty = true;
}
static Row& Toggle(int icon, const std::wstring& title, const std::wstring& sub, bool* flag, std::function<void()> after = nullptr) {
    Row& r = Add(RK_TOGGLE, icon, title, sub);
    r.getB = [flag]() { return *flag; };
    r.setB = [flag, after](bool v) { *flag = v; Changed(); if (after) after(); };
    return r;
}
static Row& ToggleFn(int icon, const std::wstring& title, const std::wstring& sub, std::function<bool()> get, std::function<void(bool)> set) {
    Row& r = Add(RK_TOGGLE, icon, title, sub);
    r.getB = std::move(get);
    r.setB = [set](bool v) { set(v); Changed(); };
    return r;
}
static Row& Choice(int icon, const std::wstring& title, const std::wstring& sub, std::vector<std::wstring> opts, std::function<int()> get,
                   std::function<void(int)> set) {
    Row& r = Add(RK_CHOICE, icon, title, sub);
    r.opts = std::move(opts);
    r.getI = std::move(get);
    r.setI = [set](int i) { set(i); Changed(); };
    return r;
}
static Row& Buttons(int icon, const std::wstring& title, const std::wstring& sub, std::vector<Btn> btns) {
    Row& r = Add(RK_BUTTONS, icon, title, sub);
    r.btns = std::move(btns);
    return r;
}
static Row& Keycap(int icon, const std::wstring& title, const std::wstring& sub, int capId, std::vector<std::wstring> caps) {
    Row& r = Add(RK_KEYCAP, icon, title, sub);
    r.capId = capId;
    r.caps = std::move(caps);
    return r;
}
static Row& Info(const std::wstring& text) { return Add(RK_INFO, IC_NONE, L"", text); }
static Row& EditRow(int icon, const std::wstring& title, const std::wstring& sub, UINT id) {
    Row& r = Add(RK_EDIT, icon, title, sub);
    r.editId = id;
    return r;
}
static Row& Advanced(int page, const wchar_t* label = L"Advanced") {
    Row& r = Add(RK_ADV, IC_NONE, label);
    r.collapsed = (bool*)&g_adv[page];
    return r;
}
static bool IsRowCard(RowKind k) { return k != RK_SECTION && k != RK_ADV && k != RK_GAP; }

static std::vector<std::wstring> Opts(std::initializer_list<const wchar_t*> l) {
    std::vector<std::wstring> v;
    for (auto* s : l) v.push_back(s);
    return v;
}

// rebinding: the next key the hook sees goes to the shortcut being edited
static ULONGLONG g_capStarted = 0;
static void BeginCapture(int target) {
    g_capStarted = GetTickCount64();
    g_capTarget = target;
    g_capture = target;
    if (g_mainWnd) SetFocus(g_mainWnd);
}
static void EndCapture() {
    g_capTarget = 0;
    g_capture = 0;
}
static int* CapSlot(int target) {
    switch (target) {
    case 1: return &g_cfg.hotkeyVk;
    case 2: return &g_cfg.hotkey2Vk;
    case 3: return &g_cfg.terminalVk;
    case 4: return &g_cfg.pasteLastKey;
    case 5: return &g_cfg.meetingKey;
    case 6: return &g_cfg.annotateKey;
    }
    return nullptr;
}
static void ApplyCapturedKey(int vk) {
    int target = g_capTarget;
    EndCapture();
    if (vk == VK_ESCAPE || !target) return;
    int* slot = CapSlot(target);
    if (!slot) return;
    bool chord = target >= 4; // Ctrl+Alt plus a letter or digit
    if (chord && !((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))) {
        ShowToast(L"Pick a letter or a digit. These shortcuts are always Ctrl+Alt plus one key.");
        return;
    }
    *slot = vk;
    Changed();
}

// the layout pass: measures every row, draws the cards, registers hits. returns the content height
static int LayoutRows(int x0, int x1, int top, bool advOpen) {
    (void)advOpen;
    int y = top;
    bool firstBlock = true;
    int cardW = x1 - x0;
    size_t i = 0;
    int keyIdx = 0;
    while (i < g_rows.size()) {
        Row& r = g_rows[i];
        if (r.kind == RK_SECTION) {
            if (!firstBlock) y += U(18);
            int th = U(22);
            Tx(r.title, x0 + U(4), y, cardW / 2, th, g_fCapB, g_P.muted);
            if (!r.right.empty()) Tx(r.right, x0 + cardW / 2, y, cardW / 2 - U(4), th, g_fCap, g_P.muted, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            y += th + U(8);
            firstBlock = false;
            i++;
            continue;
        }
        if (r.kind == RK_GAP) { y += U(14); i++; continue; }
        if (r.kind == RK_ADV) {
            if (!firstBlock) y += U(10);
            RECT hr = RC(x0, y, x0 + U(170), y + U(34));
            bool hot = Hot(5000 + keyIdx), open = *r.collapsed;
            if (hot) RRFill(UB, UW, UH, hr.left, hr.top, hr.right, hr.bottom, U(10), Col(g_P.hover));
            DrawIcon(UB, UW, UH, open ? IC_CHEV_DOWN : IC_CHEV_RIGHT, (float)hr.left + Uf(16), (float)(hr.top + hr.bottom) / 2, Uf(16), Col(g_P.muted));
            Tx(r.title, hr.left + U(32), hr.top, U(130), hr.bottom - hr.top, g_fCapB, hot ? g_P.textHi : g_P.muted);
            if (g_focusKey == 5000 + keyIdx) FocusRing(hr, U(10));
            bool* col = r.collapsed;
            AddHit(hr, 5000 + keyIdx, HK_ADV, [col]() { *col = !*col; });
            A11y(5000 + keyIdx, std::wstring(r.title) + (open ? L", expanded" : L", collapsed"), UIA_ButtonControlTypeId);
            y += U(34) + U(8);
            firstBlock = false;
            keyIdx++;
            i++;
            // a closed Advanced section hides every row up to the next section heading
            if (!*r.collapsed)
                while (i < g_rows.size() && g_rows[i].kind != RK_SECTION) i++;
            continue;
        }
        // gather the rows of this card
        size_t j = i;
        std::vector<int> heights;
        int total = 0;
        while (j < g_rows.size() && IsRowCard(g_rows[j].kind)) {
            Row& q = g_rows[j];
            int rightW = 0;
            if (q.kind == RK_TOGGLE) rightW = U(44);
            else if (q.kind == RK_CHOICE) {
                int cur = q.getI ? q.getI() : 0;
                std::wstring v = cur >= 0 && cur < (int)q.opts.size() ? q.opts[cur] : L"";
                rightW = TextW(g_dc, v, g_fRow) + U(36);
            } else if (q.kind == RK_KEYCAP) {
                if (g_capTarget == q.capId) rightW = KeycapW(L"Press a key") ;
                else for (auto& c : q.caps) rightW += KeycapW(c) + U(6);
            } else if (q.kind == RK_BUTTONS) {
                for (auto& b : q.btns) rightW += ButtonW(b.label, b.icon) + U(8);
            } else if (q.kind == RK_EDIT) rightW = U(300);
            int h;
            int textLeft = U(56);
            if (q.kind == RK_INFO) h = TextH(g_dc, q.sub, g_fBody, cardW - U(40)) + U(28);
            else if (q.kind == RK_TRY) h = U(120);
            else {
                int avail = cardW - textLeft - U(20) - rightW - U(20);
                if (q.icon == IC_NONE) avail += U(36);
                int sh = q.sub.empty() ? 0 : TextH(g_dc, q.sub, g_fBody, std::max(U(120), avail));
                h = q.sub.empty() ? U(52) : std::max(U(64), U(14) * 2 + U(22) + U(2) + sh);
            }
            heights.push_back(h);
            total += h;
            j++;
        }
        int cy0 = y, cy1 = y + total;
        bool visible = cy1 > g_viewTop && cy0 < g_viewBot;
        if (visible) DrawCard(x0, cy0, x1, cy1);
        int ry = cy0;
        for (size_t k = i; k < j; k++) {
            Row& q = g_rows[k];
            int rh = heights[k - i];
            RECT rr = RC(x0, ry, x1, ry + rh);
            int key = 1000 + (int)(k % 400) * 8;
            {
                g_skipText = !(ry + rh > g_viewTop && ry < g_viewBot);
                int midY = ry + rh / 2;
                int textLeft = x0 + U(56);
                bool interactive = q.kind == RK_TOGGLE || q.kind == RK_CHOICE || q.kind == RK_KEYCAP;
                bool hot = Hot(key) && !q.disabled;
                if (hot && interactive)
                    RRFill(UB, UW, UH, x0 + U(6), ry + U(4), x1 - U(6), ry + rh - U(4), U(12), Col(g_P.hover));
                // separator between rows, inset to the text
                if (k + 1 < j) PxSpan(UB, UW, UH, ry + rh - 1, x0 + U(20), x1 - U(20), Col(g_P.divider), 1.0f);
                if (q.kind == RK_INFO) {
                    Tx(q.sub, x0 + U(20), ry + U(14), cardW - U(40), rh - U(20), g_fBody, g_P.muted, DT_LEFT | DT_TOP | DT_WORDBREAK);
                } else if (q.kind == RK_TRY) {
                    // type here, see what gets pasted
                    int fx0 = x0 + U(20), fx1 = x0 + cardW / 2 - U(20), fy0 = ry + U(42), fy1 = fy0 + U(48);
                    DrawIcon(UB, UW, UH, IC_ARROW, (float)(x0 + cardW / 2), (float)midY, Uf(20), Col(g_P.accent));
                    RECT fr = RC(fx0, fy0, fx1, fy1);
                    bool foc = GetFocus() == EditOf(IDC_ED_TRY);
                    DrawField(fr, foc);
                    PlaceEdit(IDC_ED_TRY, fx0 + U(14), fy0 + U(13), fx1 - fx0 - U(28), U(22));
                    Tx(L"What you say", fx0 + U(2), ry + U(16), U(200), U(20), g_fCapB, g_P.muted);
                    Tx(L"What lily pastes", x0 + cardW / 2 + U(28), ry + U(16), U(220), U(20), g_fCapB, g_P.muted);
                    Tx(g_tryResult.empty() ? L"Nothing yet" : g_tryResult, x0 + cardW / 2 + U(28), fy0, cardW / 2 - U(48), fy1 - fy0 + U(8), g_fBody,
                       g_tryResult.empty() ? g_P.faint : g_P.textHi, DT_LEFT | DT_VCENTER | DT_WORDBREAK | DT_END_ELLIPSIS);
                } else {
                    if (q.statusOk >= 0) DrawStatusDot(x0 + U(30), midY, q.statusOk == 1);
                    else if (q.icon != IC_NONE)
                        DrawIcon(UB, UW, UH, q.icon, (float)x0 + Uf(30), (float)midY, Uf(20), Col(hot && interactive ? g_P.textHi : g_P.muted));
                    else textLeft = x0 + U(20);
                    // right hand control
                    int rx = x1 - U(20), rightEdge = rx;
                    if (q.kind == RK_TOGGLE) {
                        bool on = q.getB();
                        float& a = g_anim[key];
                        float tgt = on ? 1.0f : 0.0f;
                        a += (tgt - a) * 0.4f;
                        if (fabsf(a - tgt) < 0.02f || g_reduceMotion) a = tgt;
                        DrawToggle(rx, midY, a, hot, key);
                        rightEdge = rx - U(44);
                    } else if (q.kind == RK_CHOICE) {
                        int cur = q.getI ? q.getI() : 0;
                        std::wstring v = cur >= 0 && cur < (int)q.opts.size() ? q.opts[cur] : L"";
                        int vw = TextW(g_dc, v, g_fRow);
                        DrawChevron(rx, midY, hot);
                        Tx(v, rx - U(22) - vw - U(4), ry, vw + U(8), rh, g_fRow, g_P.textHi, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                        rightEdge = rx - U(22) - vw;
                    } else if (q.kind == RK_KEYCAP) {
                        if (g_capTarget == q.capId) {
                            DrawKeycap(rx, midY, L"Press a key", true);
                            rightEdge = rx - KeycapW(L"Press a key");
                        } else {
                            int cx = rx;
                            for (size_t c = q.caps.size(); c-- > 0;) {
                                bool last = c + 1 == q.caps.size();
                                DrawKeycap(cx, midY, q.caps[c], false);
                                (void)last;
                                cx -= KeycapW(q.caps[c]) + U(6);
                            }
                            rightEdge = cx;
                        }
                    } else if (q.kind == RK_BUTTONS) {
                        int bx = rx;
                        for (size_t b = q.btns.size(); b-- > 0;) {
                            int bw = ButtonW(q.btns[b].label, q.btns[b].icon);
                            RECT br = RC(bx - bw, midY - U(18), bx, midY + U(18));
                            DrawButton(br, q.btns[b].label, q.btns[b].variant, key + 1 + (int)b, q.btns[b].fn, q.btns[b].icon);
                            bx -= bw + U(8);
                        }
                        rightEdge = bx;
                    } else if (q.kind == RK_EDIT) {
                        int ew = U(300), eh = U(36);
                        RECT fr = RC(rx - ew, midY - eh / 2, rx, midY + eh / 2);
                        HWND e = EditOf(q.editId);
                        DrawField(fr, e && GetFocus() == e);
                        PlaceEdit(q.editId, fr.left + U(12), fr.top + U(8), ew - U(24), eh - U(16));
                        rightEdge = fr.left;
                    }
                    // title and help text
                    int tw = std::max(U(80), rightEdge - textLeft - U(16));
                    if (q.sub.empty()) {
                        Tx(q.title, textLeft, ry, tw, rh, g_fRow, q.disabled ? g_P.faint : g_P.textHi);
                    } else {
                        int sh = TextH(g_dc, q.sub, g_fBody, tw);
                        int blockH = U(22) + U(2) + sh;
                        int ty = ry + (rh - blockH) / 2;
                        Tx(q.title, textLeft, ty, tw, U(22), g_fRow, q.disabled ? g_P.faint : g_P.textHi);
                        Tx(q.sub, textLeft, ty + U(24), tw, sh, g_fBody, g_P.muted, DT_LEFT | DT_TOP | DT_WORDBREAK);
                    }
                    if (interactive && g_focusKey == key) FocusRing(RC(x0 + U(6), ry + U(4), x1 - U(6), ry + rh - U(4)), U(12));
                    if (!q.disabled) {
                        if (q.kind == RK_TOGGLE) {
                            auto gB = q.getB;
                            auto sB = q.setB;
                            AddHit(rr, key, HK_ROW, [gB, sB]() { sB(!gB()); });
                            A11y(key, q.title, UIA_CheckBoxControlTypeId, q.getB() ? 1 : 0, q.sub);
                        } else if (q.kind == RK_CHOICE) {
                            RECT anchor = RC(x1 - U(20) - U(260), ry, x1 - U(14), ry + rh);
                            auto gI = q.getI;
                            auto sI = q.setI;
                            auto opts = q.opts;
                            AddHit(rr, key, HK_ROW, [gI, sI, opts, anchor]() { OpenPopup(anchor, opts, gI ? gI() : 0, sI); });
                            {
                                int cur = q.getI ? q.getI() : 0;
                                A11y(key, q.title + L", " + (cur >= 0 && cur < (int)q.opts.size() ? q.opts[cur] : std::wstring()), UIA_ButtonControlTypeId, -1, q.sub);
                            }
                        } else if (q.kind == RK_KEYCAP) {
                            int cap = q.capId;
                            AddHit(rr, key, HK_ROW, [cap]() { if (g_capTarget == cap) EndCapture(); else BeginCapture(cap); });
                            {
                                std::wstring keys;
                                for (auto& c : q.caps) keys += (keys.empty() ? L"" : L" ") + c;
                                A11y(key, q.title + L", " + (g_capTarget == q.capId ? std::wstring(L"press a key") : keys), UIA_ButtonControlTypeId, -1, q.sub);
                            }
                        }
                    }
                }
            }
            ry += rh;
        }
        g_skipText = false;
        y = cy1 + U(12);
        firstBlock = false;
        i = j;
        keyIdx++;
    }
    g_skipText = false;
    return y - top;
}

// the dropdown, drawn last so it sits over everything
static void DrawPopup() {
    if (!g_pop.open) return;
    int itemH = U(38), pad = U(6);
    int vis = std::min((int)g_pop.items.size(), 9);
    int widest = 0;
    for (auto& s : g_pop.items) widest = std::max(widest, TextW(g_dc, s, g_fRow));
    int w = std::max(U(200), widest + U(64)), h = vis * itemH + pad * 2;
    int x1 = std::min((int)g_pop.anchor.right, UW - U(12)), x0 = x1 - w;
    int y0 = g_pop.anchor.bottom - U(6);
    if (y0 + h > UH - U(12)) y0 = std::max(U(12), (int)g_pop.anchor.top - h + U(6));
    int y1 = y0 + h;
    g_clipL = 0; g_clipR = 1 << 20; g_clipT = 0; g_clipB = 1 << 20;
    DrawCard(x0, y0, x1, y1);
    RECT body = RC(x0, y0, x1, y1);
    AddHit(RC(0, 0, UW, UH), 9000, HK_SCRIM, []() { ClosePopup(); }, false);
    for (int i = 0; i < vis; i++) {
        int idx = g_pop.scroll + i;
        if (idx >= (int)g_pop.items.size()) break;
        RECT ir = RC(x0 + pad, y0 + pad + i * itemH, x1 - pad, y0 + pad + (i + 1) * itemH);
        int key = 9100 + idx;
        bool hot = g_pop.hot == idx || Hot(key);
        bool sel = idx == g_pop.sel;
        if (hot) RRFill(UB, UW, UH, ir.left, ir.top, ir.right, ir.bottom, U(10), Col(g_P.hover));
        if (sel) DrawIcon(UB, UW, UH, IC_CHECK, (float)ir.right - Uf(22), (float)(ir.top + ir.bottom) / 2, Uf(16), Col(g_P.accent));
        Tx(g_pop.items[idx], ir.left + U(12), ir.top, ir.right - ir.left - U(48), ir.bottom - ir.top, g_fRow, sel ? g_P.textHi : g_P.text,
           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, false);
        auto pick = g_pop.pick;
        AddHit(ir, key, HK_POP, [pick, idx]() { ClosePopup(); if (pick) pick(idx); });
        A11y(key, g_pop.items[idx], UIA_ListItemControlTypeId, sel ? 1 : 0);
    }
    if ((int)g_pop.items.size() > vis) {
        float frac = (float)vis / g_pop.items.size();
        int trackH = h - pad * 2, thumbH = std::max(U(24), (int)(trackH * frac));
        int ty = y0 + pad + (int)((trackH - thumbH) * ((float)g_pop.scroll / (g_pop.items.size() - vis)));
        RRFill(UB, UW, UH, x1 - U(8), ty, x1 - U(4), ty + thumbH, U(2), Col(g_P.border2));
    }
    (void)body;
}
static void DrawToast() {
    if (!g_toast.live) return;
    g_clipL = 0; g_clipR = 1 << 20; g_clipT = 0; g_clipB = 1 << 20;
    int tw = TextW(g_dc, g_toast.msg, g_fRow), aw = g_toast.label.empty() ? 0 : TextW(g_dc, g_toast.label, g_fRow) + U(28);
    int w = std::min(UW - U(300), tw + aw + U(56)), h = U(48);
    int x0 = U(244) + U(36), y0 = UH - U(28) - h; // bottom left of the page, clear of the buttons on the right
    RRShadow(UB, UW, UH, x0, y0, x0 + w, y0 + h, U(14), Col(g_P.shadow), g_P.dark ? 0.45f : 0.30f, U(14), U(4));
    RRFill(UB, UW, UH, x0, y0, x0 + w, y0 + h, U(14), Col(g_P.dark ? RGB(244, 228, 236) : RGB(66, 30, 52)));
    COLORREF ink = g_P.dark ? RGB(40, 20, 34) : RGB(255, 244, 249);
    Tx(g_toast.msg, x0 + U(20), y0, w - aw - U(40), h, g_fRow, ink, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, false);
    if (!g_toast.label.empty()) {
        RECT ar = RC(x0 + w - aw - U(6), y0 + U(7), x0 + w - U(6), y0 + h - U(7));
        bool hot = Hot(9500);
        if (hot) RRFill(UB, UW, UH, ar.left, ar.top, ar.right, ar.bottom, U(9), Col(g_P.dark ? RGB(232, 206, 220) : RGB(96, 52, 78)));
        Tx(g_toast.label, ar.left, ar.top, ar.right - ar.left, ar.bottom - ar.top, g_fRow, g_P.dark ? RGB(150, 50, 100) : RGB(255, 190, 214),
           DT_CENTER | DT_VCENTER | DT_SINGLELINE, false);
        auto act = g_toast.action;
        AddHit(ar, 9500, HK_LINK, [act]() { g_toast.live = false; g_toast.expire = nullptr; if (act) act(); });
        A11y(9500, g_toast.label + L", " + g_toast.msg, UIA_ButtonControlTypeId);
    }
}
