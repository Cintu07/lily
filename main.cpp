// lily - lean local push-to-talk dictation for Windows.
// Original clean-room implementation: Win32 global hotkey + SAPI dictation
// grammar + clipboard paste. No bundled speech model, no runtime, no network.
#define INITGUID
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <sapi.h>
#include <objbase.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <audiopolicy.h>
#include <uiautomation.h>
#include <uiautomationcore.h>
#include <functiondiscoverykeys_devpkey.h>
#include "sherpa/c-api.h"
#include "textsteps.h"
#include <string>
#include <vector>
#include <cwctype>
#include <ctime>
#include <algorithm>
#include <cmath>
#include <map>
#include <iostream>
#include <fcntl.h>
#include <io.h>

static const wchar_t* kAppName   = L"lily";
static const wchar_t* kVersion   = L"0.4.0";
static const wchar_t* kMainClass = L"LilyMainWindow";
static const wchar_t* kOverClass = L"LilyOverlayWindow";

// Window messages (kept clear of WM_USER tray range collision by using WM_APP)
enum : UINT {
    WM_TRAY         = WM_APP + 1,
    WM_SAPI         = WM_APP + 2,   // SAPI reco notify; wParam=SPEI_*, lParam=result*
    WM_START_LISTEN = WM_APP + 3,
    WM_FINISH_LISTEN= WM_APP + 4,
    WM_CANCEL_LISTEN= WM_APP + 5,
    WM_REPASTE      = WM_APP + 6,
    WM_MEETING_DONE = WM_APP + 7, // lParam = heap std::wstring* (md path), freed by handler
    WM_MEETING_TOGGLE = WM_APP + 8,
    WM_ANNOTATE_DONE = WM_APP + 9, // lParam = heap std::wstring* (md path)
    WM_ANNOTATE_TOGGLE = WM_APP + 10,
    WM_CAPTURE_KEY  = WM_APP + 11, // wParam = vk captured for the shortcut being rebound
    WM_UI_NEXT      = WM_APP + 12, // an edit box asks the settings window to move focus on
    WM_TRANSCRIBED  = WM_APP + 13, // lParam = heap std::wstring* with the text of a dropped or picked file
    WM_SUMMARY_DONE = WM_APP + 14, // lParam = heap std::wstring* with a short message
};
enum : UINT_PTR {
    IDT_FINISH   = 1001, // settle-delay before paste so trailing speech lands
    IDT_RESTORE  = 1002, // clipboard restore delay
    IDT_OVERLAY  = 1003, // recording-dot blink
    IDT_TEST_END = 1004,
    IDT_OVERLAY_HIDE = 1005,
    IDT_UIHOVER = 1020, IDT_PREVIEW1 = 1010, IDT_PREVIEW2 = 1011, IDT_PREVIEW3 = 1012,
    IDT_DEMO1 = 1006, IDT_DEMO2 = 1007, IDT_DEMO3 = 1008, IDT_DEMO4 = 1009,
    IDT_IDLE = 1030, IDT_TAPGRACE = 1031, IDT_CALLPOLL = 1032, IDT_ENTER = 1033, IDT_TOAST = 1034,
};
enum MenuId : UINT {
    IDM_ENABLED = 2001, IDM_RESTORE_CLIP, IDM_OPEN_HISTORY, IDM_OPEN_CONFIG, IDM_EXIT,
    IDM_TAP_MODE, IDM_REPASTE_LAST, IDM_COPY_LAST, IDM_HISTORY_VIEWER,
    IDM_MEETING, IDM_ANNOTATE, IDM_OPEN_MAIN, IDM_MODE_HOLD, IDM_MODE_TAP, IDM_MODE_DOUBLE,
};

static HINSTANCE g_hInst = nullptr;
static HWND g_hwnd = nullptr;
static HWND g_overlay = nullptr;
static HHOOK g_hook = nullptr;
static NOTIFYICONDATAW g_nid = {};

static ISpRecognizer*  g_rec  = nullptr;
static ISpRecoContext* g_ctx  = nullptr;
static ISpRecoGrammar* g_gram = nullptr;
static std::wstring    g_recognizerId;

static bool g_enabled   = true;
static bool g_listening = false;
static bool g_finishing = false; // released key, waiting for final reco events
static bool g_testMode  = false;
struct Seg { double start; std::wstring text; };
static std::vector<Seg> g_sapiSegs;
static bool g_segmentOutput = false; // --segments: print [mm:ss] lines instead of one block
static bool g_transcribeMode = false;
static std::wstring g_transcribePath;
static ISpStream* g_fileStream = nullptr;
static std::wstring g_decodeTemp; // ffmpeg temp wav owned by SAPI file mode
static bool g_ctrlDown = false, g_altDown = false;
static bool g_blinkOn   = true;
static std::wstring g_buffer;     // finalized phrases for current utterance
static std::wstring g_liveText;   // current hypothesis, shown on overlay
static std::wstring g_overlayText; // when set, replaces the Listening title (meetings)
static int g_overlayState = 0; // 0 hidden, 1 listening, 2 done, 3 heard nothing, 4 working
static DWORD g_overlayStart = 0, g_stateStart = 0;
static int g_overlayBaseX = 0, g_overlayBaseY = 0;
static bool g_previewing = false; // the preview button feeds the bar a made up voice
static float g_level = 0;            // smoothed mic level, 0 to 1
static float g_levelHist[24] = {};   // newest first, drawn outward from the middle of the bar
static const int kPillLW = 196, kPillLH = 48; // the bar is designed at this logical size
static float g_pillS = 1.0f;                  // and drawn at this many physical pixels per logical pixel
static float g_forceUi = 0;                   // --ui-scale=1.5 draws everything at that scale, for checking layouts
static int g_pillW = 196, g_pillH = 48;
static void SetPillScale(float s) {
    g_pillS = std::max(1.0f, std::min(3.2f, s));
    g_pillW = (int)lroundf(kPillLW * g_pillS);
    g_pillH = (int)lroundf(kPillLH * g_pillS);
}
static bool g_headless = false; // test modes: never show windows on the user's desktop
static bool g_offscreenUi = false; // --render-ui: the settings window lives at -24000,-24000
static bool g_trayAdded = false;

struct Config {
    int  hotkeyVk       = VK_F9;
    bool restoreClip    = true;
    bool appendSpace    = true;
    bool tapMode        = false; // mirrors shortcutMode == tap, kept for the tray and the api
    bool removeFillers  = true;
    bool spokenPunct    = true;
    bool smartCaps      = true;
    int  settleMs       = 350;
    std::wstring scriptCmd; // optional output step: command with %IN%/%OUT% (or stdin/stdout)
    bool apiEnabled = true;
    int  apiPort = 17890;
    bool neuralEngine = false; // engine=neural -> sherpa-onnx Whisper instead of SAPI
    std::wstring ffmpegPath; // empty = auto (next to exe, then PATH)
    std::string neuralLanguage = "en";
    std::string language; // empty/auto = system default recognizer; e.g. en-US, es-ES, de-DE
    std::string grammar = "basic"; // raw | basic | polished transcript cleanup
    std::string neuralModel = "sherpa-whisper-tiny.en"; // folder name inside the models folder
    std::string pillPosition = "top"; // top | bottom
    std::string theme = "light";      // light | dark | auto
    bool startWithWindows = false;
    int  historyDays = 0; // 0 keeps everything, otherwise prune older entries on start
    int  neuralThreads = 2;
    // shortcuts
    std::string shortcutMode = "hold"; // hold | tap | double (hold to talk, or double tap to lock it on)
    int  hotkey2Vk = 0, terminalVk = 0; // labs: a second key, and a key that always pastes with Ctrl+Shift+V
    int  pasteLastKey = 'V', meetingKey = 'M', annotateKey = 'A'; // the letter in Ctrl+Alt+<letter>
    // microphone
    std::wstring micName;          // empty = system default
    bool keepMicWarm = false;      // keep the device open so the first word is never clipped
    bool avoidBluetooth = true;    // skip a headset that would drop to call quality
    // feedback
    std::string soundMode = "off"; // off | chime | click
    int  soundVolume = 50;
    bool muteMedia = false;        // mute the speakers while you dictate
    // output
    bool fixCorrections = true, spokenNumbers = true, rawDictation = false, terminalPaste = true;
    // engines
    int  idleUnloadMin = 5;        // free the neural model after this many idle minutes, 0 = never
    // labs
    bool labSecond = false, labTerminal = false, labEnter = false, labCopy = false, labDrop = false, labSummary = false;
    // meetings and annotate
    bool meetingsEnabled = true, speakerNames = true, liveChapters = true, meetingIndicator = true;
    bool keepMeetingAudio = false, descriptiveNames = false, separateNotes = false;
    std::string callMode = "ask";  // ask | always | never
    std::wstring summaryCmd;
    int  meetingDays = 0, annotateDays = 30;
    bool annotateEnabled = true;
    bool onboarded = false;
    std::wstring neuralModelDir;
    std::wstring exeDir, configPath, historyPath, logPath, replacementsPath, vocabPath, meetingsDir, apiTokenPath;
    std::wstring annotationsDir, cacheDir;
};
static Config g_cfg;

static std::wstring g_savedClip;
static bool         g_hasSavedClip = false;
static DWORD        g_clipSeqAfterPaste = 0;
static std::wstring g_lastDictation;

// colour tokens, a sakura palette. surfaces are plum-black at night and blush-cream by day,
// so every layer is a darker or lighter step of the same pink-leaning hue. the accent is
// blossom pink. its complement on the wheel is leaf green, which is why green means success
// and nothing else. gold marks work in progress, vermilion marks problems, and wisteria
// purple marks a meeting. a colour never does two jobs.
struct Pal {
    COLORREF side, page, card, field, border, border2, btn, btnHover, btnPress, navActive, hover, trackOff;
    COLORREF text, textHi, muted, faint, knob, accent, accentPress, accentHi, onAccent, okBg, okFg, warnBg, listenBg;
    COLORREF petalA, petalB;
    bool dark;
    COLORREF divider, danger, dangerBg, gold, wisteria, shadow, chip;
};
static Pal g_P;
static void InitPalette(const std::string& theme) {
    bool dark = true;
    if (theme == "light") dark = false;
    else if (theme != "dark") {
        DWORD v = 0, sz = sizeof(v);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                         L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS)
            dark = (v == 0);
    }
    if (dark) {
        g_P = {RGB(21, 11, 24), RGB(29, 16, 33), RGB(42, 25, 46), RGB(33, 19, 37), RGB(72, 44, 76), RGB(96, 60, 102),
               RGB(50, 30, 55), RGB(64, 39, 70), RGB(80, 48, 86), RGB(62, 34, 62), RGB(44, 26, 48), RGB(84, 56, 88),
               RGB(250, 234, 241), RGB(255, 244, 248), RGB(198, 160, 180), RGB(146, 108, 130), RGB(255, 248, 251),
               RGB(255, 143, 177), RGB(232, 106, 146), RGB(255, 190, 210), RGB(58, 16, 38),
               RGB(34, 60, 42), RGB(164, 224, 160), RGB(66, 50, 22), RGB(84, 36, 66),
               RGB(255, 168, 196), RGB(255, 214, 228), true};
        g_P.divider = RGB(60, 37, 64); g_P.danger = RGB(255, 112, 92); g_P.dangerBg = RGB(72, 30, 28);
        g_P.gold = RGB(255, 190, 90); g_P.wisteria = RGB(176, 146, 255); g_P.shadow = RGB(0, 0, 0); g_P.chip = RGB(58, 34, 60);
    } else {
        g_P = {RGB(255, 226, 238), RGB(255, 242, 248), RGB(255, 251, 253), RGB(255, 252, 254), RGB(248, 196, 216), RGB(238, 160, 192),
               RGB(255, 233, 242), RGB(255, 218, 232), RGB(250, 196, 218), RGB(255, 208, 228), RGB(255, 222, 236), RGB(240, 190, 210),
               RGB(86, 38, 66), RGB(62, 22, 46), RGB(158, 92, 128), RGB(196, 140, 166), RGB(255, 255, 255),
               RGB(225, 86, 134), RGB(196, 62, 110), RGB(225, 86, 134), RGB(255, 255, 255),
               RGB(218, 242, 212), RGB(46, 120, 60), RGB(255, 238, 198), RGB(252, 214, 230),
               RGB(244, 150, 184), RGB(252, 196, 216), false};
        g_P.divider = RGB(250, 226, 236); g_P.danger = RGB(200, 54, 40); g_P.dangerBg = RGB(255, 226, 220);
        g_P.gold = RGB(176, 112, 14); g_P.wisteria = RGB(110, 82, 204); g_P.shadow = RGB(210, 110, 156); g_P.chip = RGB(255, 236, 244);
    }
}

// ---------------------------------------------------------------- utilities
static std::string Narrow(const std::wstring& w, UINT cp = CP_UTF8) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(cp, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(cp, 0, w.c_str(), (int)w.size(), s.data(), (int)s.size(), nullptr, nullptr);
    return s;
}
static std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}
static void Log(const char* msg) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_cfg.logPath.c_str(), L"a") != 0 || !f) return;
    time_t t = time(nullptr); struct tm tmv{};
    localtime_s(&tmv, &t);
    fprintf(f, "[%04d-%02d-%02d %02d:%02d:%02d] %s\n", tmv.tm_year+1900, tmv.tm_mon+1, tmv.tm_mday,
            tmv.tm_hour, tmv.tm_min, tmv.tm_sec, msg);
    fclose(f);
}
static void LogHr(const char* what, HRESULT hr) {
    char buf[256];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%s failed: 0x%08lX", what, (unsigned long)hr);
    Log(buf);
}
static std::wstring ExeDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p(buf, n);
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? std::wstring(L".") : p.substr(0, pos);
}
static std::wstring TrimW(std::wstring s) {
    while (!s.empty() && iswspace(s.front())) s.erase(s.begin());
    while (!s.empty() && iswspace(s.back()))  s.pop_back();
    return s;
}
static std::wstring Upper(std::wstring s) { for (auto& c : s) c = (wchar_t)towupper(c); return s; }
static std::wstring LowerW(std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; }

static std::wstring ReadTextFileUtf8(const std::wstring& path) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return {};
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return {}; }
    std::string bytes((size_t)sz + 1, '\0');
    size_t rd = fread(bytes.data(), 1, (size_t)sz, f);
    fclose(f);
    bytes.resize(rd);
    if (bytes.size() >= 3 && (unsigned char)bytes[0] == 0xEF && (unsigned char)bytes[1] == 0xBB)
        bytes.erase(0, 3);
    return Wide(bytes);
}
static std::vector<std::wstring> SplitLines(const std::wstring& s) {
    std::vector<std::wstring> out;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find(L'\n', i);
        if (j == std::wstring::npos) j = s.size();
        std::wstring line = s.substr(i, j - i);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        out.push_back(line);
        if (j == s.size()) break;
        i = j + 1;
    }
    return out;
}
// Case-insensitive phrase replace honouring word boundaries on alpha edges,
// so "period" never mangles "periodically".
static void ReplacePhraseInsensitive(std::wstring& text, const std::wstring& from,
                                     const std::wstring& to) {
    if (from.empty()) return;
    std::wstring uf = Upper(from);
    size_t pos = 0;
    while (true) {
        std::wstring ut = Upper(text);
        size_t hit = ut.find(uf, pos);
        if (hit == std::wstring::npos) break;
        size_t after = hit + uf.size();
        bool okBefore = (hit == 0) || !iswalpha(text[hit - 1]) || !iswalpha(uf.front());
        bool okAfter  = (after >= text.size()) || !iswalpha(text[after]) || !iswalpha(uf.back());
        if (okBefore && okAfter) {
            text.replace(hit, uf.size(), to);
            pos = hit + to.size();
        } else pos = hit + 1;
    }
}
static void ApplyReplacementFile(std::wstring& text, const std::wstring& path) {
    if (path.empty()) return;
    std::wstring content = ReadTextFileUtf8(path);
    if (content.empty()) return;
    std::vector<std::pair<std::wstring, std::wstring>> rules;
    for (auto& line : SplitLines(content)) {
        size_t eq = line.find(L"=>");
        if (eq == std::wstring::npos) continue;
        std::wstring from = TrimW(line.substr(0, eq));
        std::wstring to = TrimW(line.substr(eq + 2));
        if (!from.empty()) rules.emplace_back(from, to);
    }
    std::sort(rules.begin(), rules.end(),
              [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
    for (auto& r : rules) ReplacePhraseInsensitive(text, r.first, r.second);
}
static std::wstring ForegroundExeName() {
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) return {};
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return {};
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t buf[MAX_PATH];
    DWORD sz = MAX_PATH;
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, buf, &sz)) {
        std::wstring full(buf, sz);
        size_t p = full.find_last_of(L"\\/");
        out = (p == std::wstring::npos) ? full : full.substr(p + 1);
    }
    CloseHandle(h);
    return out;
}
static std::wstring CleanupSpacing(std::wstring s) {
    // collapse horizontal whitespace runs, drop space before punctuation
    std::wstring out;
    bool pendingSpace = false;
    for (wchar_t c : s) {
        if (c == L' ' || c == L'\t') { pendingSpace = true; continue; }
        if (c == L'\n') { pendingSpace = false; out += c; continue; }
        if (pendingSpace && !out.empty() && out.back() != L'\n') {
            wchar_t puncts[] = L".,?!;:%)";
            bool noSpace = wcschr(puncts, c) != nullptr || out.back() == L'(';
            if (!noSpace) out += L' ';
        }
        pendingSpace = false;
        out += c;
    }
    s = TrimW(out);
    while (!s.empty() && (s.front() == L',' || s.front() == L'.' || s.front() == L';' ||
                          s.front() == L':' || s.front() == L')'))
        s.erase(s.begin());
    return TrimW(s);
}
static std::wstring SmartCaps(std::wstring s) {
    bool atStart = true;
    for (size_t i = 0; i < s.size(); i++) {
        wchar_t c = s[i];
        bool wordStart = (i == 0) || iswspace(s[i - 1]);
        // standalone "i" -> "I"
        if (wordStart && (c == L'i' || c == L'I') &&
            (i + 1 >= s.size() || !iswalpha(s[i + 1]))) {
            s[i] = L'I';
            c = L'I';
        }
        if (atStart && iswalpha(c)) { s[i] = (wchar_t)towupper(c); atStart = false; continue; }
        if (c == L'\n') atStart = true;
        else if ((c == L'.' || c == L'?' || c == L'!') && atStart == false) {
            // sentence may continue after spaces; look ahead
            size_t j = i + 1;
            if (j < s.size() && (s[j] == L' ' || s[j] == L'\t')) atStart = true;
            else if (j >= s.size()) atStart = true;
        }
    }
    return s;
}
static std::wstring RunScriptStep(const std::wstring& text);
static std::wstring PolishGrammar(std::wstring text) {
    const wchar_t* drop[] = {L"you know", L"i mean", L"basically", L"literally"};
    for (auto* p : drop) ReplacePhraseInsensitive(text, p, L"");
    text = CleanupSpacing(text);
    // drop a word when the previous word is the same word ("the the")
    std::wstring out;
    std::wstring prevKey;
    size_t i = 0;
    while (i < text.size()) {
        size_t sep0 = i;
        while (i < text.size() && iswspace(text[i])) i++;
        std::wstring sep = text.substr(sep0, i - sep0);
        if (i >= text.size()) { out += sep; break; }
        size_t w0 = i;
        while (i < text.size() && !iswspace(text[i])) i++;
        std::wstring word = text.substr(w0, i - w0);
        std::wstring key = LowerW(word);
        while (!key.empty() && wcschr(L".,?!;:", key.back())) key.pop_back();
        bool alphaKey = key.size() >= 2;
        for (wchar_t c : key) if (!iswalpha(c)) alphaKey = false;
        if (alphaKey && !prevKey.empty() && key == prevKey) continue;
        out += sep + word;
        if (alphaKey) prevKey = key;
    }
    text = TrimW(out);
    if (!text.empty()) {
        wchar_t last = text.back();
        if (iswalpha(last) || iswdigit(last)) text += L".";
        else if (last == L',') text.back() = L'.';
    }
    return text;
}
static std::wstring ApplyPipeline(const std::wstring& input, bool runScript = true) {
    std::wstring text = input;
    ApplyReplacementFile(text, g_cfg.replacementsPath);
    ApplyReplacementFile(text, g_cfg.vocabPath);
    std::wstring fore = ForegroundExeName();
    if (!fore.empty())
        ApplyReplacementFile(text, g_cfg.exeDir + L"\\replacements-" + fore + L".txt");
    std::string grammarMode = g_cfg.grammar.empty() ? "basic" : LowerW(Wide(g_cfg.grammar)) == L"raw" ? "raw"
                              : LowerW(Wide(g_cfg.grammar)) == L"polished" ? "polished" : "basic";
    if (g_cfg.spokenPunct && grammarMode != "raw") {
        struct { const wchar_t* from; const wchar_t* to; } sp[] = {
            {L" new paragraph", L"\n"}, {L" paragraph break", L"\n"}, {L" new line", L"\n"},
            {L" question mark", L"? "}, {L" exclamation mark", L"! "}, {L" exclamation point", L"! "},
            {L" full stop", L". "}, {L" period", L". "}, {L" comma", L", "},
            {L" colon", L": "}, {L" semicolon", L"; "},
            {L" open quote", L" \""}, {L" close quote", L"\""},
            {L" open parenthesis", L" ("}, {L" close parenthesis", L")"},
            {L" hyphen", L"-"}, {L" dash", L" - "},
        };
        for (auto& e : sp) ReplacePhraseInsensitive(text, e.from, e.to);
    }
    if (g_cfg.removeFillers && grammarMode != "raw") {
        const wchar_t* fillers[] = {L"umm", L"uhm", L"erm", L"uh", L"um", L"er"};
        for (auto* f : fillers) ReplacePhraseInsensitive(text, f, L"");
    }
    if (g_cfg.fixCorrections && grammarMode != "raw") text = ts::FixCorrections(text);
    if (g_cfg.spokenNumbers && grammarMode != "raw") text = ts::SpokenNumbers(ts::SpokenEmailsLinks(text));
    text = CleanupSpacing(text);
    if (g_cfg.smartCaps && grammarMode != "raw") text = SmartCaps(text);
    if (grammarMode == "polished") text = PolishGrammar(text);
    if (runScript) text = RunScriptStep(text);
    return TrimW(text);
}
// runs a user command with the text on stdin (or %IN%) and returns what it wrote to stdout (or %OUT%)
static bool RunTextCommand(const std::wstring& cmdIn, const std::wstring& text, const wchar_t* tag, std::wstring& result) {
    std::wstring inPath = g_cfg.exeDir + L"\\lily_" + tag + L"_in.txt";
    std::wstring outPath = g_cfg.exeDir + L"\\lily_" + tag + L"_out.txt";
    {
        FILE* f = nullptr;
        if (_wfopen_s(&f, inPath.c_str(), L"wb") == 0 && f) {
            std::string bytes = Narrow(text);
            fwrite(bytes.c_str(), 1, bytes.size(), f);
            fclose(f);
        }
    }
    std::wstring cmd = cmdIn;
    auto subst = [&cmd](const wchar_t* token, const std::wstring& val) {
        size_t p = 0;
        while ((p = cmd.find(token, p)) != std::wstring::npos) {
            cmd.replace(p, wcslen(token), val);
            p += val.size();
        }
    };
    bool templated = cmd.find(L"%IN%") != std::wstring::npos;
    subst(L"%IN%", inPath);
    subst(L"%OUT%", outPath);
    if (!templated)
        cmd += L" <\"" + inPath + L"\" >\"" + outPath + L"\"";
    int rc = _wsystem(cmd.c_str());
    result = TrimW(ReadTextFileUtf8(outPath));
    DeleteFileW(inPath.c_str());
    DeleteFileW(outPath.c_str());
    return rc == 0 && !result.empty();
}
static std::wstring RunScriptStep(const std::wstring& text) {
    if (g_cfg.scriptCmd.empty()) return text;
    std::wstring out;
    if (!RunTextCommand(g_cfg.scriptCmd, text, L"step", out)) { Log("script output step failed"); return text; }
    return out;
}

// config --------------------------------------------------------------------
struct KeyName { int vk; const wchar_t* token; const wchar_t* label; };
static const KeyName kKeyNames[] = {
    {VK_SPACE, L"SPACE", L"Space"}, {VK_CAPITAL, L"CAPSLOCK", L"Caps Lock"}, {VK_RCONTROL, L"RCONTROL", L"Right Ctrl"},
    {VK_LCONTROL, L"LCONTROL", L"Left Ctrl"}, {VK_LMENU, L"LALT", L"Left Alt"}, {VK_RMENU, L"RALT", L"Right Alt"},
    {VK_LSHIFT, L"LSHIFT", L"Left Shift"}, {VK_RSHIFT, L"RSHIFT", L"Right Shift"}, {VK_LWIN, L"LWIN", L"Left Win"},
    {VK_RWIN, L"RWIN", L"Right Win"}, {VK_INSERT, L"INSERT", L"Insert"}, {VK_DELETE, L"DELETE", L"Delete"},
    {VK_HOME, L"HOME", L"Home"}, {VK_END, L"END", L"End"}, {VK_PRIOR, L"PAGEUP", L"Page Up"}, {VK_NEXT, L"PAGEDOWN", L"Page Down"},
    {VK_PAUSE, L"PAUSE", L"Pause"}, {VK_SCROLL, L"SCROLLLOCK", L"Scroll Lock"}, {VK_TAB, L"TAB", L"Tab"},
    {VK_APPS, L"MENU", L"Menu"}, {VK_OEM_3, L"BACKTICK", L"`"},
};
static std::wstring VkLabel(int vk) {
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    for (auto& e : kKeyNames) if (e.vk == vk) return e.label;
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::wstring(1, (wchar_t)vk);
    wchar_t b[16];
    _snwprintf_s(b, 16, _TRUNCATE, L"Key %d", vk);
    return b;
}
static std::wstring VkToken(int vk) {
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    for (auto& e : kKeyNames) if (e.vk == vk) return e.token;
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::wstring(1, (wchar_t)vk);
    return std::to_wstring(vk);
}
static int ParseHotkey(const std::string& s0) {
    std::wstring s = Upper(TrimW(Wide(s0)));
    if (s.empty()) return VK_F9;
    bool numeric = true;
    for (wchar_t c : s) if (!iswdigit(c)) numeric = false;
    if (numeric && s.size() > 1) return _wtoi(s.c_str());
    if (s.size() >= 2 && s[0] == L'F') {
        int n = _wtoi(s.c_str() + 1);
        if (n >= 1 && n <= 24) return VK_F1 + n - 1;
    }
    for (auto& e : kKeyNames) if (s == e.token || s == Upper(e.label)) return e.vk;
    if (s == L"CTRL") return VK_LCONTROL;
    if (s == L"ALT") return VK_LMENU;
    if (s.size() == 1) return (int)s[0];
    return VK_F9;
}
static int ModeOf(const std::string& m) { return m == "tap" ? 1 : m == "double" ? 2 : 0; }
static void SetShortcutMode(int mode) {
    g_cfg.shortcutMode = mode == 1 ? "tap" : mode == 2 ? "double" : "hold";
    g_cfg.tapMode = mode == 1;
}
static void LoadConfig() {
    g_cfg.exeDir      = ExeDir();
    g_cfg.configPath  = g_cfg.exeDir + L"\\lily.ini";
    g_cfg.historyPath = g_cfg.exeDir + L"\\history.txt";
    g_cfg.logPath     = g_cfg.exeDir + L"\\lily.log";
    g_cfg.replacementsPath = g_cfg.exeDir + L"\\replacements.txt";
    g_cfg.vocabPath        = g_cfg.exeDir + L"\\vocabulary.txt";
    g_cfg.meetingsDir      = g_cfg.exeDir + L"\\meetings";
    g_cfg.annotationsDir   = g_cfg.exeDir + L"\\annotations";
    g_cfg.cacheDir         = g_cfg.exeDir + L"\\cache";
    g_cfg.apiTokenPath     = g_cfg.exeDir + L"\\lily-token.txt";
    g_cfg.neuralModelDir   = g_cfg.exeDir + L"\\models\\sherpa-whisper-tiny.en";

    FILE* f = nullptr;
    if (_wfopen_s(&f, g_cfg.configPath.c_str(), L"r") != 0 || !f) {
        // first run: drop a self-documenting default config
        FILE* o = nullptr;
        if (_wfopen_s(&o, g_cfg.configPath.c_str(), L"w") == 0 && o) {
            fprintf(o,
                "; Lily config - edit and restart Lily to apply.\n"
                "; hotkey: F1-F12, SPACE, RCONTROL, LCONTROL, CAPSLOCK, or a plain key. Default: F9 (hold to talk)\n"
                "hotkey=F9\n"
                "; restore what was on the clipboard before dictating pasted\n"
                "restore_clipboard=1\n"
                "; add one trailing space after each dictation\n"
                "append_space=1\n"
                "; ms to wait after you release the key for the last words to arrive\n"
                "settle_ms=350\n"
                "; mode: hold (default) or tap (press once to start, again to stop)\n"
                "mode=hold\n"
                "; output pipeline: spoken punctuation ('period', 'comma', 'new line'...),\n"
                "; filler removal (um/uh), sentence capitalization\n"
                "spoken_punctuation=1\n"
                "remove_fillers=1\n"
                "smart_capitalize=1\n"
                "; optional script step: command with %%IN%%/%%OUT%% placeholders, or a plain\n"
                "; command that reads stdin and writes stdout. Example:\n"
                "; script=python myscript.py %%IN%% %%OUT%%\n"
                "; script=\n"
                "; engine: sapi (default, ~5 MB) or neural (sherpa-onnx Whisper in\n"
                "; models\\sherpa-whisper-tiny.en;\n"
                "; heavier RAM, far better accuracy/languages)\n"
                "engine=sapi\n"
                "; recognition language: empty or auto = system default, else a code\n"
                "; such as en-US, es-ES, de-DE, hi-IN (applies on restart for SAPI)\n"
                "; language=\n"
                "; transcript grammar: raw (words as recognized), basic (default\n"
                "; cleanup), or polished (basic plus repeated word and filler fixes)\n"
                "grammar=basic\n"
                "; neural_threads=2\n"
                "; neural_language=en\n"
                "; local API: authenticated HTTP on 127.0.0.1 (token in lily-token.txt)\n"
                "api_enabled=1\n"
                "api_port=17890\n"
                "; ffmpeg for non-WAV transcription (empty = ffmpeg.exe next to this\n"
                "; exe, then PATH). Meeting toggle is Ctrl+Alt+M, annotate is Ctrl+Alt+A\n"
                "; ffmpeg_path=\n"
                "; Word replacements live in replacements.txt ('from => to' per line),\n"
                "; corrections in vocabulary.txt, per-app rules in replacements-<app>.exe.txt\n");
            fclose(o);
        }
        return;
    }
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        std::string s(line);
        size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        std::string key = s.substr(0, eq), val = s.substr(eq + 1);
        while (!key.empty() && isspace((unsigned char)key.back())) key.pop_back();
        size_t b = val.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) continue;
        val = val.substr(b);
        while (!val.empty() && isspace((unsigned char)val.back())) val.pop_back();
        if      (key == "hotkey")           g_cfg.hotkeyVk   = ParseHotkey(val);
        else if (key == "restore_clipboard") g_cfg.restoreClip = (val == "1");
        else if (key == "append_space")      g_cfg.appendSpace = (val == "1");
        else if (key == "settle_ms")         g_cfg.settleMs    = atoi(val.c_str());
        else if (key == "mode")              SetShortcutMode(val == "tap" ? 1 : (val == "double" || val == "hold_or_double") ? 2 : 0);
        else if (key == "hotkey2")           g_cfg.hotkey2Vk   = ParseHotkey(val);
        else if (key == "terminal_hotkey")   g_cfg.terminalVk  = ParseHotkey(val);
        else if (key == "paste_last_key")    g_cfg.pasteLastKey = ParseHotkey(val);
        else if (key == "meeting_key")       g_cfg.meetingKey  = ParseHotkey(val);
        else if (key == "annotate_key")      g_cfg.annotateKey = ParseHotkey(val);
        else if (key == "microphone")        g_cfg.micName     = Wide(val);
        else if (key == "keep_mic_warm")     g_cfg.keepMicWarm = (val == "1");
        else if (key == "avoid_bluetooth")   g_cfg.avoidBluetooth = (val == "1");
        else if (key == "sounds")            g_cfg.soundMode   = (val == "chime" || val == "click") ? val : "off";
        else if (key == "sound_volume")      g_cfg.soundVolume = std::max(0, std::min(100, atoi(val.c_str())));
        else if (key == "mute_media")        g_cfg.muteMedia   = (val == "1");
        else if (key == "fix_corrections")   g_cfg.fixCorrections = (val == "1");
        else if (key == "spoken_numbers")    g_cfg.spokenNumbers = (val == "1");
        else if (key == "dictate_raw")       g_cfg.rawDictation = (val == "1");
        else if (key == "terminal_paste")    g_cfg.terminalPaste = (val == "1");
        else if (key == "idle_unload_min")   g_cfg.idleUnloadMin = std::max(0, atoi(val.c_str()));
        else if (key == "lab_second")        g_cfg.labSecond   = (val == "1");
        else if (key == "lab_terminal")      g_cfg.labTerminal = (val == "1");
        else if (key == "lab_enter")         g_cfg.labEnter    = (val == "1");
        else if (key == "lab_copy")          g_cfg.labCopy     = (val == "1");
        else if (key == "lab_drop")          g_cfg.labDrop     = (val == "1");
        else if (key == "lab_summary")       g_cfg.labSummary  = (val == "1");
        else if (key == "meetings")          g_cfg.meetingsEnabled = (val == "1");
        else if (key == "speaker_names")     g_cfg.speakerNames = (val == "1");
        else if (key == "live_chapters")     g_cfg.liveChapters = (val == "1");
        else if (key == "meeting_indicator") g_cfg.meetingIndicator = (val == "1");
        else if (key == "keep_meeting_audio") g_cfg.keepMeetingAudio = (val == "1");
        else if (key == "descriptive_names") g_cfg.descriptiveNames = (val == "1");
        else if (key == "separate_notes")    g_cfg.separateNotes = (val == "1");
        else if (key == "calls")             g_cfg.callMode    = (val == "always" || val == "never") ? val : "ask";
        else if (key == "summary_cmd")       g_cfg.summaryCmd  = Wide(val);
        else if (key == "meeting_days")      g_cfg.meetingDays = std::max(0, atoi(val.c_str()));
        else if (key == "annotate_days")     g_cfg.annotateDays = std::max(0, atoi(val.c_str()));
        else if (key == "annotate")          g_cfg.annotateEnabled = (val == "1");
        else if (key == "onboarded")         g_cfg.onboarded   = (val == "1");
        else if (key == "meetings_dir")      g_cfg.meetingsDir = Wide(val);
        else if (key == "spoken_punctuation") g_cfg.spokenPunct = (val == "1");
        else if (key == "remove_fillers")    g_cfg.removeFillers = (val == "1");
        else if (key == "smart_capitalize")  g_cfg.smartCaps   = (val == "1");
        else if (key == "script")            g_cfg.scriptCmd   = Wide(val);
        else if (key == "api_enabled")       g_cfg.apiEnabled  = (val == "1");
        else if (key == "api_port")          g_cfg.apiPort     = atoi(val.c_str());
        else if (key == "engine")            g_cfg.neuralEngine = (val == "neural");
        else if (key == "neural_model_dir")  g_cfg.neuralModelDir = Wide(val);
        else if (key == "neural_model")      { g_cfg.neuralModel = val; g_cfg.neuralModelDir = g_cfg.exeDir + L"\\models\\" + Wide(val); }
        else if (key == "theme")             g_cfg.theme = (val == "light" || val == "dark") ? val : "auto";
        else if (key == "pill_position")     g_cfg.pillPosition = (val == "bottom") ? "bottom" : "top";
        else if (key == "start_with_windows") g_cfg.startWithWindows = (val == "1");
        else if (key == "history_days")      g_cfg.historyDays = atoi(val.c_str());
        else if (key == "neural_threads")    g_cfg.neuralThreads = atoi(val.c_str());
        else if (key == "neural_language")   g_cfg.neuralLanguage = val;
        else if (key == "language")          g_cfg.language     = val;
        else if (key == "grammar")           g_cfg.grammar      = val;
        else if (key == "ffmpeg_path")       g_cfg.ffmpegPath   = Wide(val);
    }
    fclose(f);
    if (g_cfg.settleMs < 0) g_cfg.settleMs = 0;
    if (g_cfg.settleMs > 5000) g_cfg.settleMs = 5000;
    if (g_cfg.apiPort < 1024 || g_cfg.apiPort > 65535) g_cfg.apiPort = 17890;
}

