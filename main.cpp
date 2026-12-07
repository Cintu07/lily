// lily - lean local push-to-talk dictation for Windows.
// Original clean-room implementation: Win32 global hotkey + SAPI dictation
// grammar + clipboard paste. No bundled speech model, no runtime, no network.
#define INITGUID
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <sapi.h>
#include <objbase.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include "sherpa/c-api.h"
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
static const wchar_t* kVersion   = L"0.3.0";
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
};
enum : UINT_PTR {
    IDT_FINISH   = 1001, // settle-delay before paste so trailing speech lands
    IDT_RESTORE  = 1002, // clipboard restore delay
    IDT_OVERLAY  = 1003, // recording-dot blink
    IDT_TEST_END = 1004,
    IDT_OVERLAY_HIDE = 1005,
    IDT_UIHOVER = 1020, IDT_PREVIEW1 = 1010, IDT_PREVIEW2 = 1011, IDT_PREVIEW3 = 1012,
    IDT_DEMO1 = 1006, IDT_DEMO2 = 1007, IDT_DEMO3 = 1008, IDT_DEMO4 = 1009,
};
enum MenuId : UINT {
    IDM_ENABLED = 2001, IDM_RESTORE_CLIP, IDM_OPEN_HISTORY, IDM_OPEN_CONFIG, IDM_EXIT,
    IDM_TAP_MODE, IDM_REPASTE_LAST, IDM_COPY_LAST, IDM_HISTORY_VIEWER,
    IDM_MEETING, IDM_ANNOTATE, IDM_OPEN_MAIN,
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
static const int kPillW = 196, kPillH = 48;
static bool g_headless = false; // test modes: never show windows on the user's desktop
static bool g_offscreenUi = false; // --render-ui: the settings window lives at -24000,-24000
static bool g_trayAdded = false;

struct Config {
    int  hotkeyVk       = VK_F9;
    bool restoreClip    = true;
    bool appendSpace    = true;
    bool tapMode        = false; // false: hold-to-talk; true: tap once start, tap again stop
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
    } else {
        g_P = {RGB(255, 226, 238), RGB(255, 242, 248), RGB(255, 251, 253), RGB(255, 252, 254), RGB(248, 196, 216), RGB(238, 160, 192),
               RGB(255, 233, 242), RGB(255, 218, 232), RGB(250, 196, 218), RGB(255, 208, 228), RGB(255, 222, 236), RGB(240, 190, 210),
               RGB(86, 38, 66), RGB(62, 22, 46), RGB(158, 92, 128), RGB(196, 140, 166), RGB(255, 255, 255),
               RGB(225, 86, 134), RGB(196, 62, 110), RGB(225, 86, 134), RGB(255, 255, 255),
               RGB(218, 242, 212), RGB(46, 120, 60), RGB(255, 238, 198), RGB(252, 214, 230),
               RGB(244, 150, 184), RGB(252, 196, 216), false};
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
static std::wstring ApplyPipeline(const std::wstring& input) {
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
    text = CleanupSpacing(text);
    if (g_cfg.smartCaps && grammarMode != "raw") text = SmartCaps(text);
    if (grammarMode == "polished") text = PolishGrammar(text);
    text = RunScriptStep(text);
    return TrimW(text);
}
static std::wstring RunScriptStep(const std::wstring& text) {
    if (g_cfg.scriptCmd.empty()) return text;
    std::wstring inPath = g_cfg.exeDir + L"\\lily_step_in.txt";
    std::wstring outPath = g_cfg.exeDir + L"\\lily_step_out.txt";
    {
        FILE* f = nullptr;
        if (_wfopen_s(&f, inPath.c_str(), L"wb") == 0 && f) {
            std::string bytes = Narrow(text);
            fwrite(bytes.c_str(), 1, bytes.size(), f);
            fclose(f);
        }
    }
    std::wstring cmd = g_cfg.scriptCmd;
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
    if (rc != 0) { Log("script output step failed"); return text; }
    std::wstring out = TrimW(ReadTextFileUtf8(outPath));
    return out.empty() ? text : out;
}

// config --------------------------------------------------------------------
static int ParseHotkey(const std::string& s0) {
    std::wstring s = Upper(TrimW(Wide(s0)));
    if (s.empty()) return VK_F9;
    bool numeric = true;
    for (wchar_t c : s) if (!iswdigit(c)) numeric = false;
    if (numeric) return _wtoi(s.c_str());
    if (s.size() >= 2 && s[0] == L'F') {
        int n = _wtoi(s.c_str() + 1);
        if (n >= 1 && n <= 12) return VK_F1 + n - 1;
    }
    struct { const wchar_t* name; int vk; } map[] = {
        {L"SPACE", VK_SPACE}, {L"CAPSLOCK", VK_CAPITAL}, {L"RCONTROL", VK_RCONTROL},
        {L"LCONTROL", VK_LCONTROL}, {L"INSERT", VK_INSERT}, {L"DELETE", VK_DELETE},
        {L"HOME", VK_HOME}, {L"END", VK_END}, {L"PAGEUP", VK_PRIOR}, {L"PAGEDOWN", VK_NEXT},
        {L"PAUSE", VK_PAUSE}, {L"SCROLLLOCK", VK_SCROLL},
    };
    for (auto& e : map) if (s == e.name) return e.vk;
    if (s.size() == 1) return (int)s[0];
    return VK_F9;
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
    char line[256];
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
        else if (key == "mode")              g_cfg.tapMode     = (val == "tap");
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
static void AppendHistory(const std::wstring& text) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"a") != 0 || !f) return;
    time_t t = time(nullptr); struct tm tmv{};
    localtime_s(&tmv, &t);
    fprintf(f, "[%04d-%02d-%02d %02d:%02d:%02d] %s\n", tmv.tm_year+1900, tmv.tm_mon+1, tmv.tm_mday,
            tmv.tm_hour, tmv.tm_min, tmv.tm_sec, Narrow(text).c_str());
    fclose(f);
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
static void SendCtrlV() {
    INPUT in[4] = {};
    in[0].type = INPUT_KEYBOARD; in[0].ki.wVk = VK_CONTROL;
    in[1].type = INPUT_KEYBOARD; in[1].ki.wVk = 'V';
    in[2].type = INPUT_KEYBOARD; in[2].ki.wVk = 'V'; in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].type = INPUT_KEYBOARD; in[3].ki.wVk = VK_CONTROL; in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, in, sizeof(INPUT));
}
static void PasteText(const std::wstring& text) {
    g_hasSavedClip = false;
    if (g_cfg.restoreClip) {
        g_hasSavedClip = ReadClipboardText(g_savedClip);
    }
    if (!WriteClipboardText(text)) { Log("clipboard write failed"); return; }
    g_clipSeqAfterPaste = GetClipboardSequenceNumber();
    SendCtrlV();
    if (g_cfg.restoreClip && g_hasSavedClip)
        SetTimer(g_hwnd, IDT_RESTORE, 600, nullptr);
}

