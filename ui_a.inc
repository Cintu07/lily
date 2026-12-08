// ui_a.inc: settings window state, the settings file, fonts, anti aliased shapes and the icon set.
// included from main.cpp after the drawing kit, which provides the Rgb type and the
// Bg* drawing primitives this file builds on.

// ---- state ---------------------------------------------------------------------------------
static HWND g_mainWnd = nullptr;
static int g_uiPage = 0;
enum { PG_GENERAL, PG_OUTPUT, PG_HISTORY, PG_MEETINGS, PG_ANNOTATE, PG_ENGINES, PG_LABS, PG_WELCOME, PG_COUNT };
static const int kNavPages = 7;
static inline int U(int v) { return (int)lroundf(v * g_ui); }
static inline float Uf(float v) { return v * g_ui; }

enum UiEdit : UINT { IDC_ED_HIST = 4201, IDC_ED_LABS, IDC_ED_SCRIPT, IDC_ED_PORT, IDC_ED_TRY, IDC_ED_SUMMARY, IDC_ED_COUNT };

// ---- helpers kept from the old window --------------------------------------------------------
static void SetStartWithWindows(bool on) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t exe[MAX_PATH];
        DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring val = L"\"" + std::wstring(exe, n) + L"\"";
        RegSetValueExW(key, L"lily", 0, REG_SZ, (const BYTE*)val.c_str(), (DWORD)((val.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, L"lily");
    }
    RegCloseKey(key);
}
static std::vector<std::wstring> g_modelNames; // folders under models\ that hold a usable model
static void ScanModels() {
    g_modelNames.clear();
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((g_cfg.exeDir + L"\\models\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        if (FindModelFiles(g_cfg.exeDir + L"\\models\\" + n).ok) g_modelNames.push_back(n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(g_modelNames.begin(), g_modelNames.end());
}
struct LangOpt { const wchar_t* label; const char* code; };
static const LangOpt kLangOpts[] = {
    {L"Auto (system default)", ""}, {L"English (US)", "en-US"}, {L"English (UK)", "en-GB"},
    {L"Spanish", "es-ES"}, {L"French", "fr-FR"}, {L"German", "de-DE"}, {L"Italian", "it-IT"},
    {L"Portuguese", "pt-BR"}, {L"Russian", "ru-RU"}, {L"Arabic", "ar-SA"}, {L"Hindi", "hi-IN"},
    {L"Japanese", "ja-JP"}, {L"Korean", "ko-KR"}, {L"Chinese", "zh-CN"}, {L"Dutch", "nl-NL"},
    {L"Swedish", "sv-SE"}, {L"Polish", "pl-PL"}, {L"Turkish", "tr-TR"}, {L"Ukrainian", "uk-UA"},
    {L"Vietnamese", "vi-VN"}, {L"Thai", "th-TH"}, {L"Indonesian", "id-ID"}, {L"Hebrew", "he-IL"},
    {L"Greek", "el-GR"}, {L"Czech", "cs-CZ"}, {L"Danish", "da-DK"}, {L"Finnish", "fi-FI"},
    {L"Norwegian", "nb-NO"}, {L"Hungarian", "hu-HU"}, {L"Romanian", "ro-RO"},
};
static const int kLangCount = (int)(sizeof(kLangOpts) / sizeof(kLangOpts[0]));
static const char* kGrammarCodes[] = {"raw", "basic", "polished"};

static void SaveConfigToFile() {
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_cfg.configPath.c_str(), L"w") != 0 || !f) return;
    auto B = [&](const char* k, bool v) { fprintf(f, "%s=%d\n", k, v ? 1 : 0); };
    auto I = [&](const char* k, int v) { fprintf(f, "%s=%d\n", k, v); };
    auto S = [&](const char* k, const std::string& v) { fprintf(f, "%s=%s\n", k, v.c_str()); };
    auto W = [&](const char* k, const std::wstring& v) { if (!v.empty()) fprintf(f, "%s=%s\n", k, Narrow(v).c_str()); };
    auto K = [&](const char* k, int vk) { if (vk) fprintf(f, "%s=%s\n", k, Narrow(VkToken(vk)).c_str()); };
    fprintf(f, "; lily settings. changed from the settings window, or by hand while lily is closed.\n");
    K("hotkey", g_cfg.hotkeyVk);
    S("mode", g_cfg.shortcutMode);
    K("hotkey2", g_cfg.hotkey2Vk);
    K("terminal_hotkey", g_cfg.terminalVk);
    K("paste_last_key", g_cfg.pasteLastKey);
    K("meeting_key", g_cfg.meetingKey);
    K("annotate_key", g_cfg.annotateKey);
    S("engine", g_cfg.neuralEngine ? "neural" : "sapi");
    S("language", g_cfg.language);
    S("neural_language", g_cfg.neuralLanguage);
    S("neural_model", g_cfg.neuralModel);
    I("neural_threads", g_cfg.neuralThreads);
    I("idle_unload_min", g_cfg.idleUnloadMin);
    W("microphone", g_cfg.micName);
    B("keep_mic_warm", g_cfg.keepMicWarm);
    B("avoid_bluetooth", g_cfg.avoidBluetooth);
    S("sounds", g_cfg.soundMode);
    I("sound_volume", g_cfg.soundVolume);
    B("mute_media", g_cfg.muteMedia);
    B("restore_clipboard", g_cfg.restoreClip);
    B("append_space", g_cfg.appendSpace);
    B("terminal_paste", g_cfg.terminalPaste);
    I("settle_ms", g_cfg.settleMs);
    B("spoken_punctuation", g_cfg.spokenPunct);
    B("remove_fillers", g_cfg.removeFillers);
    B("fix_corrections", g_cfg.fixCorrections);
    B("spoken_numbers", g_cfg.spokenNumbers);
    B("smart_capitalize", g_cfg.smartCaps);
    B("dictate_raw", g_cfg.rawDictation);
    S("grammar", g_cfg.grammar);
    W("script", g_cfg.scriptCmd);
    B("api_enabled", g_cfg.apiEnabled);
    I("api_port", g_cfg.apiPort);
    S("pill_position", g_cfg.pillPosition);
    S("theme", g_cfg.theme);
    B("start_with_windows", g_cfg.startWithWindows);
    I("history_days", g_cfg.historyDays);
    B("meetings", g_cfg.meetingsEnabled);
    B("speaker_names", g_cfg.speakerNames);
    B("live_chapters", g_cfg.liveChapters);
    B("meeting_indicator", g_cfg.meetingIndicator);
    B("keep_meeting_audio", g_cfg.keepMeetingAudio);
    B("descriptive_names", g_cfg.descriptiveNames);
    B("separate_notes", g_cfg.separateNotes);
    S("calls", g_cfg.callMode);
    W("summary_cmd", g_cfg.summaryCmd);
    I("meeting_days", g_cfg.meetingDays);
    if (g_cfg.meetingsDir != g_cfg.exeDir + L"\\meetings") W("meetings_dir", g_cfg.meetingsDir);
    B("annotate", g_cfg.annotateEnabled);
    I("annotate_days", g_cfg.annotateDays);
    B("lab_second", g_cfg.labSecond);
    B("lab_terminal", g_cfg.labTerminal);
    B("lab_enter", g_cfg.labEnter);
    B("lab_copy", g_cfg.labCopy);
    B("lab_drop", g_cfg.labDrop);
    B("lab_summary", g_cfg.labSummary);
    B("onboarded", g_cfg.onboarded);
    W("ffmpeg_path", g_cfg.ffmpegPath);
    fclose(f);
}