// history -------------------------------------------------------------------
// one line per dictation: [yyyy-mm-dd hh:mm:ss] text, then an optional tab and @app. a line break
// inside the text is stored as the two characters \n so every entry stays on one line.
struct HistEntry { std::wstring ts, app, text, raw; time_t when = 0; };
static HistEntry ParseHistLine(const std::wstring& line) {
    HistEntry e;
    e.raw = line;
    std::wstring t = TrimW(line);
    size_t close = t.find(L"] ");
    if (!t.empty() && t.front() == L'[' && close != std::wstring::npos) {
        e.ts = t.substr(1, close - 1);
        t = t.substr(close + 2);
    }
    size_t at = t.rfind(L"\t@");
    if (at != std::wstring::npos) { e.app = TrimW(t.substr(at + 2)); t = t.substr(0, at); }
    for (size_t p = 0; (p = t.find(L"\\n", p)) != std::wstring::npos;) { t.replace(p, 2, L"\n"); p += 1; }
    e.text = TrimW(t);
    int Y, M, D, h, m, s;
    if (swscanf_s(e.ts.c_str(), L"%d-%d-%d %d:%d:%d", &Y, &M, &D, &h, &m, &s) == 6) {
        struct tm tmv{};
        tmv.tm_year = Y - 1900; tmv.tm_mon = M - 1; tmv.tm_mday = D; tmv.tm_hour = h; tmv.tm_min = m; tmv.tm_sec = s; tmv.tm_isdst = -1;
        e.when = mktime(&tmv);
    }
    return e;
}
static std::wstring AgoText(time_t when, time_t now) {
    if (when <= 0) return L"";
    long long d = (long long)(now - when);
    if (d < 45) return L"just now";
    if (d < 3600) return std::to_wstring((d + 30) / 60) + L"m ago";
    if (d < 86400) return std::to_wstring(d / 3600) + L"h ago";
    if (d < 86400 * 60) return std::to_wstring(d / 86400) + L"d ago";
    return std::to_wstring(d / (86400 * 30)) + L"mo ago";
}
static std::wstring AppLabel(std::wstring exe) {
    exe = LowerW(exe);
    if (exe.size() > 4 && exe.compare(exe.size() - 4, 4, L".exe") == 0) exe.resize(exe.size() - 4);
    return exe;
}
static void AppendHistory(const std::wstring& text, const std::wstring& app = L"") {
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"a") != 0 || !f) return;
    time_t t = time(nullptr); struct tm tmv{};
    localtime_s(&tmv, &t);
    std::wstring body = text;
    for (size_t p = 0; (p = body.find(L'\n', p)) != std::wstring::npos;) { body.replace(p, 1, L"\\n"); p += 2; }
    for (auto& c : body) if (c == L'\t' || c == L'\r') c = L' ';
    fprintf(f, "[%04d-%02d-%02d %02d:%02d:%02d] %s", tmv.tm_year+1900, tmv.tm_mon+1, tmv.tm_mday,
            tmv.tm_hour, tmv.tm_min, tmv.tm_sec, Narrow(body).c_str());
    if (!app.empty()) fprintf(f, "\t@%s", Narrow(AppLabel(app)).c_str());
    fputc('\n', f);
    fclose(f);
}
static std::wstring LastDictationFromHistory() {
    auto lines = SplitLines(ReadTextFileUtf8(g_cfg.historyPath));
    for (size_t i = lines.size(); i-- > 0;)
        if (!TrimW(lines[i]).empty()) return ParseHistLine(lines[i]).text;
    return {};
}

// drop history lines older than historyDays (0 keeps everything). Lines without a
// leading [yyyy-mm-dd hh:mm:ss] stamp are kept.
static int PruneHistory(int days) {
    if (days <= 0) return 0;
    std::wstring content = ReadTextFileUtf8(g_cfg.historyPath);
    if (content.empty()) return 0;
    time_t cutoff = time(nullptr) - (time_t)days * 86400;
    std::string kept;
    int dropped = 0;
    for (auto& line : SplitLines(content)) {
        if (TrimW(line).empty()) continue;
        int Y, M, D, h, m, s;
        std::string n = Narrow(line);
        bool drop = false;
        if (sscanf_s(n.c_str(), "[%d-%d-%d %d:%d:%d]", &Y, &M, &D, &h, &m, &s) == 6) {
            struct tm tmv{};
            tmv.tm_year = Y - 1900; tmv.tm_mon = M - 1; tmv.tm_mday = D;
            tmv.tm_hour = h; tmv.tm_min = m; tmv.tm_sec = s; tmv.tm_isdst = -1;
            drop = mktime(&tmv) < cutoff;
        }
        if (drop) dropped++; else kept += n + "\n";
    }
    if (dropped) {
        FILE* f = nullptr;
        if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"wb") == 0 && f) {
            fwrite(kept.data(), 1, kept.size(), f);
            fclose(f);
        }
    }
    return dropped;
}

// clipboard + paste ----------------------------------------------------------
static bool ReadClipboardText(std::wstring& out) {
    if (!OpenClipboard(g_hwnd)) return false;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    bool ok = false;
    if (h) {
        const wchar_t* p = (const wchar_t*)GlobalLock(h);
        if (p) { out = p; ok = true; GlobalUnlock(h); }
    }
    CloseClipboard();
    return ok;
}
static bool WriteClipboardText(const std::wstring& text) {
    if (!OpenClipboard(g_hwnd)) return false;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!h) { CloseClipboard(); return false; }
    wchar_t* p = (wchar_t*)GlobalLock(h);
    memcpy(p, text.c_str(), bytes);
    GlobalUnlock(h);
    bool ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
    if (!ok) GlobalFree(h);
    CloseClipboard();
    return ok;
}
static void SendKeys(std::initializer_list<std::pair<WORD, bool>> seq) {
    std::vector<INPUT> in;
    for (auto& k : seq) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.wVk = k.first;
        if (!k.second) i.ki.dwFlags = KEYEVENTF_KEYUP;
        in.push_back(i);
    }
    SendInput((UINT)in.size(), in.data(), sizeof(INPUT));
}
static void SendCtrlV() { SendKeys({{VK_CONTROL, true}, {'V', true}, {'V', false}, {VK_CONTROL, false}}); }
static void SendCtrlShiftV() {
    SendKeys({{VK_CONTROL, true}, {VK_SHIFT, true}, {'V', true}, {'V', false}, {VK_SHIFT, false}, {VK_CONTROL, false}});
}
static bool IsTerminalExe(const std::wstring& exe) {
    static const wchar_t* t[] = {L"windowsterminal.exe", L"wt.exe", L"cmd.exe", L"powershell.exe", L"pwsh.exe", L"conhost.exe",
                                 L"openconsole.exe", L"wezterm-gui.exe", L"alacritty.exe", L"mintty.exe", L"putty.exe",
                                 L"kitty.exe", L"hyper.exe", L"tabby.exe", L"ghostty.exe"};
    for (auto* x : t) if (exe == x) return true;
    return false;
}
static void PasteText(const std::wstring& text, bool forceTerminal = false) {
    g_hasSavedClip = false;
    if (g_cfg.labCopy) { WriteClipboardText(text); return; }
    bool term = forceTerminal || (g_cfg.terminalPaste && IsTerminalExe(LowerW(ForegroundExeName())));
    if (g_cfg.restoreClip) {
        g_hasSavedClip = ReadClipboardText(g_savedClip);
    }
    if (!WriteClipboardText(text)) { Log("clipboard write failed"); return; }
    g_clipSeqAfterPaste = GetClipboardSequenceNumber();
    if (term) SendCtrlShiftV(); else SendCtrlV();
    if (g_cfg.labEnter) SetTimer(g_hwnd, IDT_ENTER, 160, nullptr);
    if (g_cfg.restoreClip && g_hasSavedClip)
        SetTimer(g_hwnd, IDT_RESTORE, 600, nullptr);
}

// overlay pill: a soft capsule with a blossom badge and flowing silk ribbons ----------------
// drawn per pixel into a 32 bit surface so every edge is smooth,
// then handed to UpdateLayeredWindow, which also gives the fade for free.
static HDC g_pillDc = nullptr;
static HBITMAP g_pillBmp = nullptr;
static uint32_t* g_pillBits = nullptr;
static int g_pillSurfW = 0, g_pillSurfH = 0;
static void EnsurePillSurface() {
    if (g_pillDc && g_pillSurfW == g_pillW && g_pillSurfH == g_pillH) return;
    HDC scr = GetDC(nullptr);
    if (!g_pillDc) g_pillDc = CreateCompatibleDC(scr);
    else { SelectObject(g_pillDc, GetStockObject(NULL_BRUSH)); if (g_pillBmp) DeleteObject(g_pillBmp); }
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = g_pillW;
    bi.bmiHeader.biHeight = -g_pillH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_pillBmp = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, (void**)&g_pillBits, nullptr, 0);
    SelectObject(g_pillDc, g_pillBmp);
    ReleaseDC(nullptr, scr);
    g_pillSurfW = g_pillW; g_pillSurfH = g_pillH;
}
static void SetOverlayState(int s) {
    g_overlayState = s;
    g_stateStart = GetTickCount();
}
struct F3 { float r, g, b; };
static inline float Clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
static inline void Blend(F3& d, const F3& s, float a) {
    a = Clamp01(a);
    d.r += (s.r - d.r) * a; d.g += (s.g - d.g) * a; d.b += (s.b - d.b) * a;
}
static float SegDist(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    float L = vx * vx + vy * vy;
    float k = L > 0 ? Clamp01((wx * vx + wy * vy) / L) : 0.0f;
    float dx = wx - vx * k, dy = wy - vy * k;
    return sqrtf(dx * dx + dy * dy);
}
// coverage of a small egg shaped petal centred on cx,cy, turned by ang. s is physical pixels per unit
static float PetalCov(float px, float py, float cx, float cy, float ang, float a, float b, float s) {
    float dx = px - cx, dy = py - cy, c = cosf(ang), sn = sinf(ang);
    float u = dx * c + dy * sn, v = -dx * sn + dy * c;
    float q = sqrtf((u / a) * (u / a) + (v / b) * (v / b));
    return Clamp01(0.5f - (q - 1.0f) * std::min(a, b) * s);
}
// paints one frame into g_pillBits. state: 1 listening, 2 done, 3 nothing heard, 4 working.
// everything is designed in logical units and sampled at the physical size, so the bar is crisp at any scale
static void PaintPillFrame(int state, DWORD now, bool meeting) {
    EnsurePillSurface();
    const bool dk = g_P.dark;
    const float PI = 3.14159265f, S = g_pillS;
    const float W = (float)kPillLW, H = (float)kPillLH, R = H / 2.0f, cy = R;
    const int PW = g_pillW, PH = g_pillH;
    const float bx = R, by = R;               // badge centre
    const float x0 = 54.0f, x1 = W - 26.0f;   // where the ribbons live
    double elapsed = (double)(now - g_stateStart);
    float t = (float)(now * 0.001);

    F3 base = dk ? F3{33, 17, 39} : F3{255, 247, 251};
    F3 border = dk ? F3{122, 76, 130} : F3{244, 172, 202};
    F3 badge = dk ? F3{62, 34, 68} : F3{255, 228, 240};
    F3 rib[3];
    if (dk) { rib[0] = {255, 120, 164}; rib[1] = {255, 176, 202}; rib[2] = {255, 222, 236}; }
    else    { rib[0] = {226, 84, 134};  rib[1] = {244, 138, 176}; rib[2] = {252, 190, 212}; }
    F3 mark = rib[0];
    if (meeting) {
        if (dk) { rib[0] = {176, 146, 255}; rib[1] = {200, 180, 255}; rib[2] = {228, 218, 255}; badge = {52, 40, 90}; }
        else    { rib[0] = {120, 92, 214};  rib[1] = {164, 136, 236}; rib[2] = {204, 186, 248}; badge = {236, 228, 255}; }
        mark = rib[0];
    }
    F3 petalOut = rib[0], petalIn = rib[2];
    if (state == 4) {
        if (dk) { rib[0] = {255, 176, 64}; rib[1] = {255, 204, 112}; rib[2] = {255, 230, 166}; }
        else    { rib[0] = {226, 142, 20}; rib[1] = {244, 178, 70};  rib[2] = {252, 212, 138}; }
    }
    if (state == 2) {
        badge = dk ? F3{30, 70, 48} : F3{214, 242, 214};
        mark = dk ? F3{120, 224, 150} : F3{44, 140, 76};
    }
    if (state == 3) {
        if (dk) { rib[0] = {255, 110, 90}; rib[1] = {255, 150, 130}; rib[2] = {255, 196, 184}; badge = {72, 30, 28}; mark = {255, 112, 92}; }
        else    { rib[0] = {214, 64, 48};  rib[1] = {238, 110, 92};  rib[2] = {248, 162, 148}; badge = {255, 226, 220}; mark = {206, 58, 44}; }
    }
    const F3 gold = dk ? F3{255, 206, 110} : F3{240, 176, 50};

    // ribbon curves, one physical column at a time
    static float yv[3][640], sl[3][640];
    static const float kk[3] = {0.118f, 0.152f, 0.094f}, ww[3] = {3.4f, -2.6f, 1.8f}, ph[3] = {0.0f, 1.4f, 2.9f},
                       af[3] = {1.0f, 0.78f, 0.56f}, wd[3] = {2.5f, 2.0f, 1.6f};
    float spd = state == 4 ? 2.4f : 1.0f;
    float settle = state == 2 ? (float)std::max(0.0, 1.0 - elapsed / 380.0) : 1.0f;
    for (int x = 0; x < PW && x < 640; x++) {
        float lx = (x + 0.5f) / S;
        float u = (lx - x0) / (x1 - x0);
        float env = (u <= 0 || u >= 1) ? 0.0f : powf(sinf(PI * u), 0.75f);
        float A;
        if (state == 1) {
            float d = fabsf(u - 0.5f) * 2.0f * 23.0f;
            int i0 = std::min(23, (int)d), i1 = std::min(23, i0 + 1);
            float lv = g_levelHist[i0] * (1.0f - (d - i0)) + g_levelHist[i1] * (d - i0);
            A = (1.1f + 11.5f * lv) * env;
        } else if (state == 4) A = 2.6f * env;
        else if (state == 2) A = 2.4f * env * settle;
        else A = 0.6f * env;
        for (int i = 0; i < 3; i++) {
            float arg = kk[i] * lx - ww[i] * spd * t + ph[i];
            yv[i][x] = cy + A * af[i] * sinf(arg);
            sl[i][x] = A * af[i] * kk[i] * cosf(arg);
        }
    }
    float lvl0 = state == 1 ? std::min(1.0f, g_levelHist[0] * 1.4f) : 0.0f;

    for (int y = 0; y < PH; y++)
        for (int x = 0; x < PW; x++) {
            float lx = (x + 0.5f) / S, ly = (y + 0.5f) / S;   // logical position of this pixel
            int xi = std::min(x, 639);
            float qx = std::min(std::max(lx, R), W - R);
            float sd = sqrtf((lx - qx) * (lx - qx) + (ly - R) * (ly - R)) - R; // logical distance to the capsule edge
            float cov = Clamp01(0.5f - sd * S);
            F3 col = base;
            float shade = 1.0f - ly / H;
            Blend(col, dk ? F3{70, 40, 78} : F3{255, 255, 255}, shade * 0.35f);
            Blend(col, border, Clamp01((sd * S + 1.7f) / 1.7f));

            float ef = Clamp01((lx - (x0 - 8.0f)) / 12.0f) * Clamp01(((x1 + 8.0f) - lx) / 12.0f);
            if (ef > 0) {
                float ra = state == 3 ? 0.65f : 1.0f;
                for (int i = 2; i >= 0; i--) {
                    float d = fabsf(ly - yv[i][xi]) / sqrtf(1.0f + sl[i][xi] * sl[i][xi]);
                    Blend(col, rib[i], 0.20f * expf(-d * d / 14.0f) * ef * ra);
                    Blend(col, rib[i], Clamp01((wd[i] * 0.5f - d) * S + 0.5f) * ef * ra);
                }
            }
            if (state == 1 || state == 4) {
                for (int k = 0; k < 4; k++) {
                    float span = x1 - x0 + 24.0f;
                    float xp = x1 + 6.0f - fmodf(t * (15.0f + 5.0f * k) + k * 43.0f, span);
                    int cxp = std::max(0, std::min(PW - 1, (int)(xp * S)));
                    float yp = yv[0][std::min(cxp, 639)] + 4.5f * sinf(t * 2.0f + k * 1.7f) * (k % 2 ? 1 : -1);
                    float pc = PetalCov(lx, ly, xp, yp, t * 1.8f + k * 2.1f, 3.6f, 2.1f, S);
                    if (pc > 0) Blend(col, rib[1], pc * 0.95f * Clamp01((xp - x0 + 4.0f) / 12.0f));
                }
            }
            if (state == 2) {
                float e = (float)std::min(1.0, elapsed / 800.0);
                if (e < 1.0f)
                    for (int k = 0; k < 7; k++) {
                        float a = -1.0f + 2.0f * k / 6.0f;
                        float dist = 18.0f + e * (50.0f + 22.0f * (float)((k * 37) % 10) / 10.0f);
                        float cxp = bx + cosf(a) * dist, cyp = by + sinf(a) * dist * 0.7f + e * e * 7.0f;
                        float pc = PetalCov(lx, ly, cxp, cyp, a + e * 6.0f * (k % 2 ? 1.0f : -1.0f), 3.4f, 2.0f, S);
                        if (pc > 0) Blend(col, rib[1], pc * (1.0f - e) * 0.95f);
                    }
            }

            float dxb = lx - bx, dyb = ly - by, rb = sqrtf(dxb * dxb + dyb * dyb);
            float bcov = Clamp01((17.0f - rb) * S + 0.5f);
            if (bcov > 0) {
                Blend(col, badge, bcov);
                Blend(col, border, Clamp01(1.1f - fabsf(rb - 16.4f) * S) * 0.7f);
                if (state == 1 || state == 4) {
                    float rot = state == 4 ? t * 5.2f : t * 0.9f + lvl0 * 2.0f;
                    float Rb = state == 4 ? 9.4f + 0.6f * sinf(t * 8.0f) : 7.4f + 4.4f * lvl0;
                    float th = atan2f(dyb, dxb) - rot;
                    float ph2 = 2.5f * th;
                    float kpk = roundf(ph2 / PI);
                    float ad = (ph2 - kpk * PI) / 2.5f;
                    float lobe = sqrtf(fabsf(cosf(ph2)));
                    float rho = Rb * (0.56f + 0.44f * lobe) - Rb * 0.16f * expf(-ad * ad / 0.03f);
                    float pcov = Clamp01((rho - rb) * S + 0.5f);
                    if (pcov > 0) {
                        float tt = Clamp01(rb / Rb);
                        F3 pc{petalIn.r + (petalOut.r - petalIn.r) * (1.0f - tt) * 0.9f, petalIn.g + (petalOut.g - petalIn.g) * (1.0f - tt) * 0.9f,
                              petalIn.b + (petalOut.b - petalIn.b) * (1.0f - tt) * 0.9f};
                        F3 rim = tt > 0.55f ? petalIn : petalOut;
                        Blend(pc, rim, (tt > 0.55f ? (tt - 0.55f) * 1.2f : 0.0f) * 0.7f);
                        Blend(col, pc, pcov);
                    }
                    Blend(col, gold, Clamp01((1.9f - rb) * S + 0.5f));
                } else if (state == 2) {
                    float pr = (float)std::min(1.0, elapsed / 260.0);
                    float L1 = 5.66f, L2 = 11.3f, drawn = pr * (L1 + L2);
                    float ax = bx - 5.5f, ay = by + 0.5f, mx = bx - 1.5f, my = by + 4.5f, cx2 = bx + 6.0f, cy2 = by - 4.0f;
                    float e1 = std::min(1.0f, drawn / L1);
                    float dmin = SegDist(lx, ly, ax, ay, ax + (mx - ax) * e1, ay + (my - ay) * e1);
                    if (drawn > L1) {
                        float e2 = std::min(1.0f, (drawn - L1) / L2);
                        dmin = std::min(dmin, SegDist(lx, ly, mx, my, mx + (cx2 - mx) * e2, my + (cy2 - my) * e2));
                    }
                    Blend(col, mark, Clamp01((1.25f - dmin) * S + 0.5f) * bcov);
                } else if (state == 3) {
                    float pr = (float)std::min(1.0, elapsed / 200.0);
                    float dmin = std::min(SegDist(lx, ly, bx - 4.4f, by - 4.4f, bx + 4.4f, by + 4.4f),
                                          SegDist(lx, ly, bx + 4.4f, by - 4.4f, bx - 4.4f, by + 4.4f));
                    Blend(col, mark, Clamp01((1.25f - dmin) * S + 0.5f) * pr);
                }
            }
            if (state == 4) {
                float gx = x0 + fmodf(t * 120.0f, (x1 - x0) + 60.0f) - 30.0f;
                int gi = std::max(0, std::min(639, std::min(PW - 1, (int)(gx * S))));
                float gd = sqrtf((lx - gx) * (lx - gx) + (ly - yv[0][gi]) * (ly - yv[0][gi]));
                Blend(col, F3{255, 255, 255}, 0.75f * expf(-gd * gd / 9.0f) * ef);
            }
            uint32_t A8 = (uint32_t)(cov * 255.0f + 0.5f);
            uint32_t Rr = (uint32_t)(std::min(255.0f, col.r) * cov + 0.5f);
            uint32_t Gg = (uint32_t)(std::min(255.0f, col.g) * cov + 0.5f);
            uint32_t Bb = (uint32_t)(std::min(255.0f, col.b) * cov + 0.5f);
            g_pillBits[y * PW + x] = (A8 << 24) | (Rr << 16) | (Gg << 8) | Bb;
        }
}
static void PresentPill(int x, int y, BYTE alpha) {
    if (!g_overlay || !g_pillDc) return;
    POINT pt{x, y}, src{0, 0};
    SIZE sz{g_pillW, g_pillH};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_overlay, nullptr, &pt, &sz, g_pillDc, &src, 0, &bf, ULW_ALPHA);
}
static void LayoutOverlay() {
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    g_overlayBaseX = wa.left + ((wa.right - wa.left) - g_pillW) / 2;
    g_overlayBaseY = g_cfg.pillPosition == "bottom" ? wa.bottom - g_pillH - (int)(26 * g_pillS) : wa.top + (int)(12 * g_pillS);
}
// one animation tick: slide and fade in on show, shake on error, then present
static void RenderOverlay() {
    if (g_headless || !g_overlay || g_overlayState == 0) return;
    DWORD now = GetTickCount();
    bool meeting = !g_overlayText.empty();
    PaintPillFrame(g_overlayState, now, meeting);
    double p = std::min(1.0, (double)(now - g_overlayStart) / 190.0);
    double ease = 1.0 - (1.0 - p) * (1.0 - p) * (1.0 - p);
    int slide = (int)((1.0 - ease) * 14.0 * g_pillS);
    int y = g_overlayBaseY + (g_cfg.pillPosition == "bottom" ? slide : -slide);
    int x = g_overlayBaseX;
    if (g_overlayState == 3) {
        double el = (double)(now - g_stateStart);
        if (el < 520) x += (int)(sin(el * 0.09) * 6.0 * g_pillS * (1.0 - el / 520.0));
    }
    PresentPill(x, y, (BYTE)(255.0 * ease));
}
static void ShowOverlay(bool show) {
    if (g_headless || !g_overlay) return;
    if (show) {
        if (g_overlayState == 0) SetOverlayState(1);
        if (!IsWindowVisible(g_overlay)) {
            g_overlayStart = GetTickCount();
            memset(g_levelHist, 0, sizeof(g_levelHist));
            g_level = 0;
        }
        LayoutOverlay();
        RenderOverlay();
        ShowWindow(g_overlay, SW_SHOWNOACTIVATE);
        RenderOverlay();
    } else ShowWindow(g_overlay, SW_HIDE);
}
static LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // clicks fall through to whatever is under the bar
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// SAPI ------------------------------------------------------------------------
static void ReleaseSapi() {
    if (g_gram) { g_gram->Release(); g_gram = nullptr; }
    if (g_ctx)  { g_ctx->Release();  g_ctx = nullptr; }
    if (g_rec)  { g_rec->Release();  g_rec = nullptr; }
    if (g_fileStream) { g_fileStream->Release(); g_fileStream = nullptr; }
    if (!g_decodeTemp.empty()) { DeleteFileW(g_decodeTemp.c_str()); g_decodeTemp.clear(); }
}
static bool DecodeToWav16k(const std::wstring& input, std::wstring& wavPath, std::wstring& tempPath);
// Pick a recognizer token for a language code such as en-US or es-ES.
// Prefers the desktop engine token over the OneCore shell token when both match.
static bool SelectRecognizerByLanguage(const std::string& lang, std::wstring& outId) {
    if (lang.empty() || lang == "auto") return false;
    struct Loc { const char* code; int lcid; };
    static const Loc kLocs[] = {
        {"en-US",1033},{"en-GB",2057},{"en",1033},{"es-ES",3082},{"es",3082},{"fr-FR",1036},{"fr",1036},
        {"de-DE",1031},{"de",1031},{"it-IT",1040},{"it",1040},{"pt-BR",1046},{"pt-PT",2070},{"pt",1046},
        {"ru-RU",1049},{"ru",1049},{"ar-SA",1025},{"ar",1025},{"hi-IN",1079},{"hi",1079},
        {"ja-JP",1041},{"ja",1041},{"ko-KR",1042},{"ko",1042},{"zh-CN",2052},{"zh",2052},
        {"nl-NL",1043},{"nl",1043},{"sv-SE",1053},{"sv",1053},{"pl-PL",1045},{"pl",1045},
        {"tr-TR",1055},{"tr",1055},{"uk-UA",1058},{"uk",1058},{"vi-VN",1066},{"vi",1066},
        {"th-TH",1054},{"th",1054},{"id-ID",1057},{"id",1057},{"he-IL",1037},{"he",1037},
        {"el-GR",1032},{"el",1032},{"cs-CZ",1029},{"cs",1029},{"da-DK",1030},{"da",1030},
        {"fi-FI",1035},{"fi",1035},{"nb-NO",1044},{"no",1044},{"hu-HU",1038},{"hu",1038},
        {"ro-RO",1048},{"ro",1048},{"bg-BG",1026},{"hr-HR",1050},{"sk-SK",1051},{"sl-SI",1060},
        {"et-EE",1061},{"lv-LV",1062},{"lt-LT",1063},
    };
    std::string low = lang;
    for (auto& c : low) c = (char)tolower((unsigned char)c);
    std::string primary = low.substr(0, 2);
    int lcid = 0;
    for (auto& e : kLocs) {
        std::string code = e.code;
        for (auto& c : code) c = (char)tolower((unsigned char)c);
        if (code == low) { lcid = e.lcid; break; }
    }
    if (!lcid) for (auto& e : kLocs) if (std::string(e.code).substr(0, 2) == primary) { lcid = e.lcid; break; }
    ISpObjectTokenCategory* cat = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL,
                                  IID_ISpObjectTokenCategory, (void**)&cat);
    if (FAILED(hr) || !cat) return false;
    hr = cat->SetId(SPCAT_RECOGNIZERS, FALSE);
    IEnumSpObjectTokens* en = nullptr;
    if (SUCCEEDED(hr)) hr = cat->EnumTokens(nullptr, nullptr, &en);
    cat->Release();
    if (FAILED(hr) || !en) return false;
    std::wstring wantId = Wide(low);
    std::wstring wantPrimary = Wide(primary);
    std::wstring wantLcid = std::to_wstring(lcid);
    ISpObjectToken* candidate = nullptr;
    std::wstring candidateId;
    bool done = false;
    while (!done) {
        ISpObjectToken* tok = nullptr;
        ULONG fetched = 0;
        if (en->Next(1, &tok, &fetched) != S_OK || !fetched || !tok) break;
        LPWSTR id = nullptr;
        tok->GetId(&id);
        std::wstring idW = id ? id : L"";
        LPWSTR attr = nullptr;
        tok->GetStringValue(L"Language", &attr);
        std::wstring attrW = attr ? attr : L"";
        if (attr) CoTaskMemFree(attr);
        std::wstring idLow = LowerW(idW);
        bool match = (lcid && attrW == wantLcid) ||
                     idLow.find(wantId) != std::wstring::npos ||
                     (!lcid && idLow.find(wantPrimary) != std::wstring::npos) ||
                     (lcid && idLow.find(wantLcid) != std::wstring::npos);
        if (match) {
            bool preferred = idLow.find(L"-80-") != std::wstring::npos &&
                             idLow.find(L"winmo") == std::wstring::npos;
            if (preferred) {
                g_rec->SetRecognizer(tok);
                outId = idW;
                if (candidate) candidate->Release();
                tok->Release();
                done = true;
                break;
            }
            if (!candidate) {
                candidate = tok;
                candidateId = idW;
                tok->AddRef();
            }
        }
        tok->Release();
        if (id) CoTaskMemFree(id);
    }
    en->Release();
    if (done) return true;
    if (candidate) {
        g_rec->SetRecognizer(candidate);
        outId = candidateId;
        candidate->Release();
        return true;
    }
    return false;
}
static std::wstring DefaultCaptureName();
static bool IsBluetoothName(const std::wstring& n);
// sapi opens its own audio input. this finds the token for the microphone chosen in settings, or a
// non bluetooth one when the default is a headset, and returns null when the system default is fine
static ISpObjectToken* FindSapiMic() {
    ISpObjectToken* found = nullptr;
    ISpObjectTokenCategory* cat = nullptr;
    if (FAILED(CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL, IID_ISpObjectTokenCategory, (void**)&cat)) || !cat) return nullptr;
    IEnumSpObjectTokens* en = nullptr;
    if (SUCCEEDED(cat->SetId(SPCAT_AUDIOIN, FALSE)) && SUCCEEDED(cat->EnumTokens(nullptr, nullptr, &en)) && en) {
        ULONG n = 0;
        en->GetCount(&n);
        bool dodge = g_cfg.micName.empty() && g_cfg.avoidBluetooth && IsBluetoothName(DefaultCaptureName());
        std::wstring want = LowerW(g_cfg.micName);
        for (ULONG i = 0; i < n && !found; i++) {
            ISpObjectToken* tok = nullptr;
            if (FAILED(en->Item(i, &tok)) || !tok) continue;
            LPWSTR nm = nullptr;
            std::wstring name;
            if (SUCCEEDED(tok->GetStringValue(nullptr, &nm)) && nm) { name = nm; CoTaskMemFree(nm); }
            std::wstring low = LowerW(name);
            bool match = false;
            if (!want.empty()) match = !low.empty() && (low.find(want) != std::wstring::npos || want.find(low) != std::wstring::npos);
            else if (dodge) match = !name.empty() && !IsBluetoothName(name);
            if (match) found = tok; else tok->Release();
        }
        en->Release();
    }
    cat->Release();
    return found;
}
static void SapiApplyMic() {
    if (!g_rec || g_transcribeMode || g_listening) return;
    ISpObjectToken* tok = FindSapiMic();
    HRESULT hr = g_rec->SetInput(tok, TRUE);
    if (tok) tok->Release();
    if (FAILED(hr)) { LogHr("SetInput(microphone)", hr); g_rec->SetInput(nullptr, TRUE); }
}
static bool InitSapi() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) { LogHr("CoInitializeEx", hr); return false; }

    hr = CoCreateInstance(CLSID_SpInprocRecognizer, nullptr, CLSCTX_ALL, IID_ISpRecognizer, (void**)&g_rec);
    if (FAILED(hr)) { LogHr("create recognizer", hr); return false; }

    // A fresh in-proc recognizer binds the system-default engine; read its
    // token id back for logging / --check. A configured language wins when
    // a matching token exists on this machine.
    if (!SelectRecognizerByLanguage(g_cfg.language, g_recognizerId)) {
        ISpObjectToken* tok = nullptr;
        if (SUCCEEDED(g_rec->GetRecognizer(&tok)) && tok) {
            g_rec->SetRecognizer(tok);
            LPWSTR id = nullptr;
            if (SUCCEEDED(tok->GetId(&id)) && id) { g_recognizerId = id; CoTaskMemFree(id); }
            tok->Release();
        }
    }

    if (g_transcribeMode) {
        // File input for --transcribe: SpFileStream over the target audio file.
        hr = CoCreateInstance(CLSID_SpStream, nullptr, CLSCTX_ALL, IID_ISpStream, (void**)&g_fileStream);
        if (FAILED(hr)) { LogHr("create SpFileStream", hr); return false; }
        {
            std::wstring wavPath, tempPath;
            if (!DecodeToWav16k(g_transcribePath, wavPath, tempPath)) return false;
            g_decodeTemp = tempPath;
            hr = g_fileStream->BindToFile(wavPath.c_str(), SPFM_OPEN_READONLY, nullptr, nullptr, SPFEI_ALL_EVENTS);
        }
        if (FAILED(hr)) { LogHr("SpFileStream.Open", hr); return false; }
        hr = g_rec->SetInput(g_fileStream, TRUE);
        if (FAILED(hr)) { LogHr("SetInput(file)", hr); return false; }
    } else {
        ISpObjectToken* micTok = FindSapiMic();
        hr = g_rec->SetInput(micTok, TRUE); // the chosen microphone, or the default one when none is chosen
        if (micTok) micTok->Release();
        if (FAILED(hr)) hr = g_rec->SetInput(nullptr, TRUE);
        if (FAILED(hr)) { LogHr("SetInput(default mic)", hr); return false; }
    }

    hr = g_rec->CreateRecoContext(&g_ctx);
    if (FAILED(hr)) { LogHr("CreateRecoContext", hr); return false; }

    hr = g_ctx->SetNotifyWindowMessage(g_hwnd, WM_SAPI, 0, 0);
    if (FAILED(hr)) LogHr("SetNotifyWindowMessage", hr);
    ULONGLONG interest = SPFEI(SPEI_RECOGNITION) | SPFEI(SPEI_FALSE_RECOGNITION) | SPFEI(SPEI_HYPOTHESIS);
    hr = g_ctx->SetInterest(interest, interest);
    if (FAILED(hr)) LogHr("SetInterest", hr);
    if (g_transcribeMode) {
        // End-of-input signalling for file streams; failure here is not fatal
        // because the safety timer in --transcribe mode still bounds the run.
        ULONGLONG endInterest = interest | SPFEI(SPEI_END_SR_STREAM);
        hr = g_ctx->SetInterest(endInterest, endInterest);
        if (FAILED(hr)) LogHr("SetInterest(end-of-stream)", hr);
    }

    hr = g_ctx->CreateGrammar(1, &g_gram);
    if (FAILED(hr)) { LogHr("CreateGrammar", hr); return false; }
    hr = g_gram->LoadDictation(nullptr, SPLO_STATIC);
    if (FAILED(hr)) { LogHr("LoadDictation", hr); return false; }
    hr = g_gram->SetGrammarState(SPGS_ENABLED);
    if (FAILED(hr)) LogHr("SetGrammarState", hr);
    // Dictation grammars activate via SetDictationState, not SetGrammarState.
    hr = g_gram->SetDictationState(SPRS_ACTIVE);
    if (FAILED(hr)) LogHr("SetDictationState", hr);

    // NOTE: no SetRecoState(INACTIVE) here - cycling it before ACTIVE makes
    // the engine treat file input as ended after the first segment.
    {
        char buf[512];
        _snprintf_s(buf, sizeof(buf), _TRUNCATE, "SAPI ready, recognizer=%s",
                    Narrow(g_recognizerId).c_str());
        Log(buf);
    }
    return true;
}
static std::wstring ResultText(ISpRecoResult* res) {
    LPWSTR txt = nullptr;
    if (FAILED(res->GetText(0, SP_GETWHOLEPHRASE, TRUE, &txt, nullptr)) || !txt) return {};
    std::wstring out = txt;
    CoTaskMemFree(txt);
    return TrimW(out);
}