// overlay pill: a soft capsule with a blossom badge and flowing silk ribbons ----------------
// drawn per pixel into a 32 bit surface so every edge is smooth,
// then handed to UpdateLayeredWindow, which also gives the fade for free.
static HDC g_pillDc = nullptr;
static HBITMAP g_pillBmp = nullptr;
static uint32_t* g_pillBits = nullptr;
static void EnsurePillSurface() {
    if (g_pillDc) return;
    HDC scr = GetDC(nullptr);
    g_pillDc = CreateCompatibleDC(scr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = kPillW;
    bi.bmiHeader.biHeight = -kPillH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_pillBmp = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, (void**)&g_pillBits, nullptr, 0);
    SelectObject(g_pillDc, g_pillBmp);
    ReleaseDC(nullptr, scr);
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
// coverage of a small egg shaped petal centred on cx,cy, turned by ang
static float PetalCov(float px, float py, float cx, float cy, float ang, float a, float b) {
    float dx = px - cx, dy = py - cy, c = cosf(ang), s = sinf(ang);
    float u = dx * c + dy * s, v = -dx * s + dy * c;
    float q = sqrtf((u / a) * (u / a) + (v / b) * (v / b));
    return Clamp01(0.5f - (q - 1.0f) * std::min(a, b));
}
// paints one frame into g_pillBits. state: 1 listening, 2 done, 3 nothing heard, 4 working
static void PaintPillFrame(int state, DWORD now, bool meeting) {
    EnsurePillSurface();
    const bool dk = g_P.dark;
    const float PI = 3.14159265f;
    const float W = (float)kPillW, H = (float)kPillH, R = H / 2.0f, cy = R;
    const float bx = R, by = R;               // badge centre
    const float x0 = 54.0f, x1 = W - 26.0f;   // where the ribbons live
    double elapsed = (double)(now - g_stateStart);
    float t = (float)(now * 0.001);

    // palette for this state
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

    // ribbon curves, one column at a time
    static float yv[3][kPillW], sl[3][kPillW];
    static const float kk[3] = {0.118f, 0.152f, 0.094f}, ww[3] = {3.4f, -2.6f, 1.8f}, ph[3] = {0.0f, 1.4f, 2.9f},
                       af[3] = {1.0f, 0.78f, 0.56f}, wd[3] = {2.5f, 2.0f, 1.6f};
    float spd = state == 4 ? 2.4f : 1.0f;
    float settle = state == 2 ? (float)std::max(0.0, 1.0 - elapsed / 380.0) : 1.0f;
    for (int x = 0; x < kPillW; x++) {
        float u = ((float)x + 0.5f - x0) / (x1 - x0);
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
            float arg = kk[i] * x - ww[i] * spd * t + ph[i];
            yv[i][x] = cy + A * af[i] * sinf(arg);
            sl[i][x] = A * af[i] * kk[i] * cosf(arg);
        }
    }
    float lvl0 = state == 1 ? std::min(1.0f, g_levelHist[0] * 1.4f) : 0.0f;

    for (int y = 0; y < kPillH; y++)
        for (int x = 0; x < kPillW; x++) {
            float px = x + 0.5f, py = y + 0.5f;
            float qx = std::min(std::max(px, R), W - R);
            float sd = sqrtf((px - qx) * (px - qx) + (py - R) * (py - R)) - R;
            float cov = Clamp01(0.5f - sd);
            F3 col = base;
            // a touch lighter at the top, like frosted glass
            float shade = 1.0f - py / H;
            Blend(col, dk ? F3{70, 40, 78} : F3{255, 255, 255}, shade * 0.35f);
            // edge ring
            Blend(col, border, Clamp01((sd + 1.7f) / 1.7f));

            // ribbons
            float ef = Clamp01((px - (x0 - 8.0f)) / 12.0f) * Clamp01(((x1 + 8.0f) - px) / 12.0f);
            if (ef > 0) {
                float ra = state == 3 ? 0.65f : 1.0f;
                for (int i = 2; i >= 0; i--) {
                    float d = fabsf(py - yv[i][x]) / sqrtf(1.0f + sl[i][x] * sl[i][x]);
                    Blend(col, rib[i], 0.20f * expf(-d * d / 14.0f) * ef * ra);
                    Blend(col, rib[i], Clamp01(wd[i] * 0.5f - d + 0.5f) * ef * ra);
                }
            }
            // petals riding the ribbon
            if (state == 1 || state == 4) {
                for (int k = 0; k < 4; k++) {
                    float span = x1 - x0 + 24.0f;
                    float xp = x1 + 6.0f - fmodf(t * (15.0f + 5.0f * k) + k * 43.0f, span);
                    int cxp = std::max(0, std::min(kPillW - 1, (int)xp));
                    float yp = yv[0][cxp] + 4.5f * sinf(t * 2.0f + k * 1.7f) * (k % 2 ? 1 : -1);
                    float pc = PetalCov(px, py, xp, yp, t * 1.8f + k * 2.1f, 3.6f, 2.1f);
                    if (pc > 0) Blend(col, rib[1], pc * 0.95f * Clamp01((xp - x0 + 4.0f) / 12.0f));
                }
            }
            // burst of petals when the paste lands
            if (state == 2) {
                float e = (float)std::min(1.0, elapsed / 800.0);
                if (e < 1.0f)
                    for (int k = 0; k < 7; k++) {
                        float a = -1.0f + 2.0f * k / 6.0f;
                        float dist = 18.0f + e * (50.0f + 22.0f * (float)((k * 37) % 10) / 10.0f);
                        float cxp = bx + cosf(a) * dist, cyp = by + sinf(a) * dist * 0.7f + e * e * 7.0f;
                        float pc = PetalCov(px, py, cxp, cyp, a + e * 6.0f * (k % 2 ? 1.0f : -1.0f), 3.4f, 2.0f);
                        if (pc > 0) Blend(col, rib[1], pc * (1.0f - e) * 0.95f);
                    }
            }

            // badge
            float dxb = px - bx, dyb = py - by, rb = sqrtf(dxb * dxb + dyb * dyb);
            float bcov = Clamp01(17.0f - rb + 0.5f);
            if (bcov > 0) {
                Blend(col, badge, bcov);
                Blend(col, border, Clamp01(1.1f - fabsf(rb - 16.4f)) * 0.7f);
                if (state == 1 || state == 4) {
                    float rot = state == 4 ? t * 5.2f : t * 0.9f + lvl0 * 2.0f;
                    float Rb = state == 4 ? 9.4f + 0.6f * sinf(t * 8.0f) : 7.4f + 4.4f * lvl0;
                    float th = atan2f(dyb, dxb) - rot;
                    float ph2 = 2.5f * th;
                    float kpk = roundf(ph2 / PI);
                    float ad = (ph2 - kpk * PI) / 2.5f;
                    float lobe = sqrtf(fabsf(cosf(ph2)));
                    float rho = Rb * (0.56f + 0.44f * lobe) - Rb * 0.16f * expf(-ad * ad / 0.03f);
                    float pcov = Clamp01(rho - rb + 0.5f);
                    if (pcov > 0) {
                        float tt = Clamp01(rb / Rb);
                        F3 pc{petalIn.r + (petalOut.r - petalIn.r) * (1.0f - tt) * 0.9f, petalIn.g + (petalOut.g - petalIn.g) * (1.0f - tt) * 0.9f,
                              petalIn.b + (petalOut.b - petalIn.b) * (1.0f - tt) * 0.9f};
                        // lighter at the rim, saturated toward the heart
                        F3 rim = tt > 0.55f ? petalIn : petalOut;
                        Blend(pc, rim, (tt > 0.55f ? (tt - 0.55f) * 1.2f : 0.0f) * 0.7f);
                        Blend(col, pc, pcov);
                    }
                    Blend(col, gold, Clamp01(1.9f - rb + 0.5f));
                } else if (state == 2) {
                    float p = (float)std::min(1.0, elapsed / 260.0);
                    float L1 = 5.66f, L2 = 11.3f, drawn = p * (L1 + L2);
                    float ax = bx - 5.5f, ay = by + 0.5f, mx = bx - 1.5f, my = by + 4.5f, cx2 = bx + 6.0f, cy2 = by - 4.0f;
                    float dmin = 99.0f;
                    float e1 = std::min(1.0f, drawn / L1);
                    dmin = SegDist(px, py, ax, ay, ax + (mx - ax) * e1, ay + (my - ay) * e1);
                    if (drawn > L1) {
                        float e2 = std::min(1.0f, (drawn - L1) / L2);
                        dmin = std::min(dmin, SegDist(px, py, mx, my, mx + (cx2 - mx) * e2, my + (cy2 - my) * e2));
                    }
                    Blend(col, mark, Clamp01(1.25f - dmin + 0.5f) * bcov);
                } else if (state == 3) {
                    float p = (float)std::min(1.0, elapsed / 200.0);
                    float dmin = std::min(SegDist(px, py, bx - 4.4f, by - 4.4f, bx + 4.4f, by + 4.4f),
                                          SegDist(px, py, bx + 4.4f, by - 4.4f, bx - 4.4f, by + 4.4f));
                    Blend(col, mark, Clamp01(1.25f - dmin + 0.5f) * p);
                }
            }
            // the glinting highlight that sweeps the ribbon while working
            if (state == 4) {
                float gx = x0 + fmodf(t * 120.0f, (x1 - x0) + 60.0f) - 30.0f;
                int gi = std::max(0, std::min(kPillW - 1, (int)gx));
                float gd = sqrtf((px - gx) * (px - gx) + (py - yv[0][gi]) * (py - yv[0][gi]));
                Blend(col, F3{255, 255, 255}, 0.75f * expf(-gd * gd / 9.0f) * ef);
            }
            uint32_t A8 = (uint32_t)(cov * 255.0f + 0.5f);
            uint32_t Rr = (uint32_t)(std::min(255.0f, col.r) * cov + 0.5f);
            uint32_t Gg = (uint32_t)(std::min(255.0f, col.g) * cov + 0.5f);
            uint32_t Bb = (uint32_t)(std::min(255.0f, col.b) * cov + 0.5f);
            g_pillBits[y * kPillW + x] = (A8 << 24) | (Rr << 16) | (Gg << 8) | Bb;
        }
}
static void PresentPill(int x, int y, BYTE alpha) {
    if (!g_overlay || !g_pillDc) return;
    POINT pt{x, y}, src{0, 0};
    SIZE sz{kPillW, kPillH};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_overlay, nullptr, &pt, &sz, g_pillDc, &src, 0, &bf, ULW_ALPHA);
}
static void LayoutOverlay() {
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    g_overlayBaseX = wa.left + ((wa.right - wa.left) - kPillW) / 2;
    g_overlayBaseY = g_cfg.pillPosition == "bottom" ? wa.bottom - kPillH - 26 : wa.top + 12;
}
// one animation tick: slide and fade in on show, shake on error, then present
static void RenderOverlay() {
    if (g_headless || !g_overlay || g_overlayState == 0) return;
    DWORD now = GetTickCount();
    bool meeting = !g_overlayText.empty();
    PaintPillFrame(g_overlayState, now, meeting);
    double p = std::min(1.0, (double)(now - g_overlayStart) / 190.0);
    double ease = 1.0 - (1.0 - p) * (1.0 - p) * (1.0 - p);
    int slide = (int)((1.0 - ease) * 14.0);
    int y = g_overlayBaseY + (g_cfg.pillPosition == "bottom" ? slide : -slide);
    int x = g_overlayBaseX;
    if (g_overlayState == 3) {
        double el = (double)(now - g_stateStart);
        if (el < 520) x += (int)(sin(el * 0.09) * 6.0 * (1.0 - el / 520.0));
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
        hr = g_rec->SetInput(nullptr, TRUE); // default microphone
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
static void CALLBACK WaveInProc(HWAVEIN, UINT msg, DWORD_PTR, DWORD_PTR p1, DWORD_PTR, DWORD_PTR) {
    if (msg != WIM_DATA) return;
    auto* h = (WAVEHDR*)p1;
    EnterCriticalSection(&g_pcmCs);
    const int16_t* s = (const int16_t*)h->lpData;
    g_pcm.insert(g_pcm.end(), s, s + h->dwBytesRecorded / 2);
    LeaveCriticalSection(&g_pcmCs);
    // During stop/reset the driver is waiting for this callback to return.
    // Re-queueing the buffer from inside the callback deadlocks that stop.
    if (g_waveIn && InterlockedCompareExchange(&g_waveClosing, 1, 1) == 0)
        waveInAddBuffer(g_waveIn, h, sizeof(WAVEHDR));
}
static bool StartWaveCapture() {
    InterlockedExchange(&g_waveClosing, 0);
    if (!g_pcmCsReady) { InitializeCriticalSection(&g_pcmCs); g_pcmCsReady = true; }
    EnterCriticalSection(&g_pcmCs);
    g_pcm.clear();
    LeaveCriticalSection(&g_pcmCs);
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 1;
    fmt.nSamplesPerSec = 16000;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 2;
    fmt.nAvgBytesPerSec = 32000;
    if (waveInOpen(&g_waveIn, WAVE_MAPPER, &fmt, (DWORD_PTR)&WaveInProc, 0, CALLBACK_FUNCTION) != MMSYSERR_NOERROR) {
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
static void StopWaveCapture(std::vector<float>& out) {
    out.clear();
    InterlockedExchange(&g_waveClosing, 1);
    if (g_waveIn) {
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
    if (!g_pcmCsReady) return;
    EnterCriticalSection(&g_pcmCs);
    out.reserve(g_pcm.size());
    for (int16_t s : g_pcm) out.push_back(s / 32768.0f);
    g_pcm.clear();
    LeaveCriticalSection(&g_pcmCs);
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
    SetTimer(g_hwnd, IDT_OVERLAY, 33, nullptr);
    ShowOverlay(true);
    InvalidateRect(g_overlay, nullptr, FALSE);
}
static void CancelListening() {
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
        ShowOverlayState(3, 1300);
        return;
    }
    text = ApplyPipeline(text);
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
    PasteText(text);
    AppendHistory(text);
    Log("dictated"); // length in history; keep log terse
    g_liveText.clear();
    ShowOverlayState(2, 850);
}

// keyboard hook ---------------------------------------------------------------
static LRESULT CALLBACK HookProc(int nCode, WPARAM wp, LPARAM lp) {
    if (nCode == HC_ACTION && g_enabled && g_hwnd) {
        auto* k = (KBDLLHOOKSTRUCT*)lp;
        bool down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
        bool up = (wp == WM_KEYUP || wp == WM_SYSKEYUP);
        // track modifiers for the Ctrl+Alt+V re-paste chord
        if (k->vkCode == VK_LCONTROL || k->vkCode == VK_RCONTROL) g_ctrlDown = down;
        if (k->vkCode == VK_LMENU || k->vkCode == VK_RMENU) g_altDown = down;
        if (down && g_ctrlDown && g_altDown && k->vkCode == 'V' && !g_listening && !g_finishing)
            PostMessageW(g_hwnd, WM_REPASTE, 0, 0);
        {
            static bool mHeld = false, aHeld = false;
            if (k->vkCode == 'M') {
                if (down && g_ctrlDown && g_altDown && !mHeld) {
                    mHeld = true;
                    PostMessageW(g_hwnd, WM_MEETING_TOGGLE, 0, 0);
                } else if (up) mHeld = false;
            }
            if (k->vkCode == 'A') {
                if (down && g_ctrlDown && g_altDown && !aHeld) {
                    aHeld = true;
                    PostMessageW(g_hwnd, WM_ANNOTATE_TOGGLE, 0, 0);
                } else if (up) aHeld = false;
            }
        }
        if ((int)k->vkCode == g_cfg.hotkeyVk) {
            if (g_cfg.tapMode) {
                static bool keyPhysicallyDown = false;
                if (down && !keyPhysicallyDown) {
                    keyPhysicallyDown = true;
                    if (!g_listening && !g_finishing) PostMessageW(g_hwnd, WM_START_LISTEN, 0, 0);
                    else if (g_listening && !g_finishing) PostMessageW(g_hwnd, WM_FINISH_LISTEN, 0, 0);
                } else if (up) keyPhysicallyDown = false;
            } else {
                if (down) {
                    if (!g_listening && !g_finishing) PostMessageW(g_hwnd, WM_START_LISTEN, 0, 0);
                } else if (up) {
                    if (g_listening && !g_finishing) PostMessageW(g_hwnd, WM_FINISH_LISTEN, 0, 0);
                }
            }
        }
        if (k->vkCode == VK_ESCAPE && down && g_listening)
            PostMessageW(g_hwnd, WM_CANCEL_LISTEN, 0, 0);
    }
    return CallNextHookEx(g_hook, nCode, wp, lp);
}

// history viewer (searchable) ---------------------------------------------------
static HWND g_histWnd = nullptr, g_histSearch = nullptr, g_histText = nullptr;
static std::vector<std::wstring> g_historyLines;
static std::vector<std::wstring> g_histShown; // rows in the main window list, same order as the list
static void RefreshHistoryView() {
    wchar_t buf[512];
    std::wstring filter;
    if (g_histSearch) {
        int n = GetWindowTextLengthW(g_histSearch);
        if (n > 0 && n < (int)(sizeof(buf) / sizeof(wchar_t))) {
            GetWindowTextW(g_histSearch, buf, (int)(sizeof(buf) / sizeof(wchar_t)));
            filter = LowerW(buf);
        }
    }
    std::wstring content = ReadTextFileUtf8(g_cfg.historyPath);
    g_historyLines.clear();
    for (auto& line : SplitLines(content))
        if (!TrimW(line).empty()) g_historyLines.push_back(line);
    std::wstring shown;
    g_histShown.clear();
    bool asList = false;
    if (g_histText) {
        wchar_t cls[32]{};
        GetClassNameW(g_histText, cls, 32);
        asList = _wcsicmp(cls, L"LISTBOX") == 0;
    }
    if (asList) {
        // the main window shows rows newest first, one per dictation
        SendMessageW(g_histText, WM_SETREDRAW, FALSE, 0);
        SendMessageW(g_histText, LB_RESETCONTENT, 0, 0);
        for (size_t i = g_historyLines.size(); i-- > 0;) {
            const std::wstring& line = g_historyLines[i];
            if (!filter.empty() && LowerW(line).find(filter) == std::wstring::npos) continue;
            g_histShown.push_back(line);
            SendMessageW(g_histText, LB_ADDSTRING, 0, (LPARAM)line.c_str());
        }
        if (g_histShown.empty())
            SendMessageW(g_histText, LB_ADDSTRING, 0, (LPARAM)(filter.empty() ? L"no dictations yet. hold the hotkey and talk."
                                                                               : L"nothing matches that search"));
        SendMessageW(g_histText, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(g_histText, nullptr, TRUE);
    } else {
        for (auto& line : g_historyLines) {
            if (filter.empty() || LowerW(line).find(filter) != std::wstring::npos) {
                if (!shown.empty()) shown += L"\r\n";
                shown += line;
            }
        }
        if (shown.empty()) shown = L"(no dictations yet)";
        if (g_histText) SetWindowTextW(g_histText, shown.c_str());
    }
    // keep last-dictation memory in sync with what is on disk
    if (!g_historyLines.empty()) {
        const std::wstring& lastLine = g_historyLines.back();
        size_t close = lastLine.rfind(L"] ");
        g_lastDictation = TrimW(close == std::wstring::npos ? lastLine : lastLine.substr(close + 2));
    }
}
static LRESULT CALLBACK HistoryProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_histSearch = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER,
                                       10, 10, 700, 28, hwnd, (HMENU)(uintptr_t)3001, g_hInst, nullptr);
        g_histText = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER |
                                       ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
                                     10, 48, 700, 440, hwnd, (HMENU)(uintptr_t)3002, g_hInst, nullptr);
        HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        SendMessageW(g_histSearch, WM_SETFONT, (WPARAM)f, TRUE);
        SendMessageW(g_histText, WM_SETFONT, (WPARAM)f, TRUE);
        return 0;
    }
    case WM_SIZE: {
        RECT rc{}; GetClientRect(hwnd, &rc);
        if (g_histSearch) SetWindowPos(g_histSearch, nullptr, 10, 10, rc.right - 20, 28, SWP_NOZORDER);
        if (g_histText) SetWindowPos(g_histText, nullptr, 10, 48, rc.right - 20,
                                     rc.bottom - 58 > 0 ? rc.bottom - 58 : 0, SWP_NOZORDER);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == 3001 && HIWORD(wp) == EN_CHANGE) RefreshHistoryView();
        return 0;
    case WM_DESTROY:
        g_histWnd = g_histSearch = g_histText = nullptr;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
static void ShowHistoryViewer() {
    if (g_histWnd) {
        ShowWindow(g_histWnd, SW_RESTORE);
        SetForegroundWindow(g_histWnd);
        RefreshHistoryView();
        return;
    }
    g_histWnd = CreateWindowExW(0, L"LilyHistoryWindow", L"lily - dictation history (type to search)",
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 760, 560,
                                nullptr, nullptr, g_hInst, nullptr);
    if (!g_histWnd) return;
    RefreshHistoryView();
    ShowWindow(g_histWnd, SW_SHOW);
    UpdateWindow(g_histWnd);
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
        size_t close = t.rfind(L"] ");
        if (!t.empty() && t.front() == L'[' && close != std::wstring::npos) {
            e.timestamp = Narrow(t.substr(1, close - 1));
            e.text = Narrow(TrimW(t.substr(close + 2)));
        } else e.text = Narrow(t);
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
            e.text = Narrow(ReadTextFileUtf8(g_cfg.meetingsDir + L"\\" + name));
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
                "{\"name\":\"get_chapters\",\"description\":\"Topic chapters for a meeting id (empty until meeting chapters are stored).\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"id\"],\"properties\":{\"id\":{\"type\":\"string\"}}}}"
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
                    payload = "{\"id\":" + JsonQuote(e->id) + ",\"title\":" + JsonQuote(e->title) +
                              ",\"notes\":" + JsonQuote(notes) + "}";
                } else {
                    payload = "{\"id\":" + JsonQuote(e->id) + ",\"chapters\":[]}";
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
static std::wstring BuildMeetingMarkdown(const std::wstring& id, const std::wstring& micOut, const std::wstring& sysOut) {
    std::vector<MeetLine> lines;
    CollectMeetLines(micOut, L"you", lines);
    CollectMeetLines(sysOut, L"them", lines);
    std::stable_sort(lines.begin(), lines.end(), [](const MeetLine& a, const MeetLine& b) { return a.t < b.t; });
    std::wstring md = L"Meeting " + id + L"\n\n## Transcript\n";
    for (auto& l : lines) md += L"[" + FormatClock(l.t) + L"] " + l.who + L": " + l.text + L"\n";
    // notes are a plain keyword pass over the transcript, not a summary model
    static const wchar_t* cues[] = {L"we need to", L"i will", L"i'll", L"let's", L"action item", L"deadline",
                                    L"follow up", L"todo", L"to do", L"next step", L"by monday", L"by tuesday",
                                    L"by wednesday", L"by thursday", L"by friday", L"by tomorrow"};
    std::wstring items;
    for (auto& l : lines) {
        std::wstring low = LowerW(l.text);
        for (auto* c : cues)
            if (low.find(c) != std::wstring::npos) {
                items += L"- [" + FormatClock(l.t) + L"] " + l.who + L": " + l.text + L"\n";
                break;
            }
    }
    md += L"\n## Notes\n";
    if (!items.empty()) md += L"Possible action items (keyword match):\n" + items;
    return md;
}
struct MeetingJob { std::wstring id, micPath, sysPath, mdPath; };
static DWORD WINAPI MeetingWorkerProc(LPVOID param) {
    auto* job = (MeetingJob*)param;
    std::wstring micText, sysText;
    if (!job->micPath.empty()) TranscribeViaSelf(job->micPath, g_cfg.neuralEngine, micText, true);
    if (!job->sysPath.empty()) TranscribeViaSelf(job->sysPath, g_cfg.neuralEngine, sysText, true);
    if (!job->micPath.empty()) DeleteFileW(job->micPath.c_str());
    if (!job->sysPath.empty()) DeleteFileW(job->sysPath.c_str());
    std::wstring content = BuildMeetingMarkdown(job->id, micText, sysText);
    FILE* f = nullptr;
    if (_wfopen_s(&f, job->mdPath.c_str(), L"wb") == 0 && f) {
        std::string bytes = Narrow(content);
        fwrite(bytes.c_str(), 1, bytes.size(), f);
        fclose(f);
    }
    g_lastMeetingMd = job->mdPath;
    InterlockedExchange(&g_meetingWorkerDone, 1);
    if (g_hwnd) PostMessageW(g_hwnd, WM_MEETING_DONE, 0, (LPARAM)new std::wstring(job->mdPath));
    delete job;
    return 0;
}
static bool StartMeeting() {
    if (g_meetingRec) return false;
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
    SetTimer(g_hwnd, IDT_OVERLAY, 33, nullptr);
    ShowOverlay(true);
    InvalidateRect(g_overlay, nullptr, FALSE);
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
        HPEN pen = CreatePen(PS_SOLID, 5, RGB(255, 45, 61));
        HGDIOBJ oldPen = SelectObject(hdc, pen);
        HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        for (auto& s : g_strokes)
            if (s.size() > 1) Polyline(hdc, s.data(), (int)s.size());
        if (g_curStroke.size() > 1) Polyline(hdc, g_curStroke.data(), (int)g_curStroke.size());
        SelectObject(hdc, oldPen);
        SelectObject(hdc, oldBrush);
        DeleteObject(pen);
        HBRUSH dark = CreateSolidBrush(RGB(20, 20, 26));
        RECT hr{12, 12, 460, 44};
        FillRect(hdc, &hr, dark);
        DeleteObject(dark);
        HFONT font = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH, L"Segoe UI");
        HGDIOBJ oldFont = SelectObject(hdc, font);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(245, 245, 248));
        DrawTextW(hdc, L"Draw here. Enter saves with the voice note. Esc cancels.",
                  -1, &hr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, oldFont);
        DeleteObject(font);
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
        HPEN pen = CreatePen(PS_SOLID, 5, RGB(255, 45, 61));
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

// main settings window -------------------------------------------------------------
static HWND g_mainWnd = nullptr;
static int g_uiPage = 0;
static bool g_capturingHotkey = false;
static HFONT g_uiFont = nullptr, g_uiFontSmall = nullptr, g_uiFontTitle = nullptr;
static std::vector<HWND> g_pgCtrl[6];
static std::vector<std::wstring> g_meetingListIds;
enum UiId : UINT {
    IDC_TAP = 4101, IDC_RESTORE, IDC_APPEND, IDC_TESTMIC, IDC_OPENCONFIG,
    IDC_HISTSEARCH, IDC_HISTLIST, IDC_REFRESH, IDC_OPENHISTORY, IDC_HISTCOPY, IDC_HISTDEL, IDC_PREVIEW, IDC_PILLBOT, IDC_THEME,
    IDC_SPOKEN, IDC_FILLERS, IDC_CAPS, IDC_OPENREPL, IDC_OPENVOCAB, IDC_SCRIPTEDIT,
    IDC_ENGSAPI, IDC_ENGNEURAL, IDC_FETCHNEURAL, IDC_OPENMODELS,
    IDC_MEETINGBTN, IDC_OPENMEET, IDC_MEETLIST,
    IDC_CAPTURE, IDC_API, IDC_APIPORT, IDC_SAVE,
    IDC_LANG, IDC_GRAMMAR, IDC_MODEL, IDC_STARTUP, IDC_CLEARHIST,
};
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
static const wchar_t* kGrammarLabels[] = {L"Raw transcript", L"Basic cleanup (default)", L"Polished grammar"};
static const char* kGrammarCodes[] = {"raw", "basic", "polished"};
static std::wstring HotkeyName(int vk) {
    if (vk >= VK_F1 && vk <= VK_F12) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    struct { int vk; const wchar_t* name; } m[] = {
        {VK_SPACE, L"Space"}, {VK_RCONTROL, L"Right Ctrl"}, {VK_LCONTROL, L"Left Ctrl"},
        {VK_RMENU, L"Right Alt"}, {VK_LMENU, L"Left Alt"}, {VK_CAPITAL, L"Caps Lock"},
        {VK_INSERT, L"Insert"}, {VK_DELETE, L"Delete"}, {VK_HOME, L"Home"}, {VK_END, L"End"},
        {VK_PRIOR, L"Page Up"}, {VK_NEXT, L"Page Down"}, {VK_PAUSE, L"Pause"},
    };
    for (auto& e : m) if (e.vk == vk) return e.name;
    if (vk > 0 && vk < 0x10000) {
        wchar_t b[4] = {(wchar_t)vk, 0, 0, 0};
        return b;
    }
    return L"F9";
}
static void SaveConfigToFile() {
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_cfg.configPath.c_str(), L"w") != 0 || !f) return;
    fprintf(f, "; Lily settings. Edited from the settings window or by hand.\n");
    fprintf(f, "hotkey=%s\n", Narrow(HotkeyName(g_cfg.hotkeyVk)).c_str());
    fprintf(f, "mode=%s\n", g_cfg.tapMode ? "tap" : "hold");
    fprintf(f, "engine=%s\n", g_cfg.neuralEngine ? "neural" : "sapi");
    fprintf(f, "restore_clipboard=%d\n", (int)g_cfg.restoreClip);
    fprintf(f, "append_space=%d\n", (int)g_cfg.appendSpace);
    fprintf(f, "spoken_punctuation=%d\n", (int)g_cfg.spokenPunct);
    fprintf(f, "remove_fillers=%d\n", (int)g_cfg.removeFillers);
    fprintf(f, "smart_capitalize=%d\n", (int)g_cfg.smartCaps);
    fprintf(f, "settle_ms=%d\n", g_cfg.settleMs);
    fprintf(f, "api_enabled=%d\n", (int)g_cfg.apiEnabled);
    fprintf(f, "api_port=%d\n", g_cfg.apiPort);
    fprintf(f, "neural_threads=%d\n", g_cfg.neuralThreads);
    fprintf(f, "neural_language=%s\n", g_cfg.neuralLanguage.c_str());
    fprintf(f, "neural_model=%s\n", g_cfg.neuralModel.c_str());
    fprintf(f, "pill_position=%s\n", g_cfg.pillPosition.c_str());
    fprintf(f, "theme=%s\n", g_cfg.theme.c_str());
    fprintf(f, "start_with_windows=%d\n", (int)g_cfg.startWithWindows);
    fprintf(f, "history_days=%d\n", g_cfg.historyDays);
    if (!g_cfg.ffmpegPath.empty())
        fprintf(f, "ffmpeg_path=%s\n", Narrow(g_cfg.ffmpegPath).c_str());
    if (!g_cfg.scriptCmd.empty())
        fprintf(f, "script=%s\n", Narrow(g_cfg.scriptCmd).c_str());
    fclose(f);
}
static UINT g_hoverCtl = 0;   // control under the pointer, for the hover fill
static int g_hoverNav = -1;    // sidebar item under the pointer
static bool IsToggleId(UINT id) {
    return id == IDC_TAP || id == IDC_RESTORE || id == IDC_APPEND || id == IDC_SPOKEN ||
           id == IDC_FILLERS || id == IDC_CAPS || id == IDC_API || id == IDC_STARTUP || id == IDC_PILLBOT;
}
static bool IsRadioId(UINT id) { return id == IDC_ENGSAPI || id == IDC_ENGNEURAL; }
static bool IsOwnerDrawCtl(HWND c) { return (GetWindowLongW(c, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW; }
// switches are owner drawn buttons that keep their state in the window user data
static bool ChkOf(HWND c) {
    if (!c) return false;
    return IsOwnerDrawCtl(c) ? GetWindowLongPtrW(c, GWLP_USERDATA) != 0
                             : SendMessageW(c, BM_GETCHECK, 0, 0) == BST_CHECKED;
}
static void ChkSet(HWND c, bool on) {
    if (!c) return;
    if (IsOwnerDrawCtl(c)) { SetWindowLongPtrW(c, GWLP_USERDATA, on ? 1 : 0); InvalidateRect(c, nullptr, FALSE); }
    else SendMessageW(c, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
}
static void DarkTheme(HWND c) {
    static HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    typedef HRESULT (WINAPI *SetThemeFn)(HWND, LPCWSTR, LPCWSTR);
    static SetThemeFn fn = ux ? (SetThemeFn)GetProcAddress(ux, "SetWindowTheme") : nullptr;
    if (fn && c) fn(c, g_P.dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
}
static HWND MakeUiCtrl(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style,
                       int x, int y, int w, int h, UINT id, int page) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                             x, y, w, h, parent, (HMENU)(uintptr_t)id, g_hInst, nullptr);
    if (c && g_uiFont) SendMessageW(c, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
    if (c) g_pgCtrl[page].push_back(c);
    if (c && (!_wcsicmp(cls, L"EDIT") || !_wcsicmp(cls, L"COMBOBOX") || !_wcsicmp(cls, L"LISTBOX"))) DarkTheme(c);
    return c;
}
static void SyncControlsFromCfg() {
    if (!g_mainWnd) return;
    auto chk = [&](UINT id, bool on) { ChkSet(GetDlgItem(g_mainWnd, id), on); };
    chk(IDC_TAP, g_cfg.tapMode);
    chk(IDC_RESTORE, g_cfg.restoreClip);
    chk(IDC_APPEND, g_cfg.appendSpace);
    chk(IDC_SPOKEN, g_cfg.spokenPunct);
    chk(IDC_FILLERS, g_cfg.removeFillers);
    chk(IDC_CAPS, g_cfg.smartCaps);
    chk(IDC_API, g_cfg.apiEnabled);
    chk(IDC_ENGSAPI, !g_cfg.neuralEngine);
    chk(IDC_ENGNEURAL, g_cfg.neuralEngine);
    HWND port = GetDlgItem(g_mainWnd, IDC_APIPORT);
    if (port) {
        wchar_t b[16];
        _snwprintf_s(b, 16, _TRUNCATE, L"%d", g_cfg.apiPort);
        SetWindowTextW(port, b);
    }
    HWND script = GetDlgItem(g_mainWnd, IDC_SCRIPTEDIT);
    if (script && GetWindowTextLengthW(script) == 0) SetWindowTextW(script, g_cfg.scriptCmd.c_str());
    HWND cap = GetDlgItem(g_mainWnd, IDC_CAPTURE);
    if (cap && !g_capturingHotkey) {
        std::wstring t = L"Hotkey: " + HotkeyName(g_cfg.hotkeyVk);
        SetWindowTextW(cap, t.c_str());
    }
    HWND meet = GetDlgItem(g_mainWnd, IDC_MEETINGBTN);
    if (meet) SetWindowTextW(meet, g_meetingRec ? L"Stop meeting" : L"Start meeting");
    chk(IDC_STARTUP, g_cfg.startWithWindows);
    chk(IDC_PILLBOT, g_cfg.pillPosition == "bottom");
    if (HWND th = GetDlgItem(g_mainWnd, IDC_THEME))
        SendMessageW(th, CB_SETCURSEL, g_cfg.theme == "dark" ? 1 : g_cfg.theme == "light" ? 2 : 0, 0);
    if (HWND mdl = GetDlgItem(g_mainWnd, IDC_MODEL)) {
        ScanModels();
        SendMessageW(mdl, CB_RESETCONTENT, 0, 0);
        int sel = 0;
        for (size_t i = 0; i < g_modelNames.size(); i++) {
            SendMessageW(mdl, CB_ADDSTRING, 0, (LPARAM)g_modelNames[i].c_str());
            if (g_modelNames[i] == Wide(g_cfg.neuralModel)) sel = (int)i;
        }
        if (g_modelNames.empty()) SendMessageW(mdl, CB_ADDSTRING, 0, (LPARAM)L"(no models installed)");
        SendMessageW(mdl, CB_SETCURSEL, sel, 0);
    }
    HWND lang = GetDlgItem(g_mainWnd, IDC_LANG);
    if (lang) {
        int sel = 0;
        for (int i = 0; i < (int)(sizeof(kLangOpts) / sizeof(kLangOpts[0])); i++)
            if (g_cfg.language == kLangOpts[i].code) { sel = i; break; }
        SendMessageW(lang, CB_SETCURSEL, sel, 0);
    }
    HWND gr = GetDlgItem(g_mainWnd, IDC_GRAMMAR);
    if (gr) {
        int sel = 1;
        for (int i = 0; i < 3; i++)
            if (g_cfg.grammar == kGrammarCodes[i]) { sel = i; break; }
        SendMessageW(gr, CB_SETCURSEL, sel, 0);
    }
}
static void GatherControlsToCfg() {
    if (!g_mainWnd) return;
    auto get = [&](UINT id) {
        HWND c = GetDlgItem(g_mainWnd, id);
        return ChkOf(c);
    };
    g_cfg.tapMode = get(IDC_TAP);
    g_cfg.restoreClip = get(IDC_RESTORE);
    g_cfg.appendSpace = get(IDC_APPEND);
    g_cfg.spokenPunct = get(IDC_SPOKEN);
    g_cfg.removeFillers = get(IDC_FILLERS);
    g_cfg.smartCaps = get(IDC_CAPS);
    g_cfg.apiEnabled = get(IDC_API);
    if (HWND th = GetDlgItem(g_mainWnd, IDC_THEME)) {
        LRESULT s = SendMessageW(th, CB_GETCURSEL, 0, 0);
        g_cfg.theme = s == 1 ? "dark" : s == 2 ? "light" : "auto";
    }
    if (GetDlgItem(g_mainWnd, IDC_PILLBOT)) g_cfg.pillPosition = get(IDC_PILLBOT) ? "bottom" : "top";
    if (GetDlgItem(g_mainWnd, IDC_STARTUP)) {
        bool want = get(IDC_STARTUP);
        if (want != g_cfg.startWithWindows) {
            g_cfg.startWithWindows = want;
            SetStartWithWindows(want);
        }
    }
    HWND port = GetDlgItem(g_mainWnd, IDC_APIPORT);
    if (port) {
        wchar_t b[32]{};
        GetWindowTextW(port, b, 32);
        int v = _wtoi(b);
        if (v >= 1024 && v <= 65535) g_cfg.apiPort = v;
    }
    HWND lang = GetDlgItem(g_mainWnd, IDC_LANG);
    if (lang) {
        LRESULT sel = SendMessageW(lang, CB_GETCURSEL, 0, 0);
        if (sel >= 0 && sel < (LRESULT)(sizeof(kLangOpts) / sizeof(kLangOpts[0]))) {
            g_cfg.language = kLangOpts[sel].code;
            std::string primary = g_cfg.language.substr(0, 2);
            if (!primary.empty() && primary != g_cfg.neuralLanguage) {
                g_cfg.neuralLanguage = primary;
                ResetNeural();
            }
        }
    }
    HWND mdl = GetDlgItem(g_mainWnd, IDC_MODEL);
    if (mdl) {
        LRESULT sel = SendMessageW(mdl, CB_GETCURSEL, 0, 0);
        if (sel >= 0 && sel < (LRESULT)g_modelNames.size() && g_modelNames[(size_t)sel] != Wide(g_cfg.neuralModel)) {
            g_cfg.neuralModel = Narrow(g_modelNames[(size_t)sel]);
            g_cfg.neuralModelDir = g_cfg.exeDir + L"\\models\\" + g_modelNames[(size_t)sel];
            ResetNeural();
            Log("neural model changed in settings");
        }
    }
    HWND gr = GetDlgItem(g_mainWnd, IDC_GRAMMAR);
    if (gr) {
        LRESULT sel = SendMessageW(gr, CB_GETCURSEL, 0, 0);
        if (sel >= 0 && sel < 3) g_cfg.grammar = kGrammarCodes[sel];
    }
    HWND script = GetDlgItem(g_mainWnd, IDC_SCRIPTEDIT);
    if (script) {
        int n = GetWindowTextLengthW(script);
        if (n > 0) {
            std::wstring s((size_t)n + 1, L'\0');
            GetWindowTextW(script, s.data(), n + 1);
            s.resize((size_t)n);
            g_cfg.scriptCmd = TrimW(s);
        } else g_cfg.scriptCmd.clear();
    }
}
static void SwitchPage(int page) {
    g_uiPage = page;
    for (int p = 0; p < 6; p++)
        for (HWND c : g_pgCtrl[p]) ShowWindow(c, (p == page) ? SW_SHOW : SW_HIDE);
    if (page == 1 && g_mainWnd) {
        g_histSearch = GetDlgItem(g_mainWnd, IDC_HISTSEARCH);
        g_histText = GetDlgItem(g_mainWnd, IDC_HISTLIST);
        RefreshHistoryView();
    }
    if (page == 4 && g_mainWnd) {
        HWND lb = GetDlgItem(g_mainWnd, IDC_MEETLIST);
        if (lb) {
            SendMessageW(lb, LB_RESETCONTENT, 0, 0);
            g_meetingListIds.clear();
            auto entries = LoadEntries();
            for (size_t i = entries.size(); i-- > 0;) {
                if (entries[i].kind != "meeting") continue;
                std::wstring row = Wide(entries[i].id + "  " + entries[i].timestamp + "  " + entries[i].title);
                SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)row.c_str());
                g_meetingListIds.push_back(Wide(entries[i].id));
            }
        }
    }
    SyncControlsFromCfg();
    if (g_mainWnd) InvalidateRect(g_mainWnd, nullptr, FALSE);
}
static void UiDrawText(HDC hdc, const std::wstring& text, int x, int y, int w, int h,
                       HFONT font, COLORREF color, DWORD flags = DT_LEFT | DT_WORDBREAK) {
    HFONT old = (HFONT)SelectObject(hdc, font ? font : g_uiFont);
    SetTextColor(hdc, color);
    SetBkMode(hdc, TRANSPARENT);
    RECT rc{x, y, x + w, y + h};
    DrawTextW(hdc, text.c_str(), -1, &rc, flags);
    SelectObject(hdc, old);
}
static void UiCard(HDC hdc, int x, int y, int w, int h) {
    HRGN rgn = CreateRoundRectRgn(x, y, x + w, y + h, 18, 18);
    HBRUSH fill = CreateSolidBrush(g_P.card);
    FillRgn(hdc, rgn, fill);
    DeleteObject(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, g_P.border);
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    RoundRect(hdc, x, y, x + w, y + h, 18, 18);
    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldBrush);
    DeleteObject(pen);
    DeleteObject(rgn);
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
static int g_clipL = 0, g_clipR = 1 << 20;
static void PxBlend(uint32_t* buf, int w, int h, int x, int y, Rgb c, float a) {
    if (x < g_clipL || x >= g_clipR || x < 0 || y < 0 || x >= w || y >= h || a <= 0.003f) return;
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
    ya = std::max((int)floorf(y0), 0);
    yb = std::min((int)ceilf(y1), h - 1);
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
static void StepPetals(int w, int h) {
    for (auto& p : g_petals) {
        p.phase += 0.045f;
        p.x += p.vx + sinf(p.phase) * 0.6f;
        p.y += p.vy;
        p.rot += p.vr;
        if (p.y > h + 40 || p.x > w + 50) SpawnPetal(p, w, h, false);
    }
}
static std::vector<uint32_t> g_bgStatic;
static HDC g_bgDc = nullptr;
static HBITMAP g_bgBmp = nullptr;
static uint32_t* g_bgBits = nullptr;
static int g_bgW = 0, g_bgH = 0;
static void BuildBackdrop(int w, int h) {
    g_bgStatic.assign((size_t)w * h, 0);
    uint32_t* b = g_bgStatic.data();
    const bool dk = g_P.dark;
    Rgb pageT = dk ? Rgb{37, 20, 43} : Rgb{255, 234, 244}, pageB = dk ? Rgb{26, 14, 31} : Rgb{255, 248, 252};
    Rgb sideT = dk ? Rgb{27, 14, 32} : Rgb{255, 208, 228}, sideB = dk ? Rgb{18, 9, 22} : Rgb{255, 236, 245};
    Rgb edge = ToRgb(g_P.border);
    for (int y = 0; y < h; y++) {
        float k = h > 1 ? (float)y / (h - 1) : 0.0f;
        Rgb pc = LerpRgb(pageT, pageB, k), sc = LerpRgb(sideT, sideB, k);
        uint32_t pv = ((uint32_t)pc.r << 16) | ((uint32_t)pc.g << 8) | (uint32_t)pc.b;
        uint32_t sv = ((uint32_t)sc.r << 16) | ((uint32_t)sc.g << 8) | (uint32_t)sc.b;
        uint32_t ev = ((uint32_t)edge.r << 16) | ((uint32_t)edge.g << 8) | (uint32_t)edge.b;
        for (int x = 0; x < w; x++) b[(size_t)y * w + x] = x < 221 ? sv : (x == 221 ? ev : pv);
    }
    // soft out of focus lights in the page, the way an anime sky has them
    g_clipL = 222; g_clipR = 1 << 20;
    const Rgb bokehA = dk ? Rgb{255, 143, 177} : Rgb{255, 255, 255}, bokehB = dk ? Rgb{255, 190, 214} : Rgb{255, 190, 214};
    const struct { float fx, y, r, a; int tone; } bokeh[] = {
        {0.60f, 150, 46, 0.30f, 0}, {0.78f, 238, 30, 0.26f, 1}, {0.92f, 120, 26, 0.30f, 0}, {0.52f, 560, 40, 0.24f, 1},
        {0.88f, 470, 58, 0.22f, 0}, {0.70f, 640, 26, 0.26f, 1}, {0.97f, 600, 34, 0.24f, 0}, {0.46f, 330, 22, 0.22f, 1}};
    for (auto& o : bokeh) BgDisc(b, w, h, o.fx * w, o.y, o.r, o.r * 0.7f, o.tone ? bokehB : bokehA, dk ? o.a * 0.45f : o.a);
    const Rgb wood = dk ? Rgb{140, 90, 104} : Rgb{118, 74, 82};
    const Rgb bOut = dk ? Rgb{255, 214, 230} : Rgb{250, 164, 200}, bIn = dk ? Rgb{240, 120, 162} : Rgb{226, 84, 134};
    const Rgb heart = dk ? Rgb{255, 196, 120} : Rgb{206, 52, 104};
    // a branch coming in from the top right corner of the page
    {
        float W = (float)w;
        BgTwig(b, w, h, {W + 30, -24}, {W - 140, 6}, {W - 260, 40}, {W - 380, 118}, 6.0f, 1.6f, wood);
        BgTwig(b, w, h, {W - 150, 8}, {W - 170, 50}, {W - 190, 90}, {W - 202, 130}, 3.0f, 1.1f, wood);
        BgTwig(b, w, h, {W - 262, 42}, {W - 296, 28}, {W - 330, 14}, {W - 352, 8}, 2.6f, 1.0f, wood);
        BgTwig(b, w, h, {W - 84, -2}, {W - 92, 38}, {W - 80, 70}, {W - 98, 104}, 3.0f, 1.1f, wood);
        const struct { float dx, y, r, rot; } bl[] = {
            {368, 124, 10, 0.3f}, {336, 108, 14, 1.1f}, {352, 12, 11, 0.7f}, {320, 20, 13, 2.0f}, {288, 82, 17, 0.2f},
            {246, 56, 16, 1.4f}, {204, 128, 12, 0.9f}, {196, 94, 14, 2.3f}, {168, 52, 15, 0.5f}, {132, 62, 13, 1.7f},
            {112, 30, 14, 0.1f}, {96, 106, 12, 1.2f}, {72, 24, 17, 2.6f}, {150, 14, 11, 0.8f}, {212, 62, 11, 1.9f}};
        for (auto& o : bl) BgBlossom(b, w, h, W - o.dx, o.y, o.r, o.rot, bOut, bIn, heart, 1.0f);
        const struct { float dx, y; } buds[] = {{262, 30}, {306, 56}, {186, 20}, {128, 88}, {356, 70}, {60, 60}};
        for (auto& o : buds) BgDisc(b, w, h, W - o.dx, o.y, 3.6f, 1.0f, bIn, 1.0f);
    }
    // and one climbing out of the bottom left of the sidebar
    g_clipL = 0; g_clipR = 221;
    {
        float H = (float)h;
        BgTwig(b, w, h, {-14, H + 10}, {30, H - 40}, {90, H - 82}, {170, H - 140}, 5.0f, 1.6f, wood);
        BgTwig(b, w, h, {70, H - 70}, {96, H - 66}, {116, H - 58}, {134, H - 48}, 2.6f, 1.0f, wood);
        BgTwig(b, w, h, {118, H - 100}, {128, H - 120}, {126, H - 136}, {120, H - 154}, 2.6f, 1.0f, wood);
        BgTwig(b, w, h, {30, H - 40}, {44, H - 66}, {46, H - 90}, {40, H - 114}, 2.6f, 1.0f, wood);
        const struct { float x, dy, r, rot; } bl[] = {
            {132, 50, 11, 0.4f}, {120, 152, 12, 1.2f}, {40, 114, 11, 0.9f}, {96, 66, 9, 2.0f}, {170, 140, 14, 0.1f},
            {150, 108, 10, 1.5f}, {60, 60, 10, 0.6f}, {22, 66, 8, 2.2f}};
        for (auto& o : bl) BgBlossom(b, w, h, o.x, H - o.dy, o.r, o.rot, bOut, bIn, heart, 1.0f);
        const struct { float x, dy; } buds[] = {{20, 22}, {80, 96}, {104, 100}, {112, 124}};
        for (auto& o : buds) BgDisc(b, w, h, o.x, H - o.dy, 3.4f, 1.0f, bIn, 1.0f);
    }
    // the logo: a pink tile with a white blossom
    g_clipL = 0; g_clipR = 1 << 20;
    BgRoundRect(b, w, h, 28, 30, 60, 62, 10, ToRgb(g_P.accent));
    BgBlossom(b, w, h, 44.0f, 46.5f, 12.5f, -1.5708f, Rgb{255, 255, 255}, Rgb{255, 226, 238}, ToRgb(g_P.accentPress), 1.0f);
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
        BgPetal(g_bgBits, w, h, p.x, p.y, p.len, p.len * 0.62f, p.rot, p.tone ? tipB : tipA, p.tone ? baseB : baseA,
                big ? 0.55f : 0.93f, big ? 3.2f : 1.0f);
    }
}
static void DrawNavIcon(HDC hdc, int index, int x, int y, COLORREF color) {
    HPEN pen = CreatePen(PS_SOLID, 2, color);
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    switch (index) {
    case 0: // microphone
        RoundRect(hdc, x + 6, y, x + 16, y + 18, 8, 8);
        MoveToEx(hdc, x + 4, y + 20, nullptr);
        LineTo(hdc, x + 18, y + 20);
        MoveToEx(hdc, x + 11, y + 20, nullptr);
        LineTo(hdc, x + 11, y + 25);
        break;
    case 1: // clock
        Ellipse(hdc, x + 1, y + 1, x + 21, y + 21);
        MoveToEx(hdc, x + 11, y + 11, nullptr);
        LineTo(hdc, x + 11, y + 11);
        LineTo(hdc, x + 11, y + 6);
        MoveToEx(hdc, x + 11, y + 11, nullptr);
        LineTo(hdc, x + 15, y + 13);
        break;
    case 2: // sliders
        for (int i = 0; i < 3; i++) {
            int yy = y + 4 + i * 7;
            MoveToEx(hdc, x, yy, nullptr);
            LineTo(hdc, x + 22, yy);
            int kx = x + 5 + (i * 6) % 13;
            Ellipse(hdc, kx - 3, yy - 3, kx + 3, yy + 3);
        }
        break;
    case 3: // chip
        RoundRect(hdc, x + 5, y + 5, x + 17, y + 17, 3, 3);
        for (int i = 0; i < 3; i++) {
            int p = x + 8 + i * 3;
            MoveToEx(hdc, p, y + 5, nullptr); LineTo(hdc, p, y + 1);
            MoveToEx(hdc, p, y + 17, nullptr); LineTo(hdc, p, y + 21);
            MoveToEx(hdc, x + 5, p, nullptr); LineTo(hdc, x + 1, p);
            MoveToEx(hdc, x + 17, p, nullptr); LineTo(hdc, x + 21, p);
        }
        break;
    case 4: // people
        Ellipse(hdc, x + 3, y + 2, x + 11, y + 10);
        Arc(hdc, x + 1, y + 10, x + 13, y + 22, x + 1, y + 16, x + 13, y + 16);
        Ellipse(hdc, x + 12, y + 4, x + 18, y + 10);
        Arc(hdc, x + 11, y + 11, x + 21, y + 21, x + 11, y + 16, x + 21, y + 16);
        break;
    default: // gear
        Ellipse(hdc, x + 7, y + 7, x + 15, y + 15);
        for (int i = 0; i < 6; i++) {
            double a = i * 3.14159265 / 3.0;
            int x1 = x + 11 + (int)(5 * cos(a));
            int y1 = y + 11 + (int)(5 * sin(a));
            int x2 = x + 11 + (int)(10 * cos(a));
            int y2 = y + 11 + (int)(10 * sin(a));
            MoveToEx(hdc, x1, y1, nullptr);
            LineTo(hdc, x2, y2);
        }
        break;
    }
    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldBrush);
    DeleteObject(pen);
}
// owner drawn controls copy the backdrop that sits behind them, so the gradient shows through
static void BackdropBehind(HWND item, HDC hdc, const RECT& rc) {
    if (!g_bgBits || !g_bgDc) return;
    POINT o{0, 0};
    MapWindowPoints(item, GetParent(item), &o, 1);
    BitBlt(hdc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, g_bgDc, o.x + rc.left, o.y + rc.top, SRCCOPY);
}
static LRESULT CALLBACK MainUiProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CTLCOLORBTN || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT ||
        msg == WM_CTLCOLORLISTBOX) {
        static HBRUSH darkBrush = CreateSolidBrush(g_P.field);
        HDC hdc = (HDC)wp;
        SetTextColor(hdc, g_P.text);
        SetBkColor(hdc, g_P.field);
        SetBkMode(hdc, OPAQUE);
        return (LRESULT)darkBrush;
    }
    switch (msg) {
    case WM_CREATE: {
        SetTimer(hwnd, IDT_UIHOVER, 40, nullptr);
        g_uiFont = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH, L"Segoe UI");
        g_uiFontSmall = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                    OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                    DEFAULT_PITCH, L"Segoe UI");
        g_uiFontTitle = CreateFontW(-30, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                    OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                    DEFAULT_PITCH, L"Segoe UI");
        const DWORD chk = BS_OWNERDRAW; // drawn as a switch
        // page 0: dictate
        MakeUiCtrl(hwnd, L"BUTTON", L"Tap to talk (press the hotkey once to start, again to stop)", chk, 262, 196, 660, 28, IDC_TAP, 0);
        MakeUiCtrl(hwnd, L"BUTTON", L"Restore the clipboard after paste", chk, 262, 232, 660, 28, IDC_RESTORE, 0);
        MakeUiCtrl(hwnd, L"BUTTON", L"Add a trailing space after dictation", chk, 262, 268, 660, 28, IDC_APPEND, 0);
        MakeUiCtrl(hwnd, L"BUTTON", L"Start dictation", BS_OWNERDRAW, 262, 330, 230, 46, IDC_TESTMIC, 0);
        MakeUiCtrl(hwnd, L"BUTTON", L"Open lily.ini", BS_OWNERDRAW, 512, 330, 220, 46, IDC_OPENCONFIG, 0);
        MakeUiCtrl(hwnd, L"BUTTON", L"Preview the bar", BS_OWNERDRAW, 748, 330, 200, 46, IDC_PREVIEW, 0);
        // page 1: history
        MakeUiCtrl(hwnd, L"EDIT", L"", ES_AUTOHSCROLL, 262, 124, 688, 34, IDC_HISTSEARCH, 1);
        MakeUiCtrl(hwnd, L"LISTBOX", L"", WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 262, 172, 688, 380, IDC_HISTLIST, 1);
        MakeUiCtrl(hwnd, L"BUTTON", L"Copy", BS_OWNERDRAW, 262, 568, 150, 42, IDC_HISTCOPY, 1);
        MakeUiCtrl(hwnd, L"BUTTON", L"Delete", BS_OWNERDRAW, 428, 568, 150, 42, IDC_HISTDEL, 1);
        MakeUiCtrl(hwnd, L"BUTTON", L"Refresh", BS_OWNERDRAW, 594, 568, 150, 42, IDC_REFRESH, 1);
        MakeUiCtrl(hwnd, L"BUTTON", L"Open file", BS_OWNERDRAW, 760, 568, 190, 42, IDC_OPENHISTORY, 1);
        // page 2: output
        MakeUiCtrl(hwnd, L"BUTTON", L"Spoken punctuation (period, comma, new line)", chk, 262, 132, 660, 28, IDC_SPOKEN, 2);
        MakeUiCtrl(hwnd, L"BUTTON", L"Remove filler words (um, uh)", chk, 262, 168, 660, 28, IDC_FILLERS, 2);
        MakeUiCtrl(hwnd, L"BUTTON", L"Capitalize sentence starts and the word I", chk, 262, 204, 660, 28, IDC_CAPS, 2);
        MakeUiCtrl(hwnd, L"BUTTON", L"Open replacements.txt", BS_OWNERDRAW, 262, 356, 260, 44, IDC_OPENREPL, 2);
        MakeUiCtrl(hwnd, L"BUTTON", L"Open vocabulary.txt", BS_OWNERDRAW, 542, 356, 240, 44, IDC_OPENVOCAB, 2);
        MakeUiCtrl(hwnd, L"EDIT", L"", ES_AUTOHSCROLL, 262, 466, 688, 32, IDC_SCRIPTEDIT, 2);
        if (HWND gr = MakeUiCtrl(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 262, 548, 320, 120, IDC_GRAMMAR, 2)) {
            for (auto* label : kGrammarLabels) SendMessageW(gr, CB_ADDSTRING, 0, (LPARAM)label);
            SendMessageW(gr, CB_SETCURSEL, 1, 0);
        }
        // page 3: engines
        MakeUiCtrl(hwnd, L"BUTTON", L"SAPI (Windows built in, tiny footprint)", BS_OWNERDRAW, 262, 150, 560, 30, IDC_ENGSAPI, 3);
        MakeUiCtrl(hwnd, L"BUTTON", L"Neural model (sherpa-onnx, loads on first use)", BS_OWNERDRAW, 262, 190, 640, 30, IDC_ENGNEURAL, 3);
        if (HWND lang = MakeUiCtrl(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 262, 262, 440, 300, IDC_LANG, 3)) {
            for (auto& o : kLangOpts) SendMessageW(lang, CB_ADDSTRING, 0, (LPARAM)o.label);
            SendMessageW(lang, CB_SETCURSEL, 0, 0);
        }
        MakeUiCtrl(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 262, 336, 440, 200, IDC_MODEL, 3);
        MakeUiCtrl(hwnd, L"BUTTON", L"Download neural files", BS_OWNERDRAW, 262, 512, 280, 46, IDC_FETCHNEURAL, 3);
        MakeUiCtrl(hwnd, L"BUTTON", L"Open models folder", BS_OWNERDRAW, 562, 512, 230, 46, IDC_OPENMODELS, 3);
        // page 4: meetings
        MakeUiCtrl(hwnd, L"BUTTON", L"Start meeting", BS_OWNERDRAW, 262, 140, 280, 48, IDC_MEETINGBTN, 4);
        MakeUiCtrl(hwnd, L"BUTTON", L"Open meetings folder", BS_OWNERDRAW, 562, 140, 250, 48, IDC_OPENMEET, 4);
        MakeUiCtrl(hwnd, L"LISTBOX", L"", WS_VSCROLL | LBS_NOTIFY, 262, 214, 688, 340, IDC_MEETLIST, 4);
        // page 5: settings
        MakeUiCtrl(hwnd, L"BUTTON", L"Hotkey: F9", BS_OWNERDRAW, 262, 150, 320, 46, IDC_CAPTURE, 5);
        if (HWND th = MakeUiCtrl(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 610, 158, 240, 200, IDC_THEME, 5)) {
            for (auto* label : {L"Match Windows", L"Night sakura", L"Day sakura"}) SendMessageW(th, CB_ADDSTRING, 0, (LPARAM)label);
            SendMessageW(th, CB_SETCURSEL, 0, 0);
        }
        MakeUiCtrl(hwnd, L"BUTTON", L"Run the local HTTP API (127.0.0.1)", chk, 262, 232, 560, 28, IDC_API, 5);
        MakeUiCtrl(hwnd, L"EDIT", L"17890", ES_AUTOHSCROLL, 262, 278, 140, 32, IDC_APIPORT, 5);
        MakeUiCtrl(hwnd, L"BUTTON", L"Start lily when I sign in to Windows", chk, 262, 328, 560, 28, IDC_STARTUP, 5);
        MakeUiCtrl(hwnd, L"BUTTON", L"Show the bar at the bottom of the screen instead of the top", chk, 262, 364, 640, 28, IDC_PILLBOT, 5);
        MakeUiCtrl(hwnd, L"BUTTON", L"Save settings", BS_OWNERDRAW, 262, 414, 230, 46, IDC_SAVE, 5);
        for (UINT id : {IDC_HISTSEARCH, IDC_SCRIPTEDIT, IDC_APIPORT})
            if (HWND e = GetDlgItem(hwnd, id)) SendMessageW(e, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(10, 10));
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC realDc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        // everything is drawn off screen and copied once, so falling petals do not flicker
        HDC hdc = CreateCompatibleDC(realDc);
        HBITMAP backBmp = CreateCompatibleBitmap(realDc, rc.right, rc.bottom);
        HGDIOBJ oldBack = SelectObject(hdc, backBmp);
        EnsureBackdrop(rc.right, rc.bottom);
        if (g_bgBits) {
            memcpy(g_bgBits, g_bgStatic.data(), g_bgStatic.size() * sizeof(uint32_t));
            DrawFallingPetals(g_bgW, g_bgH);
            BitBlt(hdc, 0, 0, rc.right, rc.bottom, g_bgDc, 0, 0, SRCCOPY);
        }
        {
            // a thin pink frame around the text boxes and lists, since the native border is grey
            static const UINT frameIds[] = {IDC_HISTSEARCH, IDC_HISTLIST, IDC_SCRIPTEDIT, IDC_APIPORT, IDC_MEETLIST};
            HPEN fp = CreatePen(PS_SOLID, 1, g_P.border2);
            HGDIOBJ fo = SelectObject(hdc, fp);
            HGDIOBJ fb = SelectObject(hdc, GetStockObject(NULL_BRUSH));
            for (UINT id : frameIds) {
                HWND c = GetDlgItem(hwnd, id);
                if (!c || !IsWindowVisible(c)) continue;
                RECT cr{};
                GetWindowRect(c, &cr);
                MapWindowPoints(nullptr, hwnd, (POINT*)&cr, 2);
                RoundRect(hdc, cr.left - 1, cr.top - 1, cr.right + 1, cr.bottom + 1, 8, 8);
            }
            SelectObject(hdc, fo);
            SelectObject(hdc, fb);
            DeleteObject(fp);
        }
        UiDrawText(hdc, L"lily", 68, 28, 150, 40, g_uiFontTitle, g_P.textHi, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        UiDrawText(hdc, Narrow(kVersion).empty() ? L"" : (std::wstring(L"v") + kVersion + L"  local"),
                   68, 68, 160, 22, g_uiFontSmall, g_P.faint, DT_LEFT | DT_SINGLELINE);
        const wchar_t* nav[] = {L"Dictate", L"History", L"Output", L"Engines", L"Meetings", L"Settings"};
        for (int i = 0; i < 6; i++) {
            int y = 132 + i * 48;
            if (i == g_uiPage || i == g_hoverNav) {
                HRGN rgn = CreateRoundRectRgn(16, y - 6, 206, y + 34, 12, 12);
                HBRUSH fill = CreateSolidBrush(i == g_uiPage ? g_P.navActive : g_P.hover);
                FillRgn(hdc, rgn, fill);
                DeleteObject(fill);
                DeleteObject(rgn);
            }
            if (i == g_uiPage) {
                HRGN bar = CreateRoundRectRgn(8, y, 12, y + 28, 4, 4);
                HBRUSH ab = CreateSolidBrush(g_P.accent);
                FillRgn(hdc, bar, ab);
                DeleteObject(ab);
                DeleteObject(bar);
            }
            DrawNavIcon(hdc, i, 30, y + 2, i == g_uiPage ? g_P.accentHi : g_P.muted);
            UiDrawText(hdc, nav[i], 66, y, 130, 28, g_uiFont, i == g_uiPage ? g_P.textHi : g_P.muted,
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        const wchar_t* titles[] = {L"Dictate", L"History", L"Output steps", L"Engines", L"Meetings", L"Settings"};
        const wchar_t* subs[] = {
            L"Hold the hotkey, talk, let go. Text lands at the cursor.",
            L"Every dictation, newest first. Type to filter, select a row to copy or delete it.",
            L"Clean the text up before it is pasted. Runs in this order.",
            L"Pick the recognizer. Neural loads on first use only.",
            L"Mic and system audio, transcribed when you stop.",
            L"Hotkey, API, and the things saved in lily.ini."};
        UiDrawText(hdc, titles[g_uiPage], 250, 34, 700, 42, g_uiFontTitle, g_P.textHi, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        UiDrawText(hdc, subs[g_uiPage], 250, 78, 700, 24, g_uiFontSmall, g_P.muted, DT_LEFT | DT_SINGLELINE);
        if (g_uiPage == 0) {
            UiCard(hdc, 250, 118, 700, 62);
            std::wstring line1 = std::wstring(L"Engine: ") +
                (g_cfg.neuralEngine ? L"Neural Whisper (sherpa-onnx)" : L"SAPI (Windows built in)");
            std::wstring line2 = L"Hotkey: " + HotkeyName(g_cfg.hotkeyVk) +
                (g_cfg.tapMode ? L" (tap to start and stop)" : L" (hold to talk)");
            UiDrawText(hdc, line1, 274, 130, 650, 26, g_uiFont, g_P.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            UiDrawText(hdc, line2, 274, 156, 650, 26, g_uiFontSmall, g_P.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            {
                HRGN pill = CreateRoundRectRgn(762, 132, 932, 162, 14, 14);
                HBRUSH pillFill = CreateSolidBrush(g_listening ? g_P.listenBg : (g_enabled ? g_P.okBg : g_P.warnBg));
                FillRgn(hdc, pill, pillFill);
                DeleteObject(pillFill);
                DeleteObject(pill);
                UiDrawText(hdc, g_listening ? L"listening" : (g_enabled ? L"ready" : L"paused"),
                           762, 134, 170, 26, g_uiFontSmall, g_listening ? g_P.text : (g_enabled ? g_P.okFg : g_P.text),
                           DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            UiDrawText(hdc, L"Idle footprint stays small. The neural engine loads on first use and is freed back to the OS only when lily exits.",
                       262, 400, 688, 52, g_uiFontSmall, g_P.muted);
            UiDrawText(hdc, L"Esc while the hotkey is held throws the current dictation away. Ctrl+Alt+V pastes the last one again. Ctrl+Alt+M toggles a meeting. Ctrl+Alt+A opens annotate.",
                       262, 458, 688, 52, g_uiFontSmall, g_P.muted);
        } else if (g_uiPage == 2) {
            UiCard(hdc, 250, 252, 700, 92);
            UiDrawText(hdc, L"replacements.txt holds one rule per line: from => to. vocabulary.txt is the same format, for names the recognizer keeps misspelling. A file called replacements-chrome.exe.txt only applies while Chrome has focus.",
                       274, 264, 652, 72, g_uiFontSmall, g_P.muted);
            UiDrawText(hdc, L"Script step (runs last, stdin in, stdout out):", 262, 432, 688, 26, g_uiFont, g_P.text, DT_LEFT | DT_SINGLELINE);
            UiDrawText(hdc, L"Transcript grammar:", 262, 514, 300, 24, g_uiFont, g_P.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        } else if (g_uiPage == 3) {
            UiDrawText(hdc, L"Recognition language:", 262, 236, 500, 24, g_uiFont, g_P.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            UiDrawText(hdc, L"Neural model:", 262, 308, 500, 24, g_uiFont, g_P.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            UiCard(hdc, 250, 392, 700, 100);
            std::wstring dll = g_cfg.exeDir + L"\\sherpa\\sherpa-onnx-c-api.dll";
            ModelFiles mf = FindModelFiles(g_cfg.neuralModelDir);
            std::wstring s1 = FileExistsW(dll) ? L"Runtime: sherpa-onnx DLL found." : L"Runtime: missing. Use Download neural files below.";
            std::wstring s2 = mf.ok ? (mf.transducer ? L"Model: transducer (parakeet style) found." : L"Model: whisper found.")
                                    : L"Model: missing. Use Download neural files below.";
            UiDrawText(hdc, s1, 274, 402, 650, 26, g_uiFont, g_P.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            UiDrawText(hdc, s2, 274, 432, 650, 26, g_uiFont, g_P.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            UiDrawText(hdc, L"Folder: " + g_cfg.neuralModelDir, 274, 462, 650, 22, g_uiFontSmall, g_P.muted, DT_LEFT | DT_SINGLELINE);
        } else if (g_uiPage == 5) {
            UiCard(hdc, 250, 488, 700, 64);
            UiDrawText(hdc, L"API port changes need a restart. Engine, hotkey, and output settings apply right away. Save writes everything to lily.ini.",
                       274, 500, 652, 44, g_uiFontSmall, g_P.muted);
            UiDrawText(hdc, L"Theme (applies on next start)", 610, 128, 330, 26, g_uiFontSmall, g_P.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            UiDrawText(hdc, L"API port", 420, 280, 200, 26, g_uiFontSmall, g_P.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        BitBlt(realDc, 0, 0, rc.right, rc.bottom, hdc, 0, 0, SRCCOPY);
        SelectObject(hdc, oldBack);
        DeleteObject(backBmp);
        DeleteDC(hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DRAWITEM: {
        auto* dis = (DRAWITEMSTRUCT*)lp;
        if (dis->CtlType != ODT_BUTTON) return TRUE;
        HDC hdc = dis->hDC;
        RECT rc = dis->rcItem;
        BackdropBehind(dis->hwndItem, hdc, rc);
        if (IsRadioId(dis->CtlID)) {
            bool on = ChkOf(dis->hwndItem);
            int cy = (rc.top + rc.bottom) / 2;
            HPEN rp = CreatePen(PS_SOLID, 2, on ? g_P.accent : g_P.faint);
            HGDIOBJ op = SelectObject(hdc, rp);
            HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
            Ellipse(hdc, rc.left + 3, cy - 9, rc.left + 21, cy + 9);
            SelectObject(hdc, op); SelectObject(hdc, ob);
            DeleteObject(rp);
            if (on) {
                HBRUSH dot = CreateSolidBrush(g_P.accent);
                HGDIOBJ ob2 = SelectObject(hdc, dot);
                HGDIOBJ op2 = SelectObject(hdc, GetStockObject(NULL_PEN));
                Ellipse(hdc, rc.left + 8, cy - 4, rc.left + 17, cy + 5);
                SelectObject(hdc, ob2); SelectObject(hdc, op2);
                DeleteObject(dot);
            }
            wchar_t lb[256]{};
            GetWindowTextW(dis->hwndItem, lb, 256);
            RECT tr{rc.left + 32, rc.top, rc.right, rc.bottom};
            HFONT of = (HFONT)SelectObject(hdc, g_uiFont);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, g_P.text);
            DrawTextW(hdc, lb, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(hdc, of);
            return TRUE;
        }
        if (IsToggleId(dis->CtlID)) {
            bool on = ChkOf(dis->hwndItem);
            int cy = (rc.top + rc.bottom) / 2;
            HRGN track = CreateRoundRectRgn(rc.left + 2, cy - 11, rc.left + 44, cy + 11, 22, 22);
            HBRUSH tf = CreateSolidBrush(on ? g_P.accent : g_P.trackOff);
            FillRgn(hdc, track, tf);
            DeleteObject(tf); DeleteObject(track);
            int kx = on ? rc.left + 25 : rc.left + 6;
            HBRUSH kb = CreateSolidBrush(g_P.knob);
            HGDIOBJ ob = SelectObject(hdc, kb);
            HGDIOBJ op = SelectObject(hdc, GetStockObject(NULL_PEN));
            Ellipse(hdc, kx, cy - 8, kx + 17, cy + 9);
            SelectObject(hdc, ob); SelectObject(hdc, op);
            DeleteObject(kb);
            wchar_t lb[256]{};
            GetWindowTextW(dis->hwndItem, lb, 256);
            RECT tr{rc.left + 56, rc.top, rc.right, rc.bottom};
            HFONT of = (HFONT)SelectObject(hdc, g_uiFontSmall);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, g_P.text);
            DrawTextW(hdc, lb, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            SelectObject(hdc, of);
            return TRUE;
        }
        HRGN rgn = CreateRoundRectRgn(rc.left, rc.top, rc.right, rc.bottom, 12, 12);
        bool accent = (dis->CtlID == IDC_TESTMIC || dis->CtlID == IDC_SAVE);
        bool hot = dis->CtlID == g_hoverCtl;
        HBRUSH fill = CreateSolidBrush((dis->itemState & ODS_SELECTED)
                                           ? (accent ? g_P.accentPress : g_P.btnPress)
                                           : (accent ? (hot ? g_P.accentHi : g_P.accent) : (hot ? g_P.btnHover : g_P.btn)));
        FillRgn(hdc, rgn, fill);
        DeleteObject(fill);
        HPEN pen = CreatePen(PS_SOLID, 1, accent ? g_P.accent : g_P.border2);
        HGDIOBJ oldPen = SelectObject(hdc, pen);
        HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, 12, 12);
        SelectObject(hdc, oldPen);
        SelectObject(hdc, oldBrush);
        DeleteObject(pen);
        DeleteObject(rgn);
        wchar_t buf[256]{};
        GetWindowTextW(dis->hwndItem, buf, 256);
        HFONT oldFont = (HFONT)SelectObject(hdc, g_uiFont);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, accent ? g_P.onAccent : g_P.textHi);
        DrawTextW(hdc, buf, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, oldFont);
        return TRUE;
    }
    case WM_COMMAND: {
        UINT id = LOWORD(wp);
        UINT code = HIWORD(wp);
        if (id == IDC_HISTSEARCH && code == EN_CHANGE) { RefreshHistoryView(); return 0; }
        if (id == IDC_MEETLIST && code == LBN_DBLCLK) {
            LRESULT sel = SendMessageW((HWND)lp, LB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < (LRESULT)g_meetingListIds.size()) {
                std::wstring path = g_cfg.meetingsDir + L"\\" + g_meetingListIds[(size_t)sel] + L".md";
                ShellExecuteW(hwnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            return 0;
        }
        if ((id == IDC_LANG || id == IDC_GRAMMAR || id == IDC_MODEL || id == IDC_THEME) && code == CBN_SELCHANGE) {
            GatherControlsToCfg();
            Log("language or grammar changed in settings");
            return 0;
        }
        if (code != BN_CLICKED) return 0;
        if (IsToggleId(id)) ChkSet((HWND)lp, !ChkOf((HWND)lp));
        switch (id) {
        case IDC_TAP: g_cfg.tapMode = ChkOf((HWND)lp); break;
        case IDC_RESTORE: g_cfg.restoreClip = ChkOf((HWND)lp); break;
        case IDC_APPEND: g_cfg.appendSpace = ChkOf((HWND)lp); break;
        case IDC_SPOKEN: g_cfg.spokenPunct = ChkOf((HWND)lp); break;
        case IDC_FILLERS: g_cfg.removeFillers = ChkOf((HWND)lp); break;
        case IDC_CAPS: g_cfg.smartCaps = ChkOf((HWND)lp); break;
        case IDC_API: g_cfg.apiEnabled = ChkOf((HWND)lp); break;
        case IDC_ENGSAPI: g_cfg.neuralEngine = false; Log("engine set to sapi"); SyncControlsFromCfg(); InvalidateRect(hwnd, nullptr, FALSE); break;
        case IDC_ENGNEURAL: g_cfg.neuralEngine = true; Log("engine set to neural"); SyncControlsFromCfg(); InvalidateRect(hwnd, nullptr, FALSE); break;
        case IDC_TESTMIC:
            if (g_listening && !g_finishing) PostMessageW(g_hwnd, WM_FINISH_LISTEN, 0, 0);
            else if (!g_listening && !g_finishing) StartListening();
            break;
        case IDC_OPENCONFIG:
            ShellExecuteW(hwnd, L"open", g_cfg.configPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case IDC_PREVIEW:
            if (!g_listening && !g_finishing && !g_previewing) {
                g_cfg.pillPosition = ChkOf(GetDlgItem(hwnd, IDC_PILLBOT)) ? "bottom" : "top";
                g_previewing = true;
                SetOverlayState(1);
                ShowOverlay(true);
                SetTimer(g_hwnd, IDT_OVERLAY, 33, nullptr);
                SetTimer(g_hwnd, IDT_PREVIEW1, 2800, nullptr);
            }
            break;
        case IDC_HISTCOPY:
        case IDC_HISTDEL: {
            HWND lb = GetDlgItem(hwnd, IDC_HISTLIST);
            LRESULT sel = lb ? SendMessageW(lb, LB_GETCURSEL, 0, 0) : LB_ERR;
            if (sel == LB_ERR || sel >= (LRESULT)g_histShown.size()) break;
            std::wstring line = g_histShown[(size_t)sel];
            if (id == IDC_HISTCOPY) {
                size_t close = line.rfind(L"] ");
                WriteClipboardText(TrimW(close == std::wstring::npos ? line : line.substr(close + 2)));
            } else {
                std::string kept;
                bool removed = false;
                for (auto& l : SplitLines(ReadTextFileUtf8(g_cfg.historyPath))) {
                    if (TrimW(l).empty()) continue;
                    if (!removed && l == line) { removed = true; continue; }
                    kept += Narrow(l) + "\n";
                }
                FILE* hf = nullptr;
                if (_wfopen_s(&hf, g_cfg.historyPath.c_str(), L"wb") == 0 && hf) { fwrite(kept.data(), 1, kept.size(), hf); fclose(hf); }
                g_histSearch = GetDlgItem(hwnd, IDC_HISTSEARCH);
                g_histText = lb;
                RefreshHistoryView();
            }
            break;
        }
        case IDC_REFRESH:
            g_histSearch = GetDlgItem(hwnd, IDC_HISTSEARCH);
            g_histText = GetDlgItem(hwnd, IDC_HISTLIST);
            RefreshHistoryView();
            break;
        case IDC_OPENHISTORY: {
            FILE* f = nullptr;
            if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"a") == 0 && f) fclose(f);
            ShellExecuteW(hwnd, L"open", g_cfg.historyPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case IDC_OPENREPL:
        case IDC_OPENVOCAB: {
            std::wstring pth = (id == IDC_OPENREPL) ? g_cfg.replacementsPath : g_cfg.vocabPath;
            FILE* f = nullptr;
            if (_wfopen_s(&f, pth.c_str(), L"a") == 0 && f) fclose(f);
            ShellExecuteW(hwnd, L"open", pth.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case IDC_FETCHNEURAL: {
            std::wstring cmd = L"powershell.exe -ExecutionPolicy Bypass -NoExit -File \"" +
                               g_cfg.exeDir + L"\\fetch-neural.ps1\"";
            STARTUPINFOW si{}; si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE,
                               nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            } else Log("fetch-neural.ps1 launch failed");
            break;
        }
        case IDC_OPENMODELS:
            ShellExecuteW(hwnd, L"open", g_cfg.neuralModelDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case IDC_MEETINGBTN:
            if (g_meetingRec) StopMeeting(); else StartMeeting();
            SetWindowTextW((HWND)lp, g_meetingRec ? L"Stop meeting" : L"Start meeting");
            break;
        case IDC_OPENMEET:
            EnsureDir(g_cfg.meetingsDir);
            ShellExecuteW(hwnd, L"open", g_cfg.meetingsDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case IDC_CAPTURE:
            g_capturingHotkey = true;
            SetWindowTextW((HWND)lp, L"Press a key... (Esc cancels)");
            SetFocus(hwnd);
            break;
        case IDC_SAVE:
            GatherControlsToCfg();
            SaveConfigToFile();
            Log("settings saved from main window");
            ShowBalloon(L"Settings saved to lily.ini");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (g_capturingHotkey) {
            if (wp == VK_ESCAPE) {
                g_capturingHotkey = false;
                SyncControlsFromCfg();
                return 0;
            }
            if (wp == VK_CONTROL || wp == VK_LCONTROL || wp == VK_RCONTROL ||
                wp == VK_MENU || wp == VK_LMENU || wp == VK_RMENU ||
                wp == VK_SHIFT || wp == VK_LSHIFT || wp == VK_RSHIFT ||
                wp == VK_LWIN || wp == VK_RWIN)
                return 0;
            g_cfg.hotkeyVk = (int)wp;
            g_capturingHotkey = false;
            SyncControlsFromCfg();
            InvalidateRect(hwnd, nullptr, FALSE);
            Log("hotkey changed in settings");
            return 0;
        }
        break;
    case WM_TIMER:
        if (wp == IDT_UIHOVER) {
            if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
                RECT cr{};
                GetClientRect(hwnd, &cr);
                if (g_petals.empty()) InitPetals(cr.right, cr.bottom);
                StepPetals(cr.right, cr.bottom);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            // hover is evaluated here and paints at once, no fade
            POINT pt{};
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            int nav = -1;
            if (pt.x >= 16 && pt.x <= 206)
                for (int i = 0; i < 6; i++) {
                    int ny = 132 + i * 48;
                    if (pt.y >= ny - 6 && pt.y <= ny + 34) nav = i;
                }
            UINT ctl = 0;
            HWND child = ChildWindowFromPointEx(hwnd, pt, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED);
            if (child && child != hwnd && IsOwnerDrawCtl(child) && !IsToggleId(GetDlgCtrlID(child)) && !IsRadioId(GetDlgCtrlID(child)))
                ctl = (UINT)GetDlgCtrlID(child);
            if (nav != g_hoverNav) {
                g_hoverNav = nav;
                RECT side{0, 0, 222, 700};
                InvalidateRect(hwnd, &side, FALSE);
            }
            if (ctl != g_hoverCtl) {
                UINT old = g_hoverCtl;
                g_hoverCtl = ctl;
                if (old) InvalidateRect(GetDlgItem(hwnd, old), nullptr, FALSE);
                if (ctl) InvalidateRect(GetDlgItem(hwnd, ctl), nullptr, FALSE);
            }
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && (g_hoverNav >= 0 || g_hoverCtl)) {
            SetCursor(LoadCursorW(nullptr, (LPCWSTR)(uintptr_t)32649)); // IDC_HAND
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        int x = (int)LOWORD(lp), y = (int)HIWORD(lp);
        if (x >= 16 && x <= 206) {
            for (int i = 0; i < 6; i++) {
                int ny = 132 + i * 48;
                if (y >= ny - 6 && y <= ny + 34) { SwitchPage(i); break; }
            }
        }
        return 0;
    }
    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, IDT_UIHOVER);
        g_mainWnd = nullptr;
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
    g_mainWnd = CreateWindowExW(0, L"LilySettingsWindow", L"lily - settings",
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                                g_offscreenUi ? -24000 : CW_USEDEFAULT, g_offscreenUi ? -24000 : CW_USEDEFAULT, 1020, 680,
                                nullptr, nullptr, g_hInst, nullptr);
    if (!g_mainWnd) return;
    {
        // dark title bar and caption colours (windows 10 2004 and later, ignored before that)
        static HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        typedef HRESULT (WINAPI *DwmSetFn)(HWND, DWORD, LPCVOID, DWORD);
        DwmSetFn setAttr = dwm ? (DwmSetFn)GetProcAddress(dwm, "DwmSetWindowAttribute") : nullptr;
        if (setAttr) {
            BOOL dark = g_P.dark ? TRUE : FALSE;
            COLORREF cap = g_P.side, txt = g_P.text;
            setAttr(g_mainWnd, 20, &dark, sizeof(dark));
            setAttr(g_mainWnd, 35, &cap, sizeof(cap));
            setAttr(g_mainWnd, 36, &txt, sizeof(txt));
        }
    }
    SwitchPage(0);
    if (g_offscreenUi) {
        ShowWindow(g_mainWnd, SW_SHOWNOACTIVATE); // far outside every monitor, only for rendering
    } else if (!g_headless) {
        ShowWindow(g_mainWnd, SW_SHOW);
        SetForegroundWindow(g_mainWnd);
    }
}

// tray -------------------------------------------------------------------------
static void AddTray() {
    memset(&g_nid, 0, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd; g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    // Prefer our own icon (dark tile + recording dot) shipped beside the exe.
    std::wstring icoPath = g_cfg.exeDir + L"\\lily.ico";
    g_nid.hIcon = (HICON)LoadImageW(nullptr, icoPath.c_str(), IMAGE_ICON, 32, 32,
                                    LR_LOADFROMFILE | LR_DEFAULTSIZE);
    if (!g_nid.hIcon)
        g_nid.hIcon = LoadIconW(nullptr, (LPCWSTR)(uintptr_t)32512); // IDI_APPLICATION
    if (g_cfg.hotkeyVk >= VK_F1 && g_cfg.hotkeyVk <= VK_F12)
        _snwprintf_s(g_nid.szTip, 128, _TRUNCATE, L"lily - hold F%d to talk", g_cfg.hotkeyVk - VK_F1 + 1);
    else
        wcscpy_s(g_nid.szTip, L"lily - hold your hotkey to talk");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    g_trayAdded = true;
    g_nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
}
static void ShowTrayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_OPEN_MAIN, L"Open lily");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_enabled ? MF_CHECKED : 0), IDM_ENABLED, L"Dictation enabled (hold F9)");
    AppendMenuW(m, MF_STRING | (g_cfg.restoreClip ? MF_CHECKED : 0), IDM_RESTORE_CLIP, L"Restore clipboard after paste");
    AppendMenuW(m, MF_STRING | (g_cfg.tapMode ? MF_CHECKED : 0), IDM_TAP_MODE, L"Tap-to-talk (instead of hold)");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_lastDictation.empty() ? MF_GRAYED : 0), IDM_REPASTE_LAST, L"Re-paste last dictation (Ctrl+Alt+V)");
    AppendMenuW(m, MF_STRING | (g_lastDictation.empty() ? MF_GRAYED : 0), IDM_COPY_LAST, L"Copy last dictation");
    AppendMenuW(m, MF_STRING, IDM_HISTORY_VIEWER, L"History viewer (search)");
    AppendMenuW(m, MF_STRING | (g_meetingRec ? MF_CHECKED : 0), IDM_MEETING,
                g_meetingRec ? L"Stop meeting" : L"Start meeting (mic + system audio)");
    AppendMenuW(m, MF_STRING, IDM_ANNOTATE, L"Annotate (draw + talk, Ctrl+Alt+A)");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_OPEN_HISTORY, L"Open history.txt");
    AppendMenuW(m, MF_STRING, IDM_OPEN_CONFIG, L"Open lily.ini");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"Exit lily");
    POINT pt{}; GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, g_hwnd, nullptr);
    DestroyMenu(m);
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
            if (g_uiPage >= 5) {
                KillTimer(hwnd, IDT_DEMO4);
                if (g_mainWnd)
                    SetWindowPos(g_mainWnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                return 0;
            }
            SwitchPage(g_uiPage + 1);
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
        if (lp == WM_CONTEXTMENU || lp == WM_RBUTTONUP) ShowTrayMenu();
        else if (lp == WM_LBUTTONDBLCLK) ShowMainWindow();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDM_ENABLED:
            Log(g_enabled ? "disabled via tray" : "enabled via tray");
            g_enabled = !g_enabled;
            if (!g_enabled && g_listening) CancelListening();
            return 0;
        case IDM_RESTORE_CLIP:
            g_cfg.restoreClip = !g_cfg.restoreClip;
            return 0;
        case IDM_TAP_MODE:
            g_cfg.tapMode = !g_cfg.tapMode;
            Log(g_cfg.tapMode ? "tap-to-talk on" : "hold-to-talk on");
            return 0;
        case IDM_REPASTE_LAST:
            if (!g_lastDictation.empty()) PasteText(g_lastDictation);
            return 0;
        case IDM_COPY_LAST:
            if (!g_lastDictation.empty()) WriteClipboardText(g_lastDictation);
            return 0;
        case IDM_HISTORY_VIEWER:
            ShowHistoryViewer();
            return 0;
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
    WNDCLASSEXW hc{};
    hc.cbSize = sizeof(hc); hc.lpfnWndProc = HistoryProc; hc.hInstance = g_hInst;
    hc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); hc.lpszClassName = L"LilyHistoryWindow";
    if (!RegisterClassExW(&hc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    WNDCLASSEXW ac{};
    ac.cbSize = sizeof(ac); ac.lpfnWndProc = AnnotProc; ac.hInstance = g_hInst;
    ac.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); ac.lpszClassName = L"LilyAnnotateWindow";
    if (!RegisterClassExW(&ac) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    WNDCLASSEXW mc{};
    mc.cbSize = sizeof(mc); mc.lpfnWndProc = MainUiProc; mc.hInstance = g_hInst;
    mc.hbrBackground = CreateSolidBrush(g_P.page); mc.lpszClassName = L"LilySettingsWindow";
    if (!RegisterClassExW(&mc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    return true;
}

// --render-pill out.bmp: draws every bar state into a sheet without creating a window
static int RenderPillSheet(const std::wstring& outBmp) {
    struct Scene { const char* name; int state; bool meeting; int hist; DWORD age; };
    const Scene scenes[] = {
        {"listening, silent", 1, false, 0, 0}, {"listening, talking", 1, false, 1, 0},
        {"listening, soft", 1, false, 2, 0},   {"meeting", 1, true, 1, 0},
        {"working", 4, false, 0, 0},           {"done", 2, false, 0, 400},
        {"nothing heard", 3, false, 0, 400},   {"done, just started", 2, false, 0, 90},
    };
    const int S = 3, cellW = kPillW * S + 40, cellH = kPillH * S + 40, cols = 2, rows = 4;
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
        for (int y = 0; y < kPillH * S; y++)
            for (int x = 0; x < kPillW * S; x++) {
                // bilinear sample of the premultiplied pill, then composite over a dark title bar colour
                float fx = (x + 0.5f) / S - 0.5f, fy = (y + 0.5f) / S - 0.5f;
                int x0 = std::max(0, std::min(kPillW - 1, (int)floorf(fx))), y0 = std::max(0, std::min(kPillH - 1, (int)floorf(fy)));
                int x1 = std::min(kPillW - 1, x0 + 1), y1 = std::min(kPillH - 1, y0 + 1);
                float tx = std::max(0.0f, std::min(1.0f, fx - x0)), ty = std::max(0.0f, std::min(1.0f, fy - y0));
                float ch[4] = {0, 0, 0, 0};
                for (int c = 0; c < 4; c++) {
                    int sh = c * 8;
                    float a = (float)((g_pillBits[y0 * kPillW + x0] >> sh) & 255), b = (float)((g_pillBits[y0 * kPillW + x1] >> sh) & 255);
                    float d = (float)((g_pillBits[y1 * kPillW + x0] >> sh) & 255), e = (float)((g_pillBits[y1 * kPillW + x1] >> sh) & 255);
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

// --render-ui dir: draws every settings page to dir\page-N.bmp. the window is created far
// outside every monitor, so nothing shows up on screen while it renders.
static int RenderUiPages(const std::wstring& dir) {
    g_headless = true; g_offscreenUi = true;
    EnsureDir(dir);
    // sample history so the list page has something to show, never the real file
    EnsureDir(g_cfg.cacheDir);
    g_cfg.historyPath = g_cfg.cacheDir + L"\\render-history.txt";
    {
        FILE* f = nullptr;
        if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"wb") == 0 && f) {
            fputs("[2026-12-08 09:12:41] Can you send me the deck before the standup?\n"
                  "[2026-12-08 09:40:02] I will look at the failing build after lunch.\n"
                  "[2026-12-08 10:05:17] Let's move the review to Thursday morning.\n", f);
            fclose(f);
        }
    }
    ShowMainWindow();
    if (!g_mainWnd) return 1;
    RECT wr{};
    GetWindowRect(g_mainWnd, &wr);
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    HDC scr = GetDC(nullptr);
    {   // the compositor lags behind a window that was only just shown, so let it settle first
        MSG m{};
        ULONGLONG end = GetTickCount64() + 1500;
        while (GetTickCount64() < end) {
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
            Sleep(10);
        }
    }
    for (int page = 0; page < 6; page++) {
        SwitchPage(page);
        MSG m{};
        ULONGLONG end = GetTickCount64() + 900;
        while (GetTickCount64() < end) {
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
            Sleep(10);
        }
        for (int pass = 0; pass < 2; pass++) {
            RedrawWindow(g_mainWnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW | RDW_ERASE);
            ULONGLONG until = GetTickCount64() + 350;
            while (GetTickCount64() < until) {
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
                Sleep(10);
            }
        }
        HDC mem = CreateCompatibleDC(scr);
        HBITMAP bmp = CreateCompatibleBitmap(scr, w, h);
        HGDIOBJ old = SelectObject(mem, bmp);
        PrintWindow(g_mainWnd, mem, 2);
        SelectObject(mem, old);
        wchar_t name[64];
        _snwprintf_s(name, 64, _TRUNCATE, L"\\page-%d.bmp", page);
        SaveBitmapAsBmp(bmp, dir + name);
        DeleteObject(bmp);
        DeleteDC(mem);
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
    LoadConfig();

    bool checkMode = false;
    bool mcpMode = false;
    bool selfTest = false;
    std::wstring renderPillPath, renderUiDir;
    bool meetingTest = false;
    int meetingSeconds = 10;
    bool annotTest = false;
    bool uiTest = false;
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
                                kOverClass, L"", WS_POPUP, 0, 0, kPillW, kPillH, nullptr, nullptr, hInst, nullptr);

    bool sapiFailed = false;
    if (!uiTest && !(g_transcribeMode && g_cfg.neuralEngine)) sapiFailed = !InitSapi();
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
    {   // restore last dictation memory for Ctrl+Alt+V / tray actions
        auto lines = SplitLines(ReadTextFileUtf8(g_cfg.historyPath));
        for (size_t li = lines.size(); li-- > 0;) {
            auto& line = lines[li];
            if (TrimW(line).empty()) continue;
            size_t close = line.rfind(L"] ");
            g_lastDictation = TrimW(close == std::wstring::npos ? line : line.substr(close + 2));
            break;
        }
    }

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

    if (uiTest) {
        ShowMainWindow();
        MSG mm{};
        for (int page = 0; page < 6; page++) {
            SwitchPage(page);
            ULONGLONG endAt = GetTickCount64() + 60;
            while (GetTickCount64() < endAt) {
                while (PeekMessageW(&mm, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&mm); DispatchMessageW(&mm);
                }
                Sleep(5);
            }
        }
        printf("ui-test: main window and all 6 pages constructed ok\n");
        fflush(stdout);
        ReleaseSapi(); CoUninitialize();
        return 0;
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