// ---- fonts ---------------------------------------------------------------------------------
static HFONT g_fTitle, g_fBrand, g_fRow, g_fBody, g_fCap, g_fCapB, g_fHero;
static bool FontExists(const wchar_t* face) {
    LOGFONTW lf{};
    wcscpy_s(lf.lfFaceName, face);
    lf.lfCharSet = DEFAULT_CHARSET;
    bool found = false;
    HDC dc = GetDC(nullptr);
    EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) -> int { *(bool*)p = true; return 0; },
                        (LPARAM)&found, 0);
    ReleaseDC(nullptr, dc);
    return found;
}
static HFONT MakeFont(int px, int weight, const wchar_t* face) {
    return CreateFontW(-(int)lroundf(px * g_ui), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}
// everything is drawn at this fraction of the size the display scale alone would give, which is what makes the window
// calm instead of chunky. type scale in logical pixels before that: 14 caption, 15 body, 16 row title, 22 brand, 26 page title, 32 hero
static const float kDensity = 0.85f;
static void MakeFonts() {
    for (HFONT* f : {&g_fTitle, &g_fBrand, &g_fRow, &g_fBody, &g_fCap, &g_fCapB, &g_fHero})
        if (*f) { DeleteObject(*f); *f = nullptr; }
    const wchar_t* text = FontExists(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
    const wchar_t* disp = FontExists(L"Segoe UI Variable Display") ? L"Segoe UI Variable Display" : L"Segoe UI";
    g_fTitle = MakeFont(26, FW_SEMIBOLD, disp);
    g_fBrand = MakeFont(22, FW_SEMIBOLD, disp);
    g_fHero = MakeFont(32, FW_SEMIBOLD, disp);
    g_fRow = MakeFont(16, FW_SEMIBOLD, text);
    g_fBody = MakeFont(15, FW_NORMAL, text);
    g_fCap = MakeFont(14, FW_NORMAL, text);
    g_fCapB = MakeFont(14, FW_SEMIBOLD, text);
}

// ---- anti aliased shapes ---------------------------------------------------------------------
static inline Rgb Col(COLORREF c) { return ToRgb(c); }
static inline Rgb MixRgb(COLORREF a, COLORREF b, float k) { return LerpRgb(ToRgb(a), ToRgb(b), k); }
static void PxSpan(uint32_t* buf, int w, int h, int y, int xa, int xb, Rgb c, float a) {
    if (y < g_clipT || y >= g_clipB || y < 0 || y >= h) return;
    xa = std::max(xa, std::max(0, g_clipL));
    xb = std::min(xb, std::min(w, g_clipR));
    if (xa >= xb) return;
    uint32_t* row = buf + (size_t)y * w;
    if (a >= 0.999f) {
        uint32_t v = ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | (uint32_t)c.b;
        for (int x = xa; x < xb; x++) row[x] = v;
        return;
    }
    int ia = (int)(a * 256.0f), ja = 256 - ia;
    for (int x = xa; x < xb; x++) {
        uint32_t d = row[x];
        uint32_t dr = (((d >> 16) & 255) * ja + (uint32_t)c.r * ia) >> 8;
        uint32_t dg = (((d >> 8) & 255) * ja + (uint32_t)c.g * ia) >> 8;
        uint32_t db = ((d & 255) * ja + (uint32_t)c.b * ia) >> 8;
        row[x] = (dr << 16) | (dg << 8) | db;
    }
}
// rounded rectangle, filled. the straight parts are spans, only the four corners are anti aliased
static void RRFill(uint32_t* b, int w, int h, int X0, int Y0, int X1, int Y1, int r, Rgb c, float a = 1.0f) {
    if (X1 <= X0 || Y1 <= Y0 || a <= 0.001f) return;
    r = std::max(0, std::min(r, std::min((X1 - X0) / 2, (Y1 - Y0) / 2)));
    int ya = std::max(Y0, std::max(0, g_clipT)), yb = std::min(Y1, std::min(h, g_clipB));
    for (int y = ya; y < yb; y++) {
        bool top = y < Y0 + r, bot = y >= Y1 - r;
        if (!top && !bot) { PxSpan(b, w, h, y, X0, X1, c, a); continue; }
        PxSpan(b, w, h, y, X0 + r, X1 - r, c, a);
        float dyc = top ? (float)(Y0 + r) - (y + 0.5f) : (y + 0.5f) - (float)(Y1 - r);
        for (int x = 0; x < r; x++) {
            float dxc = (float)r - (x + 0.5f);
            float cov = Clamp01(0.5f - (sqrtf(dxc * dxc + dyc * dyc) - (float)r));
            if (cov <= 0) continue;
            PxBlend(b, w, h, X0 + x, y, c, cov * a);
            PxBlend(b, w, h, X1 - 1 - x, y, c, cov * a);
        }
    }
}
static inline float SdRR(float px, float py, float cx, float cy, float hx, float hy, float r) {
    float qx = fabsf(px - cx) - (hx - r), qy = fabsf(py - cy) - (hy - r);
    return sqrtf(std::max(qx, 0.0f) * std::max(qx, 0.0f) + std::max(qy, 0.0f) * std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - r;
}
// an outline that sits inside the rectangle
static void RRRing(uint32_t* b, int w, int h, int X0, int Y0, int X1, int Y1, int r, float thick, Rgb c, float a = 1.0f) {
    if (X1 <= X0 || Y1 <= Y0 || a <= 0.001f) return;
    r = std::max(0, std::min(r, std::min((X1 - X0) / 2, (Y1 - Y0) / 2)));
    float cx = (X0 + X1) / 2.0f, cy = (Y0 + Y1) / 2.0f, hx = (X1 - X0) / 2.0f, hy = (Y1 - Y0) / 2.0f;
    int tt = (int)ceilf(thick) + 1;
    int ya = std::max(Y0, std::max(0, g_clipT)), yb = std::min(Y1, std::min(h, g_clipB));
    for (int y = ya; y < yb; y++) {
        bool band = y < Y0 + r || y >= Y1 - r || y < Y0 + tt || y >= Y1 - tt;
        int xs[2][2] = {{X0, X1}, {0, 0}};
        int segs = 1;
        if (!band) { xs[0][0] = X0; xs[0][1] = X0 + tt; xs[1][0] = X1 - tt; xs[1][1] = X1; segs = 2; }
        for (int s = 0; s < segs; s++)
            for (int x = std::max(xs[s][0], std::max(0, g_clipL)); x < std::min(xs[s][1], std::min(w, g_clipR)); x++) {
                float sd = SdRR(x + 0.5f, y + 0.5f, cx, cy, hx, hy, (float)r);
                float cov = Clamp01(0.5f - sd) * Clamp01(0.5f + sd + thick);
                if (cov > 0) PxBlend(b, w, h, x, y, c, cov * a);
            }
    }
}
// a soft shadow that only paints outside the shape, fading over `spread` pixels. the falloff is measured from a copy
// of the shape pushed down by dy, which is what makes it read as light from above
static void RRShadow(uint32_t* b, int w, int h, int X0, int Y0, int X1, int Y1, int r, Rgb c, float peak, int spread, int dy) {
    r = std::max(0, std::min(r, std::min((X1 - X0) / 2, (Y1 - Y0) / 2)));
    float cx = (X0 + X1) / 2.0f, cy = (Y0 + Y1) / 2.0f, hx = (X1 - X0) / 2.0f, hy = (Y1 - Y0) / 2.0f;
    auto px = [&](int x, int y) {
        float sd0 = SdRR(x + 0.5f, y + 0.5f, cx, cy, hx, hy, (float)r);
        if (sd0 <= -0.5f) return;
        float sd = SdRR(x + 0.5f, y + 0.5f, cx, cy + dy, hx, hy, (float)r);
        if (sd >= spread) return;
        float k = 1.0f - std::max(0.0f, sd) / (float)spread;
        PxBlend(b, w, h, x, y, c, peak * k * k * Clamp01(sd0 + 0.5f));
    };
    int ya = std::max(Y0 - spread, std::max(0, g_clipT)), yb = std::min(Y1 + spread + dy, std::min(h, g_clipB));
    for (int y = ya; y < yb; y++) {
        int xs[2][2];
        if (y >= Y0 + r && y < Y1 - r) { xs[0][0] = X0 - spread; xs[0][1] = X0; xs[1][0] = X1; xs[1][1] = X1 + spread; }
        else if (y >= Y0 && y < Y1) { xs[0][0] = X0 - spread; xs[0][1] = X0 + r; xs[1][0] = X1 - r; xs[1][1] = X1 + spread; }
        else { xs[0][0] = X0 - spread; xs[0][1] = X1 + spread; xs[1][0] = xs[1][1] = 0; }
        for (int sg = 0; sg < 2; sg++)
            for (int x = std::max(xs[sg][0], 0); x < std::min(xs[sg][1], w); x++) px(x, y);
    }
}
static void StrokeCircle(uint32_t* b, int w, int h, float cx, float cy, float r, float thick, Rgb c, float a = 1.0f) {
    int xa, ya, xb, yb;
    BgBox(w, h, cx - r - thick - 1, cy - r - thick - 1, cx + r + thick + 1, cy + r + thick + 1, xa, ya, xb, yb);
    for (int y = ya; y <= yb; y++)
        for (int x = xa; x <= xb; x++) {
            float d = fabsf(sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy)) - r) - thick / 2.0f;
            PxBlend(b, w, h, x, y, c, Clamp01(0.5f - d) * a);
        }
}

// ---- icons -------------------------------------------------------------------------------------
// every icon lives on a 24 unit grid and is made of the same few strokes, so the set shares one weight
enum Ico {
    IC_SLIDERS, IC_LIST, IC_CLOCK, IC_PEOPLE, IC_FRAME, IC_CHIP, IC_FLASK, IC_KEYBOARD, IC_PRESS, IC_LANG, IC_WAVE, IC_BOOK, IC_MIC,
    IC_BOLT, IC_POWER, IC_HEADSET, IC_SPEAKER, IC_WINDOW, IC_PLAY, IC_GLOBE, IC_REFRESH, IC_SEARCH, IC_FOLDER, IC_PENCIL, IC_SPARK,
    IC_DOC, IC_CHECK, IC_TRASH, IC_COPY, IC_CAMERA, IC_TERMINAL, IC_WAND, IC_PALETTE, IC_PLUG, IC_DOWNLOAD, IC_TIMER, IC_LOCK,
    IC_INFO, IC_EXTERNAL, IC_CHEV_DOWN, IC_CHEV_RIGHT, IC_X, IC_ARROW, IC_DOT, IC_NONE
};
static void DrawIcon(uint32_t* buf, int w, int h, int id, float cx, float cy, float size, Rgb col, float alpha = 1.0f) {
    const float k = size / 24.0f;
    const float sw = std::max(1.5f, 1.75f * k);
    auto P = [&](float u) { return cx + (u - 12.0f) * k; };
    auto Q = [&](float v) { return cy + (v - 12.0f) * k; };
    auto L = [&](float u0, float v0, float u1, float v1) { BgCapsule(buf, w, h, P(u0), Q(v0), sw / 2, P(u1), Q(v1), sw / 2, col); };
    auto Ci = [&](float u, float v, float r) { StrokeCircle(buf, w, h, P(u), Q(v), r * k, sw, col, alpha); };
    auto Do = [&](float u, float v, float r) { BgDisc(buf, w, h, P(u), Q(v), r * k, 1.0f, col, alpha); };
    auto Rr = [&](float u, float v, float wu, float hu, float ru) {
        RRRing(buf, w, h, (int)lroundf(P(u)), (int)lroundf(Q(v)), (int)lroundf(P(u + wu)), (int)lroundf(Q(v + hu)), (int)lroundf(ru * k), sw, col, alpha);
    };
    auto Ar = [&](float u, float v, float r, float a0, float a1) {
        float prevx = 0, prevy = 0;
        bool have = false;
        for (float a = a0; a <= a1 + 0.01f; a += 12.0f) {
            float rad = a * 3.14159265f / 180.0f;
            float x = u + r * cosf(rad), y = v + r * sinf(rad);
            if (have) L(prevx, prevy, x, y);
            prevx = x; prevy = y; have = true;
        }
    };
    (void)alpha;
    switch (id) {
    case IC_SLIDERS:
        L(3, 7, 5.6, 7); L(10.4, 7, 21, 7); Ci(8, 7, 2.4);
        L(3, 12, 13.6, 12); L(18.4, 12, 21, 12); Ci(16, 12, 2.4);
        L(3, 17, 7.6, 17); L(12.4, 17, 21, 17); Ci(10, 17, 2.4);
        break;
    case IC_LIST:
        Do(4.5, 7, 1.3); Do(4.5, 12, 1.3); Do(4.5, 17, 1.3);
        L(9, 7, 21, 7); L(9, 12, 21, 12); L(9, 17, 17, 17);
        break;
    case IC_CLOCK: Ci(12, 12, 9); L(12, 7, 12, 12); L(12, 12, 15.5, 14); break;
    case IC_PEOPLE:
        Ci(9, 8.5, 3.2); Ar(9, 20, 6, 180, 360);
        Ci(17.2, 9.5, 2.5); Ar(17.2, 20, 4.2, 200, 340);
        break;
    case IC_FRAME:
        L(3.5, 9, 3.5, 3.5); L(3.5, 3.5, 9, 3.5); L(15, 3.5, 20.5, 3.5); L(20.5, 3.5, 20.5, 9);
        L(3.5, 15, 3.5, 20.5); L(3.5, 20.5, 9, 20.5); L(15, 20.5, 20.5, 20.5); L(20.5, 20.5, 20.5, 15);
        Do(12, 12, 2.2);
        break;
    case IC_CHIP:
        Rr(7, 7, 10, 10, 2);
        for (float v : {10.0f, 14.0f}) { L(v, 3, v, 7); L(v, 17, v, 21); L(3, v, 7, v); L(17, v, 21, v); }
        break;
    case IC_FLASK:
        L(9, 3, 15, 3); L(10, 3, 10, 9); L(14, 3, 14, 9); L(10, 9, 4.6, 18.4); L(14, 9, 19.4, 18.4);
        L(4.6, 18.4, 5.6, 20); L(19.4, 18.4, 18.4, 20); L(5.6, 20, 18.4, 20);
        Do(11, 15.5, 1.1); Do(14.5, 17, 0.9);
        break;
    case IC_KEYBOARD:
        Rr(2.5, 6.5, 19, 11, 2.5);
        for (float u : {6.5f, 10.5f, 14.5f, 18.0f}) Do(u, 10.2, 0.9);
        L(8, 14.2, 16, 14.2);
        break;
    case IC_PRESS: Do(12, 12, 2); Ci(12, 12, 5.8); Ci(12, 12, 9.5); break;
    case IC_LANG:
        L(3.5, 19, 7.5, 6.5); L(7.5, 6.5, 11.5, 19); L(5, 14.6, 10, 14.6);
        L(14, 8, 21, 8); L(17.5, 5.5, 17.5, 8); L(15, 18.5, 19.5, 11.5); L(20, 18.5, 15.5, 11.5);
        break;
    case IC_WAVE: L(4, 10, 4, 14); L(8, 6, 8, 18); L(12, 3, 12, 21); L(16, 7, 16, 17); L(20, 10, 20, 14); break;
    case IC_BOOK: Rr(5, 3.5, 14, 17, 2.2); L(9, 3.5, 9, 20.5); L(12, 8, 16, 8); L(12, 11.5, 16, 11.5); break;
    case IC_MIC: Rr(9, 3, 6, 11.5, 3); Ar(12, 11, 6.5, 0, 180); L(12, 17.5, 12, 21); L(8.5, 21, 15.5, 21); break;
    case IC_BOLT: L(13, 3, 6, 13.5); L(6, 13.5, 11.5, 13.5); L(11.5, 13.5, 10.5, 21); L(10.5, 21, 18, 10); L(18, 10, 12.5, 10); L(12.5, 10, 13, 3); break;
    case IC_POWER: Ar(12, 12.5, 7.5, 305, 595); L(12, 3, 12, 11); break;
    case IC_HEADSET: Ar(12, 13, 7.8, 180, 360); Rr(3.6, 12.5, 3.6, 6.5, 1.6); Rr(16.8, 12.5, 3.6, 6.5, 1.6); break;
    case IC_SPEAKER:
        Rr(3, 9.5, 4, 5, 1); L(7, 9.5, 12, 5.5); L(12, 5.5, 12, 18.5); L(12, 18.5, 7, 14.5);
        Ar(13.5, 12, 4, -50, 50); Ar(13.5, 12, 7.8, -50, 50);
        break;
    case IC_WINDOW: Rr(3, 5, 18, 14, 3); L(3, 9.5, 21, 9.5); Do(6.4, 7.3, 0.7); break;
    case IC_PLAY: L(8, 5, 8, 19); L(8, 5, 19, 12); L(19, 12, 8, 19); break;
    case IC_GLOBE:
        Ci(12, 12, 9); L(3, 12, 21, 12);
        for (float a = 0; a < 360; a += 12) {
            float r0 = a * 3.14159265f / 180.0f, r1 = (a + 12) * 3.14159265f / 180.0f;
            L(12 + 4.2f * cosf(r0), 12 + 9 * sinf(r0), 12 + 4.2f * cosf(r1), 12 + 9 * sinf(r1));
        }
        break;
    case IC_REFRESH: Ar(12, 12, 7.5, 30, 320); L(19, 4.5, 19, 9.5); L(19, 9.5, 14, 9.5); break;
    case IC_SEARCH: Ci(10.5, 10.5, 6.5); L(15.4, 15.4, 20.5, 20.5); break;
    case IC_FOLDER:
        L(3, 6.5, 3, 19); L(3, 19, 21, 19); L(21, 19, 21, 9.5); L(21, 9.5, 11.5, 9.5); L(11.5, 9.5, 9.5, 6.5); L(9.5, 6.5, 3, 6.5);
        break;
    case IC_PENCIL: L(16, 4, 20, 8); L(5, 15, 16, 4); L(5, 15, 9, 19); L(9, 19, 20, 8); L(3.5, 20.5, 5, 15); L(3.5, 20.5, 9, 19); break;
    case IC_SPARK:
        L(12, 3, 14, 10); L(14, 10, 21, 12); L(21, 12, 14, 14); L(14, 14, 12, 21); L(12, 21, 10, 14); L(10, 14, 3, 12); L(3, 12, 10, 10); L(10, 10, 12, 3);
        break;
    case IC_DOC: Rr(5, 3, 14, 18, 2.5); L(8.5, 9, 15.5, 9); L(8.5, 13, 15.5, 13); L(8.5, 17, 12.5, 17); break;
    case IC_CHECK: L(5, 12.5, 10, 17.5); L(10, 17.5, 19, 7); break;
    case IC_TRASH: Rr(6, 8, 12, 12.5, 2.2); L(4, 8, 20, 8); L(9, 8, 9, 4.8); L(9, 4.8, 15, 4.8); L(15, 4.8, 15, 8); L(10, 11.5, 10, 17); L(14, 11.5, 14, 17); break;
    case IC_COPY: Rr(4, 4, 11.5, 11.5, 2.5); Rr(8.5, 8.5, 11.5, 11.5, 2.5); break;
    case IC_CAMERA: Rr(3, 7, 13, 10, 2.5); L(16, 10.5, 21, 7.5); L(21, 7.5, 21, 16.5); L(21, 16.5, 16, 13.5); break;
    case IC_TERMINAL: Rr(3, 4.5, 18, 15, 2.5); L(7.5, 9.5, 11, 12); L(11, 12, 7.5, 14.5); L(12.5, 15, 16.5, 15); break;
    case IC_WAND: L(4, 20, 14, 10); L(17, 3.5, 17, 9.5); L(14, 6.5, 20, 6.5); Do(19.5, 13.5, 1); Do(8, 6, 0.9); break;
    case IC_PALETTE:
        Ci(12, 12, 9); Do(8, 10, 1.3); Do(12, 7, 1.3); Do(16.2, 10, 1.3); Do(8.8, 15, 1.3);
        break;
    case IC_PLUG: L(9, 3, 9, 8); L(15, 3, 15, 8); Rr(6, 8, 12, 5.5, 2); L(12, 13.5, 12, 21); break;
    case IC_DOWNLOAD: L(12, 4, 12, 15); L(7, 10.5, 12, 15.5); L(12, 15.5, 17, 10.5); L(4.5, 20, 19.5, 20); break;
    case IC_TIMER: Ci(12, 13.5, 7.5); L(12, 13.5, 12, 9.5); L(9.5, 3, 14.5, 3); L(12, 3, 12, 6); break;
    case IC_LOCK: Rr(5, 10.5, 14, 10, 2.5); Ar(12, 10.5, 4.5, 180, 360); Do(12, 15.5, 1.3); break;
    case IC_INFO: Ci(12, 12, 9); L(12, 11, 12, 17); Do(12, 7.8, 1.1); break;
    case IC_EXTERNAL: Rr(4, 7, 13, 13, 2.5); L(12, 12, 20, 4); L(14, 4, 20, 4); L(20, 4, 20, 10); break;
    case IC_CHEV_DOWN: L(6, 9, 12, 15); L(12, 15, 18, 9); break;
    case IC_CHEV_RIGHT: L(9, 6, 15, 12); L(15, 12, 9, 18); break;
    case IC_X: L(6, 6, 18, 18); L(18, 6, 6, 18); break;
    case IC_ARROW: L(4, 12, 19, 12); L(14, 7, 19, 12); L(19, 12, 14, 17); break;
    case IC_DOT: Do(12, 12, 4.5); break;
    default: break;
    }
}

// ---- text is collected while the shapes are drawn, then painted on top in one pass --------------
struct TextOp { std::wstring s; RECT r; HFONT f; COLORREF c; UINT flags; bool clip; RECT cr; };
static std::vector<TextOp> g_text;
static bool g_skipText = false; // rows scrolled out of view still lay out and register hits, but make no text
static bool g_txNoClip = false; // header and sidebar text sits outside the scrolling viewport
static RECT g_txClip{0, 0, 0, 0}; // when set, text made while it is set is clipped to this rectangle as well
static void Tx(const std::wstring& s, int x, int y, int w, int h, HFONT f, COLORREF c,
               UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, bool clip = true) {
    if (s.empty() || g_skipText) return;
    g_text.push_back({s, RECT{x, y, x + w, y + h}, f, c, flags | DT_NOPREFIX, clip && !g_txNoClip, g_txClip});
}
static int TextW(HDC dc, const std::wstring& s, HFONT f) {
    HFONT o = (HFONT)SelectObject(dc, f);
    RECT r{0, 0, 0, 0};
    DrawTextW(dc, s.c_str(), -1, &r, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, o);
    return r.right - r.left;
}
static int TextH(HDC dc, const std::wstring& s, HFONT f, int width) {
    if (s.empty()) return 0;
    HFONT o = (HFONT)SelectObject(dc, f);
    RECT r{0, 0, std::max(1, width), 0};
    DrawTextW(dc, s.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, o);
    return r.bottom - r.top;
}