// neural backend (sherpa-onnx Whisper, loaded dynamically) ----------------------
struct SherpaApi {
    HMODULE dll = nullptr;
    decltype(&SherpaOnnxCreateOfflineRecognizer) create = nullptr;
    decltype(&SherpaOnnxDestroyOfflineRecognizer) destroyRec = nullptr;
    decltype(&SherpaOnnxCreateOfflineStream) createStream = nullptr;
    decltype(&SherpaOnnxDestroyOfflineStream) destroyStream = nullptr;
    decltype(&SherpaOnnxAcceptWaveformOffline) accept = nullptr;
    decltype(&SherpaOnnxDecodeOfflineStream) decode = nullptr;
    decltype(&SherpaOnnxGetOfflineStreamResult) getResult = nullptr;
    decltype(&SherpaOnnxDestroyOfflineRecognizerResult) destroyResult = nullptr;
};
static SherpaApi g_sherpa;
static const SherpaOnnxOfflineRecognizer* g_neuralRec = nullptr;
static bool g_neuralTried = false;
static bool g_neuralListening = false;
static bool g_termDictation = false; // the terminal key started this dictation
static ULONGLONG g_lastNeuralUse = 0; // for freeing the model after it sits idle
// A model folder is any folder holding an encoder, a decoder and a tokens file.
// A joiner file marks a transducer (parakeet), otherwise it is treated as whisper.
// int8 files win over fp32 ones when both are there.
struct ModelFiles { std::wstring encoder, decoder, joiner, tokens; bool transducer = false, ok = false; };
static ModelFiles FindModelFiles(const std::wstring& dir) {
    ModelFiles mf;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return mf;
    auto better = [](const std::wstring& cur, const std::wstring& cand) {
        if (cur.empty()) return true;
        return LowerW(cand).find(L"int8") != std::wstring::npos &&
               LowerW(cur).find(L"int8") == std::wstring::npos;
    };
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring name = fd.cFileName, low = LowerW(name), full = dir + L"\\" + name;
        bool onnx = low.size() > 5 && low.compare(low.size() - 5, 5, L".onnx") == 0;
        if (onnx && low.find(L"encoder") != std::wstring::npos && better(mf.encoder, name)) mf.encoder = full;
        else if (onnx && low.find(L"decoder") != std::wstring::npos && better(mf.decoder, name)) mf.decoder = full;
        else if (onnx && low.find(L"joiner") != std::wstring::npos && better(mf.joiner, name)) mf.joiner = full;
        else if (low.size() >= 10 && low.compare(low.size() - 10, 10, L"tokens.txt") == 0) mf.tokens = full;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    mf.transducer = !mf.joiner.empty();
    mf.ok = !mf.encoder.empty() && !mf.decoder.empty() && !mf.tokens.empty();
    return mf;
}
static bool EnsureNeural() {
    if (g_neuralRec) return true;
    if (g_neuralTried) return false;
    g_neuralTried = true;
    std::wstring sherpaDir = g_cfg.exeDir + L"\\sherpa";
    SetDllDirectoryW(sherpaDir.c_str());
    std::wstring dllPath = sherpaDir + L"\\sherpa-onnx-c-api.dll";
    g_sherpa.dll = LoadLibraryW(dllPath.c_str());
    if (!g_sherpa.dll) { Log("neural: sherpa-onnx-c-api.dll not found/loadable"); return false; }
    auto proc = [&](const char* name) -> FARPROC { return GetProcAddress(g_sherpa.dll, name); };
    g_sherpa.create = (decltype(&SherpaOnnxCreateOfflineRecognizer))proc("SherpaOnnxCreateOfflineRecognizer");
    g_sherpa.destroyRec = (decltype(&SherpaOnnxDestroyOfflineRecognizer))proc("SherpaOnnxDestroyOfflineRecognizer");
    g_sherpa.createStream = (decltype(&SherpaOnnxCreateOfflineStream))proc("SherpaOnnxCreateOfflineStream");
    g_sherpa.destroyStream = (decltype(&SherpaOnnxDestroyOfflineStream))proc("SherpaOnnxDestroyOfflineStream");
    g_sherpa.accept = (decltype(&SherpaOnnxAcceptWaveformOffline))proc("SherpaOnnxAcceptWaveformOffline");
    g_sherpa.decode = (decltype(&SherpaOnnxDecodeOfflineStream))proc("SherpaOnnxDecodeOfflineStream");
    g_sherpa.getResult = (decltype(&SherpaOnnxGetOfflineStreamResult))proc("SherpaOnnxGetOfflineStreamResult");
    g_sherpa.destroyResult = (decltype(&SherpaOnnxDestroyOfflineRecognizerResult))proc("SherpaOnnxDestroyOfflineRecognizerResult");
    if (!g_sherpa.create || !g_sherpa.createStream || !g_sherpa.accept || !g_sherpa.decode || !g_sherpa.getResult) {
        Log("neural: sherpa-onnx exports missing");
        return false;
    }
    ModelFiles mf = FindModelFiles(g_cfg.neuralModelDir);
    if (!mf.ok) {
        Log("neural: no usable model in the model folder (need encoder, decoder, tokens)");
        return false;
    }
    static std::string sEnc, sDec, sJoin, sTok;
    sEnc = Narrow(mf.encoder);
    sDec = Narrow(mf.decoder);
    sJoin = Narrow(mf.joiner);
    sTok = Narrow(mf.tokens);
    SherpaOnnxOfflineRecognizerConfig cfg{};
    cfg.feat_config.sample_rate = 16000;
    cfg.feat_config.feature_dim = 80;
    if (mf.transducer) {
        // nemo style transducer such as parakeet tdt
        cfg.model_config.transducer.encoder = sEnc.c_str();
        cfg.model_config.transducer.decoder = sDec.c_str();
        cfg.model_config.transducer.joiner = sJoin.c_str();
        cfg.model_config.model_type = "nemo_transducer";
    } else {
        cfg.model_config.whisper.encoder = sEnc.c_str();
        cfg.model_config.whisper.decoder = sDec.c_str();
        cfg.model_config.whisper.language = g_cfg.neuralLanguage.c_str();
        cfg.model_config.whisper.task = "transcribe";
        cfg.model_config.whisper.tail_paddings = 0;
        cfg.model_config.model_type = "";
    }
    cfg.model_config.tokens = sTok.c_str();
    cfg.model_config.num_threads = g_cfg.neuralThreads > 0 ? g_cfg.neuralThreads : 2;
    cfg.model_config.debug = 0;
    cfg.model_config.provider = "cpu";
    cfg.model_config.modeling_unit = "";
    cfg.model_config.bpe_vocab = "";
    cfg.decoding_method = "greedy_search";
    cfg.max_active_paths = 4;
    g_neuralRec = g_sherpa.create(&cfg);
    if (!g_neuralRec) { Log("neural: SherpaOnnxCreateOfflineRecognizer failed (check model files)"); return false; }
    Log(mf.transducer ? "neural backend ready (sherpa-onnx transducer)" : "neural backend ready (sherpa-onnx whisper)");
    g_lastNeuralUse = GetTickCount64();
    return true;
}
static void ResetNeural() {
    if (g_neuralRec && g_sherpa.destroyRec) g_sherpa.destroyRec(g_neuralRec);
    g_neuralRec = nullptr;
    g_neuralTried = false;
}
static std::wstring NeuralTranscribeSamples(const std::vector<float>& samples) {
    if (samples.empty() || !EnsureNeural()) return {};
    const SherpaOnnxOfflineStream* stream = g_sherpa.createStream(g_neuralRec);
    if (!stream) return {};
    g_sherpa.accept(stream, 16000, samples.data(), (int32_t)samples.size());
    g_sherpa.decode(g_neuralRec, stream);
    const SherpaOnnxOfflineRecognizerResult* res = g_sherpa.getResult(stream);
    std::wstring text;
    if (res && res->text) text = Wide(std::string(res->text));
    if (res && g_sherpa.destroyResult) g_sherpa.destroyResult(res);
    if (g_sherpa.destroyStream) g_sherpa.destroyStream(stream);
    g_lastNeuralUse = GetTickCount64();
    return TrimW(text);
}
static bool ReadWav16k(const std::wstring& path, std::vector<float>& out) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
    std::vector<unsigned char> bytes;
    unsigned char chunk[65536];
    size_t n = 0;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) bytes.insert(bytes.end(), chunk, chunk + n);
    fclose(f);
    auto u16 = [&bytes](size_t p) -> unsigned { return bytes[p] | (bytes[p + 1] << 8); };
    auto u32 = [&bytes](size_t p) -> unsigned {
        return bytes[p] | (bytes[p + 1] << 8) | (bytes[p + 2] << 16) | ((unsigned)bytes[p + 3] << 24);
    };
    if (bytes.size() < 44 || memcmp(bytes.data(), "RIFF", 4) != 0 || memcmp(bytes.data() + 8, "WAVE", 4) != 0)
        return false;
    unsigned fmtTag = 0, channels = 0, rate = 0, bits = 0;
    size_t dataPos = 0, dataSize = 0;
    for (size_t p = 12; p + 8 <= bytes.size();) {
        unsigned sz = u32(p + 4);
        if (memcmp(bytes.data() + p, "fmt ", 4) == 0 && sz >= 16) {
            fmtTag = u16(p + 8); channels = u16(p + 10); rate = u32(p + 12); bits = u16(p + 22);
        } else if (memcmp(bytes.data() + p, "data", 4) == 0) {
            dataPos = p + 8;
            dataSize = std::min<size_t>(sz, bytes.size() > dataPos ? bytes.size() - dataPos : 0);
            break;
        }
        p += 8 + sz + (sz & 1);
    }
    if (!dataPos || !channels || !rate || !bits) return false;
    size_t frameBytes = channels * (bits / 8);
    if (!frameBytes || (fmtTag != 1 && fmtTag != 3)) return false;
    size_t frames = dataSize / frameBytes;
    std::vector<float> mono;
    mono.reserve(frames);
    for (size_t i = 0; i < frames; i++) {
        size_t base = dataPos + i * frameBytes;
        double sum = 0;
        for (unsigned ch = 0; ch < channels; ch++) {
            size_t at = base + ch * (bits / 8);
            double v = 0;
            if (fmtTag == 3 && bits == 32) {
                float fv; memcpy(&fv, bytes.data() + at, 4); v = fv;
            } else if (bits == 16) {
                int16_t s; memcpy(&s, bytes.data() + at, 2); v = s / 32768.0;
            } else if (bits == 8) {
                v = (bytes[at] - 128) / 128.0;
            } else if (bits == 24) {
                int32_t s = bytes[at] | (bytes[at + 1] << 8) | (bytes[at + 2] << 16);
                if (s & 0x800000) s -= 0x1000000;
                v = s / 8388608.0;
            } else if (bits == 32) {
                int32_t s; memcpy(&s, bytes.data() + at, 4); v = s / 2147483648.0;
            }
            sum += v;
        }
        mono.push_back((float)(sum / channels));
    }
    if (rate == 16000) { out = mono; return true; }
    size_t outLen = (size_t)((double)mono.size() * 16000.0 / rate);
    out.resize(outLen);
    for (size_t i = 0; i < outLen; i++) {
        double src = (double)i * rate / 16000.0;
        size_t lo = (size_t)src;
        size_t hi = std::min(lo + 1, mono.size() - 1);
        double frac = src - lo;
        out[i] = (float)(mono[lo] * (1 - frac) + mono[hi] * frac);
    }
    return true;
}
static std::wstring NeuralTranscribeFile(const std::wstring& path);
static std::wstring NeuralTranscribeWav(const std::wstring& path) {
    std::vector<float> samples;
    if (!ReadWav16k(path, samples)) return {};
    return NeuralTranscribeSamples(samples);
}
// ffmpeg decode + wav writer + self-transcription ------------------------------
static bool FileHasPath(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static bool FileExistsW(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}
static bool EndsWithLower(const std::wstring& s, const wchar_t* suffix) {
    std::wstring low = LowerW(s);
    size_t n = wcslen(suffix);
    return low.size() >= n && low.compare(low.size() - n, n, suffix) == 0;
}
static void EnsureDir(const std::wstring& p) { CreateDirectoryW(p.c_str(), nullptr); }
static std::wstring FindFfmpeg() {
    if (!g_cfg.ffmpegPath.empty()) return g_cfg.ffmpegPath;
    std::wstring beside = g_cfg.exeDir + L"\\ffmpeg.exe";
    if (FileExistsW(beside)) return beside;
    wchar_t buf[32768];
    DWORD n = GetEnvironmentVariableW(L"PATH", buf, 32768);
    if (n > 0 && n < sizeof(buf) / sizeof(wchar_t)) {
        std::wstring path(buf, n);
        size_t i = 0;
        while (i <= path.size()) {
            size_t j = path.find(L';', i);
            if (j == std::wstring::npos) j = path.size();
            std::wstring dir = path.substr(i, j - i);
            if (!dir.empty() && FileExistsW(dir + L"\\ffmpeg.exe")) return dir + L"\\ffmpeg.exe";
            if (j == path.size()) break;
            i = j + 1;
        }
    }
    return L"ffmpeg"; // let CreateProcess search PATH
}
// Returns true and sets wavPath (temp file in cache\ when decoding; tempPath
// then holds the file to delete after use).
static bool DecodeToWav16k(const std::wstring& input, std::wstring& wavPath, std::wstring& tempPath) {
    wavPath.clear(); tempPath.clear();
    if (EndsWithLower(input, L".wav")) { wavPath = input; return true; }
    EnsureDir(g_cfg.cacheDir);
    wchar_t name[128];
    _snwprintf_s(name, 128, _TRUNCATE, L"decode-%lu-%llu.wav",
                (unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64());
    tempPath = g_cfg.cacheDir + L"\\" + name;
    std::wstring ff = FindFfmpeg();
    std::wstring cmd = L"\"" + ff + L"\" -v error -y -i \"" + input +
                       L"\" -vn -ac 1 -ar 16000 -f wav \"" + tempPath + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) {
        Log("ffmpeg launch failed (is ffmpeg installed?)");
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exitCode != 0 || !FileExistsW(tempPath)) {
        Log("ffmpeg decode failed");
        DeleteFileW(tempPath.c_str());
        tempPath.clear();
        return false;
    }
    wavPath = tempPath;
    return true;
}
static bool WriteWav16k(const std::wstring& path, const std::vector<float>& samples) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
    uint32_t dataBytes = (uint32_t)(samples.size() * 2);
    struct { char riff[4]; uint32_t size; char wave[4]; char fmt[4]; uint32_t fmtSize;
             uint16_t tag, channels; uint32_t rate, byteRate; uint16_t blockAlign, bits;
             char data[4]; uint32_t dataSize; } hdr{};
    memcpy(hdr.riff, "RIFF", 4); memcpy(hdr.wave, "WAVE", 4);
    memcpy(hdr.fmt, "fmt ", 4); memcpy(hdr.data, "data", 4);
    hdr.size = 36 + dataBytes;
    hdr.fmtSize = 16; hdr.tag = 1; hdr.channels = 1; hdr.rate = 16000;
    hdr.byteRate = 32000; hdr.blockAlign = 2; hdr.bits = 16; hdr.dataSize = dataBytes;
    fwrite(&hdr, 1, sizeof(hdr), f);
    for (float s : samples) {
        float c = s < -1.0f ? -1.0f : (s > 1.0f ? 1.0f : s);
        int16_t v = (int16_t)(c * 32767.0f);
        fwrite(&v, 2, 1, f);
    }
    fclose(f);
    return true;
}
// speech segmentation: energy based, so meeting transcripts get timestamps ---------
static std::wstring FormatClock(double sec) {
    int s = (int)sec;
    wchar_t b[32];
    if (s >= 3600) _snwprintf_s(b, 32, _TRUNCATE, L"%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
    else _snwprintf_s(b, 32, _TRUNCATE, L"%02d:%02d", s / 60, s % 60);
    return b;
}
// returns [start, end) sample ranges that contain speech
static std::vector<std::pair<size_t, size_t>> DetectSpeech(const std::vector<float>& s) {
    const size_t frame = 480; // 30 ms at 16 kHz
    std::vector<std::pair<size_t, size_t>> out;
    size_t nf = s.size() / frame;
    if (nf < 4) { if (!s.empty()) out.push_back({0, s.size()}); return out; }
    std::vector<float> rms(nf);
    for (size_t f = 0; f < nf; f++) {
        double acc = 0;
        for (size_t i = 0; i < frame; i++) { double v = s[f * frame + i]; acc += v * v; }
        rms[f] = (float)sqrt(acc / frame);
    }
    std::vector<float> sorted = rms;
    std::sort(sorted.begin(), sorted.end());
    float floorLevel = sorted[nf / 5];
    float thr = std::max(0.006f, floorLevel * 3.5f);
    const size_t hang = 13, minLen = 8, pad = 5, maxLen = 900; // frames
    long start = -1, lastSpeech = -1;
    auto flush = [&](long a, long b) {
        if (a < 0 || (size_t)(b - a + 1) < minLen) return;
        size_t from = (size_t)std::max<long>(0, a - (long)pad);
        size_t to = std::min(nf, (size_t)b + 1 + pad);
        while (to - from > maxLen) {
            out.push_back({from * frame, (from + maxLen) * frame});
            from += maxLen;
        }
        out.push_back({from * frame, to * frame});
    };
    for (size_t f = 0; f < nf; f++) {
        bool speech = rms[f] > thr;
        if (speech) { if (start < 0) start = (long)f; lastSpeech = (long)f; }
        else if (start >= 0 && (long)f - lastSpeech > (long)hang) { flush(start, lastSpeech); start = -1; }
    }
    if (start >= 0) flush(start, lastSpeech);
    return out;
}
static void NeuralSegments(const std::vector<float>& samples, std::vector<Seg>& out) {
    out.clear();
    for (auto& r : DetectSpeech(samples)) {
        std::vector<float> part(samples.begin() + r.first, samples.begin() + r.second);
        std::wstring t = NeuralTranscribeSamples(part);
        if (!t.empty()) out.push_back({(double)r.first / 16000.0, t});
    }
}
static void NeuralSegmentsFromFile(const std::wstring& path, std::vector<Seg>& out) {
    out.clear();
    std::wstring wavPath, tempPath;
    if (!DecodeToWav16k(path, wavPath, tempPath)) return;
    std::vector<float> samples;
    if (ReadWav16k(wavPath, samples)) NeuralSegments(samples, out);
    if (!tempPath.empty()) DeleteFileW(tempPath.c_str());
}
// Transcribe a wav by running our own CLI in a child process and capturing
// stdout. Used by the meeting/annotate workers so transcription never has
// to fight the live recognizer in this process.
static bool TranscribeViaSelf(const std::wstring& wavPath, bool neural, std::wstring& outText, bool segments = false) {
    outText.clear();
    wchar_t exeBuf[MAX_PATH];
    DWORD en = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    std::wstring exe(exeBuf, en);
    std::wstring flag = std::wstring(segments ? L"--segments " : L"") + (neural ? L"--transcribe-neural" : L"--transcribe");
    std::wstring cmd = L"\"" + exe + L"\" " + flag + L" \"" + wavPath + L"\"";
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return false;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                             nullptr, nullptr, &si, &pi);
    CloseHandle(hWrite);
    if (!ok) { CloseHandle(hRead); return false; }
    std::string bytes;
    char buf[8192];
    DWORD got = 0;
    while (ReadFile(hRead, buf, sizeof(buf), &got, nullptr) && got > 0)
        bytes.append(buf, buf + got);
    CloseHandle(hRead);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    outText = TrimW(Wide(bytes));
    return exitCode == 0;
}

static std::wstring NeuralTranscribeFile(const std::wstring& path) {
    std::wstring wavPath, tempPath;
    if (!DecodeToWav16k(path, wavPath, tempPath)) return {};
    std::wstring text = NeuralTranscribeWav(wavPath);
    if (!tempPath.empty()) DeleteFileW(tempPath.c_str());
    return text;
}

// waveIn mic capture for neural push-to-talk (16 kHz mono s16)
static HWAVEIN g_waveIn = nullptr;
static volatile LONG g_waveClosing = 0;
static std::vector<int16_t> g_pcm;
static CRITICAL_SECTION g_pcmCs;
static bool g_pcmCsReady = false;
struct CaptureBuf { WAVEHDR hdr{}; std::vector<char> data; };
static std::vector<CaptureBuf*> g_waveBufs;
static volatile LONG g_micCapturing = 0; // 1 while a dictation or meeting wants the samples
static void CALLBACK WaveInProc(HWAVEIN, UINT msg, DWORD_PTR, DWORD_PTR p1, DWORD_PTR, DWORD_PTR) {
    if (msg != WIM_DATA) return;
    auto* h = (WAVEHDR*)p1;
    EnterCriticalSection(&g_pcmCs);
    const int16_t* s = (const int16_t*)h->lpData;
    g_pcm.insert(g_pcm.end(), s, s + h->dwBytesRecorded / 2);
    // a warm mic that nobody is using keeps only the last 300 ms, which becomes the pre-roll
    if (!g_micCapturing && g_pcm.size() > 4800) g_pcm.erase(g_pcm.begin(), g_pcm.end() - 4800);
    LeaveCriticalSection(&g_pcmCs);
    // During stop/reset the driver is waiting for this callback to return.
    // Re-queueing the buffer from inside the callback deadlocks that stop.
    if (g_waveIn && InterlockedCompareExchange(&g_waveClosing, 1, 1) == 0)
        waveInAddBuffer(g_waveIn, h, sizeof(WAVEHDR));
}

// microphones: wasapi gives the full friendly names, winmm gives the device index we open by
struct MicInfo { std::wstring name; UINT waveIdx; };
static std::vector<MicInfo> g_mics;
static std::wstring EndpointName(IMMDevice* d) {
    std::wstring out;
    IPropertyStore* ps = nullptr;
    if (d && SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && ps) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal) out = v.pwszVal;
        PropVariantClear(&v);
        ps->Release();
    }
    return out;
}
static std::wstring DefaultCaptureName() {
    std::wstring out;
    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, IID_IMMDeviceEnumerator, (void**)&en)) && en) {
        IMMDevice* dev = nullptr;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eCapture, eCommunications, &dev)) && dev) {
            out = EndpointName(dev);
            dev->Release();
        }
        en->Release();
    }
    return out;
}
static bool IsBluetoothName(const std::wstring& n) {
    std::wstring l = LowerW(n);
    for (auto* k : {L"hands-free", L"handsfree", L"bluetooth", L"airpods", L"buds"})
        if (l.find(k) != std::wstring::npos) return true;
    return false;
}
static void ScanMics() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); // harmless when the thread already has COM
    g_mics.clear();
    std::vector<std::wstring> full;
    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, IID_IMMDeviceEnumerator, (void**)&en)) && en) {
        IMMDeviceCollection* col = nullptr;
        if (SUCCEEDED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col)) && col) {
            UINT n = 0;
            col->GetCount(&n);
            for (UINT i = 0; i < n; i++) {
                IMMDevice* d = nullptr;
                if (FAILED(col->Item(i, &d)) || !d) continue;
                std::wstring nm = EndpointName(d);
                if (!nm.empty()) full.push_back(nm);
                d->Release();
            }
            col->Release();
        }
        en->Release();
    }
    UINT n = waveInGetNumDevs();
    for (UINT i = 0; i < n; i++) {
        WAVEINCAPSW c{};
        if (waveInGetDevCapsW(i, &c, sizeof(c)) != MMSYSERR_NOERROR) continue;
        std::wstring w = c.szPname, shown = w;
        for (auto& f : full)
            if (f.size() >= w.size() && _wcsnicmp(f.c_str(), w.c_str(), std::min<size_t>(w.size(), 30)) == 0) { shown = f; break; }
        g_mics.push_back({shown, i});
    }
}
static UINT ResolveMicDevice() {
    if (g_mics.empty()) ScanMics();
    if (!g_cfg.micName.empty()) {
        for (auto& m : g_mics) if (_wcsicmp(m.name.c_str(), g_cfg.micName.c_str()) == 0) return m.waveIdx;
        Log("chosen microphone not found, using the system default");
    }
    if (g_cfg.avoidBluetooth && IsBluetoothName(DefaultCaptureName()))
        for (auto& m : g_mics) if (!IsBluetoothName(m.name)) return m.waveIdx;
    return WAVE_MAPPER;
}
static bool OpenWave() {
    if (g_waveIn) return true;
    InterlockedExchange(&g_waveClosing, 0);
    if (!g_pcmCsReady) { InitializeCriticalSection(&g_pcmCs); g_pcmCsReady = true; }
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 1;
    fmt.nSamplesPerSec = 16000;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 2;
    fmt.nAvgBytesPerSec = 32000;
    UINT dev = ResolveMicDevice();
    MMRESULT r = waveInOpen(&g_waveIn, dev, &fmt, (DWORD_PTR)&WaveInProc, 0, CALLBACK_FUNCTION);
    if (r != MMSYSERR_NOERROR && dev != WAVE_MAPPER)
        r = waveInOpen(&g_waveIn, WAVE_MAPPER, &fmt, (DWORD_PTR)&WaveInProc, 0, CALLBACK_FUNCTION);
    if (r != MMSYSERR_NOERROR) {
        Log("waveInOpen failed");
        g_waveIn = nullptr;
        return false;
    }
    // 100 ms buffers: the level meter reads fresh samples and a key release
    // never loses more than a tenth of a second at the tail of the utterance
    for (int i = 0; i < 16; i++) {
        auto* b = new CaptureBuf();
        b->data.resize(3200);
        ZeroMemory(&b->hdr, sizeof(b->hdr));
        b->hdr.lpData = b->data.data();
        b->hdr.dwBufferLength = (DWORD)b->data.size();
        waveInPrepareHeader(g_waveIn, &b->hdr, sizeof(WAVEHDR));
        waveInAddBuffer(g_waveIn, &b->hdr, sizeof(WAVEHDR));
        g_waveBufs.push_back(b);
    }
    if (waveInStart(g_waveIn) != MMSYSERR_NOERROR) {
        Log("waveInStart failed");
        waveInClose(g_waveIn);
        g_waveIn = nullptr;
        return false;
    }
    return true;
}
static void CloseWave() {
    InterlockedExchange(&g_waveClosing, 1);
    if (!g_waveIn) return;
    waveInStop(g_waveIn);
    waveInReset(g_waveIn);
    for (auto* b : g_waveBufs) {
        waveInUnprepareHeader(g_waveIn, &b->hdr, sizeof(WAVEHDR));
        delete b;
    }
    g_waveBufs.clear();
    waveInClose(g_waveIn);
    g_waveIn = nullptr;
}
static bool StartWaveCapture() {
    bool wasOpen = g_waveIn != nullptr;
    if (!OpenWave()) return false;
    EnterCriticalSection(&g_pcmCs);
    if (!wasOpen) g_pcm.clear(); // a warm mic keeps its pre-roll, a cold one starts empty
    LeaveCriticalSection(&g_pcmCs);
    InterlockedExchange(&g_micCapturing, 1);
    return true;
}
static void StopWaveCapture(std::vector<float>& out) {
    out.clear();
    InterlockedExchange(&g_micCapturing, 0);
    if (!(g_cfg.keepMicWarm && g_waveIn)) CloseWave();
    if (!g_pcmCsReady) return;
    EnterCriticalSection(&g_pcmCs);
    out.reserve(g_pcm.size());
    for (int16_t s : g_pcm) out.push_back(s / 32768.0f);
    g_pcm.clear();
    LeaveCriticalSection(&g_pcmCs);
}
// applies the keep-the-mic-warm setting right away
static void ApplyMicWarm() {
    if (g_headless) return;
    if (g_cfg.keepMicWarm) OpenWave();
    else if (!g_micCapturing) CloseWave();
}

// sound cues: tiny tones synthesised in memory, never louder than half scale
static std::vector<unsigned char> g_cue[3];
static std::string g_cueSig;
static void BuildCues() {
    std::string sig = g_cfg.soundMode + std::to_string(g_cfg.soundVolume);
    if (sig == g_cueSig) return;
    g_cueSig = sig;
    const int sr = 22050;
    const float vol = g_cfg.soundVolume / 100.0f * 0.5f;
    bool click = g_cfg.soundMode == "click";
    struct Note { float hz, ms; };
    auto make = [&](std::initializer_list<Note> notes) {
        std::vector<int16_t> pcm;
        uint32_t noise = 12345;
        for (auto& n : notes) {
            int len = (int)(n.ms / 1000.0f * sr);
            for (int i = 0; i < len; i++) {
                float tt = (float)i / sr;
                float env = tt < 0.004f ? tt / 0.004f : expf(-(tt - 0.004f) * (click ? 520.0f : 6.0f / (n.ms / 1000.0f)));
                float s = sinf(2.0f * 3.14159265f * n.hz * tt) + (click ? 0.0f : 0.25f * sinf(4.0f * 3.14159265f * n.hz * tt));
                if (click) { noise = noise * 1664525u + 1013904223u; s = 0.7f * s + 0.5f * ((noise >> 9) / 4194304.0f - 1.0f); }
                pcm.push_back((int16_t)(std::max(-1.0f, std::min(1.0f, s * env * vol)) * 30000.0f));
            }
        }
        std::vector<unsigned char> w(44 + pcm.size() * 2);
        auto put32 = [&](size_t o, uint32_t v) { memcpy(&w[o], &v, 4); };
        auto put16 = [&](size_t o, uint16_t v) { memcpy(&w[o], &v, 2); };
        memcpy(&w[0], "RIFF", 4); put32(4, (uint32_t)(36 + pcm.size() * 2)); memcpy(&w[8], "WAVEfmt ", 8);
        put32(16, 16); put16(20, 1); put16(22, 1); put32(24, sr); put32(28, sr * 2); put16(32, 2); put16(34, 16);
        memcpy(&w[36], "data", 4); put32(40, (uint32_t)(pcm.size() * 2));
        memcpy(&w[44], pcm.data(), pcm.size() * 2);
        return w;
    };
    if (click) {
        g_cue[0] = make({{2400, 16}});
        g_cue[1] = make({{1700, 14}});
        g_cue[2] = make({{420, 22}});
    } else {
        g_cue[0] = make({{660, 70}, {880, 120}});
        g_cue[1] = make({{1046, 160}});
        g_cue[2] = make({{330, 100}, {262, 150}});
    }
}
static void PlayCue(int kind) {
    if (g_headless || g_cfg.soundMode == "off" || g_cfg.soundVolume <= 0) return;
    BuildCues();
    PlaySoundW((LPCWSTR)g_cue[kind].data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}
// mute the speakers while you dictate, and put them back exactly as they were
static bool g_mutedByUs = false;
static IAudioEndpointVolume* RenderVolume() {
    IMMDeviceEnumerator* en = nullptr;
    IAudioEndpointVolume* v = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, IID_IMMDeviceEnumerator, (void**)&en)) && en) {
        IMMDevice* dev = nullptr;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eMultimedia, &dev)) && dev) {
            dev->Activate(IID_IAudioEndpointVolume, CLSCTX_ALL, nullptr, (void**)&v);
            dev->Release();
        }
        en->Release();
    }
    return v;
}
static void MuteMedia(bool on) {
    if (g_headless) return;
    if (on) {
        if (!g_cfg.muteMedia || g_mutedByUs) return;
        IAudioEndpointVolume* v = RenderVolume();
        if (!v) return;
        BOOL m = FALSE;
        v->GetMute(&m);
        if (!m) { v->SetMute(TRUE, nullptr); g_mutedByUs = true; }
        v->Release();
    } else if (g_mutedByUs) {
        IAudioEndpointVolume* v = RenderVolume();
        if (v) { v->SetMute(FALSE, nullptr); v->Release(); }
        g_mutedByUs = false;
    }
}

// feeds the bar: reads the mic level (our own capture, or the sapi audio level),
// smooths it with a fast attack and a slow release, and pushes it into the history
static void SampleLevel() {
    float raw = 0;
    if (g_previewing) {
        // a few syllables of fake speech so the bar can be judged without a mic
        double ts = (double)(GetTickCount() - g_stateStart) / 1000.0;
        double env = 0.5 + 0.5 * sin(ts * 5.3) * sin(ts * 1.7 + 0.6);
        raw = (float)std::max(0.05, std::min(1.0, 0.15 + 0.8 * env * env));
    } else if (g_waveIn && g_pcmCsReady) {
        EnterCriticalSection(&g_pcmCs);
        size_t n = g_pcm.size(), w = std::min<size_t>(n, 1600);
        double acc = 0;
        for (size_t i = n - w; i < n; i++) { double v = g_pcm[i] / 32768.0; acc += v * v; }
        LeaveCriticalSection(&g_pcmCs);
        if (w) raw = std::min(1.0f, (float)sqrt(acc / (double)w) * 7.0f);
    } else if (g_rec && g_listening) {
        SPRECOGNIZERSTATUS st{};
        if (SUCCEEDED(g_rec->GetStatus(&st))) raw = std::min(1.0f, st.AudioStatus.dwAudioLevel / 60.0f);
    }
    g_level += (raw - g_level) * (raw > g_level ? 0.65f : 0.18f);
    memmove(&g_levelHist[1], &g_levelHist[0], sizeof(g_levelHist) - sizeof(float));
    g_levelHist[0] = g_level;
}

// dictation state transitions --------------------------------------------------
static void StartListening() {
    if (!g_enabled || g_listening || g_finishing || !g_rec) return;
    g_previewing = false;
    g_buffer.clear(); g_liveText.clear();
    if (g_cfg.neuralEngine) {
        if (EnsureNeural() && StartWaveCapture()) {
            g_neuralListening = true;
            g_listening = true; g_blinkOn = true;
            PlayCue(0); MuteMedia(true);
            SetTimer(g_hwnd, IDT_OVERLAY, 33, nullptr);
            ShowOverlay(true);
            InvalidateRect(g_overlay, nullptr, FALSE);
            return;
        }
        Log("neural start failed, falling back to SAPI for this utterance");
    }
    HRESULT hr = g_rec->SetRecoState(SPRST_ACTIVE);
    if (FAILED(hr)) { LogHr("SetRecoState ACTIVE", hr); return; }
    g_listening = true; g_blinkOn = true;
    PlayCue(0); MuteMedia(true);
    SetTimer(g_hwnd, IDT_OVERLAY, 33, nullptr);
    ShowOverlay(true);
    InvalidateRect(g_overlay, nullptr, FALSE);
}
static void CancelListening() {
    MuteMedia(false);
    KillTimer(g_hwnd, IDT_FINISH); KillTimer(g_hwnd, IDT_OVERLAY);
    g_finishing = false; g_listening = false;
    if (g_neuralListening) {
        g_neuralListening = false;
        std::vector<float> sink;
        StopWaveCapture(sink);
    }
    g_buffer.clear(); g_liveText.clear();
    if (g_rec) g_rec->SetRecoState(SPRST_INACTIVE);
    g_overlayState = 0;
    ShowOverlay(false);
}
static void ShowOverlayState(int state, UINT hideMs) {
    if (g_headless) return;
    SetOverlayState(state);
    ShowOverlay(true);
    SetTimer(g_hwnd, IDT_OVERLAY, 33, nullptr);
    if (hideMs) SetTimer(g_hwnd, IDT_OVERLAY_HIDE, hideMs, nullptr);
}
static void FinishListening() {
    MuteMedia(false);
    KillTimer(g_hwnd, IDT_FINISH);
    g_finishing = false; g_listening = false;
    if (!g_headless && g_overlayState == 1) {
        // working state while the model decodes; one frame is drawn up front
        // because a neural decode blocks this thread
        SetOverlayState(4);
        RenderOverlay();
    }
    std::wstring text;
    if (g_neuralListening) {
        g_neuralListening = false;
        std::vector<float> samples;
        StopWaveCapture(samples);
        text = NeuralTranscribeSamples(samples);
    } else {
        if (g_rec) g_rec->SetRecoState(SPRST_INACTIVE);
        text = TrimW(g_buffer);
    }
    g_buffer.clear(); g_liveText.clear();
    if (g_testMode) {
        if (!text.empty()) { printf("%s\n", Narrow(text).c_str()); fflush(stdout); }
        g_overlayState = 0;
        ShowOverlay(false);
        return;
    }
    if (text.empty()) {
        Log("dictation finished with no recognized text");
        PlayCue(2);
        ShowOverlayState(3, 1300);
        return;
    }
    if (!g_cfg.rawDictation) text = ApplyPipeline(text);
    if (text.empty()) {
        Log("dictation became empty after output pipeline");
        ShowOverlayState(3, 1300);
        return;
    }
    g_lastDictation = text;
    if (g_cfg.appendSpace) {
        wchar_t last = text.back();
        if (last != L' ' && last != L'\t' && last != L'\n') text += L' ';
    }
    PasteText(text, g_termDictation);
    AppendHistory(text, ForegroundExeName());
    g_termDictation = false;
    Log("dictated"); // length in history; keep log terse
    g_liveText.clear();
    PlayCue(1);
    ShowOverlayState(2, 850);
}

// keyboard hook ---------------------------------------------------------------
// one small state machine per shortcut turns raw key events into start, finish and cancel.
// hold: talk while the key is down. tap: press to start, press to stop. double: hold to talk,
// or tap twice to lock the mic on until the next tap.
struct KeyFsm { bool down = false, latched = false, pending = false, owns = false; DWORD downAt = 0, tapAt = 0; };
enum FsmAct { FA_NONE, FA_START, FA_FINISH, FA_CANCEL };
static const DWORD kHoldMs = 320, kDoubleMs = 450;
static FsmAct FsmKey(KeyFsm& k, int mode, bool isDown, DWORD now, bool listening, bool finishing) {
    if (isDown) {
        if (k.down) return FA_NONE; // key repeat
        k.down = true;
        k.downAt = now;
        if (mode == 1) {
            if (!listening && !finishing) { k.owns = true; return FA_START; }
            if (listening && !finishing) { k.owns = false; return FA_FINISH; }
            return FA_NONE;
        }
        if (mode == 2) {
            if (!listening && !finishing) { k.latched = false; k.pending = false; k.owns = true; return FA_START; }
            if (listening && !finishing) {
                if (k.latched) { k.latched = false; k.owns = false; return FA_FINISH; }
                if (k.pending && now - k.tapAt <= kDoubleMs) { k.pending = false; k.latched = true; return FA_NONE; }
            }
            return FA_NONE;
        }
        if (!listening && !finishing) { k.owns = true; return FA_START; }
        return FA_NONE;
    }
    if (!k.down) return FA_NONE;
    k.down = false;
    if (mode == 1 || !k.owns) return FA_NONE;
    if (mode == 2) {
        if (k.latched) return FA_NONE;
        if (now - k.downAt >= kHoldMs) { k.owns = false; k.pending = false; return FA_FINISH; }
        k.pending = true; // a quick tap: keep listening a moment in case a second tap follows
        k.tapAt = now;
        return FA_NONE;
    }
    k.owns = false;
    return (listening && !finishing) ? FA_FINISH : FA_NONE;
}
static FsmAct FsmTick(KeyFsm& k, int, DWORD now) {
    if (k.pending && !k.latched && now - k.tapAt > kDoubleMs) { k.pending = false; k.owns = false; return FA_CANCEL; }
    return FA_NONE;
}
static KeyFsm g_fsm[3]; // primary, second, terminal
static volatile int g_capture = 0; // while the settings window rebinds a shortcut, the next key press goes to it
static LRESULT CALLBACK HookProc(int nCode, WPARAM wp, LPARAM lp) {
    if (nCode == HC_ACTION && g_hwnd) {
        auto* k = (KBDLLHOOKSTRUCT*)lp;
        bool down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
        bool up = (wp == WM_KEYUP || wp == WM_SYSKEYUP);
        if (g_capture && !(k->flags & LLKHF_INJECTED)) {
            if (down) PostMessageW(g_hwnd, WM_CAPTURE_KEY, (WPARAM)k->vkCode, 0);
            return 1; // swallowed, so the key press does not also reach the app underneath
        }
        if (g_enabled && !(k->flags & LLKHF_INJECTED)) {
            int vk = (int)k->vkCode;
            if (vk == VK_LCONTROL || vk == VK_RCONTROL) g_ctrlDown = down;
            if (vk == VK_LMENU || vk == VK_RMENU) g_altDown = down;
            if (down && g_ctrlDown && g_altDown && vk == g_cfg.pasteLastKey && !g_listening && !g_finishing)
                PostMessageW(g_hwnd, WM_REPASTE, 0, 0);
            static bool mHeld = false, aHeld = false;
            if (vk == g_cfg.meetingKey && g_cfg.meetingsEnabled) {
                if (down && g_ctrlDown && g_altDown && !mHeld) { mHeld = true; PostMessageW(g_hwnd, WM_MEETING_TOGGLE, 0, 0); }
                else if (up) mHeld = false;
            }
            if (vk == g_cfg.annotateKey && g_cfg.annotateEnabled) {
                if (down && g_ctrlDown && g_altDown && !aHeld) { aHeld = true; PostMessageW(g_hwnd, WM_ANNOTATE_TOGGLE, 0, 0); }
                else if (up) aHeld = false;
            }
            int keys[3] = {g_cfg.hotkeyVk, g_cfg.labSecond ? g_cfg.hotkey2Vk : 0, g_cfg.labTerminal ? g_cfg.terminalVk : 0};
            for (int i = 0; i < 3; i++) {
                if (!keys[i] || vk != keys[i] || !(down || up)) continue;
                FsmAct a = FsmKey(g_fsm[i], ModeOf(g_cfg.shortcutMode), down, GetTickCount(), g_listening, g_finishing);
                if (a == FA_START) {
                    g_termDictation = (i == 2);
                    PostMessageW(g_hwnd, WM_START_LISTEN, 0, 0);
                    // an Alt key that is let go alone would open the menu bar of the app underneath
                    if (vk == VK_LMENU || vk == VK_RMENU) SendKeys({{0xE8, true}, {0xE8, false}});
                } else if (a == FA_FINISH) PostMessageW(g_hwnd, WM_FINISH_LISTEN, 0, 0);
                else if (a == FA_CANCEL) PostMessageW(g_hwnd, WM_CANCEL_LISTEN, 0, 0);
                if (g_fsm[i].pending) SetTimer(g_hwnd, IDT_TAPGRACE, kDoubleMs + 40, nullptr);
            }
            if (vk == VK_ESCAPE && down && g_listening) PostMessageW(g_hwnd, WM_CANCEL_LISTEN, 0, 0);
        }
    }
    return CallNextHookEx(g_hook, nCode, wp, lp);
}

// transcript store + search (shared by MCP / local API) -------------------------
struct TranscriptEntry {
    std::string id, kind, timestamp, title, text;
};
static std::wstring FormatFileTime(const FILETIME& ft) {
    FILETIME local{};
    FileTimeToLocalFileTime(&ft, &local);
    SYSTEMTIME st{};
    FileTimeToSystemTime(&local, &st);
    wchar_t buf[64];
    _snwprintf_s(buf, 64, _TRUNCATE, L"%04d-%02d-%02d %02d:%02d:%02d",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}
static std::vector<TranscriptEntry> LoadEntries() {
    std::vector<TranscriptEntry> out;
    int idx = 0;
    for (auto& line : SplitLines(ReadTextFileUtf8(g_cfg.historyPath))) {
        std::wstring t = TrimW(line);
        if (t.empty()) continue;
        idx++;
        TranscriptEntry e;
        char idbuf[32];
        _snprintf_s(idbuf, sizeof(idbuf), _TRUNCATE, "dict-%04d", idx);
        e.id = idbuf; e.kind = "dictation";
        HistEntry he = ParseHistLine(line);
        e.timestamp = Narrow(he.ts);
        e.text = Narrow(he.text);
        e.title = e.text.substr(0, 80);
        out.push_back(e);
    }
    const wchar_t* pats[] = {L"*.txt", L"*.md"};
    for (auto* pat : pats) {
        std::wstring full = g_cfg.meetingsDir + L"\\" + pat;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(full.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            TranscriptEntry e;
            e.kind = "meeting";
            std::wstring name = fd.cFileName;
            size_t dot = name.find_last_of(L'.');
            e.id = Narrow(dot == std::wstring::npos ? name : name.substr(0, dot));
            e.timestamp = Narrow(FormatFileTime(fd.ftLastWriteTime));
            if (name.size() > 9 && name.compare(name.size() - 9, 9, L".notes.md") == 0) continue; // folded into its meeting
            std::wstring body = ReadTextFileUtf8(g_cfg.meetingsDir + L"\\" + name);
            if (dot != std::wstring::npos) {
                std::wstring side = ReadTextFileUtf8(g_cfg.meetingsDir + L"\\" + name.substr(0, dot) + L".notes.md");
                if (!side.empty()) body += L"\n" + side;
            }
            e.text = Narrow(body);
            auto lines = SplitLines(Wide(e.text));
            e.title = lines.empty() ? e.id : Narrow(TrimW(lines[0]));
            out.push_back(e);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return out;
}
static const TranscriptEntry* FindEntry(const std::vector<TranscriptEntry>& entries,
                                        const std::string& id) {
    for (auto& e : entries) if (e.id == id) return &e;
    return nullptr;
}
static std::string StemToken(std::string t) {
    auto ends = [&t](const char* suf) {
        size_t n = strlen(suf);
        return t.size() > n && t.compare(t.size() - n, n, suf) == 0;
    };
    if (t.size() > 4 && ends("ies")) { t.resize(t.size() - 3); t += "y"; }
    else if (t.size() > 5 && ends("ing")) {
        t.resize(t.size() - 3);
        // running -> runn -> run
        if (t.size() > 2 && t[t.size() - 1] == t[t.size() - 2] && !strchr("aeiouls", t.back())) t.pop_back();
    }
    else if (t.size() > 4 && ends("ed")) t.resize(t.size() - 2);
    else if (t.size() > 4 && ends("es")) t.resize(t.size() - 2);
    else if (t.size() > 3 && ends("s") && !ends("ss")) t.resize(t.size() - 1);
    return t;
}
static std::vector<std::string> Tokenize(const std::string& s, bool stem) {
    std::vector<std::string> out;
    std::string cur;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c >= 0x80) {
            cur += (char)tolower(c);
        } else if (!cur.empty()) {
            out.push_back(stem ? StemToken(cur) : cur);
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(stem ? StemToken(cur) : cur);
    return out;
}
static std::string MakeSnippet(const std::string& text, const std::vector<std::string>& qraw) {
    std::string low;
    low.reserve(text.size());
    for (unsigned char c : text) low += (char)tolower(c);
    size_t pos = std::string::npos;
    for (auto& q : qraw) {
        pos = low.find(q);
        if (pos != std::string::npos) break;
        // prefix (fuzzy) match
        for (size_t i = 0; i + q.size() <= low.size(); i++)
            if (low.compare(i, q.size(), q) == 0) { pos = i; break; }
        if (pos != std::string::npos) break;
    }
    if (pos == std::string::npos) pos = 0;
    size_t begin = pos > 60 ? pos - 60 : 0;
    size_t end = std::min(text.size(), pos + 140);
    return (begin ? "..." : "") + text.substr(begin, end - begin) + (end < text.size() ? "..." : "");
}
static std::vector<std::pair<double, TranscriptEntry>> SearchEntries(
        const std::vector<TranscriptEntry>& entries, const std::string& query, int limit) {
    std::vector<std::pair<double, TranscriptEntry>> hits;
    auto qraw = Tokenize(query, false);
    auto qstem = Tokenize(query, true);
    if (qstem.empty() || entries.empty()) return hits;
    const double k1 = 1.2, b = 0.75;
    int N = (int)entries.size();
    std::vector<std::map<std::string, int>> dfs(N);
    std::vector<int> lens(N, 0);
    std::map<std::string, int> df;
    double avgdl = 0;
    for (int i = 0; i < N; i++) {
        for (auto& t : Tokenize(entries[i].text + " " + entries[i].title, true)) {
            if (dfs[i][t]++ == 0) df[t]++;
            lens[i]++;
        }
        avgdl += lens[i];
    }
    avgdl /= N;
    if (avgdl <= 0) avgdl = 1;
    for (int i = 0; i < N; i++) {
        double score = 0;
        for (size_t qi = 0; qi < qstem.size(); qi++) {
            const std::string& q = qstem[qi];
            auto addTerm = [&](const std::string& term, double weight) {
                auto it = dfs[i].find(term);
                if (it == dfs[i].end()) return;
                int dfi = df[term];
                double idf = log(1.0 + (N - dfi + 0.5) / (dfi + 0.5));
                double tf = it->second;
                double denom = tf + k1 * (1 - b + b * (double)lens[i] / avgdl);
                score += weight * idf * (tf * (k1 + 1) / denom);
            };
            addTerm(q, 1.0);
            // fuzzy: doc terms sharing a prefix with the query term
            if (q.size() >= 4) {
                for (auto& kv : dfs[i]) {
                    const std::string& t = kv.first;
                    if (t != q && t.size() >= 4 &&
                        (t.compare(0, q.size() < t.size() ? q.size() : t.size(),
                                   q.substr(0, q.size() < t.size() ? q.size() : t.size())) == 0))
                        addTerm(t, 0.4);
                }
            }
        }
        if (score > 0) hits.emplace_back(score, entries[i]);
    }
    std::sort(hits.begin(), hits.end(),
              [](const auto& a, const auto& b2) { return a.first > b2.first; });
    if (limit > 0 && (int)hits.size() > limit) hits.resize(limit);
    return hits;
}

// minimal JSON helpers (enough for MCP request/response shaping) ----------------
static std::string JsonQuote(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) { char b[8]; _snprintf_s(b, sizeof(b), _TRUNCATE, "\\u%04x", c); out += b; }
            else out += (char)c;
        }
    }
    out += "\"";
    return out;
}
static void AppendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) out += (char)cp;
    else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
    else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
}
static bool JsonExtractString(const std::string& json, const char* key, std::string& out, size_t from = 0) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = json.find(pat, from);
    if (p == std::string::npos) return false;
    p = json.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    p++;
    while (p < json.size() && isspace((unsigned char)json[p])) p++;
    if (p >= json.size() || json[p] != '"') return false;
    p++;
    out.clear();
    while (p < json.size()) {
        char c = json[p++];
        if (c == '"') return true;
        if (c == '\\' && p < json.size()) {
            char e = json[p++];
            switch (e) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                if (p + 4 > json.size()) return false;
                unsigned cp = (unsigned)strtoul(json.substr(p, 4).c_str(), nullptr, 16);
                p += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 <= json.size() &&
                    json[p] == '\\' && json[p + 1] == 'u') {
                    unsigned lo = (unsigned)strtoul(json.substr(p + 2, 4).c_str(), nullptr, 16);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        p += 6;
                    }
                }
                AppendUtf8(out, cp);
                break;
            }
            default: out += e; break;
            }
        } else out += c;
    }
    return false;
}
static int JsonExtractInt(const std::string& json, const char* key, int dflt, size_t from = 0) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = json.find(pat, from);
    if (p == std::string::npos) return dflt;
    p = json.find(':', p + pat.size());
    if (p == std::string::npos) return dflt;
    return atoi(json.c_str() + p + 1);
}
static std::string JsonExtractRawId(const std::string& json) {
    size_t p = json.find("\"id\"");
    if (p == std::string::npos) return "";
    p = json.find(':', p + 4);
    if (p == std::string::npos) return "";
    p++;
    while (p < json.size() && isspace((unsigned char)json[p])) p++;
    if (p >= json.size()) return "";
    if (json[p] == '"') {
        size_t e = p + 1;
        while (e < json.size()) { if (json[e] == '\\') e += 2; else if (json[e] == '"') break; else e++; }
        return json.substr(p, e - p + 1);
    }
    size_t e = p;
    while (e < json.size() && json[e] != ',' && json[e] != '}' && !isspace((unsigned char)json[e])) e++;
    return json.substr(p, e - p);
}
static std::string EntryJson(const TranscriptEntry& e, bool withText, double score = -1) {
    std::string s = "{\"id\":" + JsonQuote(e.id) + ",\"kind\":" + JsonQuote(e.kind) +
                    ",\"timestamp\":" + JsonQuote(e.timestamp) + ",\"title\":" + JsonQuote(e.title);
    if (score >= 0) { char b[32]; _snprintf_s(b, sizeof(b), _TRUNCATE, "%.3f", score); s += ",\"score\":"; s += b; }
    if (withText) s += ",\"text\":" + JsonQuote(e.text);
    s += "}";
    return s;
}
static size_t ArgsPos(const std::string& json) {
    size_t p = json.find("\"arguments\"");
    return p == std::string::npos ? 0 : p;
}

// MCP server over stdio -----------------------------------------------------------
static std::wstring ExtractSection(const std::wstring& md, const wchar_t* heading);
static std::wstring MeetingPath(const std::wstring& id);
static bool SaveSummaryToFile(const std::wstring& path, const std::wstring& summary);
static void McpSend(const std::string& line) {
    std::cout << line << "\n";
    std::cout.flush();
}
static void RunMcpServer() {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (TrimW(Wide(line)).empty()) continue;
        std::string method;
        JsonExtractString(line, "method", method);
        std::string rawId = JsonExtractRawId(line);
        auto respond = [&](const std::string& result) {
            if (rawId.empty()) return;
            McpSend("{\"jsonrpc\":\"2.0\",\"id\":" + rawId + ",\"result\":" + result + "}");
        };
        auto respondError = [&](int code, const std::string& msg) {
            if (rawId.empty()) return;
            McpSend("{\"jsonrpc\":\"2.0\",\"id\":" + rawId + ",\"error\":{\"code\":" +
                    std::to_string(code) + ",\"message\":" + JsonQuote(msg) + "}}");
        };
        if (method == "initialize") {
            respond("{\"protocolVersion\":\"2024-11-05\",\"capabilities\":{\"tools\":{},\"resources\":{}},"
                    "\"serverInfo\":{\"name\":\"lily\",\"version\":" + JsonQuote(Narrow(kVersion)) + "}}");
        } else if (method == "ping") {
            respond("{}");
        } else if (method.rfind("notifications/", 0) == 0) {
            continue;
        } else if (method == "tools/list") {
            respond("{\"tools\":["
                "{\"name\":\"list_meetings\",\"description\":\"Meetings recorded on this machine, newest first.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"limit\":{\"type\":\"integer\"}}}},"
                "{\"name\":\"list_dictations\",\"description\":\"Recent dictations from history, newest first.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"limit\":{\"type\":\"integer\"}}}},"
                "{\"name\":\"search_transcripts\",\"description\":\"BM25-ranked search over transcripts (dictations and meetings).\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"query\"],\"properties\":{\"query\":{\"type\":\"string\"},\"limit\":{\"type\":\"integer\"}}}},"
                "{\"name\":\"get_transcript\",\"description\":\"One transcript by id (dict-0001 or a meeting file stem).\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"id\"],\"properties\":{\"id\":{\"type\":\"string\"}}}},"
                "{\"name\":\"get_meeting_notes\",\"description\":\"Stored notes/title for a meeting id, when present.\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"id\"],\"properties\":{\"id\":{\"type\":\"string\"}}}},"
                "{\"name\":\"get_chapters\",\"description\":\"Chapters of a meeting id with their start times, split at long pauses.\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"id\"],\"properties\":{\"id\":{\"type\":\"string\"}}}},"
                "{\"name\":\"set_summary\",\"description\":\"Save a summary you wrote into the meeting file, under a Summary heading. Read the transcript with get_transcript first.\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"id\",\"summary\"],\"properties\":{\"id\":{\"type\":\"string\"},\"summary\":{\"type\":\"string\"}}}}"
                "]}");
        } else if (method == "resources/list") {
            auto entries = LoadEntries();
            std::string res = "{\"resources\":[";
            bool first = true;
            for (auto& e : entries) {
                if (!first) res += ",";
                first = false;
                std::string uri = std::string("lily://") + e.kind + "/" + e.id;
                res += "{\"uri\":" + JsonQuote(uri) + ",\"name\":" + JsonQuote(e.title) +
                       ",\"mimeType\":\"text/markdown\"}";
            }
            res += "]}";
            respond(res);
        } else if (method == "resources/read") {
            std::string uri;
            JsonExtractString(line, "uri", uri);
            auto entries = LoadEntries();
            const TranscriptEntry* found = nullptr;
            for (auto& e : entries)
                if (uri.size() >= e.id.size() && uri.compare(uri.size() - e.id.size(), e.id.size(), e.id) == 0)
                    found = &e;
            if (!found) { respondError(-32004, "resource not found"); continue; }
            std::string md = "# " + found->title + "\n\n- kind: " + found->kind +
                             "\n- timestamp: " + found->timestamp + "\n\n" + found->text + "\n";
            respond("{\"contents\":[{\"uri\":" + JsonQuote(uri) +
                    ",\"mimeType\":\"text/markdown\",\"text\":" + JsonQuote(md) + "}]}");
        } else if (method == "tools/call") {
            std::string name;
            JsonExtractString(line, "name", name, line.find("\"params\""));
            size_t ap = ArgsPos(line);
            auto entries = LoadEntries();
            std::string payload;
            if (name == "list_meetings" || name == "list_dictations") {
                std::string kind = (name == "list_meetings") ? "meeting" : "dictation";
                int limit = JsonExtractInt(line, "limit", 20, ap);
                payload = "{\"items\":[";
                int count = 0;
                bool first = true;
                for (size_t i = entries.size(); i-- > 0 && count < limit;) {
                    if (entries[i].kind != kind) continue;
                    if (!first) payload += ",";
                    first = false;
                    payload += EntryJson(entries[i], false);
                    count++;
                }
                payload += "],\"count\":" + std::to_string(count) + "}";
            } else if (name == "search_transcripts") {
                std::string q;
                JsonExtractString(line, "query", q, ap);
                int limit = JsonExtractInt(line, "limit", 10, ap);
                auto hits = SearchEntries(entries, q, limit);
                auto qraw = Tokenize(q, false);
                payload = "{\"hits\":[";
                bool first = true;
                for (auto& h : hits) {
                    if (!first) payload += ",";
                    first = false;
                    std::string item = EntryJson(h.second, false, h.first);
                    item.insert(item.size() - 1, ",\"snippet\":" + JsonQuote(MakeSnippet(h.second.text, qraw)));
                    payload += item;
                }
                payload += "]}";
            } else if (name == "set_summary") {
                std::string id, summary;
                JsonExtractString(line, "id", id, ap);
                JsonExtractString(line, "summary", summary, ap);
                const TranscriptEntry* e = FindEntry(entries, id);
                if (!e || e->kind != "meeting") { respondError(-32004, "meeting not found: " + id); continue; }
                bool saved = false;
                WIN32_FIND_DATAW fd{};
                HANDLE fh = FindFirstFileW((g_cfg.meetingsDir + L"\\" + Wide(id) + L".md").c_str(), &fd);
                if (fh != INVALID_HANDLE_VALUE) { FindClose(fh); saved = SaveSummaryToFile(MeetingPath(Wide(id)), Wide(summary)); }
                payload = "{\"id\":" + JsonQuote(id) + ",\"saved\":" + std::string(saved ? "true" : "false") + "}";
            } else if (name == "get_transcript" || name == "get_meeting_notes" || name == "get_chapters") {
                std::string id;
                if (!JsonExtractString(line, "id", id, ap)) JsonExtractString(line, "meeting_id", id, ap);
                const TranscriptEntry* e = FindEntry(entries, id);
                if (!e) { respondError(-32004, "not found: " + id); continue; }
                if (name == "get_transcript") {
                    payload = EntryJson(*e, true);
                } else if (name == "get_meeting_notes") {
                    std::string notes;
                    size_t np = e->text.find("## Notes");
                    if (np != std::string::npos) notes = e->text.substr(np);
                    std::string summary = Narrow(ExtractSection(Wide(e->text), L"Summary"));
                    payload = "{\"id\":" + JsonQuote(e->id) + ",\"title\":" + JsonQuote(e->title) +
                              ",\"notes\":" + JsonQuote(notes) + ",\"summary\":" + JsonQuote(summary) + "}";
                } else {
                    payload = "{\"id\":" + JsonQuote(e->id) + ",\"chapters\":[";
                    bool firstCh = true;
                    for (auto& cl : SplitLines(ExtractSection(Wide(e->text), L"Chapters"))) {
                        size_t rb = cl.find(L"] ");
                        if (cl.size() < 6 || cl.find(L"- [") != 0 || rb == std::wstring::npos) continue;
                        if (!firstCh) payload += ",";
                        firstCh = false;
                        payload += "{\"time\":" + JsonQuote(Narrow(cl.substr(3, rb - 3))) + ",\"title\":" + JsonQuote(Narrow(TrimW(cl.substr(rb + 2)))) + "}";
                    }
                    payload += "]}";
                }
            } else {
                respondError(-32602, "unknown tool: " + name);
                continue;
            }
            respond("{\"content\":[{\"type\":\"text\",\"text\":" + JsonQuote(payload) +
                    "}],\"structuredContent\":" + payload + "}");
        } else {
            respondError(-32601, "method not found: " + method);
        }
    }
}

// authenticated local HTTP API -----------------------------------------------------
static std::string g_apiToken;
static SOCKET g_apiListen = INVALID_SOCKET;
static volatile LONG g_apiStop = 0;
static std::string LoadOrCreateApiToken() {
    std::wstring existing = TrimW(ReadTextFileUtf8(g_cfg.apiTokenPath));
    if (!existing.empty()) return Narrow(existing);
    uint64_t x = (uint64_t)GetTickCount64() ^ (uint64_t)time(nullptr) * 2654435761ull ^
                 (uint64_t)GetCurrentProcessId() << 32;
    std::string tok;
    const char* hexd = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        tok += hexd[x & 0xF];
    }
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_cfg.apiTokenPath.c_str(), L"w") == 0 && f) {
        fwrite(tok.c_str(), 1, tok.size(), f);
        fclose(f);
    }
    return tok;
}
static void HttpSend(SOCKET s, int code, const char* status, const std::string& body) {
    char hdr[512];
    int n = _snprintf_s(hdr, sizeof(hdr), _TRUNCATE,
                        "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                        code, status, body.size());
    send(s, hdr, n, 0);
    if (!body.empty()) send(s, body.c_str(), (int)body.size(), 0);
}
static bool HeaderHasToken(const std::string& req) {
    std::string low = req;
    for (auto& c : low) c = (char)tolower((unsigned char)c);
    std::string pat = "x-lily-token:";
    size_t p = low.find(pat);
    if (p == std::string::npos) return false;
    p += pat.size();
    while (p < low.size() && isspace((unsigned char)low[p])) p++;
    size_t e = low.find("\r\n", p);
    std::wstring got = TrimW(Wide(low.substr(p, e == std::string::npos ? std::string::npos : e - p)));
    return Narrow(got) == g_apiToken;
}
static DWORD WINAPI ApiThreadProc(LPVOID) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
    g_apiListen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_apiListen == INVALID_SOCKET) { WSACleanup(); return 1; }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((u_short)g_cfg.apiPort);
    if (bind(g_apiListen, (sockaddr*)&addr, sizeof(addr)) != 0 ||
        listen(g_apiListen, 8) != 0) {
        Log("local API bind/listen failed");
        closesocket(g_apiListen);
        g_apiListen = INVALID_SOCKET;
        WSACleanup();
        return 1;
    }
    Log("local API listening on 127.0.0.1");
    while (!g_apiStop) {
        fd_set rf{};
        FD_SET(g_apiListen, &rf);
        timeval tv{0, 500000};
        if (select(0, &rf, nullptr, nullptr, &tv) <= 0) continue;
        SOCKET c = accept(g_apiListen, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;
        char buf[8192]{};
        int got = recv(c, buf, (int)sizeof(buf) - 1, 0);
        if (got <= 0) { closesocket(c); continue; }
        std::string req(buf, (size_t)got);
        std::string method, path;
        {
            size_t sp1 = req.find(' ');
            size_t sp2 = sp1 == std::string::npos ? sp1 : req.find(' ', sp1 + 1);
            if (sp1 != std::string::npos && sp2 != std::string::npos) {
                method = req.substr(0, sp1);
                path = req.substr(sp1 + 1, sp2 - sp1 - 1);
            }
        }
        if (!HeaderHasToken(req)) {
            HttpSend(c, 401, "Unauthorized", "{\"error\":\"bad or missing X-Lily-Token\"}");
            closesocket(c);
            continue;
        }
        std::string base = path.substr(0, path.find('?'));
        if (method == "GET" && base == "/status") {
            std::string body = "{\"app\":\"lily\",\"version\":" + JsonQuote(Narrow(kVersion)) +
                ",\"enabled\":" + std::string(g_enabled ? "true" : "false") +
                ",\"listening\":" + std::string(g_listening ? "true" : "false") +
                ",\"tap_mode\":" + std::string(g_cfg.tapMode ? "true" : "false") +
                ",\"hotkey_vk\":" + std::to_string(g_cfg.hotkeyVk) +
                ",\"last_length\":" + std::to_string(g_lastDictation.size()) + "}";
            HttpSend(c, 200, "OK", body);
        } else if (method == "GET" && base == "/last") {
            HttpSend(c, 200, "OK", "{\"text\":" + JsonQuote(Narrow(g_lastDictation)) + "}");
        } else if (method == "GET" && base == "/history") {
            std::string q;
            size_t qp = path.find("q=");
            if (qp != std::string::npos) {
                std::string raw = path.substr(qp + 2);
                size_t amp = raw.find('&');
                if (amp != std::string::npos) raw = raw.substr(0, amp);
                // minimal percent-decoding for spaces
                std::string dec;
                for (size_t i = 0; i < raw.size(); i++) {
                    if (raw[i] == '%' && i + 2 < raw.size())
                        dec += (char)strtol(raw.substr(i + 1, 2).c_str(), nullptr, 16), i += 2;
                    else if (raw[i] == '+') dec += ' ';
                    else dec += raw[i];
                }
                q = dec;
            }
            auto entries = LoadEntries();
            std::string body;
            if (q.empty()) {
                body = "{\"items\":[";
                bool first = true;
                for (size_t i = entries.size(); i-- > 0;) {
                    if (!first) body += ",";
                    first = false;
                    body += EntryJson(entries[i], true);
                    if (body.size() > 200000) break;
                }
                body += "]}";
            } else {
                auto hits = SearchEntries(entries, q, 20);
                body = "{\"hits\":[";
                bool first = true;
                for (auto& h : hits) {
                    if (!first) body += ",";
                    first = false;
                    body += EntryJson(h.second, true, h.first);
                }
                body += "]}";
            }
            HttpSend(c, 200, "OK", body);
        } else if (method == "POST" && base == "/paste-last") {
            if (g_lastDictation.empty()) HttpSend(c, 404, "Not Found", "{\"error\":\"no last dictation\"}");
            else {
                PostMessageW(g_hwnd, WM_REPASTE, 0, 0);
                HttpSend(c, 200, "OK", "{\"queued\":true}");
            }
        } else {
            HttpSend(c, 404, "Not Found", "{\"error\":\"unknown route\"}");
        }
        closesocket(c);
    }
    if (g_apiListen != INVALID_SOCKET) { closesocket(g_apiListen); g_apiListen = INVALID_SOCKET; }
    WSACleanup();
    return 0;
}

// meetings + annotate -------------------------------------------------------------
static void ShowBalloon(const std::wstring& text) {
    if (g_headless || !g_trayAdded) return;
    NOTIFYICONDATAW nid = g_nid;
    nid.uFlags = NIF_INFO;
    wcscpy_s(nid.szInfoTitle, L"lily");
    wcsncpy_s(nid.szInfo, text.c_str(), 255);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}
static std::wstring TimestampId() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[64];
    _snwprintf_s(buf, 64, _TRUNCATE, L"%04d%02d%02d-%02d%02d%02d",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}
// --- system audio loopback (WASAPI) ---
static bool g_meetingRec = false;
static HANDLE g_sysThread = nullptr;
static volatile LONG g_sysRun = 0;
static std::vector<float> g_sysSamples;
static CRITICAL_SECTION g_sysCs;
static bool g_sysCsReady = false;
static volatile LONG g_meetingWorkerDone = 0;
static std::wstring g_lastMeetingMd;
static DWORD WINAPI SysCaptureProc(LPVOID) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) { Log("meeting: CoInitializeEx failed"); return 1; }
    IMMDeviceEnumerator* en = nullptr;
    hr = CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, IID_IMMDeviceEnumerator, (void**)&en);
    IMMDevice* dev = nullptr;
    if (SUCCEEDED(hr)) hr = en->GetDefaultAudioEndpoint(eRender, eMultimedia, &dev);
    if (en) en->Release();
    IAudioClient* client = nullptr;
    if (SUCCEEDED(hr)) hr = dev->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr, (void**)&client);
    if (dev) dev->Release();
    WAVEFORMATEX* pwf = nullptr;
    if (SUCCEEDED(hr)) hr = client->GetMixFormat(&pwf);
    int channels = pwf ? (int)pwf->nChannels : 2;
    int rate = pwf ? (int)pwf->nSamplesPerSec : 48000;
    int bits = pwf ? (int)pwf->wBitsPerSample : 32;
    bool isFloat = false;
    if (pwf) {
        if (pwf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) isFloat = true;
        else if (pwf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
            auto* ext = (WAVEFORMATEXTENSIBLE*)pwf;
            isFloat = ext->SubFormat.Data1 == 3;
        }
    }
    if (SUCCEEDED(hr))
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                200000, 0, pwf, nullptr);
    IAudioCaptureClient* cap = nullptr;
    if (SUCCEEDED(hr)) hr = client->GetService(IID_IAudioCaptureClient, (void**)&cap);
    if (FAILED(hr)) {
        LogHr("meeting: WASAPI loopback init", hr);
        if (cap) cap->Release();
        if (client) client->Release();
        if (pwf) CoTaskMemFree(pwf);
        CoUninitialize();
        return 1;
    }
    client->Start();
    while (InterlockedCompareExchange(&g_sysRun, 1, 1) == 1) {
        UINT32 packet = 0;
        if (FAILED(cap->GetNextPacketSize(&packet)) || packet == 0) { Sleep(10); continue; }
        while (packet > 0 && InterlockedCompareExchange(&g_sysRun, 1, 1) == 1) {
            BYTE* data = nullptr;
            DWORD flags = 0;
            UINT32 frames = 0;
            if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
            std::vector<float> mono;
            mono.reserve(frames);
            if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data) {
                for (UINT32 i = 0; i < frames; i++) {
                    double sum = 0;
                    for (int c = 0; c < channels; c++) {
                        size_t idx = (size_t)i * channels + c;
                        if (isFloat) sum += ((float*)data)[idx];
                        else if (bits == 16) sum += ((int16_t*)data)[idx] / 32768.0;
                        else if (bits == 32) sum += ((int32_t*)data)[idx] / 2147483648.0;
                        else if (bits == 8) sum += (((uint8_t*)data)[idx] - 128) / 128.0;
                    }
                    mono.push_back((float)(sum / (channels ? channels : 1)));
                }
            } else mono.assign(frames, 0.0f);
            cap->ReleaseBuffer(frames);
            if (rate != 16000 && !mono.empty()) {
                std::vector<float> rs;
                size_t outLen = (size_t)((double)mono.size() * 16000.0 / rate);
                rs.resize(outLen);
                for (size_t i = 0; i < outLen; i++) {
                    double src = (double)i * rate / 16000.0;
                    size_t lo = (size_t)src;
                    size_t hi = std::min(lo + 1, mono.size() - 1);
                    double frac = src - lo;
                    rs[i] = (float)(mono[lo] * (1 - frac) + mono[hi] * frac);
                }
                mono.swap(rs);
            }
            EnterCriticalSection(&g_sysCs);
            g_sysSamples.insert(g_sysSamples.end(), mono.begin(), mono.end());
            LeaveCriticalSection(&g_sysCs);
            if (FAILED(cap->GetNextPacketSize(&packet))) packet = 0;
        }
    }
    client->Stop();
    cap->Release();
    client->Release();
    if (pwf) CoTaskMemFree(pwf);
    CoUninitialize();
    return 0;
}
// meeting markdown: two tracks merged by time, "you" is the mic and "them" is system audio
struct MeetLine { double t; std::wstring who, text; };
static bool ParseSegLine(const std::wstring& line, double& t, std::wstring& text) {
    if (line.size() < 4 || line[0] != L'[') return false;
    size_t close = line.find(L']');
    if (close == std::wstring::npos) return false;
    std::vector<int> parts;
    int cur = 0; bool any = false;
    for (size_t i = 1; i < close; i++) {
        if (iswdigit(line[i])) { cur = cur * 10 + (line[i] - L'0'); any = true; }
        else if (line[i] == L':' && any) { parts.push_back(cur); cur = 0; any = false; }
        else return false;
    }
    if (!any) return false;
    parts.push_back(cur);
    t = parts.size() == 3 ? parts[0] * 3600.0 + parts[1] * 60.0 + parts[2]
      : parts.size() == 2 ? parts[0] * 60.0 + parts[1] : parts[0];
    text = TrimW(line.substr(close + 1));
    return !text.empty();
}
static void CollectMeetLines(const std::wstring& out, const wchar_t* who, std::vector<MeetLine>& dst) {
    double lastT = 0;
    for (auto& raw : SplitLines(out)) {
        std::wstring line = TrimW(raw);
        if (line.empty()) continue;
        double t; std::wstring text;
        if (ParseSegLine(line, t, text)) { lastT = t; dst.push_back({t, who, text}); }
        else dst.push_back({lastT, who, line}); // untimed output keeps its place after the last stamp
    }
}
// pieces of a meeting file: "## Heading" sections
static std::wstring ExtractSection(const std::wstring& md, const wchar_t* heading) {
    size_t p = md.find(std::wstring(L"## ") + heading);
    if (p == std::wstring::npos) return {};
    size_t s = md.find(L'\n', p);
    if (s == std::wstring::npos) return {};
    s++;
    size_t e = md.find(L"\n## ", s);
    return TrimW(md.substr(s, e == std::wstring::npos ? std::wstring::npos : e - s));
}
static std::wstring ReplaceSection(std::wstring md, const wchar_t* heading, const std::wstring& body) {
    std::wstring h = std::wstring(L"## ") + heading;
    size_t p = md.find(L"\n" + h);
    if (p != std::wstring::npos) {
        size_t e = md.find(L"\n## ", p + 1);
        md.erase(p, e == std::wstring::npos ? std::wstring::npos : e - p);
    }
    while (!md.empty() && md.back() == L'\n') md.pop_back();
    return md + L"\n\n" + h + L"\n" + body + L"\n";
}
static std::wstring ChapterTitle(const std::wstring& text) {
    std::wstring out;
    int words = 0;
    for (size_t i = 0; i < text.size() && words < 7;) {
        while (i < text.size() && iswspace(text[i])) i++;
        size_t j = i;
        while (j < text.size() && !iswspace(text[j])) j++;
        if (j > i) { if (!out.empty()) out += L' '; out += text.substr(i, j - i); words++; }
        i = j;
    }
    while (!out.empty() && wcschr(L".,;:!?", out.back())) out.pop_back();
    if (!out.empty()) out[0] = (wchar_t)towupper(out[0]);
    return out;
}
// a new chapter starts after a pause of 45 seconds, or after 5 minutes at the next short pause
static std::wstring BuildChapters(const std::vector<MeetLine>& lines) {
    std::wstring out;
    double chStart = -1, lastT = -1;
    for (auto& l : lines) {
        bool fresh = chStart < 0 || (l.t - lastT > 45) || (l.t - chStart > 300 && l.t - lastT > 8);
        if (fresh) {
            out += L"- [" + FormatClock(l.t) + L"] " + ChapterTitle(l.text) + L"\n";
            chStart = l.t;
        }
        lastT = l.t;
    }
    return out;
}
static std::wstring BuildMeetingMarkdown(const std::wstring& id, const std::wstring& micOut, const std::wstring& sysOut) {
    std::vector<MeetLine> lines;
    CollectMeetLines(micOut, L"you", lines);
    CollectMeetLines(sysOut, L"them", lines);
    std::stable_sort(lines.begin(), lines.end(), [](const MeetLine& a, const MeetLine& b) { return a.t < b.t; });
    std::wstring md = L"Meeting " + id + L"\n\n## Transcript\n";
    for (auto& l : lines) {
        md += L"[" + FormatClock(l.t) + L"] ";
        if (g_cfg.speakerNames) md += l.who + L": ";
        md += l.text + L"\n";
    }
    if (g_cfg.liveChapters && !lines.empty()) md += L"\n## Chapters\n" + BuildChapters(lines);
    // notes are a plain keyword pass over the transcript, not a summary model
    static const wchar_t* cues[] = {L"we need to", L"i will", L"i'll", L"let's", L"action item", L"deadline",
                                    L"follow up", L"todo", L"to do", L"next step", L"by monday", L"by tuesday",
                                    L"by wednesday", L"by thursday", L"by friday", L"by tomorrow"};
    std::wstring items;
    for (auto& l : lines) {
        std::wstring low = LowerW(l.text);
        for (auto* c : cues)
            if (low.find(c) != std::wstring::npos) {
                items += L"- [" + FormatClock(l.t) + L"] " + (g_cfg.speakerNames ? l.who + L": " : L"") + l.text + L"\n";
                break;
            }
    }
    md += L"\n## Notes\n";
    if (!items.empty()) md += L"Possible action items (keyword match):\n" + items;
    return md;
}
static std::wstring MeetingSlug(const std::wstring& md) {
    std::wstring body = ExtractSection(md, L"Transcript");
    size_t p = body.find(L": ");
    size_t nl = body.find(L'\n');
    if (p == std::wstring::npos || (nl != std::wstring::npos && p > nl)) {
        size_t c = body.find(L"] ");
        p = c == std::wstring::npos ? 0 : c + 2 - 2;
    }
    std::wstring first = body.substr(p == 0 ? 0 : p + 2, 120);
    std::wstring slug;
    int words = 0;
    bool dash = true;
    for (wchar_t c : first) {
        if (c == L'\n') break;
        if (iswalnum(c) && c < 128) { slug += (wchar_t)towlower(c); dash = false; }
        else if (!dash) {
            slug += L'-';
            dash = true;
            if (++words >= 6) break;
        }
        if (slug.size() > 40) break;
    }
    while (!slug.empty() && slug.back() == L'-') slug.pop_back();
    return slug;
}
static std::wstring MeetingPath(const std::wstring& id) { return g_cfg.meetingsDir + L"\\" + id + L".md"; }
static bool WriteFileUtf8(const std::wstring& path, const std::wstring& content) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
    std::string bytes = Narrow(content);
    fwrite(bytes.c_str(), 1, bytes.size(), f);
    fclose(f);
    return true;
}
static bool SaveSummaryToFile(const std::wstring& path, const std::wstring& summary) {
    std::wstring md = ReadTextFileUtf8(path);
    if (md.empty()) return false;
    return WriteFileUtf8(path, ReplaceSection(md, L"Summary", TrimW(summary)));
}
static std::wstring SummaryPrompt(const std::wstring& transcript) {
    return L"Summarize this meeting transcript. Start with a one line title, then 3 to 5 bullets covering what was decided, "
           L"then a list of action items with an owner where one is named.\n\n" + transcript;
}
// deletes meeting files older than the retention window, 0 keeps everything
static int PruneFiles(const std::wstring& dir, const wchar_t* pattern, int days) {
    if (days <= 0) return 0;
    FILETIME nowFt{};
    GetSystemTimeAsFileTime(&nowFt);
    ULARGE_INTEGER now{};
    now.LowPart = nowFt.dwLowDateTime; now.HighPart = nowFt.dwHighDateTime;
    ULONGLONG window = (ULONGLONG)days * 86400ULL * 10000000ULL;
    int removed = 0;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\" + pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        ULARGE_INTEGER w{};
        w.LowPart = fd.ftLastWriteTime.dwLowDateTime; w.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        if (now.QuadPart > w.QuadPart && now.QuadPart - w.QuadPart > window)
            if (DeleteFileW((dir + L"\\" + fd.cFileName).c_str())) removed++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return removed;
}
static int PruneMeetings(int days) { return PruneFiles(g_cfg.meetingsDir, L"meeting-*", days); }
static int PruneAnnotations(int days) { return PruneFiles(g_cfg.annotationsDir, L"annotate-*", days); }
struct MeetingJob { std::wstring id, micPath, sysPath, mdPath; };
static DWORD WINAPI MeetingWorkerProc(LPVOID param) {
    auto* job = (MeetingJob*)param;
    std::wstring micText, sysText;
    if (!job->micPath.empty()) TranscribeViaSelf(job->micPath, g_cfg.neuralEngine, micText, true);
    if (!job->sysPath.empty()) TranscribeViaSelf(job->sysPath, g_cfg.neuralEngine, sysText, true);
    if (!g_cfg.keepMeetingAudio) {
        if (!job->micPath.empty()) DeleteFileW(job->micPath.c_str());
        if (!job->sysPath.empty()) DeleteFileW(job->sysPath.c_str());
    }
    std::wstring content = BuildMeetingMarkdown(job->id, micText, sysText);
    std::wstring mdPath = job->mdPath;
    if (g_cfg.descriptiveNames) {
        std::wstring slug = MeetingSlug(content);
        if (!slug.empty()) mdPath = g_cfg.meetingsDir + L"\\meeting-" + job->id + L"-" + slug + L".md";
    }
    std::wstring notes;
    if (g_cfg.separateNotes) {
        size_t cp = content.find(L"\n## Chapters");
        if (cp == std::wstring::npos) cp = content.find(L"\n## Notes");
        if (cp != std::wstring::npos) {
            notes = L"Meeting " + job->id + L"\n" + content.substr(cp);
            content.resize(cp);
            content += L"\n";
        }
    }
    WriteFileUtf8(mdPath, content);
    if (!notes.empty()) WriteFileUtf8(mdPath.substr(0, mdPath.size() - 3) + L".notes.md", notes);
    if (g_cfg.labSummary && !g_cfg.summaryCmd.empty()) {
        std::wstring summary;
        if (RunTextCommand(g_cfg.summaryCmd, SummaryPrompt(ExtractSection(content, L"Transcript")), L"summary", summary))
            SaveSummaryToFile(mdPath, summary);
        else Log("meeting summary command failed");
    }
    PruneMeetings(g_cfg.meetingDays);
    g_lastMeetingMd = mdPath;
    InterlockedExchange(&g_meetingWorkerDone, 1);
    if (g_hwnd) PostMessageW(g_hwnd, WM_MEETING_DONE, 0, (LPARAM)new std::wstring(mdPath));
    delete job;
    return 0;
}
// a summary on demand: runs the summary command on one meeting in the background
struct SummaryJob { std::wstring path; };
static DWORD WINAPI SummaryWorkerProc(LPVOID param) {
    auto* job = (SummaryJob*)param;
    std::wstring md = ReadTextFileUtf8(job->path), summary;
    std::wstring msg = L"Summary saved";
    if (g_cfg.summaryCmd.empty() || !RunTextCommand(g_cfg.summaryCmd, SummaryPrompt(ExtractSection(md, L"Transcript")), L"summary", summary) ||
        !SaveSummaryToFile(job->path, summary))
        msg = L"The summary command did not return anything. Check it in Meetings settings.";
    if (g_hwnd) PostMessageW(g_hwnd, WM_SUMMARY_DONE, 0, (LPARAM)new std::wstring(msg));
    delete job;
    return 0;
}
static void StartSummary(const std::wstring& path) {
    auto* job = new SummaryJob{path};
    HANDLE h = CreateThread(nullptr, 0, SummaryWorkerProc, job, 0, nullptr);
    if (h) CloseHandle(h); else delete job;
}
static bool StartMeeting() {
    if (g_meetingRec || !g_cfg.meetingsEnabled) return false;
    if (g_listening) CancelListening();
    EnsureDir(g_cfg.meetingsDir);
    if (!g_sysCsReady) { InitializeCriticalSection(&g_sysCs); g_sysCsReady = true; }
    EnterCriticalSection(&g_sysCs);
    g_sysSamples.clear();
    LeaveCriticalSection(&g_sysCs);
    bool micOk = StartWaveCapture();
    if (!micOk) Log("meeting: mic capture failed, recording system audio only");
    g_meetingRec = true;
    InterlockedExchange(&g_sysRun, 1);
    InterlockedExchange(&g_meetingWorkerDone, 0);
    g_sysThread = CreateThread(nullptr, 0, SysCaptureProc, nullptr, 0, nullptr);
    if (!g_sysThread && !micOk) {
        g_meetingRec = false;
        return false;
    }
    g_overlayText = L"Meeting recording";
    g_liveText.clear();
    if (g_cfg.meetingIndicator) {
        SetTimer(g_hwnd, IDT_OVERLAY, 33, nullptr);
        ShowOverlay(true);
        InvalidateRect(g_overlay, nullptr, FALSE);
    }
    Log("meeting recording started");
    return true;
}
static void StopMeeting() {
    if (!g_meetingRec) return;
    g_meetingRec = false;
    std::vector<float> mic;
    StopWaveCapture(mic);
    InterlockedExchange(&g_sysRun, 0);
    if (g_sysThread) {
        WaitForSingleObject(g_sysThread, 3000);
        CloseHandle(g_sysThread);
        g_sysThread = nullptr;
    }
    std::vector<float> sys;
    EnterCriticalSection(&g_sysCs);
    sys.swap(g_sysSamples);
    LeaveCriticalSection(&g_sysCs);
    KillTimer(g_hwnd, IDT_OVERLAY);
    g_overlayText.clear();
    g_overlayState = 0;
    ShowOverlay(false);
    if (mic.empty() && sys.empty()) { Log("meeting stopped with no audio captured"); return; }
    std::wstring id = TimestampId();
    auto* job = new MeetingJob();
    job->id = id;
    job->mdPath = g_cfg.meetingsDir + L"\\meeting-" + id + L".md";
    if (!mic.empty()) {
        job->micPath = g_cfg.meetingsDir + L"\\meeting-" + id + L"-mic.wav";
        WriteWav16k(job->micPath, mic);
    }
    if (!sys.empty()) {
        job->sysPath = g_cfg.meetingsDir + L"\\meeting-" + id + L"-system.wav";
        WriteWav16k(job->sysPath, sys);
    }
    HANDLE h = CreateThread(nullptr, 0, MeetingWorkerProc, job, 0, nullptr);
    if (!h) {
        Log("meeting: failed to start transcription worker");
        delete job;
        return;
    }
    CloseHandle(h);
    Log("meeting stopped, transcribing in background");
}
// --- call detection: which known call app is using the microphone right now ---
static std::wstring DetectCallApp() {
    static const wchar_t* apps[] = {L"zoom.exe", L"teams.exe", L"ms-teams.exe", L"slack.exe", L"discord.exe", L"webex.exe",
                                    L"webexhost.exe", L"skype.exe", L"whatsapp.exe", L"telegram.exe", L"signal.exe"};
    std::wstring found;
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, IID_IMMDeviceEnumerator, (void**)&en)) || !en) return found;
    IMMDevice* dev = nullptr;
    if (SUCCEEDED(en->GetDefaultAudioEndpoint(eCapture, eConsole, &dev)) && dev) {
        IAudioSessionManager2* mgr = nullptr;
        if (SUCCEEDED(dev->Activate(IID_IAudioSessionManager2, CLSCTX_ALL, nullptr, (void**)&mgr)) && mgr) {
            IAudioSessionEnumerator* se = nullptr;
            if (SUCCEEDED(mgr->GetSessionEnumerator(&se)) && se) {
                int n = 0;
                se->GetCount(&n);
                for (int i = 0; i < n && found.empty(); i++) {
                    IAudioSessionControl* ctl = nullptr;
                    if (FAILED(se->GetSession(i, &ctl)) || !ctl) continue;
                    IAudioSessionControl2* c2 = nullptr;
                    AudioSessionState st = AudioSessionStateInactive;
                    ctl->GetState(&st);
                    if (st == AudioSessionStateActive && SUCCEEDED(ctl->QueryInterface(IID_IAudioSessionControl2, (void**)&c2)) && c2) {
                        DWORD pid = 0;
                        c2->GetProcessId(&pid);
                        HANDLE h = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
                        if (h) {
                            wchar_t buf[MAX_PATH];
                            DWORD sz = MAX_PATH;
                            if (QueryFullProcessImageNameW(h, 0, buf, &sz)) {
                                std::wstring full(buf, sz);
                                size_t sl = full.find_last_of(L"\\/");
                                std::wstring exe = LowerW(sl == std::wstring::npos ? full : full.substr(sl + 1));
                                for (auto* a : apps) if (exe == a) found = exe;
                            }
                            CloseHandle(h);
                        }
                        c2->Release();
                    }
                    ctl->Release();
                }
                se->Release();
            }
            mgr->Release();
        }
        dev->Release();
    }
    en->Release();
    return found;
}
static std::wstring g_callSeen;
static bool g_callPrompt = false, g_callAutoStarted = false;
static void PollCalls() {
    if (g_headless || !g_cfg.meetingsEnabled || g_cfg.callMode == "never" || g_listening) return;
    std::wstring app = DetectCallApp();
    if (app.empty()) {
        g_callSeen.clear();
        g_callPrompt = false;
        if (g_callAutoStarted && g_meetingRec) StopMeeting();
        g_callAutoStarted = false;
        return;
    }
    if (g_meetingRec || app == g_callSeen) return;
    g_callSeen = app;
    std::wstring label = AppLabel(app);
    if (g_cfg.callMode == "always") {
        if (StartMeeting()) { g_callAutoStarted = true; ShowBalloon(L"Recording your " + label + L" call. It stops when the call ends."); }
    } else {
        g_callPrompt = true;
        ShowBalloon(L"A call started in " + label + L". Click here to record it, or ignore this.");
    }
}

// --- annotate: draw over the screen while talking ---
static HWND g_annotWnd = nullptr;
static HBITMAP g_annotBmp = nullptr;
static HDC g_annotMem = nullptr;
static int g_annotW = 0, g_annotH = 0;
static std::vector<std::vector<POINT>> g_strokes;
static std::vector<POINT> g_curStroke;
static bool g_annotDrawing = false;
static bool g_annotMic = false;
static volatile LONG g_annotWorkerDone = 0;
static std::wstring g_lastAnnotMd;
static bool SaveBitmapAsBmp(HBITMAP bmp, const std::wstring& path) {
    BITMAP bm{};
    if (!GetObjectW(bmp, sizeof(bm), &bm)) return false;
    HDC screen = GetDC(nullptr);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = bm.bmWidth;
    info.bmiHeader.biHeight = bm.bmHeight;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    size_t rowBytes = ((size_t)bm.bmWidth * 32 + 31) / 32 * 4;
    std::vector<unsigned char> bits(rowBytes * bm.bmHeight, 0);
    int lines = GetDIBits(screen, bmp, 0, bm.bmHeight, bits.data(), &info, DIB_RGB_COLORS);
    ReleaseDC(nullptr, screen);
    if (lines <= 0) return false;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
    BITMAPFILEHEADER fh{};
    fh.bfType = 0x4D42;
    fh.bfSize = (DWORD)(sizeof(fh) + sizeof(BITMAPINFOHEADER) + bits.size());
    fh.bfOffBits = sizeof(fh) + sizeof(BITMAPINFOHEADER);
    fwrite(&fh, 1, sizeof(fh), f);
    fwrite(&info.bmiHeader, 1, sizeof(BITMAPINFOHEADER), f);
    fwrite(bits.data(), 1, bits.size(), f);
    fclose(f);
    return true;
}
struct AnnotJob { std::wstring mdPath, bmpPath, wavPath; std::vector<float> samples; };
static DWORD WINAPI AnnotWorkerProc(LPVOID param) {
    auto* job = (AnnotJob*)param;
    std::wstring text;
    if (!job->samples.empty()) {
        EnsureDir(g_cfg.cacheDir);
        WriteWav16k(job->wavPath, job->samples);
        TranscribeViaSelf(job->wavPath, g_cfg.neuralEngine, text);
        DeleteFileW(job->wavPath.c_str());
    }
    std::wstring bmpName = job->bmpPath;
    size_t p = bmpName.find_last_of(L"\\/");
    if (p != std::wstring::npos) bmpName = bmpName.substr(p + 1);
    std::wstring content = L"Annotate\n\n" + text + L"\n\nImage: " + bmpName + L"\n";
    FILE* f = nullptr;
    if (_wfopen_s(&f, job->mdPath.c_str(), L"wb") == 0 && f) {
        std::string bytes = Narrow(content);
        fwrite(bytes.c_str(), 1, bytes.size(), f);
        fclose(f);
    }
    g_lastAnnotMd = job->mdPath;
    InterlockedExchange(&g_annotWorkerDone, 1);
    if (g_hwnd) PostMessageW(g_hwnd, WM_ANNOTATE_DONE, 0, (LPARAM)new std::wstring(job->mdPath));
    delete job;
    return 0;
}
static void FinishAnnotate(bool cancel);
static LRESULT CALLBACK AnnotProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (g_annotMem && g_annotBmp) {
            HDC mem = CreateCompatibleDC(hdc);
            HGDIOBJ old = SelectObject(mem, g_annotBmp);
            BitBlt(hdc, 0, 0, g_annotW, g_annotH, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteDC(mem);
        }
        HPEN pen = CreatePen(PS_SOLID, (int)(5 * std::max(1.0f, g_pillS)), RGB(255, 45, 61));
        HGDIOBJ oldPen = SelectObject(hdc, pen);
        HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        for (auto& s : g_strokes)
            if (s.size() > 1) Polyline(hdc, s.data(), (int)s.size());
        if (g_curStroke.size() > 1) Polyline(hdc, g_curStroke.data(), (int)g_curStroke.size());
        SelectObject(hdc, oldPen);
        SelectObject(hdc, oldBrush);
        DeleteObject(pen);
        {   // a small plum banner with a pink dot, sized for the screen it is on
            float s = std::max(1.0f, g_pillS);
            int pad = (int)(20 * s), bh = (int)(44 * s), bw = (int)(500 * s), m0 = (int)(16 * s);
            RECT hr{m0, m0, m0 + bw, m0 + bh};
            HBRUSH plum = CreateSolidBrush(RGB(48, 24, 52));
            HPEN rim = CreatePen(PS_SOLID, 1, RGB(120, 70, 126));
            HGDIOBJ op = SelectObject(hdc, rim), ob = SelectObject(hdc, plum);
            RoundRect(hdc, hr.left, hr.top, hr.right, hr.bottom, bh, bh);
            SelectObject(hdc, op); SelectObject(hdc, ob);
            DeleteObject(plum); DeleteObject(rim);
            HBRUSH pink = CreateSolidBrush(RGB(255, 143, 177));
            HGDIOBJ ob2 = SelectObject(hdc, pink);
            HGDIOBJ op2 = SelectObject(hdc, GetStockObject(NULL_PEN));
            int dr = (int)(6 * s);
            Ellipse(hdc, hr.left + pad - dr, (hr.top + hr.bottom) / 2 - dr, hr.left + pad + dr, (hr.top + hr.bottom) / 2 + dr);
            SelectObject(hdc, ob2); SelectObject(hdc, op2);
            DeleteObject(pink);
            HFONT font = CreateFontW(-(int)(16 * s), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            HGDIOBJ oldFont = SelectObject(hdc, font);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(255, 240, 246));
            RECT tr{hr.left + pad + dr + (int)(12 * s), hr.top, hr.right - pad, hr.bottom};
            DrawTextW(hdc, L"Draw on the screen and talk. Enter saves. Esc discards.", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(hdc, oldFont);
            DeleteObject(font);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
        g_annotDrawing = true;
        g_curStroke.clear();
        g_curStroke.push_back({(LONG)LOWORD(lp), (LONG)HIWORD(lp)});
        SetCapture(hwnd);
        return 0;
    case WM_MOUSEMOVE:
        if (g_annotDrawing) {
            POINT pt{(LONG)LOWORD(lp), (LONG)HIWORD(lp)};
            if (g_curStroke.empty() || g_curStroke.back().x != pt.x || g_curStroke.back().y != pt.y) {
                g_curStroke.push_back(pt);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_annotDrawing) {
            g_annotDrawing = false;
            if (g_curStroke.size() > 1) g_strokes.push_back(g_curStroke);
            g_curStroke.clear();
            ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { FinishAnnotate(true); return 0; }
        if (wp == VK_RETURN) { FinishAnnotate(false); return 0; }
        return 0;
    case WM_DESTROY:
        g_annotWnd = nullptr;
        if (g_annotMem) { DeleteDC(g_annotMem); g_annotMem = nullptr; }
        if (g_annotBmp) { DeleteObject(g_annotBmp); g_annotBmp = nullptr; }
        g_strokes.clear();
        g_curStroke.clear();
        g_annotDrawing = false;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
static bool StartAnnotate() {
    if (g_annotWnd) return false;
    if (g_listening) CancelListening();
    EnsureDir(g_cfg.annotationsDir);
    EnsureDir(g_cfg.cacheDir);
    HDC screen = GetDC(nullptr);
    int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    g_annotW = w; g_annotH = h;
    g_annotBmp = CreateCompatibleBitmap(screen, w, h);
    g_annotMem = CreateCompatibleDC(screen);
    SelectObject(g_annotMem, g_annotBmp);
    BitBlt(g_annotMem, 0, 0, w, h, screen, x, y, SRCCOPY);
    ReleaseDC(nullptr, screen);
    g_strokes.clear();
    g_curStroke.clear();
    InterlockedExchange(&g_annotWorkerDone, 0);
    g_annotWnd = CreateWindowExW(WS_EX_TOPMOST, L"LilyAnnotateWindow", L"", WS_POPUP,
                                 x, y, w, h, nullptr, nullptr, g_hInst, nullptr);
    if (!g_annotWnd) {
        if (g_annotMem) { DeleteDC(g_annotMem); g_annotMem = nullptr; }
        if (g_annotBmp) { DeleteObject(g_annotBmp); g_annotBmp = nullptr; }
        return false;
    }
    if (!g_headless) {
        ShowWindow(g_annotWnd, SW_SHOW);
        SetForegroundWindow(g_annotWnd);
        UpdateWindow(g_annotWnd);
    }
    g_annotMic = StartWaveCapture();
    if (!g_annotMic) Log("annotate: mic capture failed, drawing without audio");
    return true;
}
static void FinishAnnotate(bool cancel) {
    if (!g_annotWnd) return;
    HWND hwnd = g_annotWnd;
    std::vector<float> samples;
    if (g_annotMic) {
        StopWaveCapture(samples);
        g_annotMic = false;
    }
    auto* job = new AnnotJob();
    if (!cancel) {
        HPEN pen = CreatePen(PS_SOLID, (int)(5 * std::max(1.0f, g_pillS)), RGB(255, 45, 61));
        HGDIOBJ oldPen = SelectObject(g_annotMem, pen);
        HGDIOBJ oldBrush = SelectObject(g_annotMem, GetStockObject(NULL_BRUSH));
        for (auto& s : g_strokes)
            if (s.size() > 1) Polyline(g_annotMem, s.data(), (int)s.size());
        SelectObject(g_annotMem, oldPen);
        SelectObject(g_annotMem, oldBrush);
        DeleteObject(pen);
        std::wstring id = TimestampId();
        job->bmpPath = g_cfg.annotationsDir + L"\\annotate-" + id + L".bmp";
        job->mdPath = g_cfg.annotationsDir + L"\\annotate-" + id + L".md";
        job->wavPath = g_cfg.cacheDir + L"\\annotate-" + id + L".wav";
        job->samples = samples;
        SaveBitmapAsBmp(g_annotBmp, job->bmpPath);
    }
    DestroyWindow(hwnd);
    if (cancel) {
        delete job;
        return;
    }
    HANDLE h = CreateThread(nullptr, 0, AnnotWorkerProc, job, 0, nullptr);
    if (!h) {
        Log("annotate: failed to start worker");
        delete job;
        return;
    }
    CloseHandle(h);
}

// ---- anti aliased sakura backdrop ---------------------------------------------------------
// the window background is rendered in software. a gradient, soft bokeh, two cherry branches and
// the logo are drawn once into a cached layer. falling petals are composited over a copy of it
// each tick. every shape is signed distance coverage, so the edges are smooth.
struct Rgb { int r, g, b; };
static Rgb ToRgb(COLORREF c) { return {(int)GetRValue(c), (int)GetGValue(c), (int)GetBValue(c)}; }
static Rgb LerpRgb(Rgb a, Rgb b, float k) {
    return {(int)(a.r + (b.r - a.r) * k + 0.5f), (int)(a.g + (b.g - a.g) * k + 0.5f), (int)(a.b + (b.b - a.b) * k + 0.5f)};
}
static int g_clipL = 0, g_clipR = 1 << 20, g_clipT = 0, g_clipB = 1 << 20;
static void PxBlend(uint32_t* buf, int w, int h, int x, int y, Rgb c, float a) {
    if (x < g_clipL || x >= g_clipR || y < g_clipT || y >= g_clipB || x < 0 || y < 0 || x >= w || y >= h || a <= 0.003f) return;
    if (a > 1.0f) a = 1.0f;
    uint32_t& d = buf[(size_t)y * w + x];
    int dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
    dr = (int)lroundf(dr + (c.r - dr) * a);
    dg = (int)lroundf(dg + (c.g - dg) * a);
    db = (int)lroundf(db + (c.b - db) * a);
    d = ((uint32_t)dr << 16) | ((uint32_t)dg << 8) | (uint32_t)db;
}
static void BgBox(int w, int h, float x0, float y0, float x1, float y1, int& xa, int& ya, int& xb, int& yb) {
    xa = std::max((int)floorf(x0), std::max(0, g_clipL));
    xb = std::min((int)ceilf(x1), std::min(w - 1, g_clipR - 1));
    ya = std::max((int)floorf(y0), std::max(0, g_clipT));
    yb = std::min((int)ceilf(y1), std::min(h - 1, g_clipB - 1));
}
static void BgDisc(uint32_t* buf, int w, int h, float cx, float cy, float r, float soft, Rgb c, float alpha) {
    int xa, ya, xb, yb;
    BgBox(w, h, cx - r - soft - 1, cy - r - soft - 1, cx + r + soft + 1, cy + r + soft + 1, xa, ya, xb, yb);
    for (int y = ya; y <= yb; y++)
        for (int x = xa; x <= xb; x++) {
            float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy)) - r;
            PxBlend(buf, w, h, x, y, c, Clamp01(0.5f - d / soft) * alpha);
        }
}
static void BgCapsule(uint32_t* buf, int w, int h, float x0, float y0, float r0, float x1, float y1, float r1, Rgb c) {
    float rm = std::max(r0, r1) + 2;
    int xa, ya, xb, yb;
    BgBox(w, h, std::min(x0, x1) - rm, std::min(y0, y1) - rm, std::max(x0, x1) + rm, std::max(y0, y1) + rm, xa, ya, xb, yb);
    float vx = x1 - x0, vy = y1 - y0, L = vx * vx + vy * vy;
    for (int y = ya; y <= yb; y++)
        for (int x = xa; x <= xb; x++) {
            float wx = x + 0.5f - x0, wy = y + 0.5f - y0;
            float k = L > 0 ? Clamp01((wx * vx + wy * vy) / L) : 0.0f;
            float dx = wx - vx * k, dy = wy - vy * k;
            float d = sqrtf(dx * dx + dy * dy) - (r0 + (r1 - r0) * k);
            PxBlend(buf, w, h, x, y, c, Clamp01(0.5f - d));
        }
}
static void BgRoundRect(uint32_t* buf, int w, int h, float x0, float y0, float x1, float y1, float rad, Rgb c) {
    int xa, ya, xb, yb;
    BgBox(w, h, x0 - 2, y0 - 2, x1 + 2, y1 + 2, xa, ya, xb, yb);
    float hx = (x1 - x0) / 2, hy = (y1 - y0) / 2, mx = (x0 + x1) / 2, my = (y0 + y1) / 2;
    for (int y = ya; y <= yb; y++)
        for (int x = xa; x <= xb; x++) {
            float qx = fabsf(x + 0.5f - mx) - (hx - rad), qy = fabsf(y + 0.5f - my) - (hy - rad);
            float d = sqrtf(std::max(qx, 0.0f) * std::max(qx, 0.0f) + std::max(qy, 0.0f) * std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - rad;
            PxBlend(buf, w, h, x, y, c, Clamp01(0.5f - d));
        }
}
// five petals with the little notch in each tip, deeper pink toward the heart
static void BgBlossom(uint32_t* buf, int w, int h, float cx, float cy, float R, float rot, Rgb outer, Rgb inner, Rgb heart, float alpha) {
    const float PI = 3.14159265f;
    int xa, ya, xb, yb;
    BgBox(w, h, cx - R - 2, cy - R - 2, cx + R + 2, cy + R + 2, xa, ya, xb, yb);
    for (int y = ya; y <= yb; y++)
        for (int x = xa; x <= xb; x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy, rr = sqrtf(dx * dx + dy * dy);
            float ph = 2.5f * (atan2f(dy, dx) - rot);
            float k = roundf(ph / PI), ad = (ph - k * PI) / 2.5f;
            float rho = R * (0.55f + 0.45f * sqrtf(fabsf(cosf(ph)))) - R * 0.15f * expf(-ad * ad / 0.02f);
            float cov = Clamp01(rho - rr + 0.5f);
            if (cov <= 0) continue;
            float tt = Clamp01(rr / R);
            Rgb c = LerpRgb(inner, outer, powf(tt, 0.85f));
            PxBlend(buf, w, h, x, y, c, cov * alpha);
        }
    // stamens and the heart
    for (int k = 0; k < 5; k++) {
        float a = rot + k * 1.25664f + 0.628f;
        BgDisc(buf, w, h, cx + cosf(a) * R * 0.34f, cy + sinf(a) * R * 0.34f, std::max(0.8f, R * 0.055f), 1.0f, heart, alpha);
    }
    BgDisc(buf, w, h, cx, cy, std::max(1.2f, R * 0.11f), 1.0f, heart, alpha);
}
// a falling petal: egg shaped, pointed at the base, notched at the tip. soft > 1 blurs the edge
static void BgPetal(uint32_t* buf, int w, int h, float cx, float cy, float len, float wid, float ang, Rgb tip, Rgb basec, float alpha, float soft) {
    float rm = len * 0.75f + soft * 2 + 2;
    int xa, ya, xb, yb;
    BgBox(w, h, cx - rm, cy - rm, cx + rm, cy + rm, xa, ya, xb, yb);
    float ca = cosf(ang), sa = sinf(ang);
    for (int y = ya; y <= yb; y++)
        for (int x = xa; x <= xb; x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            float u = (dx * ca + dy * sa) / len + 0.5f, v = -dx * sa + dy * ca;
            if (u < -0.08f || u > 1.08f) continue;
            float uc = Clamp01(u);
            float s2 = uc < 0.62f ? (uc - 0.62f) / 0.62f : (uc - 0.62f) / 0.38f;
            float hw = wid * 0.5f * sqrtf(std::max(0.0f, 1.0f - s2 * s2));
            float d = (fabsf(v) - hw) * 0.8f;
            if (u < 0 || u > 1) d = std::max(d, (u < 0 ? -u : u - 1.0f) * len);
            float cov = Clamp01(0.5f - d / soft);
            if (u > 0.84f) cov *= Clamp01((fabsf(v) - wid * 0.2f * Clamp01((u - 0.84f) / 0.16f)) / soft + 0.5f);
            if (cov <= 0) continue;
            PxBlend(buf, w, h, x, y, LerpRgb(basec, tip, uc), cov * alpha);
        }
}
struct P2 { float x, y; };
static P2 Bez3(P2 a, P2 b, P2 c, P2 d, float t) {
    float u = 1 - t, k0 = u * u * u, k1 = 3 * u * u * t, k2 = 3 * u * t * t, k3 = t * t * t;
    return {k0 * a.x + k1 * b.x + k2 * c.x + k3 * d.x, k0 * a.y + k1 * b.y + k2 * c.y + k3 * d.y};
}
static void BgTwig(uint32_t* buf, int w, int h, P2 a, P2 b, P2 c, P2 d, float r0, float r1, Rgb wood) {
    P2 prev = a;
    for (int i = 1; i <= 22; i++) {
        P2 q = Bez3(a, b, c, d, i / 22.0f);
        BgCapsule(buf, w, h, prev.x, prev.y, r0 + (r1 - r0) * (i - 1) / 22.0f, q.x, q.y, r0 + (r1 - r0) * i / 22.0f, wood);
        prev = q;
    }
}
static float g_ui = 1.0f; // physical pixels per logical pixel, from the monitor dpi
struct Petal { float x, y, vx, vy, rot, vr, len, phase; int tone; };
static std::vector<Petal> g_petals;
static uint32_t g_petalSeed = 12345;
static float PetalRand() { g_petalSeed = g_petalSeed * 1664525u + 1013904223u; return (g_petalSeed >> 8) / 16777216.0f; }
static void SpawnPetal(Petal& p, int w, int h, bool anywhere) {
    float d = PetalRand();
    p.len = 9.0f + d * d * 24.0f;
    if (anywhere) { p.x = PetalRand() * w; p.y = PetalRand() * h; }
    else if (PetalRand() < 0.3f) { p.x = -40.0f; p.y = PetalRand() * h * 0.7f; }
    else { p.x = PetalRand() * (w + 60) - 40.0f; p.y = -40.0f - PetalRand() * 80.0f; }
    p.vy = 0.55f + p.len * 0.03f + PetalRand() * 0.5f;
    p.vx = 0.45f + PetalRand() * 0.9f + p.len * 0.02f;   // a steady breeze from the left
    p.rot = PetalRand() * 6.28f;
    p.vr = (PetalRand() - 0.5f) * 0.07f;
    p.phase = PetalRand() * 6.28f;
    p.tone = PetalRand() > 0.45f ? 1 : 0;
}
static void InitPetals(int w, int h) {
    g_petals.assign(28, Petal{});
    for (auto& p : g_petals) SpawnPetal(p, w, h, true);
}
static void StepPetals(int w, int h, float dt = 1.0f) { // dt is in 40 ms frames, so the drift speed does not depend on the frame rate
    for (auto& p : g_petals) {
        p.phase += 0.045f * dt;
        p.x += (p.vx + sinf(p.phase) * 0.6f) * g_ui * dt;
        p.y += p.vy * g_ui * dt;
        p.rot += p.vr * dt;
        if (p.y > h + 40 || p.x > w + 50) SpawnPetal(p, w, h, false);
    }
}
static std::vector<uint32_t> g_bgStatic;
static HDC g_bgDc = nullptr;
static HBITMAP g_bgBmp = nullptr;
static uint32_t* g_bgBits = nullptr;
static int g_bgW = 0, g_bgH = 0;
static void BuildBackdrop(int w, int h) {
    const float k = g_ui;
    const int SB = (int)lroundf(244 * k); // sidebar width
    auto K = [&](float v) { return v * k; };
    g_bgStatic.assign((size_t)w * h, 0);
    uint32_t* b = g_bgStatic.data();
    const bool dk = g_P.dark;
    Rgb pageT = dk ? Rgb{37, 20, 43} : Rgb{255, 233, 243}, pageB = dk ? Rgb{26, 14, 31} : Rgb{255, 248, 252};
    Rgb sideT = dk ? Rgb{27, 14, 32} : Rgb{255, 206, 227}, sideB = dk ? Rgb{18, 9, 22} : Rgb{255, 236, 245};
    Rgb edge = ToRgb(g_P.border);
    for (int y = 0; y < h; y++) {
        float yk = h > 1 ? (float)y / (h - 1) : 0.0f;
        Rgb pc = LerpRgb(pageT, pageB, yk), sc = LerpRgb(sideT, sideB, yk);
        uint32_t pv = ((uint32_t)pc.r << 16) | ((uint32_t)pc.g << 8) | (uint32_t)pc.b;
        uint32_t sv = ((uint32_t)sc.r << 16) | ((uint32_t)sc.g << 8) | (uint32_t)sc.b;
        uint32_t ev = ((uint32_t)edge.r << 16) | ((uint32_t)edge.g << 8) | (uint32_t)edge.b;
        for (int x = 0; x < w; x++) b[(size_t)y * w + x] = x < SB - 1 ? sv : (x == SB - 1 ? ev : pv);
    }
    // soft out of focus lights in the page, the way an anime sky has them
    g_clipL = SB; g_clipR = 1 << 20;
    const Rgb bokehA = dk ? Rgb{255, 143, 177} : Rgb{255, 255, 255}, bokehB = dk ? Rgb{255, 190, 214} : Rgb{255, 190, 214};
    const struct { float fx, y, r, a; int tone; } bokeh[] = {
        {0.60f, 150, 46, 0.30f, 0}, {0.80f, 238, 30, 0.26f, 1}, {0.93f, 120, 26, 0.30f, 0}, {0.52f, 560, 40, 0.24f, 1},
        {0.88f, 470, 58, 0.22f, 0}, {0.70f, 640, 26, 0.26f, 1}, {0.97f, 600, 34, 0.24f, 0}, {0.46f, 330, 22, 0.22f, 1}};
    for (auto& o : bokeh) BgDisc(b, w, h, o.fx * w, K(o.y), K(o.r), K(o.r) * 0.7f, o.tone ? bokehB : bokehA, dk ? o.a * 0.45f : o.a);
    const Rgb wood = dk ? Rgb{140, 90, 104} : Rgb{118, 74, 82};
    const Rgb bOut = dk ? Rgb{255, 214, 230} : Rgb{250, 164, 200}, bIn = dk ? Rgb{240, 120, 162} : Rgb{226, 84, 134};
    const Rgb heart = dk ? Rgb{255, 196, 120} : Rgb{206, 52, 104};
    // a branch coming in from the top right corner of the page
    {
        float W = (float)w;
        BgTwig(b, w, h, {W + K(30), -K(24)}, {W - K(140), K(6)}, {W - K(260), K(40)}, {W - K(330), K(104)}, K(6.0f), K(1.6f), wood);
        BgTwig(b, w, h, {W - K(150), K(8)}, {W - K(170), K(50)}, {W - K(190), K(90)}, {W - K(202), K(130)}, K(3.0f), K(1.1f), wood);
        BgTwig(b, w, h, {W - K(84), -K(2)}, {W - K(92), K(38)}, {W - K(80), K(70)}, {W - K(98), K(104)}, K(3.0f), K(1.1f), wood);
        const struct { float dx, y, r, rot; } bl[] = {
            {318, 100, 11, 0.3f}, {288, 82, 17, 0.2f},
            {246, 56, 16, 1.4f}, {204, 128, 12, 0.9f}, {196, 94, 14, 2.3f}, {168, 52, 15, 0.5f}, {132, 62, 13, 1.7f},
            {112, 30, 14, 0.1f}, {96, 106, 12, 1.2f}, {72, 24, 17, 2.6f}, {150, 14, 11, 0.8f}, {212, 62, 11, 1.9f}};
        for (auto& o : bl) BgBlossom(b, w, h, W - K(o.dx), K(o.y), K(o.r), o.rot, bOut, bIn, heart, 1.0f);
        const struct { float dx, y; } buds[] = {{262, 30}, {306, 66}, {186, 20}, {128, 88}, {60, 60}};
        for (auto& o : buds) BgDisc(b, w, h, W - K(o.dx), K(o.y), K(3.6f), 1.0f, bIn, 1.0f);
    }
    // and one climbing along the sidebar, above the footer, when the window is tall enough to leave room
    g_clipL = 0; g_clipR = SB - 1;
    if (h >= (int)K(600)) {
        float H = (float)h;
        BgTwig(b, w, h, {-K(14), H - K(126)}, {K(50), H - K(150)}, {K(120), H - K(176)}, {K(206), H - K(236)}, K(5.0f), K(1.6f), wood);
        BgTwig(b, w, h, {K(116), H - K(176)}, {K(134), H - K(160)}, {K(146), H - K(148)}, {K(154), H - K(138)}, K(2.6f), K(1.0f), wood);
        BgTwig(b, w, h, {K(74), H - K(163)}, {K(76), H - K(180)}, {K(80), H - K(194)}, {K(82), H - K(206)}, K(2.4f), K(1.0f), wood);
        const struct { float x, dy, r, rot; } bl[] = {
            {30, 146, 11, 0.4f}, {72, 168, 9, 1.2f}, {118, 178, 12, 0.9f}, {160, 208, 11, 2.0f}, {200, 234, 13, 0.1f},
            {154, 138, 9, 1.5f}, {82, 206, 10, 0.6f}, {188, 196, 8, 2.2f}};
        for (auto& o : bl) BgBlossom(b, w, h, K(o.x), H - K(o.dy), K(o.r), o.rot, bOut, bIn, heart, 1.0f);
        const struct { float x, dy; } buds[] = {{10, 132}, {98, 186}, {140, 190}, {176, 222}};
        for (auto& o : buds) BgDisc(b, w, h, K(o.x), H - K(o.dy), K(3.4f), 1.0f, bIn, 1.0f);
    }
    g_clipL = 0; g_clipR = 1 << 20;
}
static void EnsureBackdrop(int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (g_bgBits && g_bgW == w && g_bgH == h) return;
    if (g_bgBmp) { SelectObject(g_bgDc, GetStockObject(NULL_BRUSH)); DeleteObject(g_bgBmp); g_bgBmp = nullptr; }
    HDC scr = GetDC(nullptr);
    if (!g_bgDc) g_bgDc = CreateCompatibleDC(scr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_bgBmp = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, (void**)&g_bgBits, nullptr, 0);
    SelectObject(g_bgDc, g_bgBmp);
    ReleaseDC(nullptr, scr);
    g_bgW = w; g_bgH = h;
    BuildBackdrop(w, h);
}
static void DrawFallingPetals(int w, int h) {
    const bool dk = g_P.dark;
    const Rgb tipA = dk ? Rgb{255, 206, 224} : Rgb{255, 196, 218}, baseA = dk ? Rgb{240, 130, 170} : Rgb{240, 132, 172};
    const Rgb tipB = dk ? Rgb{255, 168, 198} : Rgb{248, 150, 186}, baseB = dk ? Rgb{226, 100, 146} : Rgb{226, 96, 144};
    g_clipL = 0; g_clipR = 1 << 20;
    for (auto& p : g_petals) {
        bool big = p.len > 24.0f;
        BgPetal(g_bgBits, w, h, p.x, p.y, p.len * g_ui, p.len * 0.62f * g_ui, p.rot, p.tone ? tipB : tipA, p.tone ? baseB : baseA,
                big ? 0.55f : 0.93f, big ? 3.2f : 1.0f);
    }
}
// the settings window: state and drawing kit, row model, pages, then the window itself
#include "ui_a.inc"
#include "ui_b.inc"
#include "ui_c.inc"
#include "ui_e.inc"
#include "ui_d.inc"

// tray -------------------------------------------------------------------------
static void AddTray() {
    memset(&g_nid, 0, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd; g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    // Prefer our own icon (dark tile + recording dot) shipped beside the exe.
    std::wstring icoPath = g_cfg.exeDir + L"\\lily.ico";
    g_nid.hIcon = (HICON)LoadImageW(nullptr, icoPath.c_str(), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                    LR_LOADFROMFILE);
    if (!g_nid.hIcon)
        g_nid.hIcon = LoadIconW(nullptr, (LPCWSTR)(uintptr_t)32512); // IDI_APPLICATION
    _snwprintf_s(g_nid.szTip, 128, _TRUNCATE, g_cfg.tapMode ? L"lily - tap %s to talk" : L"lily - hold %s to talk", VkLabel(g_cfg.hotkeyVk).c_str());
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    g_trayAdded = true;
    g_nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
}
static void ShowTrayMenu() {
    HMENU m = CreatePopupMenu();
    HMENU modes = CreatePopupMenu();
    int mode = ModeOf(g_cfg.shortcutMode);
    AppendMenuW(modes, MF_STRING | (mode == 0 ? MF_CHECKED : 0), IDM_MODE_HOLD, L"Hold to talk");
    AppendMenuW(modes, MF_STRING | (mode == 1 ? MF_CHECKED : 0), IDM_MODE_TAP, L"Tap to start and stop");
    AppendMenuW(modes, MF_STRING | (mode == 2 ? MF_CHECKED : 0), IDM_MODE_DOUBLE, L"Hold, or tap twice to lock");
    std::wstring key = VkLabel(g_cfg.hotkeyVk);
    std::wstring chord = L"Ctrl+Alt+";
    AppendMenuW(m, MF_STRING, IDM_OPEN_MAIN, L"Open lily");
    SetMenuDefaultItem(m, IDM_OPEN_MAIN, FALSE);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_enabled ? MF_CHECKED : 0), IDM_ENABLED, (L"Dictation on (" + key + L")").c_str());
    AppendMenuW(m, MF_POPUP, (UINT_PTR)modes, L"Shortcut mode");
    AppendMenuW(m, MF_STRING | (g_cfg.restoreClip ? MF_CHECKED : 0), IDM_RESTORE_CLIP, L"Restore the clipboard after paste");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_lastDictation.empty() ? MF_GRAYED : 0), IDM_REPASTE_LAST,
                (L"Paste last dictation (" + chord + VkLabel(g_cfg.pasteLastKey) + L")").c_str());
    AppendMenuW(m, MF_STRING | (g_lastDictation.empty() ? MF_GRAYED : 0), IDM_COPY_LAST, L"Copy last dictation");
    AppendMenuW(m, MF_STRING, IDM_HISTORY_VIEWER, L"History\u2026");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_meetingRec ? MF_CHECKED : 0), IDM_MEETING,
                g_meetingRec ? L"Stop meeting recording" : (L"Start meeting recording (" + chord + VkLabel(g_cfg.meetingKey) + L")").c_str());
    AppendMenuW(m, MF_STRING, IDM_ANNOTATE, (L"Annotate (" + chord + VkLabel(g_cfg.annotateKey) + L")").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_OPEN_HISTORY, L"Open history file");
    AppendMenuW(m, MF_STRING, IDM_OPEN_CONFIG, L"Open lily.ini");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"Quit lily");
    POINT pt{}; GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, g_hwnd, nullptr);
    DestroyMenu(m); // destroys the submenu with it
}

// main window -------------------------------------------------------------------
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SAPI: {
        // Window notification params are just the values we registered; the
        // actual events (and results) are drained via GetEvents.
        if (!g_ctx) return 0;
        SPEVENT ev{};
        ULONG fetched = 0;
        while (SUCCEEDED(g_ctx->GetEvents(1, &ev, &fetched)) && fetched > 0) {
            UINT evt = (UINT)ev.eEventId;
            auto* res = (ev.elParamType == SPET_LPARAM_IS_OBJECT && ev.lParam)
                            ? (ISpRecoResult*)ev.lParam : nullptr;
            if (evt == SPEI_RECOGNITION && res) {
                std::wstring t = ResultText(res);
                if (g_transcribeMode && !t.empty()) Log(Narrow(t).c_str());
                if (!t.empty()) {
                    if (g_testMode) {
                        printf("%s\n", Narrow(t).c_str()); fflush(stdout);
                    } else if (g_listening || g_finishing) {
                        if (!g_buffer.empty()) g_buffer += L' ';
                        g_buffer += t;
                        if (g_transcribeMode) g_sapiSegs.push_back({(double)ev.ullAudioStreamOffset / 32000.0, t});
                        g_liveText.clear();
                        if (g_overlay) InvalidateRect(g_overlay, nullptr, FALSE);
                    }
                }
            } else if (evt == SPEI_HYPOTHESIS && res) {
                if ((g_listening || g_finishing) && g_overlay) {
                    g_liveText = ResultText(res);
                    InvalidateRect(g_overlay, nullptr, FALSE);
                }
            }
            if (res) res->Release();
            if ((evt == SPEI_END_INPUT_STREAM || evt == SPEI_END_SR_STREAM) && g_transcribeMode) {
                Log("transcribe: end-of-stream event");
                PostQuitMessage(0);
            }
            ZeroMemory(&ev, sizeof(ev));
            fetched = 0;
        }
        return 0;
    }
    case WM_START_LISTEN: StartListening(); return 0;
    case WM_FINISH_LISTEN:
        if (g_listening && !g_finishing) {
            g_finishing = true;
            if (g_testMode) { FinishListening(); }
            else SetTimer(hwnd, IDT_FINISH, (UINT)g_cfg.settleMs, nullptr);
        }
        return 0;
    case WM_CANCEL_LISTEN: CancelListening(); return 0;
    case WM_REPASTE:
        if (g_enabled && !g_listening && !g_lastDictation.empty()) PasteText(g_lastDictation);
        return 0;
    case WM_MEETING_TOGGLE:
        if (g_meetingRec) StopMeeting(); else StartMeeting();
        return 0;
    case WM_ANNOTATE_TOGGLE:
        if (g_annotWnd) FinishAnnotate(false); else StartAnnotate();
        return 0;
    case WM_MEETING_DONE:
    case WM_ANNOTATE_DONE: {
        auto* p = (std::wstring*)lp;
        if (p) {
            ShowBalloon(*p);
            Log(Narrow(*p).c_str());
            RefreshMeetings();
            delete p;
        }
        return 0;
    }
    case WM_TIMER:
        switch ((UINT_PTR)wp) {
        case IDT_FINISH: FinishListening(); return 0;
        case IDT_OVERLAY: {
            if (!g_overlay || g_overlayState == 0) return 0;
            if (g_overlayState == 1 || g_overlayState == 4) SampleLevel();
            RenderOverlay();
            return 0;
        }
        case IDT_PREVIEW1:
            KillTimer(hwnd, IDT_PREVIEW1);
            SetOverlayState(4);
            SetTimer(hwnd, IDT_PREVIEW2, 700, nullptr);
            return 0;
        case IDT_PREVIEW2:
            KillTimer(hwnd, IDT_PREVIEW2);
            g_previewing = false;
            SetOverlayState(2);
            SetTimer(hwnd, IDT_PREVIEW3, 1000, nullptr);
            return 0;
        case IDT_PREVIEW3:
            KillTimer(hwnd, IDT_PREVIEW3);
            SetTimer(hwnd, IDT_OVERLAY_HIDE, 10, nullptr);
            return 0;
        case IDT_OVERLAY_HIDE:
            KillTimer(hwnd, IDT_OVERLAY_HIDE);
            KillTimer(hwnd, IDT_OVERLAY);
            g_overlayState = 0;
            ShowOverlay(false);
            return 0;
        case IDT_DEMO1:
            KillTimer(hwnd, IDT_DEMO1);
            if (g_mainWnd)
                SetWindowPos(g_mainWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
            PostMessageW(hwnd, WM_START_LISTEN, 0, 0);
            SetTimer(hwnd, IDT_DEMO2, 6000, nullptr);
            return 0;
        case IDT_DEMO2:
            KillTimer(hwnd, IDT_DEMO2);
            PostMessageW(hwnd, WM_FINISH_LISTEN, 0, 0);
            SetTimer(hwnd, IDT_DEMO3, 2600, nullptr);
            return 0;
        case IDT_DEMO3:
            KillTimer(hwnd, IDT_DEMO3);
            SwitchPage(1);
            SetTimer(hwnd, IDT_DEMO4, 1500, nullptr);
            return 0;
        case IDT_DEMO4:
            if (g_uiPage >= kNavPages - 1) {
                KillTimer(hwnd, IDT_DEMO4);
                if (g_mainWnd)
                    SetWindowPos(g_mainWnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                return 0;
            }
            SwitchPage(g_uiPage + 1);
            return 0;
        case IDT_IDLE:
            if (g_neuralRec && g_cfg.idleUnloadMin > 0 && !g_listening && !g_finishing &&
                GetTickCount64() - g_lastNeuralUse > (ULONGLONG)g_cfg.idleUnloadMin * 60000ULL) {
                ResetNeural();
                SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
                Log("neural model freed after sitting idle");
            }
            return 0;
        case IDT_CALLPOLL: PollCalls(); return 0;
        case IDT_TAPGRACE:
            KillTimer(hwnd, IDT_TAPGRACE);
            for (int i = 0; i < 3; i++)
                if (FsmTick(g_fsm[i], ModeOf(g_cfg.shortcutMode), GetTickCount()) == FA_CANCEL) PostMessageW(hwnd, WM_CANCEL_LISTEN, 0, 0);
            return 0;
        case IDT_ENTER:
            KillTimer(hwnd, IDT_ENTER);
            SendKeys({{VK_RETURN, true}, {VK_RETURN, false}});
            return 0;
        case IDT_RESTORE:
            KillTimer(hwnd, IDT_RESTORE);
            if (g_hasSavedClip && GetClipboardSequenceNumber() == g_clipSeqAfterPaste)
                WriteClipboardText(g_savedClip);
            g_hasSavedClip = false; g_savedClip.clear();
            return 0;
        case IDT_TEST_END: PostQuitMessage(0); return 0;
        }
        break;
    case WM_TRAY:
        if (LOWORD(lp) == WM_CONTEXTMENU || LOWORD(lp) == WM_RBUTTONUP) ShowTrayMenu();
        else if (LOWORD(lp) == WM_LBUTTONDBLCLK) ShowMainWindow();
        else if (LOWORD(lp) == NIN_BALLOONUSERCLICK && g_callPrompt) { g_callPrompt = false; StartMeeting(); }
        return 0;
    case WM_SUMMARY_DONE: {
        auto* m = (std::wstring*)lp;
        if (m) { ShowBalloon(*m); delete m; }
        if (g_mainWnd) InvalidateRect(g_mainWnd, nullptr, FALSE);
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDM_ENABLED:
            Log(g_enabled ? "disabled via tray" : "enabled via tray");
            g_enabled = !g_enabled;
            if (!g_enabled && g_listening) CancelListening();
            return 0;
        case IDM_RESTORE_CLIP:
            g_cfg.restoreClip = !g_cfg.restoreClip;
            SaveConfigToFile();
            return 0;
        case IDM_TAP_MODE:
            SetShortcutMode(g_cfg.tapMode ? 0 : 1);
            Log(g_cfg.tapMode ? "tap-to-talk on" : "hold-to-talk on");
            return 0;
        case IDM_REPASTE_LAST:
            if (!g_lastDictation.empty()) PasteText(g_lastDictation);
            return 0;
        case IDM_COPY_LAST:
            if (!g_lastDictation.empty()) WriteClipboardText(g_lastDictation);
            return 0;
        case IDM_HISTORY_VIEWER:
            g_uiPage = PG_HISTORY;
            ShowMainWindow();
            return 0;
        case IDM_MODE_HOLD: SetShortcutMode(0); SaveConfigToFile(); return 0;
        case IDM_MODE_TAP: SetShortcutMode(1); SaveConfigToFile(); return 0;
        case IDM_MODE_DOUBLE: SetShortcutMode(2); SaveConfigToFile(); return 0;
        case IDM_OPEN_MAIN:
            ShowMainWindow();
            return 0;
        case IDM_MEETING:
            if (g_meetingRec) StopMeeting(); else StartMeeting();
            return 0;
        case IDM_ANNOTATE:
            if (g_annotWnd) FinishAnnotate(false); else StartAnnotate();
            return 0;
        case IDM_OPEN_HISTORY: {
            FILE* f = nullptr;
            if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"a") == 0 && f) fclose(f);
            ShellExecuteW(hwnd, L"open", g_cfg.historyPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        case IDM_OPEN_CONFIG:
            ShellExecuteW(hwnd, L"open", g_cfg.configPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        case IDM_EXIT: PostQuitMessage(0); return 0;
        }
        break;
    case WM_DESTROY:
        MuteMedia(false);
        if (g_hook) { UnhookWindowsHookEx(g_hook); g_hook = nullptr; }
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool RegisterClasses() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = WndProc; wc.hInstance = g_hInst;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); wc.lpszClassName = kMainClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    WNDCLASSEXW oc{};
    oc.cbSize = sizeof(oc); oc.lpfnWndProc = OverlayProc; oc.hInstance = g_hInst;
    oc.lpszClassName = kOverClass;
    if (!RegisterClassExW(&oc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    WNDCLASSEXW ac{};
    ac.cbSize = sizeof(ac); ac.lpfnWndProc = AnnotProc; ac.hInstance = g_hInst;
    ac.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); ac.lpszClassName = L"LilyAnnotateWindow";
    if (!RegisterClassExW(&ac) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    WNDCLASSEXW mc{};
    mc.cbSize = sizeof(mc); mc.lpfnWndProc = MainUiProc; mc.hInstance = g_hInst;
    mc.hbrBackground = CreateSolidBrush(g_P.page); mc.lpszClassName = L"LilySettingsWindow";
    {   // the blossom icon next to the exe, at the sizes the title bar and the task switcher ask for
        std::wstring ico = g_cfg.exeDir + L"\\lily.ico";
        mc.hIcon = (HICON)LoadImageW(nullptr, ico.c_str(), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_LOADFROMFILE);
        mc.hIconSm = (HICON)LoadImageW(nullptr, ico.c_str(), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_LOADFROMFILE);
    }
    if (!RegisterClassExW(&mc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    return true;
}

// --render-pill out.bmp: draws every bar state into a sheet without creating a window
static int RenderPillSheet(const std::wstring& outBmp) {
    SetPillScale(g_forceUi > 0 ? g_forceUi : 1.0f);
    struct Scene { const char* name; int state; bool meeting; int hist; DWORD age; };
    const Scene scenes[] = {
        {"listening, silent", 1, false, 0, 0}, {"listening, talking", 1, false, 1, 0},
        {"listening, soft", 1, false, 2, 0},   {"meeting", 1, true, 1, 0},
        {"working", 4, false, 0, 0},           {"done", 2, false, 0, 400},
        {"nothing heard", 3, false, 0, 400},   {"done, just started", 2, false, 0, 90},
    };
    const int S = 3, cellW = g_pillW * S + 40, cellH = g_pillH * S + 40, cols = 2, rows = 4;
    int W = cellW * cols, H = cellH * rows;
    std::vector<unsigned char> img((size_t)W * H * 3, 0);
    DWORD now = 100000;
    for (int i = 0; i < 8; i++) {
        const Scene& sc = scenes[i];
        for (int k = 0; k < 24; k++) {
            float v = 0;
            if (sc.hist == 1) v = 0.15f + 0.8f * fabsf((float)sin(k * 0.55 + 1.0)) * (1.0f - k / 40.0f);
            if (sc.hist == 2) v = 0.12f + 0.25f * fabsf((float)sin(k * 0.8));
            g_levelHist[k] = v;
        }
        g_stateStart = now - sc.age;
        PaintPillFrame(sc.state, now, sc.meeting);
        int ox = (i % cols) * cellW + 20, oy = (i / cols) * cellH + 20;
        for (int y = 0; y < g_pillH * S; y++)
            for (int x = 0; x < g_pillW * S; x++) {
                // bilinear sample of the premultiplied pill, then composite over a dark title bar colour
                float fx = (x + 0.5f) / S - 0.5f, fy = (y + 0.5f) / S - 0.5f;
                int x0 = std::max(0, std::min(g_pillW - 1, (int)floorf(fx))), y0 = std::max(0, std::min(g_pillH - 1, (int)floorf(fy)));
                int x1 = std::min(g_pillW - 1, x0 + 1), y1 = std::min(g_pillH - 1, y0 + 1);
                float tx = std::max(0.0f, std::min(1.0f, fx - x0)), ty = std::max(0.0f, std::min(1.0f, fy - y0));
                float ch[4] = {0, 0, 0, 0};
                for (int c = 0; c < 4; c++) {
                    int sh = c * 8;
                    float a = (float)((g_pillBits[y0 * g_pillW + x0] >> sh) & 255), b = (float)((g_pillBits[y0 * g_pillW + x1] >> sh) & 255);
                    float d = (float)((g_pillBits[y1 * g_pillW + x0] >> sh) & 255), e = (float)((g_pillBits[y1 * g_pillW + x1] >> sh) & 255);
                    ch[c] = (a + (b - a) * tx) * (1 - ty) + (d + (e - d) * tx) * ty;
                }
                float A = ch[3];
                float bg[3] = {84, 88, 110};
                float out[3] = {ch[2] + bg[0] * (255 - A) / 255, ch[1] + bg[1] * (255 - A) / 255, ch[0] + bg[2] * (255 - A) / 255};
                size_t o = (((size_t)(oy + y)) * W + (ox + x)) * 3;
                img[o] = (unsigned char)std::min(255.0f, out[0]); img[o + 1] = (unsigned char)std::min(255.0f, out[1]);
                img[o + 2] = (unsigned char)std::min(255.0f, out[2]);
            }
        // flat background colour for the rest of this cell
    }
    // fill untouched pixels with the same bar colour
    for (size_t p = 0; p < (size_t)W * H; p++)
        if (!img[p * 3] && !img[p * 3 + 1] && !img[p * 3 + 2]) { img[p * 3] = 84; img[p * 3 + 1] = 88; img[p * 3 + 2] = 110; }
    FILE* f = nullptr;
    if (_wfopen_s(&f, outBmp.c_str(), L"wb") != 0 || !f) return 1;
    BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
    size_t rowBytes = ((size_t)W * 3 + 3) & ~3u;
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = (DWORD)(fh.bfOffBits + rowBytes * H);
    ih.biSize = sizeof(ih); ih.biWidth = W; ih.biHeight = H; ih.biPlanes = 1; ih.biBitCount = 24;
    fwrite(&fh, 1, sizeof(fh), f); fwrite(&ih, 1, sizeof(ih), f);
    std::vector<unsigned char> row(rowBytes, 0);
    for (int y = H - 1; y >= 0; y--) {
        for (int x = 0; x < W; x++) {
            size_t o = ((size_t)y * W + x) * 3;
            row[x * 3] = img[o + 2]; row[x * 3 + 1] = img[o + 1]; row[x * 3 + 2] = img[o];
        }
        fwrite(row.data(), 1, rowBytes, f);
    }
    fclose(f);
    return 0;
}

// --render-ui dir: draws every settings screen to dir\<name>.bmp. the window is created far
// outside every monitor, so nothing ever appears on the desktop
static void PumpFor(int ms) {
    MSG m{};
    ULONGLONG end = GetTickCount64() + (ULONGLONG)ms;
    while (GetTickCount64() < end) {
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        Sleep(10);
    }
}
static int RenderUiPages(const std::wstring& dir) {
    g_headless = true; g_offscreenUi = true;
    EnsureDir(dir);
    EnsureDir(g_cfg.cacheDir);
    // sample data in the cache folder, never the real files
    g_cfg.configPath = g_cfg.cacheDir + L"\\render.ini";
    g_cfg.historyPath = g_cfg.cacheDir + L"\\render-history.txt";
    g_cfg.meetingsDir = g_cfg.cacheDir + L"\\render-meetings";
    EnsureDir(g_cfg.meetingsDir);
    g_cfg.onboarded = true;
    g_cfg.labSecond = false;
    {
        FILE* f = nullptr;
        if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"wb") == 0 && f) {
            fputs("[2026-12-07 18:20:10] Can you send me the deck before the standup?\t@slack\n"
                  "[2026-12-08 09:12:41] I will look at the failing build after lunch.\t@windowsterminal\n"
                  "[2026-12-08 09:40:02] Let's move the review to Thursday morning.\t@chrome\n"
                  "[2026-12-08 10:05:17] Email john.smith@gmail.com the 25% figure, then book the room for 3 pm.\t@outlook\n"
                  "[2026-12-08 10:31:44] Okay, that works for me.\t@code\n", f);
            fclose(f);
        }
        const char* m1 = "Meeting 20261208-101500\n\n## Transcript\n[00:05] you: hello team welcome to the sprint review\n[00:12] them: thanks, let's start with the release\n"
                         "[01:40] you: the build is green and we ship on friday\n[02:30] them: i will follow up with design by thursday\n"
                         "[04:10] you: any blockers before we wrap up\n\n## Chapters\n- [00:05] Hello team welcome to the sprint review\n- [01:40] The build is green and we ship on friday\n"
                         "\n## Notes\nPossible action items (keyword match):\n- [02:30] them: i will follow up with design by thursday\n"
                         "\n## Summary\nSprint review. The release ships on Friday. Design follow-up due Thursday.\n";
        const char* m2 = "Meeting 20261207-160000\n\n## Transcript\n[00:03] you: quick sync about the launch plan\n[00:20] them: we need to finalise pricing\n\n## Notes\n";
        std::wstring p1 = g_cfg.meetingsDir + L"\\meeting-20261208-101500.md", p2 = g_cfg.meetingsDir + L"\\meeting-20261207-160000.md";
        if (_wfopen_s(&f, p1.c_str(), L"wb") == 0 && f) { fputs(m1, f); fclose(f); }
        if (_wfopen_s(&f, p2.c_str(), L"wb") == 0 && f) { fputs(m2, f); fclose(f); }
    }
    ShowMainWindow();
    if (!g_mainWnd) return 1;
    RECT wr{};
    GetWindowRect(g_mainWnd, &wr);
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    HDC scr = GetDC(nullptr);
    PumpFor(1500); // the compositor lags behind a window that was only just shown
    auto shot = [&](const wchar_t* name) {
        PumpFor(900); // the compositor needs a moment to catch up with child windows that were just shown or hidden
        for (int pass = 0; pass < 3; pass++) {
            RedrawWindow(g_mainWnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW | RDW_ERASE | RDW_FRAME);
            PumpFor(400);
        }
        HDC mem = CreateCompatibleDC(scr);
        HBITMAP bmp = CreateCompatibleBitmap(scr, w, h);
        HGDIOBJ old = SelectObject(mem, bmp);
        PrintWindow(g_mainWnd, mem, 2);
        SelectObject(mem, old);
        SaveBitmapAsBmp(bmp, dir + L"\\" + name + L".bmp");
        DeleteObject(bmp);
        DeleteDC(mem);
    };
    SwitchPage(PG_GENERAL);
    shot(L"warmup"); // the first capture of a new window is often half drawn, so it is thrown away
    DeleteFileW((dir + L"\\warmup.bmp").c_str());
    shot(L"general");
    g_scroll[PG_GENERAL] = U(640); shot(L"general-scrolled");
    g_adv[PG_GENERAL] = true; g_scroll[PG_GENERAL] = U(330); shot(L"general-advanced");
    g_adv[PG_GENERAL] = false;
    SwitchPage(PG_GENERAL);
    {   // a dropdown open over the page
        OpenPopup(RC(U(250), U(300), U(1010), U(360)), Opts({L"Auto (system default)", L"English (US)", L"English (UK)", L"Spanish", L"French", L"German"}), 1, nullptr);
        shot(L"dropdown");
        ClosePopup();
    }
    {   // keyboard focus on one row, the pointer over another
        SwitchPage(PG_GENERAL);
        PumpFor(300);
        int kf = -1, kh = -1;
        for (size_t i = 0; i < g_rows.size(); i++) {
            if (g_rows[i].title == L"Shortcut mode") kf = 1000 + (int)(i % 400) * 8;
            if (g_rows[i].title == L"Speech model") kh = 1000 + (int)(i % 400) * 8;
        }
        if (const Hit* h = HitByKey(kh)) g_mouse = {(h->r.left + h->r.right) / 2, (h->r.top + h->r.bottom) / 2};
        g_pinMouse = true;
        g_focusKey = kf;
        shot(L"focus-hover");
        g_pinMouse = false; g_focusKey = -1; g_mouse = {-1, -1};
    }
    SwitchPage(PG_OUTPUT); shot(L"output");
    g_scroll[PG_OUTPUT] = U(520); shot(L"output-try");
    SwitchPage(PG_HISTORY); g_histSel = 3; shot(L"history");
    ShowToast(L"Deleted 1 dictation", L"Undo", nullptr, nullptr); shot(L"history-toast"); g_toast.live = false;
    SwitchPage(PG_MEETINGS); g_tab[PG_MEETINGS] = 0; g_meetSel = 0; shot(L"meetings");
    g_tab[PG_MEETINGS] = 1; SwitchPage(PG_MEETINGS); shot(L"meetings-settings");
    g_tab[PG_MEETINGS] = 0;
    SwitchPage(PG_ANNOTATE); g_adv[PG_ANNOTATE] = true; shot(L"annotate");
    SwitchPage(PG_ENGINES); shot(L"engines");
    SwitchPage(PG_LABS); g_cfg.labEnter = true; shot(L"labs"); g_cfg.labEnter = false;
    SwitchPage(PG_WELCOME); shot(L"welcome");
    {   // what a new user sees before anything has been recorded
        FILE* f = nullptr;
        if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"wb") == 0 && f) fclose(f);
        SwitchPage(PG_HISTORY);
        shot(L"history-empty");
        std::wstring emptyDir = g_cfg.cacheDir + L"\\render-empty";
        EnsureDir(emptyDir);
        g_cfg.meetingsDir = emptyDir;
        g_tab[PG_MEETINGS] = 0;
        SwitchPage(PG_MEETINGS);
        shot(L"meetings-empty");
        RemoveDirectoryW(emptyDir.c_str());
    }
    ReleaseDC(nullptr, scr);
    DeleteFileW(g_cfg.historyPath.c_str());
    DestroyWindow(g_mainWnd);
    return 0;
}

// --selftest: pure checks of the text pipeline, search, parsers and file helpers.
// Never opens a window or an audio device, so it is safe to run anywhere (CI too).
static int RunSelfTest() {
    int failed = 0, total = 0;
    auto check = [&](const char* name, bool ok, const std::string& detail = "") {
        total++;
        if (!ok) failed++;
        printf("%s  %s%s%s\n", ok ? "pass" : "FAIL", name, detail.empty() ? "" : "  ", detail.c_str());
    };
    EnsureDir(g_cfg.cacheDir);
    // output pipeline, with the cfg pinned so the user's lily.ini cannot change the result
    g_cfg.spokenPunct = true; g_cfg.removeFillers = true; g_cfg.smartCaps = true;
    g_cfg.scriptCmd.clear(); g_cfg.grammar = "basic";
    auto pipe = [&](const wchar_t* in) { return Narrow(ApplyPipeline(in)); };
    check("pipeline spoken punctuation", pipe(L"hello world comma this is a test period") == "Hello world, this is a test.",
          pipe(L"hello world comma this is a test period"));
    check("pipeline filler removal", pipe(L"um i think uh we should go") == "I think we should go",
          pipe(L"um i think uh we should go"));
    check("pipeline new line", pipe(L"one new line two") == "One\nTwo", pipe(L"one new line two"));
    check("pipeline word boundary", pipe(L"it runs periodically period") == "It runs periodically.",
          pipe(L"it runs periodically period"));
    g_cfg.grammar = "raw";
    check("grammar raw leaves words alone", pipe(L"hello period") == "hello period", pipe(L"hello period"));
    g_cfg.grammar = "polished";
    check("grammar polished", pipe(L"the the cat you know sat") == "The cat sat.", pipe(L"the the cat you know sat"));
    g_cfg.grammar = "basic";
    // clock and segment parsing
    check("clock mm:ss", Narrow(FormatClock(65)) == "01:05");
    check("clock h:mm:ss", Narrow(FormatClock(3725)) == "1:02:05");
    double t = 0; std::wstring txt;
    check("parse segment line", ParseSegLine(L"[01:05] hello there", t, txt) && t == 65 && txt == L"hello there");
    check("parse rejects plain text", !ParseSegLine(L"hello there", t, txt));
    // meeting markdown merge
    {
        std::wstring md = BuildMeetingMarkdown(L"x", L"[00:05] hello there\n[00:20] i will send the notes by friday",
                                               L"[00:12] sounds good");
        size_t a = md.find(L"hello there"), b = md.find(L"sounds good"), c = md.find(L"send the notes");
        check("meeting merge order", a != std::wstring::npos && a < b && b < c);
        check("meeting speaker labels", md.find(L"you: hello there") != std::wstring::npos &&
                                        md.find(L"them: sounds good") != std::wstring::npos);
        check("meeting action items", md.find(L"Possible action items") != std::wstring::npos);
    }
    // history pruning against a temp file
    {
        std::wstring saved = g_cfg.historyPath;
        g_cfg.historyPath = g_cfg.cacheDir + L"\\selftest-history.txt";
        FILE* f = nullptr;
        if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"wb") == 0 && f) {
            fputs("[2020-01-01 10:00:00] old one\n[2999-01-01 10:00:00] far future\nno stamp line\n", f);
            fclose(f);
        }
        int dropped = PruneHistory(30);
        std::wstring after = ReadTextFileUtf8(g_cfg.historyPath);
        check("history prune drops old keeps new", dropped == 1 && after.find(L"old one") == std::wstring::npos &&
                                                   after.find(L"far future") != std::wstring::npos &&
                                                   after.find(L"no stamp line") != std::wstring::npos);
        DeleteFileW(g_cfg.historyPath.c_str());
        g_cfg.historyPath = saved;
    }
    // search
    {
        std::vector<TranscriptEntry> es(3);
        es[0].id = "a"; es[0].text = "we shipped the launch plan on friday"; es[0].title = "launch";
        es[1].id = "b"; es[1].text = "grocery list eggs milk bread"; es[1].title = "groceries";
        es[2].id = "c"; es[2].text = "running late for the standup"; es[2].title = "late";
        auto hits = SearchEntries(es, "launch", 5);
        check("search ranks match first", !hits.empty() && hits[0].second.id == "a");
        auto stem = SearchEntries(es, "run", 5);
        check("search stems running to run", !stem.empty() && stem[0].second.id == "c");
        auto pre = SearchEntries(es, "ship", 5);
        check("search prefix match", !pre.empty() && pre[0].second.id == "a");
        check("search no match is empty", SearchEntries(es, "zebra", 5).empty());
    }
    // json helpers
    {
        std::string out;
        check("json unicode escape", JsonExtractString("{\"q\":\"caf\\u00e9 \\\"x\\\"\"}", "q", out) && out == "caf\xC3\xA9 \"x\"", out);
        check("json quote", JsonQuote("a\"b\n") == "\"a\\\"b\\n\"");
        check("json int", JsonExtractInt("{\"limit\": 7}", "limit", 1) == 7);
    }
    // speech detection on a synthetic signal: 2s quiet, 1s tone, 2s quiet, 1s tone
    {
        std::vector<float> s;
        auto tone = [&](double sec) { for (int i = 0; i < (int)(sec * 16000); i++) s.push_back((float)(0.3 * sin(i * 2.0 * 3.14159265 * 220.0 / 16000.0))); };
        auto quiet = [&](double sec) { for (int i = 0; i < (int)(sec * 16000); i++) s.push_back((float)(0.0005 * ((i * 7919) % 200 - 100) / 100.0)); };
        quiet(2); tone(1); quiet(2); tone(1);
        auto r = DetectSpeech(s);
        bool ok = r.size() == 2 && fabs(r[0].first / 16000.0 - 2.0) < 0.4 && fabs(r[1].first / 16000.0 - 5.0) < 0.4;
        check("speech detection finds two segments", ok, "found " + std::to_string(r.size()));
    }
    // wav round trip and model folder detection use the cache folder, removed afterwards
    EnsureDir(g_cfg.cacheDir);
    {
        std::wstring wp = g_cfg.cacheDir + L"\\selftest.wav";
        std::vector<float> s(16000, 0.25f), back;
        bool w = WriteWav16k(wp, s), r = ReadWav16k(wp, back);
        check("wav write and read", w && r && back.size() == s.size() && fabs(back[100] - 0.25f) < 0.001f);
        DeleteFileW(wp.c_str());
    }
    {
        std::wstring dir = g_cfg.cacheDir + L"\\selftest-model";
        EnsureDir(dir);
        auto touch = [&](const wchar_t* n) { FILE* f = nullptr; if (_wfopen_s(&f, (dir + L"\\" + n).c_str(), L"wb") == 0 && f) fclose(f); };
        touch(L"x-encoder.onnx"); touch(L"x-encoder.int8.onnx"); touch(L"x-decoder.int8.onnx"); touch(L"x-tokens.txt");
        ModelFiles mf = FindModelFiles(dir);
        check("model folder whisper layout", mf.ok && !mf.transducer && mf.encoder.find(L"int8") != std::wstring::npos);
        touch(L"joiner.int8.onnx");
        check("model folder transducer layout", FindModelFiles(dir).transducer);
        for (auto* n : {L"x-encoder.onnx", L"x-encoder.int8.onnx", L"x-decoder.int8.onnx", L"x-tokens.txt", L"joiner.int8.onnx"})
            DeleteFileW((dir + L"\\" + n).c_str());
        RemoveDirectoryW(dir.c_str());
    }
    // spoken numbers, emails, links and self corrections
    {
        auto S = [](const std::wstring& s) { return Narrow(s); };
        check("numbers join tens and units", S(ts::SpokenNumbers(L"i have twenty five apples")) == "i have 25 apples", S(ts::SpokenNumbers(L"i have twenty five apples")));
        check("numbers keep small words", S(ts::SpokenNumbers(L"one of the five dogs")) == "one of the five dogs");
        check("numbers percent", S(ts::SpokenNumbers(L"it grew twenty five percent")) == "it grew 25%");
        check("numbers hundreds", S(ts::SpokenNumbers(L"two hundred and fifty people")) == "250 people", S(ts::SpokenNumbers(L"two hundred and fifty people")));
        check("numbers thousands", S(ts::SpokenNumbers(L"three thousand four hundred")) == "3400", S(ts::SpokenNumbers(L"three thousand four hundred")));
        check("numbers decimals", S(ts::SpokenNumbers(L"pi is three point one four")) == "pi is 3.14", S(ts::SpokenNumbers(L"pi is three point one four")));
        check("numbers years", S(ts::SpokenNumbers(L"in twenty twenty six we ship")) == "in 2026 we ship", S(ts::SpokenNumbers(L"in twenty twenty six we ship")));
        check("numbers keep punctuation", S(ts::SpokenNumbers(L"call me at fifty.")) == "call me at 50.");
        check("email from spoken words", S(ts::SpokenEmailsLinks(L"write to john dot smith at gmail dot com now")) == "write to john.smith@gmail.com now",
              S(ts::SpokenEmailsLinks(L"write to john dot smith at gmail dot com now")));
        check("plain 'at' is left alone", S(ts::SpokenEmailsLinks(L"meet me at noon")) == "meet me at noon");
        check("link with a path", S(ts::SpokenEmailsLinks(L"see github dot com slash cintu07 slash lily")) == "see github.com/cintu07/lily",
              S(ts::SpokenEmailsLinks(L"see github dot com slash cintu07 slash lily")));
        check("link with a scheme", S(ts::SpokenEmailsLinks(L"open https colon slash slash example dot org")) == "open https://example.org",
              S(ts::SpokenEmailsLinks(L"open https colon slash slash example dot org")));
        check("correction swaps the last word", S(ts::FixCorrections(L"meet at three no wait four")) == "meet at four");
        check("correction stops at a conjunction", S(ts::FixCorrections(L"meet at three no wait four and bring snacks")) == "meet at four and bring snacks",
              S(ts::FixCorrections(L"meet at three no wait four and bring snacks")));
        check("correction swaps a short phrase", S(ts::FixCorrections(L"send it to john no wait to mary")) == "send it to mary", S(ts::FixCorrections(L"send it to john no wait to mary")));
        check("scratch that drops the clause", S(ts::FixCorrections(L"good morning. send it now scratch that")) == "good morning.", S(ts::FixCorrections(L"good morning. send it now scratch that")));
        check("repeated words collapse", S(ts::FixCorrections(L"the the cat sat")) == "the cat sat");
        check("deliberate repeats stay", S(ts::FixCorrections(L"it is very very big")) == "it is very very big");
        g_cfg.fixCorrections = true; g_cfg.spokenNumbers = true; g_cfg.grammar = "basic"; g_cfg.scriptCmd.clear();
        check("pipeline runs the new steps in order", Narrow(ApplyPipeline(L"um meet at three no wait four and bring twenty five percent more", false)) == "Meet at four and bring 25% more",
              Narrow(ApplyPipeline(L"um meet at three no wait four and bring twenty five percent more", false)));
    }
    // the shortcut state machines
    {
        KeyFsm k;
        DWORD t0 = 1000;
        check("hold: down starts, up finishes", FsmKey(k, 0, true, t0, false, false) == FA_START && FsmKey(k, 0, false, t0 + 500, true, false) == FA_FINISH);
        KeyFsm k2;
        check("tap: press starts", FsmKey(k2, 1, true, t0, false, false) == FA_START);
        check("tap: release does nothing", FsmKey(k2, 1, false, t0 + 80, true, false) == FA_NONE);
        check("tap: second press finishes", FsmKey(k2, 1, true, t0 + 900, true, false) == FA_FINISH);
        KeyFsm k3;
        check("double: first press starts", FsmKey(k3, 2, true, t0, false, false) == FA_START);
        check("double: a quick tap keeps listening", FsmKey(k3, 2, false, t0 + 90, true, false) == FA_NONE && FsmTick(k3, 2, t0 + 200) == FA_NONE);
        check("double: second tap locks it on", FsmKey(k3, 2, true, t0 + 250, true, false) == FA_NONE && k3.latched);
        check("double: release keeps it on", FsmKey(k3, 2, false, t0 + 330, true, false) == FA_NONE);
        check("double: another tap finishes", FsmKey(k3, 2, true, t0 + 3000, true, false) == FA_FINISH);
        KeyFsm k4;
        FsmKey(k4, 2, true, t0, false, false);
        check("double: a long hold finishes on release", FsmKey(k4, 2, false, t0 + 700, true, false) == FA_FINISH);
        KeyFsm k5;
        FsmKey(k5, 2, true, t0, false, false);
        FsmKey(k5, 2, false, t0 + 90, true, false);
        check("double: a lone tap is cancelled", FsmTick(k5, 2, t0 + 700) == FA_CANCEL);
        KeyFsm k6;
        check("key repeat is ignored", FsmKey(k6, 0, true, t0, false, false) == FA_START && FsmKey(k6, 0, true, t0 + 30, true, false) == FA_NONE);
    }
    // history lines, key names, chapters, summaries
    {
        HistEntry e = ParseHistLine(L"[2026-12-08 10:05:17] hello\\nworld\t@code");
        check("history line parses text, app and time", e.text == L"hello\nworld" && e.app == L"code" && e.ts == L"2026-12-08 10:05:17" && e.when > 0);
        HistEntry old = ParseHistLine(L"[2026-12-08 10:05:17] plain old line");
        check("old history lines still parse", old.text == L"plain old line" && old.app.empty());
        check("time ago text", AgoText(1000, 1000 + 3 * 3600) == L"3h ago" && AgoText(1000, 1010) == L"just now" && AgoText(1000, 1000 + 86400 * 2) == L"2d ago");
        check("key tokens round trip", ParseHotkey(Narrow(VkToken(VK_RCONTROL))) == VK_RCONTROL && ParseHotkey("LALT") == VK_LMENU && ParseHotkey("F9") == VK_F9 &&
                                       ParseHotkey(Narrow(VkToken('V'))) == 'V');
        check("key labels read well", VkLabel(VK_LMENU) == L"Left Alt" && VkLabel(VK_F9) == L"F9" && VkLabel('M') == L"M");
        g_cfg.liveChapters = true; g_cfg.speakerNames = true;
        std::wstring md = BuildMeetingMarkdown(L"x", L"[00:05] hello team welcome\n[02:00] now the budget", L"[00:20] thanks");
        std::wstring ch = ExtractSection(md, L"Chapters");
        check("chapters split at a long pause", ch.find(L"- [00:05] Hello team welcome") != std::wstring::npos && ch.find(L"- [02:00] Now the budget") != std::wstring::npos &&
                                                ch.find(L"[00:20]") == std::wstring::npos);
        check("meeting slug from the first words", Narrow(MeetingSlug(md)).rfind("hello-team-welcome", 0) == 0, Narrow(MeetingSlug(md)));
        std::wstring withSum = ReplaceSection(md, L"Summary", L"Short.");
        check("summary section is added and replaced", ExtractSection(withSum, L"Summary") == L"Short." && ExtractSection(ReplaceSection(withSum, L"Summary", L"Longer."), L"Summary") == L"Longer.");
        g_cfg.speakerNames = false;
        check("speaker names can be left out", BuildMeetingMarkdown(L"x", L"[00:05] hi there", L"").find(L"you:") == std::wstring::npos);
        g_cfg.speakerNames = true;
    }
    // sound cues, device and terminal detection, retention
    {
        std::string savedMode = g_cfg.soundMode;
        int savedVol = g_cfg.soundVolume;
        g_cfg.soundMode = "chime"; g_cfg.soundVolume = 50; g_cueSig.clear();
        BuildCues();
        bool wavOk = true;
        for (int k = 0; k < 3; k++) wavOk = wavOk && g_cue[k].size() > 400 && memcmp(g_cue[k].data(), "RIFF", 4) == 0 && memcmp(g_cue[k].data() + 8, "WAVE", 4) == 0;
        check("chime cues are valid wav data", wavOk);
        size_t chimeStart = g_cue[0].size();
        g_cfg.soundMode = "click"; g_cueSig.clear();
        BuildCues();
        check("click cues are shorter than chimes", g_cue[0].size() < chimeStart);
        int16_t peak = 0;
        for (size_t i = 44; i + 1 < g_cue[0].size(); i += 2) { int16_t s; memcpy(&s, &g_cue[0][i], 2); peak = std::max<int16_t>(peak, (int16_t)abs(s)); }
        check("cues never go past half scale", peak > 0 && peak <= 16384, std::to_string(peak));
        g_cfg.soundMode = savedMode; g_cfg.soundVolume = savedVol; g_cueSig.clear();
        check("headsets are recognised by name", IsBluetoothName(L"Headset (Galaxy Buds2 Hands-Free AG Audio)") && IsBluetoothName(L"AirPods Pro") &&
                                                  !IsBluetoothName(L"Microphone Array (Realtek(R) Audio)"));
        check("terminals are recognised by exe", IsTerminalExe(L"windowsterminal.exe") && IsTerminalExe(L"pwsh.exe") && !IsTerminalExe(L"chrome.exe"));
        // retention: one file older than the window is deleted, a fresh one and a stranger stay
        std::wstring dir = g_cfg.cacheDir + L"\\selftest-prune";
        EnsureDir(dir);
        auto touch = [&](const wchar_t* n) { FILE* f = nullptr; if (_wfopen_s(&f, (dir + L"\\" + n).c_str(), L"wb") == 0 && f) { fputs("x", f); fclose(f); } };
        touch(L"meeting-old.md"); touch(L"meeting-new.md"); touch(L"notes-old.txt");
        FILETIME ft{};
        SYSTEMTIME st{};
        GetSystemTime(&st);
        SystemTimeToFileTime(&st, &ft);
        ULARGE_INTEGER u;
        u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
        u.QuadPart -= 100ULL * 86400ULL * 10000000ULL;
        FILETIME old{};
        old.dwLowDateTime = u.LowPart; old.dwHighDateTime = u.HighPart;
        for (const wchar_t* n : {L"meeting-old.md", L"notes-old.txt"}) {
            HANDLE h = CreateFileW((dir + L"\\" + n).c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) { SetFileTime(h, nullptr, nullptr, &old); CloseHandle(h); }
        }
        int removed = PruneFiles(dir, L"meeting-*", 30);
        check("retention deletes only old matching files", removed == 1 && !FileHasPath(dir + L"\\meeting-old.md") && FileHasPath(dir + L"\\meeting-new.md") &&
                                                           FileHasPath(dir + L"\\notes-old.txt"));
        check("a zero day window keeps everything", PruneFiles(dir, L"meeting-*", 0) == 0);
        for (const wchar_t* n : {L"meeting-new.md", L"notes-old.txt"}) DeleteFileW((dir + L"\\" + n).c_str());
        RemoveDirectoryW(dir.c_str());
    }
    printf("\n%d of %d passed\n", total - failed, total);
    return failed ? 1 : 0;
}

// mingw's windows-subsystem CRT wants a WinMain symbol; forward to wWinMain.
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR lpCmdLine, int);
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmdLine, int nShow) {
    std::wstring cmd;
    if (lpCmdLine) {
        int n = MultiByteToWideChar(CP_ACP, 0, lpCmdLine, -1, nullptr, 0);
        if (n > 0) { cmd.resize((size_t)n - 1); MultiByteToWideChar(CP_ACP, 0, lpCmdLine, -1, cmd.data(), n); }
    }
    return wWinMain(hInst, hPrev, cmd.data(), nShow);
}
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR lpCmdLine, int) {
    g_hInst = hInst;
    {   // per monitor dpi awareness, so text and shapes are drawn at the real pixel size instead of being stretched
        typedef BOOL (WINAPI *DpiFn)(HANDLE);
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        DpiFn setDpi = u32 ? (DpiFn)GetProcAddress(u32, "SetProcessDpiAwarenessContext") : nullptr;
        if (setDpi) setDpi((HANDLE)-4);
        typedef UINT (WINAPI *SysDpiFn)();
        SysDpiFn sysDpi = u32 ? (SysDpiFn)GetProcAddress(u32, "GetDpiForSystem") : nullptr;
        SetPillScale(sysDpi ? sysDpi() / 96.0f : 1.0f);
    }
    LoadConfig();

    bool checkMode = false;
    bool mcpMode = false;
    bool selfTest = false;
    std::wstring renderPillPath, renderUiDir;
    bool meetingTest = false;
    int meetingSeconds = 10;
    bool annotTest = false;
    bool uiTest = false;
    int uiHold = 0; // --ui-hold=N keeps the real window alive offscreen for N seconds, for tools that inspect it
    bool demoUi = false;
    bool demoDone = false;
    int testSeconds = 0;
    if (lpCmdLine) {
        std::wstring cmd = lpCmdLine;
        if (cmd.find(L"--check") != std::wstring::npos) checkMode = true;
        if (cmd.find(L"--mcp") != std::wstring::npos || TrimW(cmd) == L"mcp") mcpMode = true;
        if (cmd.find(L"--segments") != std::wstring::npos) g_segmentOutput = true;
        if (cmd.find(L"--selftest") != std::wstring::npos) selfTest = true;
        {
            size_t ru = cmd.find(L"--render-ui");
            if (ru != std::wstring::npos) {
                std::wstring rest = TrimW(cmd.substr(ru + wcslen(L"--render-ui")));
                if (!rest.empty() && rest.front() == L'"') rest = rest.substr(1, rest.find(L'"', 1) - 1);
                else rest = rest.substr(0, rest.find_first_of(L" \t"));
                renderUiDir = rest;
            }
            size_t rp = cmd.find(L"--render-pill");
            if (rp != std::wstring::npos) {
                std::wstring rest = TrimW(cmd.substr(rp + wcslen(L"--render-pill")));
                if (!rest.empty() && rest.front() == L'"') rest = rest.substr(1, rest.find(L'"', 1) - 1);
                else rest = rest.substr(0, rest.find_first_of(L" \t"));
                renderPillPath = rest;
            }
        }
        {
            size_t mp = cmd.find(L"--meeting-record");
            if (mp != std::wstring::npos) {
                meetingTest = true;
                int v = _wtoi(cmd.c_str() + mp + wcslen(L"--meeting-record"));
                if (v > 0) meetingSeconds = v;
            }
            if (cmd.find(L"--annotate-test") != std::wstring::npos) annotTest = true;
            if (meetingTest || annotTest) g_headless = true;
            if (cmd.find(L"--ui-test") != std::wstring::npos) { uiTest = true; g_headless = true; }
            {
                size_t uh = cmd.find(L"--ui-hold=");
                if (uh != std::wstring::npos) { uiHold = std::max(1, _wtoi(cmd.c_str() + uh + 10)); g_headless = true; }
            }
            if (cmd.find(L"--demo-ui") != std::wstring::npos) demoUi = true;
            if (cmd.find(L"--demo-done") != std::wstring::npos) demoDone = true;
        }
        size_t tp = cmd.find(L"--test");
        if (tp != std::wstring::npos && cmd.find(L"--transcribe") == std::wstring::npos) {
            g_testMode = true; testSeconds = 20;
            std::wstring rest = cmd.substr(tp + 6);
            int v = _wtoi(rest.c_str());
            if (v > 0) testSeconds = v;
        }
        size_t trn = cmd.find(L"--transcribe-neural");
        if (trn != std::wstring::npos) {
            std::wstring rest = TrimW(cmd.substr(trn + wcslen(L"--transcribe-neural")));
            if (!rest.empty()) {
                g_transcribeMode = true;
                g_cfg.neuralEngine = true;
                if (rest.front() == L'"') {
                    size_t close = rest.find(L'"', 1);
                    g_transcribePath = rest.substr(1, close == std::wstring::npos ? std::wstring::npos : close - 1);
                } else {
                    size_t sp = rest.find_first_of(L" \t");
                    g_transcribePath = rest.substr(0, sp);
                }
            }
        }
        size_t tr = trn == std::wstring::npos ? cmd.find(L"--transcribe") : std::wstring::npos;
        if (tr != std::wstring::npos) {
            std::wstring rest = TrimW(cmd.substr(tr + wcslen(L"--transcribe")));
            if (!rest.empty()) {
                g_transcribeMode = true;
                if (rest.front() == L'"') {
                    size_t close = rest.find(L'"', 1);
                    g_transcribePath = rest.substr(1, close == std::wstring::npos ? std::wstring::npos : close - 1);
                } else {
                    size_t sp = rest.find_first_of(L" \t");
                    g_transcribePath = rest.substr(0, sp);
                }
            }
        }
    }
    if (lpCmdLine) {
        std::wstring c2 = lpCmdLine;
        if (c2.find(L"--theme-light") != std::wstring::npos) g_cfg.theme = "light";
        if (c2.find(L"--theme-dark") != std::wstring::npos) g_cfg.theme = "dark";
        size_t us = c2.find(L"--ui-scale=");
        if (us != std::wstring::npos) { g_forceUi = (float)_wtof(c2.c_str() + us + 11); if (g_forceUi < 1.0f || g_forceUi > 3.2f) g_forceUi = 0; }
    }
    InitPalette(g_cfg.theme);
    if (checkMode || g_testMode || g_transcribeMode || meetingTest || annotTest || uiTest || selfTest) {
        // Keep an inherited stdout (terminal / pipe / file). Only attach to the
        // parent console when we were launched with no valid std handle.
        HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!hOut || hOut == INVALID_HANDLE_VALUE) {
            AttachConsole(ATTACH_PARENT_PROCESS);
            FILE* dummy = nullptr;
            freopen_s(&dummy, "CONOUT$", "w", stdout);
        }
    }

    if (selfTest) return RunSelfTest();
    if (!renderPillPath.empty()) return RenderPillSheet(renderPillPath);
    if (!renderUiDir.empty()) {
        if (!RegisterClasses()) return 1;
        return RenderUiPages(renderUiDir);
    }

    if (!g_transcribeMode && !checkMode && !uiTest && !meetingTest && !annotTest && !mcpMode && g_cfg.historyDays > 0) {
        int dropped = PruneHistory(g_cfg.historyDays);
        if (dropped) { char b[64]; _snprintf_s(b, sizeof(b), _TRUNCATE, "pruned %d old history lines", dropped); Log(b); }
    }

    if (mcpMode) {
        RunMcpServer();
        return 0;
    }

    if (!RegisterClasses()) return 1;
    g_hwnd = CreateWindowExW(0, kMainClass, kAppName, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, nullptr);
    if (!g_hwnd) return 1;
    g_overlay = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT,
                                kOverClass, L"", WS_POPUP, 0, 0, g_pillW, g_pillH, nullptr, nullptr, hInst, nullptr);

    bool sapiFailed = false;
    if (!uiTest && !uiHold && !(g_transcribeMode && g_cfg.neuralEngine)) sapiFailed = !InitSapi();
    if (sapiFailed) {
        if (checkMode || g_testMode || g_transcribeMode || meetingTest || annotTest || uiTest) { printf("SAPI init FAILED - see lily.log\n"); return 2; }
        MessageBoxW(g_hwnd, L"lily could not start the Windows speech recognizer.\n"
                            L"Check that a speech language pack and a microphone are installed.\n"
                            L"Details were written to lily.log.",
                    kAppName, MB_OK | MB_ICONERROR);
        ReleaseSapi(); CoUninitialize();
        return 1;
    }
    wchar_t vbuf[256];
    _snwprintf_s(vbuf, 256, _TRUNCATE, L"lily %s starting (recognizer: %s)", kVersion,
                 g_recognizerId.empty() ? L"(default)" : g_recognizerId.c_str());
    Log(Narrow(vbuf).c_str());
    g_lastDictation = LastDictationFromHistory(); // for Ctrl+Alt+V and the tray actions

    if (checkMode) {
        printf("lily %s --check\n", Narrow(kVersion).c_str());
        printf("recognizer: %s\n", Narrow(g_recognizerId).c_str());
        // default audio input token id via the token category object
        ISpObjectTokenCategory* cat = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL,
                                      IID_ISpObjectTokenCategory, (void**)&cat);
        if (SUCCEEDED(hr) && cat) {
            hr = cat->SetId(SPCAT_AUDIOIN, FALSE);
            LPWSTR id = nullptr;
            if (SUCCEEDED(hr)) hr = cat->GetDefaultTokenId(&id);
            if (SUCCEEDED(hr) && id) {
                printf("audio input: %s\n", Narrow(id).c_str());
                CoTaskMemFree(id);
            } else printf("audio input: NO DEFAULT TOKEN (0x%08lX) - plug in a mic\n", (unsigned long)hr);
            cat->Release();
        } else printf("audio input: category create failed (0x%08lX)\n", (unsigned long)hr);
        printf("hotkey vk=%d restore_clipboard=%d\n", g_cfg.hotkeyVk, (int)g_cfg.restoreClip);
        {
            std::wstring dll = g_cfg.exeDir + L"\\sherpa\\sherpa-onnx-c-api.dll";
            ModelFiles mf = FindModelFiles(g_cfg.neuralModelDir);
            printf("engine=%s neural_dll=%d neural_model=%d kind=%s (dir: %s)\n",
                   g_cfg.neuralEngine ? "neural" : "sapi",
                   FileExistsW(dll) ? 1 : 0, mf.ok ? 1 : 0,
                   mf.transducer ? "transducer" : "whisper",
                   Narrow(g_cfg.neuralModelDir).c_str());
        }
        ReleaseSapi(); CoUninitialize();
        return 0;
    }

    if (demoDone) {
        ShowOverlayState(2, 0);
        MSG mm{};
        ULONGLONG endAt = GetTickCount64() + 2500;
        while (GetTickCount64() < endAt) {
            while (PeekMessageW(&mm, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&mm); DispatchMessageW(&mm);
            }
            Sleep(10);
        }
        ReleaseSapi(); CoUninitialize();
        return 0;
    }

    if (uiHold) {
        g_offscreenUi = true;
        EnsureDir(g_cfg.cacheDir);
        g_cfg.configPath = g_cfg.cacheDir + L"\\uihold.ini";
        g_cfg.historyPath = g_cfg.cacheDir + L"\\uihold-history.txt";
        g_cfg.meetingsDir = g_cfg.cacheDir + L"\\uihold-meetings";
        EnsureDir(g_cfg.meetingsDir);
        g_cfg.onboarded = true;
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"wb") == 0 && f) {
                fputs("[2026-12-08 09:00:00] first one\t@slack\n[2026-12-08 09:10:00] second one\t@chrome\n", f);
                fclose(f);
            }
        }
        ShowMainWindow();
        PumpFor(uiHold * 1000);
        if (g_mainWnd) DestroyWindow(g_mainWnd);
        DeleteFileW(g_cfg.historyPath.c_str());
        DeleteFileW(g_cfg.configPath.c_str());
        return 0;
    }
    if (uiTest) {
        // drives the real window with synthetic mouse and keyboard input. settings go to a scratch ini, never the real one
        g_offscreenUi = true;
        EnsureDir(g_cfg.cacheDir);
        g_cfg.configPath = g_cfg.cacheDir + L"\\uitest.ini";
        g_cfg.historyPath = g_cfg.cacheDir + L"\\uitest-history.txt";
        g_cfg.meetingsDir = g_cfg.cacheDir + L"\\uitest-meetings";
        EnsureDir(g_cfg.meetingsDir);
        g_cfg.onboarded = true;
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"wb") == 0 && f) {
                fputs("[2026-12-08 09:00:00] first one\t@code\n[2026-12-08 09:10:00] second one\t@chrome\n[2026-12-08 09:20:00] third one\n", f);
                fclose(f);
            }
        }
        int failed = 0, total = 0;
        auto check = [&](const char* name, bool ok) { total++; if (!ok) failed++; printf("%s  %s\n", ok ? "pass" : "FAIL", name); fflush(stdout); };
        ShowMainWindow();
        PumpFor(400);
        auto keyOfRow = [&](const wchar_t* title) {
            for (size_t i = 0; i < g_rows.size(); i++) if (g_rows[i].title == title) return 1000 + (int)(i % 400) * 8;
            return -1;
        };
        auto click = [&](int key) {
            PumpFor(120);
            const Hit* h = HitByKey(key);
            if (!h) return false;
            LPARAM lp = MAKELPARAM((h->r.left + h->r.right) / 2, (h->r.top + h->r.bottom) / 2);
            SendMessageW(g_mainWnd, WM_MOUSEMOVE, 0, lp);
            SendMessageW(g_mainWnd, WM_LBUTTONDOWN, MK_LBUTTON, lp);
            SendMessageW(g_mainWnd, WM_LBUTTONUP, 0, lp);
            PumpFor(120);
            return true;
        };
        check("window paints and registers hit areas", g_hits.size() > 10);
        check("nav click opens Output", click(101) && g_uiPage == PG_OUTPUT);
        {
            bool before = g_cfg.removeFillers;
            int k = keyOfRow(L"Remove filler words");
            check("toggle row flips the setting", k >= 0 && click(k) && g_cfg.removeFillers == !before);
            check("the change was saved to the ini", ReadTextFileUtf8(g_cfg.configPath).find(before ? L"remove_fillers=0" : L"remove_fillers=1") != std::wstring::npos);
        }
        SetWindowTextW(EditOf(IDC_ED_TRY), L"twenty five percent of john dot smith at gmail dot com");
        PumpFor(200);
        check("try box runs the pipeline live", g_tryResult.find(L"25%") != std::wstring::npos && g_tryResult.find(L"john.smith@gmail.com") != std::wstring::npos);
        SetWindowTextW(EditOf(IDC_ED_SCRIPT), L"python polish.py");
        PumpFor(100);
        check("script edit writes the setting", g_cfg.scriptCmd == L"python polish.py");
        g_cfg.scriptCmd.clear();
        SetWindowTextW(EditOf(IDC_ED_SCRIPT), L"");
        check("nav click opens General", click(100) && g_uiPage == PG_GENERAL);
        {
            int k = keyOfRow(L"Language");
            check("choice row opens a dropdown", k >= 0 && click(k) && g_pop.open);
            check("picking an option applies it", click(9100 + 3) && !g_pop.open && g_cfg.language == "es-ES");
        }
        {
            int k = keyOfRow(L"Shortcut");
            check("keycap row starts a capture", k >= 0 && click(k) && g_capTarget == 1 && g_capture == 1);
            SendMessageW(g_mainWnd, WM_CAPTURE_KEY, VK_F8, 0);
            PumpFor(100);
            check("captured key becomes the shortcut", g_cfg.hotkeyVk == VK_F8 && g_capture == 0);
            check("the shortcut is saved as a readable token", ReadTextFileUtf8(g_cfg.configPath).find(L"hotkey=F8") != std::wstring::npos);
            click(k);
            SendMessageW(g_mainWnd, WM_CAPTURE_KEY, VK_RMENU, 0);
            check("a modifier key can be the shortcut", g_cfg.hotkeyVk == VK_RMENU && ParseHotkey(Narrow(VkToken(g_cfg.hotkeyVk))) == VK_RMENU);
            g_cfg.hotkeyVk = VK_F9;
        }
        {
            int k = keyOfRow(L"Paste last dictation");
            g_scroll[PG_GENERAL] = U(700); // bring the row into view, only visible rows have hit areas
            PumpFor(200);
            click(k);
            SendMessageW(g_mainWnd, WM_CAPTURE_KEY, VK_F5, 0);
            check("chords refuse keys that are not a letter or digit", g_cfg.pasteLastKey == 'V' && g_toast.live);
            g_toast.live = false;
        }
        {   // tab has to reach rows that start out below the fold, and bring them into view
            SwitchPage(PG_OUTPUT);
            PumpFor(200);
            int target = keyOfRow(L"Dictate without processing");
            bool reached = false;
            std::string visited;
            for (int i = 0; i < 80 && !reached; i++) {
                HWND f = GetFocus(); // an edit box that has focus gets the key and hands it back, like in real use
                SendMessageW((f && f != g_mainWnd && IsChild(g_mainWnd, f)) ? f : g_mainWnd, WM_KEYDOWN, VK_TAB, 0);
                PumpFor(60);
                reached = g_focusKey == target;
                visited += std::to_string(g_focusKey) + " ";
            }
            if (!reached) printf("      target %d, visited %s\n", target, visited.c_str());
            PumpFor(200);
            check("tab reaches a row below the fold", reached);
            const Hit* hh = HitByKey(target);
            check("and scrolls it into view", hh && !hh->hidden && g_scroll[PG_OUTPUT] > 0);
            g_focusKey = -1;
            SwitchPage(PG_GENERAL);
            PumpFor(100);
        }
        check("nav click opens History", click(102) && g_uiPage == PG_HISTORY);
        check("history lists newest first", g_hist.size() == 3 && g_hist[0].text == L"third one" && g_hist[1].app == L"chrome");
        check("history rows select", click(2000 + 1) && g_histSel == 1);
        check("delete removes the entry and offers undo", click(2900) && g_hist.size() == 2 && g_toast.live);
        check("undo brings it back in place", click(9500) && g_hist.size() == 3 && g_hist[1].text == L"second one");
        SetWindowTextW(EditOf(IDC_ED_HIST), L"third");
        PumpFor(150);
        check("search filters the list", g_hist.size() == 1);
        SetWindowTextW(EditOf(IDC_ED_HIST), L"");
        PumpFor(100);
        check("nav click opens Meetings", click(103) && g_uiPage == PG_MEETINGS);
        check("settings tab shows meeting settings", click(4211) && g_tab[PG_MEETINGS] == 1 && keyOfRow(L"Speaker names") >= 0);
        g_tab[PG_MEETINGS] = 0;
        check("nav click opens Labs", click(106) && g_uiPage == PG_LABS);
        check("lab card turns a lab on and picks a default key", click(6100) && g_cfg.labSecond && g_cfg.hotkey2Vk == VK_F10);
        g_cfg.labSecond = false;
        check("welcome screen leads into the app", (SwitchPage(PG_WELCOME), click(7302)) && g_cfg.onboarded && g_uiPage == PG_GENERAL);
        {
            g_scroll[PG_GENERAL] = 0;
            SendMessageW(g_mainWnd, WM_KEYDOWN, VK_TAB, 0);
            PumpFor(100);
            check("tab moves keyboard focus", g_focusKey >= 0);
            g_focusKey = keyOfRow(L"Shortcut mode");
            PumpFor(100);
            SendMessageW(g_mainWnd, WM_KEYDOWN, VK_RETURN, 0);
            PumpFor(100);
            check("enter opens the focused dropdown", g_pop.open);
            SendMessageW(g_mainWnd, WM_KEYDOWN, VK_DOWN, 0);
            SendMessageW(g_mainWnd, WM_KEYDOWN, VK_RETURN, 0);
            PumpFor(100);
            check("arrow keys and enter pick an option", !g_pop.open && ModeOf(g_cfg.shortcutMode) == 1);
            SetShortcutMode(0);
        }
        g_cfg.theme = "dark";
        ApplyTheme();
        PumpFor(150);
        check("theme switches live", g_P.dark);
        g_cfg.theme = "light";
        ApplyTheme();
        check("window survives every page in both themes", [&]() { for (int pg = 0; pg < PG_COUNT; pg++) { SwitchPage(pg); PumpFor(60); } return g_mainWnd != nullptr; }());
        {   // the settings window animates petals, so a frame has to stay cheap
            SwitchPage(PG_GENERAL);
            PumpFor(200);
            LARGE_INTEGER fq, t0, t1;
            QueryPerformanceFrequency(&fq);
            QueryPerformanceCounter(&t0);
            for (int i = 0; i < 40; i++) { InvalidateRect(g_mainWnd, nullptr, FALSE); UpdateWindow(g_mainWnd); }
            QueryPerformanceCounter(&t1);
            double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)fq.QuadPart / 40.0;
            printf("      one frame takes %.1f ms\n", ms);
            check("a frame paints in under 20 ms", ms < 20.0);
        }
        DestroyWindow(g_mainWnd);
        DeleteFileW(g_cfg.historyPath.c_str());
        DeleteFileW(g_cfg.configPath.c_str());
        printf("\nui-test: %d of %d passed\n", total - failed, total);
        fflush(stdout);
        ReleaseSapi(); CoUninitialize();
        return failed ? 1 : 0;
    }

    if (meetingTest) {
        if (!StartMeeting()) { printf("meeting start FAILED - see lily.log\n"); return 2; }
        printf("recording meeting for %ds...\n", meetingSeconds);
        fflush(stdout);
        MSG mm{};
        ULONGLONG endAt = GetTickCount64() + (ULONGLONG)meetingSeconds * 1000ULL;
        while (GetTickCount64() < endAt) {
            while (PeekMessageW(&mm, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&mm); DispatchMessageW(&mm);
            }
            Sleep(20);
        }
        printf("stopping capture...\n");
        fflush(stdout);
        StopMeeting();
        printf("capture stopped, transcription worker running...\n");
        fflush(stdout);
        ULONGLONG deadline = GetTickCount64() + 180000;
        while (InterlockedCompareExchange(&g_meetingWorkerDone, 1, 1) == 0 &&
               GetTickCount64() < deadline) {
            while (PeekMessageW(&mm, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&mm); DispatchMessageW(&mm);
            }
            Sleep(50);
        }
        printf("meeting transcript: %s\n", Narrow(g_lastMeetingMd).c_str());
        fflush(stdout);
        ReleaseSapi(); CoUninitialize();
        return g_lastMeetingMd.empty() ? 3 : 0;
    }

    if (annotTest) {
        if (!StartAnnotate()) { printf("annotate start FAILED - see lily.log\n"); return 2; }
        MSG mm{};
        ULONGLONG endAt = GetTickCount64() + 800;
        while (GetTickCount64() < endAt) {
            while (PeekMessageW(&mm, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&mm); DispatchMessageW(&mm);
            }
            Sleep(20);
        }
        FinishAnnotate(false);
        ULONGLONG deadline = GetTickCount64() + 120000;
        while (InterlockedCompareExchange(&g_annotWorkerDone, 1, 1) == 0 &&
               GetTickCount64() < deadline) {
            while (PeekMessageW(&mm, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&mm); DispatchMessageW(&mm);
            }
            Sleep(50);
        }
        printf("annotate note: %s\n", Narrow(g_lastAnnotMd).c_str());
        fflush(stdout);
        ReleaseSapi(); CoUninitialize();
        return g_lastAnnotMd.empty() ? 3 : 0;
    }

    if (g_transcribeMode) {
        if (g_cfg.neuralEngine) {
            if (!EnsureNeural()) { printf("neural init FAILED - see lily.log\n"); return 2; }
            if (g_segmentOutput) {
                std::vector<Seg> segs;
                NeuralSegmentsFromFile(g_transcribePath, segs);
                if (segs.empty()) { printf("neural transcription produced no text (unsupported format or silence)\n"); return 3; }
                for (auto& sg : segs) printf("[%s] %s\n", Narrow(FormatClock(sg.start)).c_str(), Narrow(sg.text).c_str());
                fflush(stdout);
                return 0;
            }
            std::wstring text = NeuralTranscribeFile(g_transcribePath);
            if (text.empty()) {
                printf("neural transcription produced no text (unsupported format or silence)\n");
                return 3;
            }
            printf("%s\n", Narrow(text).c_str());
            fflush(stdout);
            return 0;
        }
        HRESULT hr = g_rec->SetRecoState(SPRST_ACTIVE);
        if (FAILED(hr)) { printf("SetRecoState failed 0x%08lX\n", (unsigned long)hr); return 2; }
        g_listening = true;
        SetTimer(g_hwnd, IDT_TEST_END, 600000, nullptr); // safety bound; END_SR_STREAM quits sooner
        MSG m{};
        while (GetMessageW(&m, nullptr, 0, 0)) { TranslateMessage(&m); DispatchMessageW(&m); }
        if (g_segmentOutput) {
            for (auto& sg : g_sapiSegs) printf("[%s] %s\n", Narrow(FormatClock(sg.start)).c_str(), Narrow(sg.text).c_str());
        } else {
            std::wstring text = TrimW(g_buffer);
            if (!text.empty()) printf("%s\n", Narrow(text).c_str());
        }
        fflush(stdout);
        ReleaseSapi(); CoUninitialize();
        return 0;
    }

    if (g_testMode) {
        printf("lily --test: listening for %ds, speak into the mic. Final phrases print below.\n", testSeconds);
        fflush(stdout);
        HRESULT hr = g_rec->SetRecoState(SPRST_ACTIVE);
        if (FAILED(hr)) { printf("SetRecoState failed 0x%08lX\n", (unsigned long)hr); return 2; }
        g_listening = true;
        SetTimer(g_hwnd, IDT_TEST_END, (UINT)(testSeconds * 1000), nullptr);
        MSG m{};
        while (GetMessageW(&m, nullptr, 0, 0)) { TranslateMessage(&m); DispatchMessageW(&m); }
        ReleaseSapi(); CoUninitialize();
        return 0;
    }

    // single instance
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"LilyDictationSingleton");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND ex = FindWindowW(L"LilySettingsWindow", nullptr);
        if (ex) {
            ShowWindow(ex, SW_RESTORE);
            SetForegroundWindow(ex);
        } else {
            MessageBoxW(g_hwnd, L"lily is already running (look for its tray icon).", kAppName, MB_OK | MB_ICONINFORMATION);
        }
        ReleaseSapi(); CoUninitialize();
        return 0;
    }

    g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, HookProc, hInst, 0);
    if (!g_hook) LogHr("SetWindowsHookEx(WH_KEYBOARD_LL)", HRESULT_FROM_WIN32(GetLastError()));
    AddTray();
    SetTimer(g_hwnd, IDT_IDLE, 30000, nullptr);
    SetTimer(g_hwnd, IDT_CALLPOLL, 6000, nullptr);
    ApplyMicWarm();
    PruneMeetings(g_cfg.meetingDays);
    PruneAnnotations(g_cfg.annotateDays);
    if (!g_cfg.onboarded) ShowMainWindow();

    HANDLE hApiThread = nullptr;
    if (g_cfg.apiEnabled) {
        g_apiToken = LoadOrCreateApiToken();
        hApiThread = CreateThread(nullptr, 0, ApiThreadProc, nullptr, 0, nullptr);
        if (!hApiThread) Log("failed to start local API thread");
    }

    if (demoUi) {
        ShowMainWindow();
        SetTimer(g_hwnd, IDT_DEMO1, 700, nullptr);
    }

    MSG m{};
    while (GetMessageW(&m, nullptr, 0, 0)) { TranslateMessage(&m); DispatchMessageW(&m); }

    g_apiStop = 1;
    if (hApiThread) {
        WaitForSingleObject(hApiThread, 2000);
        CloseHandle(hApiThread);
    }
    ReleaseSapi();
    CoUninitialize();
    if (hMutex) CloseHandle(hMutex);
    return 0;
}
