// ui_c.inc: what is on each screen. row pages are lists of settings, the rest (history, meetings,
// labs, welcome) are drawn by hand because they are lists of things rather than lists of settings.

static const wchar_t* kNbsp = L"\u00A0";
static std::wstring Nb(const std::wstring& a, const std::wstring& b) { return a + kNbsp + b; }

// ---- cached data that is too slow to read every frame -------------------------------------------------------
static int g_replCount = 0, g_vocabCount = 0;
static std::wstring g_defaultMic;
static int CountRules(const std::wstring& path) {
    int n = 0;
    for (auto& l : SplitLines(ReadTextFileUtf8(path))) if (l.find(L"=>") != std::wstring::npos) n++;
    return n;
}
static void RefreshSmallCaches() {
    g_replCount = CountRules(g_cfg.replacementsPath);
    g_vocabCount = CountRules(g_cfg.vocabPath);
    ScanModels();
    ScanMics();
    g_defaultMic = DefaultCaptureName();
}
static std::wstring PrettyModel(std::wstring n) {
    for (auto* p : {L"sherpa-onnx-", L"sherpa-"}) if (n.rfind(p, 0) == 0) n = n.substr(wcslen(p));
    for (auto& c : n) if (c == L'-' || c == L'_') c = L' ';
    size_t en = n.find(L".en");
    if (en != std::wstring::npos) n.replace(en, 3, L" (English)");
    if (!n.empty()) n[0] = (wchar_t)towupper(n[0]);
    return n;
}
// measured with the sherpa-onnx runtime on this machine, empty when the size is not known
static std::wstring ModelMemory(const std::wstring& n) {
    std::wstring l = LowerW(n);
    if (l.find(L"tiny") != std::wstring::npos) return L"about 290\u00A0MB";
    if (l.find(L"base") != std::wstring::npos) return L"about 480\u00A0MB";
    if (l.find(L"small") != std::wstring::npos) return L"about 950\u00A0MB";
    return L"";
}
static void ApplyTheme(); // defined with the window

static void PreviewBar() {
    if (g_listening || g_finishing || g_previewing || g_headless) return;
    g_previewing = true;
    SetOverlayState(1);
    ShowOverlay(true);
    SetTimer(g_hwnd, IDT_OVERLAY, 33, nullptr);
    SetTimer(g_hwnd, IDT_PREVIEW1, 2800, nullptr);
}
static void OpenFileIn(const std::wstring& path, bool create) {
    if (create) { FILE* f = nullptr; if (_wfopen_s(&f, path.c_str(), L"a") == 0 && f) fclose(f); }
    ShellExecuteW(g_mainWnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
static void OpenUrl(const wchar_t* url) { ShellExecuteW(g_mainWnd, L"open", url, nullptr, nullptr, SW_SHOWNORMAL); }
static const wchar_t* kReleasesUrl = L"https://github.com/Cintu07/lily/releases";

static void SetLanguageFromIndex(int i) {
    if (i < 0 || i >= kLangCount) return;
    g_cfg.language = kLangOpts[i].code;
    std::string primary = g_cfg.language.substr(0, 2);
    if (!primary.empty() && primary != g_cfg.neuralLanguage) { g_cfg.neuralLanguage = primary; ResetNeural(); }
    // sapi picks its recognizer when it starts, so a new language means starting it again
    if (g_rec && !g_headless && !g_listening && !g_finishing) { ReleaseSapi(); InitSapi(); }
}
static std::vector<std::wstring> SpeechOptions() {
    std::vector<std::wstring> v{L"SAPI, built in to Windows"};
    for (auto& m : g_modelNames) v.push_back(PrettyModel(m));
    return v;
}
static int SpeechIndex() {
    if (!g_cfg.neuralEngine) return 0;
    for (size_t i = 0; i < g_modelNames.size(); i++) if (g_modelNames[i] == Wide(g_cfg.neuralModel)) return (int)i + 1;
    return 0;
}
static void SetSpeech(int i) {
    if (i <= 0 || i > (int)g_modelNames.size()) { g_cfg.neuralEngine = false; Log("engine set to sapi"); return; }
    g_cfg.neuralEngine = true;
    g_cfg.neuralModel = Narrow(g_modelNames[(size_t)i - 1]);
    g_cfg.neuralModelDir = g_cfg.exeDir + L"\\models\\" + g_modelNames[(size_t)i - 1];
    ResetNeural();
    Log("neural model changed in settings");
}
static std::wstring ModeSub() {
    int m = ModeOf(g_cfg.shortcutMode);
    if (m == 1) return L"Tap once to start and tap again to stop.";
    if (m == 2) return L"Hold to talk, or tap twice to lock the mic on. Tap once more to stop.";
    return L"Hold the shortcut while you talk. Let go and the text is pasted.";
}

// ---- row pages ------------------------------------------------------------------------------------------------------
static void RowsGeneral() {
    Section(L"Status");
    {
        bool on = g_enabled;
        Row& r = Buttons(IC_DOT, on ? L"Enabled" : L"Paused",
                         on ? (g_listening ? L"Listening now" : L"Ready in every app. " + ModeSub()) : L"Dictation is off. The shortcut does nothing until you enable it.",
                         {Btn{on ? L"Pause" : L"Enable", []() { g_enabled = !g_enabled; if (!g_enabled && g_listening) CancelListening(); }, on ? 0 : 1}});
        r.statusOk = on ? 1 : 0;
    }
    Section(L"Dictation");
    Keycap(IC_KEYBOARD, L"Shortcut", g_capTarget == 1 ? L"Press the key to use. Esc cancels." : L"Click to record a new key.", 1, {VkLabel(g_cfg.hotkeyVk)});
    Choice(IC_PRESS, L"Shortcut mode", ModeSub(), Opts({L"Hold to talk", L"Tap to start and stop", L"Hold, or tap twice to lock"}),
           []() { return ModeOf(g_cfg.shortcutMode); }, [](int i) { SetShortcutMode(i); });
    if (g_cfg.labSecond)
        Keycap(IC_KEYBOARD, L"Second shortcut", g_capTarget == 2 ? L"Press the key to use. Esc cancels." : L"Another key that dictates the same way.", 2, {VkLabel(g_cfg.hotkey2Vk)});
    if (g_cfg.labTerminal)
        Keycap(IC_TERMINAL, L"Terminal shortcut", g_capTarget == 3 ? L"Press the key to use. Esc cancels." : L"Dictates and always pastes with Ctrl+Shift+V.", 3, {VkLabel(g_cfg.terminalVk)});
    {
        std::vector<std::wstring> o;
        for (int i = 0; i < kLangCount; i++) o.push_back(kLangOpts[i].label);
        Choice(IC_LANG, L"Language", L"What you speak. SAPI needs the matching Windows speech pack.", o,
               []() { for (int i = 0; i < kLangCount; i++) if (g_cfg.language == kLangOpts[i].code) return i; return 0; },
               [](int i) { SetLanguageFromIndex(i); });
    }
    Choice(IC_WAVE, L"Speech model",
           g_cfg.neuralEngine ? (ModelMemory(Wide(g_cfg.neuralModel)).empty() ? std::wstring(L"Runs on this computer. It loads the first time you dictate.")
                                                                             : L"Runs on this computer and takes " + ModelMemory(Wide(g_cfg.neuralModel)) + L" of memory while loaded.")
                                 : std::wstring(L"Runs on this computer. SAPI idles at about 5\u00A0MB of memory."),
           SpeechOptions(), []() { return SpeechIndex(); }, [](int i) { SetSpeech(i); });
    Buttons(IC_BOOK, L"Vocabulary",
            g_vocabCount ? std::to_wstring(g_vocabCount) + (g_vocabCount == 1 ? L" correction" : L" corrections") + L" for names the recognizer gets wrong."
                         : L"Add names and terms the recognizer gets wrong, one \u201Cfrom => to\u201D per line.",
            {Btn{L"Open file", []() { OpenFileIn(g_cfg.vocabPath, true); }, 0, IC_EXTERNAL}});
    {
        std::vector<std::wstring> o{L"System default"};
        for (auto& m : g_mics) o.push_back(m.name);
        Choice(IC_MIC, L"Microphone", g_cfg.micName.empty() && !g_defaultMic.empty() ? L"Using " + g_defaultMic + L"." : L"Where your voice comes in.", o,
               []() { if (g_cfg.micName.empty()) return 0; for (size_t i = 0; i < g_mics.size(); i++) if (_wcsicmp(g_mics[i].name.c_str(), g_cfg.micName.c_str()) == 0) return (int)i + 1; return 0; },
               [](int i) { g_cfg.micName = (i <= 0 || i > (int)g_mics.size()) ? L"" : g_mics[(size_t)i - 1].name; if (g_waveIn && !g_micCapturing) { CloseWave(); ApplyMicWarm(); } SapiApplyMic(); });
    }
    Toggle(IC_BOLT, L"Keep the mic ready", L"Opens the mic ahead of time so the neural engine starts at once and keeps the first word. Windows shows the mic as in use.", &g_cfg.keepMicWarm, []() { ApplyMicWarm(); });
    Toggle(IC_POWER, L"Launch at login", L"Start lily with Windows. It waits in the tray until you press the shortcut.", &g_cfg.startWithWindows,
           []() { SetStartWithWindows(g_cfg.startWithWindows); });
    Advanced(PG_GENERAL);
    Toggle(IC_HEADSET, L"Avoid Bluetooth headsets", L"Use another mic when your headset would drop to call quality.", &g_cfg.avoidBluetooth, []() { SapiApplyMic(); });
    Toggle(IC_TERMINAL, L"Paste with Ctrl+Shift+V in terminals", L"Terminals ignore Ctrl+V. lily switches by itself.", &g_cfg.terminalPaste);
    Toggle(IC_COPY, L"Restore the clipboard", L"Puts back what you had copied once the text is pasted.", &g_cfg.restoreClip);
    Toggle(IC_DOC, L"Add a trailing space", L"Keeps the next word from sticking to the last one.", &g_cfg.appendSpace);
    Choice(IC_TIMER, L"Wait after you let go", L"Gives the last words time to arrive before lily pastes.", Opts({L"0.1 s", L"0.35 s", L"0.6 s", L"1 s"}),
           []() { return g_cfg.settleMs <= 200 ? 0 : g_cfg.settleMs <= 450 ? 1 : g_cfg.settleMs <= 800 ? 2 : 3; },
           [](int i) { static const int ms[] = {100, 350, 600, 1000}; g_cfg.settleMs = ms[std::max(0, std::min(3, i))]; });
    Toggle(IC_PLUG, L"Local API", L"Lets other tools read your history on 127.0.0.1 with a token. Applies after a restart.", &g_cfg.apiEnabled);
    EditRow(IC_PLUG, L"API port", L"1024 to 65535. Applies after a restart.", IDC_ED_PORT);
    Section(L"Output");
    Keycap(IC_DOC, L"Paste last dictation", g_capTarget == 4 ? L"Press a letter or digit. Esc cancels." : L"Pastes it again. Always Ctrl+Alt plus one key.", 4,
           g_capTarget == 4 ? std::vector<std::wstring>{} : std::vector<std::wstring>{L"Ctrl", L"Alt", VkLabel(g_cfg.pasteLastKey)});
    Choice(IC_SPEAKER, L"While dictating", L"What happens to the sound coming out of your speakers.", Opts({L"Do nothing", L"Mute the speakers"}),
           []() { return g_cfg.muteMedia ? 1 : 0; }, [](int i) { g_cfg.muteMedia = i == 1; });
    Choice(IC_WINDOW, L"Dictation bar", L"Where the bar slides in while you talk.", Opts({L"Top", L"Bottom"}),
           []() { return g_cfg.pillPosition == "bottom" ? 1 : 0; }, [](int i) { g_cfg.pillPosition = i == 1 ? "bottom" : "top"; });
    Buttons(IC_PLAY, L"Preview the bar", L"Plays the whole sequence with a made up voice. No mic involved.", {Btn{L"Preview", []() { PreviewBar(); }, 0}});
    Section(L"Application");
    Choice(IC_SPEAKER, L"Sounds", L"A short cue when dictation starts, lands or finds nothing.", Opts({L"Off", L"Soft chime", L"Keyboard click"}),
           []() { return g_cfg.soundMode == "chime" ? 1 : g_cfg.soundMode == "click" ? 2 : 0; },
           [](int i) { g_cfg.soundMode = i == 1 ? "chime" : i == 2 ? "click" : "off"; g_cueSig.clear(); PlayCue(0); });
    if (g_cfg.soundMode != "off")
        Choice(IC_SPEAKER, L"Sound volume", L"Cues never get louder than half scale.", Opts({L"25%", L"50%", L"75%", L"100%"}),
               []() { return g_cfg.soundVolume <= 25 ? 0 : g_cfg.soundVolume <= 50 ? 1 : g_cfg.soundVolume <= 75 ? 2 : 3; },
               [](int i) { g_cfg.soundVolume = (i + 1) * 25; g_cueSig.clear(); PlayCue(0); });
    Choice(IC_PALETTE, L"Appearance", L"Light or dark, or follow what Windows uses.", Opts({L"Light", L"Dark", L"Match Windows"}),
           []() { return g_cfg.theme == "light" ? 0 : g_cfg.theme == "dark" ? 1 : 2; },
           [](int i) { g_cfg.theme = i == 0 ? "light" : i == 1 ? "dark" : "auto"; ApplyTheme(); });
    Buttons(IC_DOC, L"Settings file", L"Everything here is saved to lily.ini next to lily.exe.", {Btn{L"Open lily.ini", []() { OpenFileIn(g_cfg.configPath, false); }, 0, IC_EXTERNAL}});
}

static void RowsOutput() {
    ToggleFn(IC_WAND, L"Clean up what I say", L"Removes ums, repeats and self-corrections, and writes spoken numbers, emails and links as text.",
             []() { return g_cfg.removeFillers && g_cfg.fixCorrections && g_cfg.spokenNumbers; },
             [](bool v) { g_cfg.removeFillers = g_cfg.fixCorrections = g_cfg.spokenNumbers = v; });
    Section(L"Every dictation", L"Runs top to bottom");
    Buttons(IC_LIST, L"Replacements", g_replCount ? std::to_wstring(g_replCount) + (g_replCount == 1 ? L" rule" : L" rules") + L" in replacements.txt, one \u201Cfrom => to\u201D per line."
                                                  : L"No rules yet. Write \u201Cfrom => to\u201D, one per line.",
            {Btn{L"Open file", []() { OpenFileIn(g_cfg.replacementsPath, true); }, 0, IC_EXTERNAL}});
    Buttons(IC_FOLDER, L"Per app rules", L"A file named replacements-<app>.exe.txt applies only while that app has focus, such as replacements-chrome.exe.txt.",
            {Btn{L"Open folder", []() { OpenFileIn(g_cfg.exeDir, false); }, 0, IC_EXTERNAL}});
    Toggle(IC_SPARK, L"Spoken punctuation", L"Say \u201Cperiod\u201D, \u201Ccomma\u201D or \u201Cnew line\u201D and lily writes it.", &g_cfg.spokenPunct);
    Toggle(IC_X, L"Remove filler words", L"Drops um, uh and er.", &g_cfg.removeFillers);
    Toggle(IC_REFRESH, L"Fix repeats and self-corrections", L"\u201CThree, no wait, four\u201D becomes \u201Cfour\u201D. \u201CScratch that\u201D drops the last clause.", &g_cfg.fixCorrections);
    Toggle(IC_GLOBE, L"Numbers, emails and links", L"\u201CTwenty five percent\u201D becomes 25%. \u201Cjohn at gmail dot com\u201D becomes an address.", &g_cfg.spokenNumbers);
    Toggle(IC_LANG, L"Capitalize sentences", L"Starts each sentence with a capital and writes \u201CI\u201D properly.", &g_cfg.smartCaps);
    Choice(IC_DOC, L"Grammar", L"Raw keeps the words as heard. Polished also fixes stutters and filler phrases.", Opts({L"Raw", L"Basic", L"Polished"}),
           []() { return g_cfg.grammar == "raw" ? 0 : g_cfg.grammar == "polished" ? 2 : 1; }, [](int i) { g_cfg.grammar = kGrammarCodes[std::max(0, std::min(2, i))]; });
    EditRow(IC_TERMINAL, L"Script step", L"Runs last. The text goes in on stdin, the result comes out on stdout.", IDC_ED_SCRIPT);
    Section(L"Try it");
    Add(RK_TRY);
    Section(L"Without processing");
    Toggle(IC_X, L"Dictate without processing", L"Pastes your words exactly as heard. Skips every step above.", &g_cfg.rawDictation);
}

static void RowsAnnotate() {
    Toggle(IC_FRAME, L"Annotate", L"Freezes your screen. Draw on it and talk, then press Enter to save both.", &g_cfg.annotateEnabled);
    Keycap(IC_KEYBOARD, L"Shortcut", g_capTarget == 6 ? L"Press a letter or digit. Esc cancels." : L"Always Ctrl+Alt plus one key.", 6,
           g_capTarget == 6 ? std::vector<std::wstring>{} : std::vector<std::wstring>{L"Ctrl", L"Alt", VkLabel(g_cfg.annotateKey)});
    Advanced(PG_ANNOTATE, L"How it works");
    Info(L"Press the shortcut and lily freezes the screen. Drag with the mouse to draw in red while you talk. Enter saves the picture with a transcript of what you said, Esc throws it away.");
    Section(L"After an annotation");
    Choice(IC_TIMER, L"Keep annotations", L"Older pictures and notes are deleted.", Opts({L"Forever", L"7 days", L"30 days", L"90 days"}),
           []() { return g_cfg.annotateDays == 0 ? 0 : g_cfg.annotateDays <= 7 ? 1 : g_cfg.annotateDays <= 30 ? 2 : 3; },
           [](int i) { static const int d[] = {0, 7, 30, 90}; g_cfg.annotateDays = d[std::max(0, std::min(3, i))]; PruneAnnotations(g_cfg.annotateDays); });
    Buttons(IC_FOLDER, L"Folder", g_cfg.annotationsDir, {Btn{L"Reveal", []() { EnsureDir(g_cfg.annotationsDir); OpenFileIn(g_cfg.annotationsDir, false); }, 0, IC_EXTERNAL}});
}

static bool FileHas(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static void RowsEngines() {
    Section(L"Recognizer");
    Choice(IC_CHIP, L"Engine", g_cfg.neuralEngine ? L"Neural models understand more languages and accents. They load the first time you dictate."
                                                  : L"SAPI is built in to Windows. It is tiny, but less accurate.",
           Opts({L"SAPI", L"Neural"}), []() { return g_cfg.neuralEngine ? 1 : 0; },
           [](int i) { g_cfg.neuralEngine = i == 1; Log(i == 1 ? "engine set to neural" : "engine set to sapi"); });
    if (!g_modelNames.empty())
        Choice(IC_WAVE, L"Neural model", ModelMemory(Wide(g_cfg.neuralModel)).empty() ? std::wstring(L"Used when the engine is Neural.") : L"Used when the engine is Neural. It takes " + ModelMemory(Wide(g_cfg.neuralModel)) + L" of memory while loaded.", [] { std::vector<std::wstring> v; for (auto& m : g_modelNames) v.push_back(PrettyModel(m)); return v; }(),
               []() { for (size_t i = 0; i < g_modelNames.size(); i++) if (g_modelNames[i] == Wide(g_cfg.neuralModel)) return (int)i; return 0; },
               [](int i) { if (i >= 0 && i < (int)g_modelNames.size()) { g_cfg.neuralModel = Narrow(g_modelNames[(size_t)i]); g_cfg.neuralModelDir = g_cfg.exeDir + L"\\models\\" + g_modelNames[(size_t)i]; ResetNeural(); } });
    Section(L"Files");
    {
        bool dll = FileHas(g_cfg.exeDir + L"\\sherpa\\sherpa-onnx-c-api.dll");
        Row& r = Buttons(IC_DOT, L"Runtime", dll ? L"sherpa-onnx is installed next to lily.exe." : L"sherpa-onnx is missing. Download it to use neural models.",
                         dll ? std::vector<Btn>{} : std::vector<Btn>{Btn{L"Download", []() {
                             std::wstring cmd = L"powershell.exe -ExecutionPolicy Bypass -NoExit -File \"" + g_cfg.exeDir + L"\\fetch-neural.ps1\"";
                             STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
                             if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
                             else Log("fetch-neural.ps1 launch failed"); }, 1, IC_DOWNLOAD}});
        r.statusOk = dll ? 1 : 0;
    }
    {
        ModelFiles mf = FindModelFiles(g_cfg.neuralModelDir);
        Row& r = Buttons(IC_DOT, L"Model files", mf.ok ? (mf.transducer ? L"A transducer model such as Parakeet was found." : L"A Whisper model was found.") : L"No model found in the models folder.",
                         {Btn{L"Open folder", []() { EnsureDir(g_cfg.exeDir + L"\\models"); OpenFileIn(g_cfg.exeDir + L"\\models", false); }, 0, IC_EXTERNAL}});
        r.statusOk = mf.ok ? 1 : 0;
    }
    Section(L"Memory and speed");
    Choice(IC_TIMER, L"Free the model when idle", L"Unloads the neural model after it sits unused. The next dictation loads it again.", Opts({L"Never", L"2 minutes", L"5 minutes", L"10 minutes", L"30 minutes"}),
           []() { return g_cfg.idleUnloadMin == 0 ? 0 : g_cfg.idleUnloadMin <= 2 ? 1 : g_cfg.idleUnloadMin <= 5 ? 2 : g_cfg.idleUnloadMin <= 10 ? 3 : 4; },
           [](int i) { static const int m[] = {0, 2, 5, 10, 30}; g_cfg.idleUnloadMin = m[std::max(0, std::min(4, i))]; });
    Choice(IC_CHIP, L"Threads", L"More threads decode faster and use more of your processor.", Opts({L"1", L"2", L"4", L"6", L"8"}),
           []() { return g_cfg.neuralThreads <= 1 ? 0 : g_cfg.neuralThreads <= 2 ? 1 : g_cfg.neuralThreads <= 4 ? 2 : g_cfg.neuralThreads <= 6 ? 3 : 4; },
           [](int i) { static const int n[] = {1, 2, 4, 6, 8}; g_cfg.neuralThreads = n[std::max(0, std::min(4, i))]; ResetNeural(); });
    Section(L"Tools");
    Buttons(IC_DOC, L"Transcribe an audio file", L"WAV works as is. MP3, M4A and video need ffmpeg. The text lands on your clipboard.",
            {Btn{L"Choose file\u2026", []() { PostMessageW(g_mainWnd, WM_APP + 30, 0, 0); }, 0}});
}

// ---- meetings -----------------------------------------------------------------------------------------------------------
static void RowsMeetingSettings() {
    Toggle(IC_PEOPLE, L"Meetings", L"Record your mic and the system sound together, and transcribe it all on this computer.", &g_cfg.meetingsEnabled);
    Keycap(IC_KEYBOARD, L"Shortcut", g_capTarget == 5 ? L"Press a letter or digit. Esc cancels." : L"Starts and stops a recording. Always Ctrl+Alt plus one key.", 5,
           g_capTarget == 5 ? std::vector<std::wstring>{} : std::vector<std::wstring>{L"Ctrl", L"Alt", VkLabel(g_cfg.meetingKey)});
    Toggle(IC_WAVE, L"Speaker names", L"Label lines \u201Cyou\u201D for your mic and \u201Cthem\u201D for everyone else.", &g_cfg.speakerNames);
    Toggle(IC_BOOK, L"Chapters", L"Split the transcript into chapters at long pauses.", &g_cfg.liveChapters);
    Section(L"When a call starts");
    Choice(IC_CAMERA, L"Calls", L"lily notices when Zoom, Teams, Slack, Discord or Webex start using your mic.", Opts({L"Ask each time", L"Record automatically", L"Ignore"}),
           []() { return g_cfg.callMode == "always" ? 1 : g_cfg.callMode == "never" ? 2 : 0; },
           [](int i) { g_cfg.callMode = i == 1 ? "always" : i == 2 ? "never" : "ask"; });
    Section(L"After a meeting");
    Buttons(IC_SPARK, L"Summary", g_cfg.summaryCmd.empty() ? L"Pick a command that reads the transcript on stdin and prints a summary. Any local model or CLI will do."
                                                         : L"Runs your command on the transcript and saves the result in the file.",
            {Btn{L"Copy a summary prompt", []() { PostMessageW(g_mainWnd, WM_APP + 31, 0, 0); }, 0, IC_COPY}});
    EditRow(IC_TERMINAL, L"Summary command", L"For example: opencode run. It receives the prompt on stdin.", IDC_ED_SUMMARY);
    Choice(IC_TIMER, L"Keep meetings", L"Older meeting files are deleted.", Opts({L"Forever", L"7 days", L"30 days", L"90 days"}),
           []() { return g_cfg.meetingDays == 0 ? 0 : g_cfg.meetingDays <= 7 ? 1 : g_cfg.meetingDays <= 30 ? 2 : 3; },
           [](int i) { static const int d[] = {0, 7, 30, 90}; g_cfg.meetingDays = d[std::max(0, std::min(3, i))]; PruneMeetings(g_cfg.meetingDays); });
    Toggle(IC_SPEAKER, L"Keep the audio", L"Saves the recording next to the transcript. It is deleted when the meeting is.", &g_cfg.keepMeetingAudio);
    Section(L"Export");
    Buttons(IC_FOLDER, L"Transcript folder", g_cfg.meetingsDir,
            {Btn{L"Reveal", []() { EnsureDir(g_cfg.meetingsDir); OpenFileIn(g_cfg.meetingsDir, false); }, 0, IC_EXTERNAL},
             Btn{L"Change\u2026", []() { PostMessageW(g_mainWnd, WM_APP + 32, 0, 0); }, 0}});
    Toggle(IC_PENCIL, L"Descriptive file names", L"Name each file after what was said first, not only the date.", &g_cfg.descriptiveNames);
    Toggle(IC_DOC, L"Separate notes file", L"Save chapters and notes in a second file beside the transcript.", &g_cfg.separateNotes);
    Advanced(PG_MEETINGS);
    Toggle(IC_WINDOW, L"Show the recording bar", L"Keeps the bar on screen while a meeting records.", &g_cfg.meetingIndicator);
}

// ---- history ---------------------------------------------------------------------------------------------------------------
static std::vector<HistEntry> g_hist;
static int g_histSel = -1, g_histScroll = 0, g_detailScroll = 0;
static std::wstring g_histFilter;
static FILETIME g_histStamp{};
static void RefreshHist() {
    g_hist.clear();
    auto lines = SplitLines(ReadTextFileUtf8(g_cfg.historyPath));
    std::wstring f = LowerW(g_histFilter);
    for (size_t i = lines.size(); i-- > 0;) {
        if (TrimW(lines[i]).empty()) continue;
        HistEntry e = ParseHistLine(lines[i]);
        if (!f.empty() && LowerW(e.text + L" " + e.app).find(f) == std::wstring::npos) continue;
        g_hist.push_back(e);
    }
    if (g_histSel >= (int)g_hist.size()) g_histSel = (int)g_hist.size() - 1;
}
static void PollHistFile() {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (GetFileAttributesExW(g_cfg.historyPath.c_str(), GetFileExInfoStandard, &d) && CompareFileTime(&d.ftLastWriteTime, &g_histStamp) != 0) {
        g_histStamp = d.ftLastWriteTime;
        RefreshHist();
    }
}
static void WriteHistLines(const std::vector<std::wstring>& lines) {
    std::string out;
    for (auto& l : lines) out += Narrow(l) + "\n";
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_cfg.historyPath.c_str(), L"wb") == 0 && f) { fwrite(out.data(), 1, out.size(), f); fclose(f); }
}
static void DeleteHist(int idx) {
    if (idx < 0 || idx >= (int)g_hist.size()) return;
    std::wstring raw = g_hist[(size_t)idx].raw;
    std::vector<std::wstring> lines;
    for (auto& l : SplitLines(ReadTextFileUtf8(g_cfg.historyPath))) if (!TrimW(l).empty()) lines.push_back(l);
    size_t pos = lines.size();
    for (size_t i = lines.size(); i-- > 0;) if (lines[i] == raw) { pos = i; break; }
    if (pos == lines.size()) return;
    lines.erase(lines.begin() + (long)pos);
    WriteHistLines(lines);
    RefreshHist();
    ShowToast(L"Deleted 1 dictation", L"Undo", [raw, pos]() {
        std::vector<std::wstring> ls;
        for (auto& l : SplitLines(ReadTextFileUtf8(g_cfg.historyPath))) if (!TrimW(l).empty()) ls.push_back(l);
        ls.insert(ls.begin() + (long)std::min(pos, ls.size()), raw);
        WriteHistLines(ls);
        RefreshHist();
    });
}

// ---- meetings recordings list -----------------------------------------------------------------------------------------
struct MeetItem { std::wstring id, title, when, text, path; time_t t = 0; };
static std::vector<MeetItem> g_meets;
static int g_meetSel = -1, g_meetScroll = 0;
static std::wstring FriendlyMeetingTitle(const std::wstring& id, time_t t) {
    // meeting-20261208-101500 becomes "8 Dec, 10:15"
    int Y, M, D, h, m, s;
    std::wstring digits;
    for (wchar_t c : id) if (iswdigit(c)) digits += c;
    if (digits.size() >= 14 && swscanf_s(digits.c_str(), L"%4d%2d%2d%2d%2d%2d", &Y, &M, &D, &h, &m, &s) == 6) {
        static const wchar_t* mo[] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun", L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
        wchar_t b[64];
        _snwprintf_s(b, 64, _TRUNCATE, L"%d %s, %02d:%02d", D, mo[std::max(0, std::min(11, M - 1))], h, m);
        return b;
    }
    (void)t;
    return id;
}
static void RefreshMeetings() {
    g_meets.clear();
    for (auto& e : LoadEntries()) {
        if (e.kind != "meeting") continue;
        MeetItem m;
        m.id = Wide(e.id);
        m.text = Wide(e.text);
        m.path = MeetingPath(m.id);
        int Y, M, D, h, mi, s;
        m.t = 0;
        if (sscanf_s(e.timestamp.c_str(), "%d-%d-%d %d:%d:%d", &Y, &M, &D, &h, &mi, &s) == 6) {
            struct tm tmv{}; tmv.tm_year = Y - 1900; tmv.tm_mon = M - 1; tmv.tm_mday = D; tmv.tm_hour = h; tmv.tm_min = mi; tmv.tm_sec = s; tmv.tm_isdst = -1;
            m.t = mktime(&tmv);
        }
        {   // the id is the start time, which beats the file time for a meeting that was edited later
            std::wstring digits;
            for (wchar_t c : m.id) if (iswdigit(c)) digits += c;
            int y2, mo2, d2, h2, mi2, s2;
            if (digits.size() >= 14 && swscanf_s(digits.c_str(), L"%4d%2d%2d%2d%2d%2d", &y2, &mo2, &d2, &h2, &mi2, &s2) == 6) {
                struct tm tmv{}; tmv.tm_year = y2 - 1900; tmv.tm_mon = mo2 - 1; tmv.tm_mday = d2; tmv.tm_hour = h2; tmv.tm_min = mi2; tmv.tm_sec = s2; tmv.tm_isdst = -1;
                m.t = mktime(&tmv);
            }
        }
        m.title = FriendlyMeetingTitle(m.id, m.t);
        m.when = AgoText(m.t, time(nullptr));
        g_meets.push_back(m);
    }
    std::sort(g_meets.begin(), g_meets.end(), [](const MeetItem& a, const MeetItem& b) { return a.t > b.t; });
    if (g_meetSel >= (int)g_meets.size()) g_meetSel = (int)g_meets.size() - 1;
}
static void DeleteMeeting(int idx) {
    if (idx < 0 || idx >= (int)g_meets.size()) return;
    std::wstring path = g_meets[(size_t)idx].path, notes = path.substr(0, path.size() - 3) + L".notes.md";
    MoveFileExW(path.c_str(), (path + L".deleted").c_str(), MOVEFILE_REPLACE_EXISTING);
    if (FileHas(notes)) MoveFileExW(notes.c_str(), (notes + L".deleted").c_str(), MOVEFILE_REPLACE_EXISTING);
    RefreshMeetings();
    ShowToast(L"Deleted 1 meeting", L"Undo",
              [path, notes]() {
                  MoveFileExW((path + L".deleted").c_str(), path.c_str(), 0);
                  if (FileHas(notes + L".deleted")) MoveFileExW((notes + L".deleted").c_str(), notes.c_str(), 0);
                  RefreshMeetings();
              },
              [path, notes]() { DeleteFileW((path + L".deleted").c_str()); DeleteFileW((notes + L".deleted").c_str()); });
}

// a scrolling list of items inside a rectangle. returns nothing, registers one hit per visible item
template <class F>
static void ListPane(const RECT& pane, int count, int itemH, int& scroll, int hitBase, std::function<void(int)> pick, std::function<std::wstring(int)> nameOf, int selected, F drawItem) {
    int total = count * itemH, viewH = pane.bottom - pane.top;
    scroll = std::max(0, std::min(scroll, std::max(0, total - viewH)));
    int oL = g_clipL, oR = g_clipR, oT = g_clipT, oB = g_clipB;
    g_clipL = pane.left; g_clipR = pane.right; g_clipT = std::max(pane.top, (LONG)g_viewTop); g_clipB = std::min(pane.bottom, (LONG)g_viewBot);
    g_txClip = pane;
    for (int i = 0; i < count; i++) {
        int y = pane.top + i * itemH - scroll;
        if (y + itemH < pane.top || y > pane.bottom) continue;
        RECT ir = RC(pane.left, y, pane.right, y + itemH);
        drawItem(i, ir, Hot(hitBase + i));
        RECT hr = ir;
        hr.top = std::max(hr.top, pane.top); hr.bottom = std::min(hr.bottom, pane.bottom);
        int idx = i;
        AddHit(hr, hitBase + i, HK_ITEM, [pick, idx]() { pick(idx); }, true);
        A11y(hitBase + i, nameOf(idx), UIA_ListItemControlTypeId, idx == selected ? 1 : 0);
    }
    if (total > viewH) {
        int trackH = viewH - U(8), thumbH = std::max(U(28), trackH * viewH / total);
        int ty = pane.top + U(4) + (int)((trackH - thumbH) * ((float)scroll / (total - viewH)));
        RRFill(UB, UW, UH, pane.right - U(7), ty, pane.right - U(3), ty + thumbH, U(2), Col(g_P.border2));
    }
    g_txClip = RECT{0, 0, 0, 0};
    g_clipL = oL; g_clipR = oR; g_clipT = oT; g_clipB = oB;
}
// the list entry look shared by history and meetings
static void DrawListItem(const RECT& ir, bool sel, bool hot, const std::wstring& title, const std::wstring& sub, const std::wstring& right, int icon) {
    RECT r = RC(ir.left + U(6), ir.top + U(3), ir.right - U(6), ir.bottom - U(3));
    if (sel) {
        RRFill(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(12), Col(g_P.navActive));
        RRFill(UB, UW, UH, r.left, r.top + U(14), r.left + U(3), r.bottom - U(14), U(2), Col(g_P.accent));
    } else if (hot) RRFill(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(12), Col(g_P.hover));
    int x = r.left + U(16);
    if (icon != IC_NONE) { DrawIcon(UB, UW, UH, icon, (float)x + Uf(9), (float)(r.top + r.bottom) / 2 - Uf(1), Uf(18), Col(g_P.muted)); x += U(30); }
    int rw = right.empty() ? 0 : TextW(g_dc, right, g_fCap) + U(8);
    Tx(title, x, r.top + U(9), r.right - x - U(14) - rw, U(22), g_fRow, g_P.textHi);
    if (!right.empty()) Tx(right, r.right - U(14) - rw, r.top + U(10), rw, U(20), g_fCap, g_P.muted, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    Tx(sub, x, r.top + U(31), r.right - x - U(14), U(20), g_fCap, g_P.muted);
}
// a detail card made of a heading and scrolling paragraphs, with a row of buttons pinned to the bottom
struct Block { std::wstring head, body; bool mono = false; };
static void DrawDetail(const RECT& card, const std::wstring& title, const std::wstring& meta, const std::vector<Block>& blocks, std::vector<Btn> btns, int keyBase) {
    DrawCard(card.left, card.top, card.right, card.bottom);
    int pad = U(24), x = card.left + pad, w = card.right - card.left - pad * 2;
    Tx(title, x, card.top + U(18), w, U(26), g_fRow, g_P.textHi);
    Tx(meta, x, card.top + U(44), w, U(20), g_fCap, g_P.muted);
    int barH = U(66);
    RECT body = RC(card.left + U(2), card.top + U(76), card.right - U(2), card.bottom - barH);
    PxSpan(UB, UW, UH, body.top - 1, card.left + pad, card.right - pad, Col(g_P.divider), 1.0f);
    PxSpan(UB, UW, UH, body.bottom, card.left + pad, card.right - pad, Col(g_P.divider), 1.0f);
    int oT = g_clipT, oB = g_clipB, oL = g_clipL, oR = g_clipR;
    g_clipL = body.left; g_clipR = body.right; g_clipT = std::max(body.top, (LONG)g_viewTop); g_clipB = std::min(body.bottom, (LONG)g_viewBot);
    int y = body.top + U(14) - g_detailScroll;
    int contentTop = y;
    g_txClip = body;
    for (auto& b : blocks) {
        if (!b.head.empty()) { Tx(b.head, x, y, w, U(20), g_fCapB, g_P.muted); y += U(26); }
        int bh = TextH(g_dc, b.body, g_fBody, w);
        if (y + bh > body.top && y < body.bottom) {
            TextOp op{b.body, RECT{x, y, x + w, y + bh}, g_fBody, g_P.text, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX, true};
            // detail text is clipped to the body of the card
            op.r = RECT{x, y, x + w, y + bh};
            op.cr = body;
            g_text.push_back(op);
        }
        y += bh + U(18);
    }
    int contentH = y - contentTop + U(14), viewH = body.bottom - body.top;
    g_detailScroll = std::max(0, std::min(g_detailScroll, std::max(0, contentH - viewH)));
    if (contentH > viewH) {
        int trackH = viewH - U(8), thumbH = std::max(U(28), trackH * viewH / contentH);
        int ty = body.top + U(4) + (int)((trackH - thumbH) * ((float)g_detailScroll / (contentH - viewH)));
        RRFill(UB, UW, UH, body.right - U(8), ty, body.right - U(4), ty + thumbH, U(2), Col(g_P.border2));
    }
    g_txClip = RECT{0, 0, 0, 0};
    g_clipL = oL; g_clipR = oR; g_clipT = oT; g_clipB = oB;
    int bx = card.right - pad;
    int need = 0;
    for (auto& b : btns) need += ButtonW(b.label, b.icon) + U(8);
    bool dropIcons = need - U(8) > card.right - card.left - pad * 2; // narrow card: keep the labels, lose the icons
    if (dropIcons) for (auto& b : btns) b.icon = -1;
    for (size_t b = btns.size(); b-- > 0;) {
        int bw = ButtonW(btns[b].label, btns[b].icon);
        RECT br = RC(bx - bw, card.bottom - barH + (barH - U(36)) / 2, bx, card.bottom - barH + (barH - U(36)) / 2 + U(36));
        DrawButton(br, btns[b].label, btns[b].variant, keyBase + (int)b, btns[b].fn, btns[b].icon);
        bx -= bw + U(8);
    }
}
static std::wstring MeetingTitleLine(const MeetItem& m) { return m.title; }
static void DrawEmptyState(const RECT& area, int icon, const std::wstring& head, const std::wstring& body, const std::wstring& btn, std::function<void()> act, int key) {
    int cx = (area.left + area.right) / 2, cy = (area.top + area.bottom) / 2 - U(40);
    RRFill(UB, UW, UH, cx - U(32), cy - U(32), cx + U(32), cy + U(32), U(18), Col(g_P.chip));
    DrawIcon(UB, UW, UH, icon, (float)cx, (float)cy, Uf(28), Col(g_P.accent));
    Tx(head, cx - U(240), cy + U(44), U(480), U(28), g_fRow, g_P.textHi, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    Tx(body, cx - U(260), cy + U(74), U(520), U(44), g_fBody, g_P.muted, DT_CENTER | DT_TOP | DT_WORDBREAK);
    if (!btn.empty()) {
        int bw = ButtonW(btn, -1);
        DrawButton(RC(cx - bw / 2, cy + U(126), cx + bw / 2, cy + U(126) + U(38)), btn, 1, key, act);
    }
}

static void DrawHistoryPage(int x0, int x1, int top, int bottom) {
    int listW = std::min(U(320), (x1 - x0) * 38 / 100), gap = U(16);
    RECT searchR = RC(x0, top, x0 + listW, top + U(40));
    DrawField(searchR, GetFocus() == EditOf(IDC_ED_HIST));
    DrawIcon(UB, UW, UH, IC_SEARCH, (float)searchR.left + Uf(20), (float)(searchR.top + searchR.bottom) / 2, Uf(16), Col(g_P.muted));
    PlaceEdit(IDC_ED_HIST, searchR.left + U(38), searchR.top + U(10), listW - U(52), U(20));
    RECT pane = RC(x0, top + U(52), x0 + listW, bottom);
    RECT detail = RC(x0 + listW + gap, top, x1, bottom);
    if (g_hist.empty()) {
        RECT area = RC(x0, top + U(60), x1, bottom);
        if (g_histFilter.empty())
            DrawEmptyState(area, IC_CLOCK, L"Nothing dictated yet", L"Hold your shortcut anywhere and talk. Every dictation lands here, on this computer only.", L"", nullptr, 0);
        else
            DrawEmptyState(area, IC_SEARCH, L"No match", L"No dictation contains \u201C" + g_histFilter + L"\u201D.", L"Clear search", []() { g_histFilter.clear(); SetWindowTextW(EditOf(IDC_ED_HIST), L""); RefreshHist(); }, 7000);
        return;
    }
    time_t now = time(nullptr);
    ListPane(pane, (int)g_hist.size(), U(66), g_histScroll, 2000, [](int i) { g_histSel = i; g_detailScroll = 0; },
             [](int i) { const HistEntry& e = g_hist[(size_t)i]; return e.text + (e.app.empty() ? L"" : L", " + e.app) + L", " + AgoText(e.when, time(nullptr)); }, g_histSel,
             [&](int i, const RECT& ir, bool hot) {
        const HistEntry& e = g_hist[(size_t)i];
        std::wstring one = e.text;
        for (auto& c : one) if (c == L'\n') c = L' ';
        std::wstring sub = L"Dictation" + (e.app.empty() ? std::wstring() : L" \u00B7 " + e.app);
        DrawListItem(ir, i == g_histSel, hot, one, sub, AgoText(e.when, now), IC_NONE);
    });
    if (g_histSel >= 0 && g_histSel < (int)g_hist.size()) {
        const HistEntry& e = g_hist[(size_t)g_histSel];
        std::wstring meta = (e.ts.empty() ? L"" : e.ts) + (e.app.empty() ? L"" : L"  \u00B7  " + e.app) + L"  \u00B7  " + std::to_wstring(e.text.size()) + L" characters";
        int sel = g_histSel;
        std::wstring text = e.text;
        DrawDetail(detail, L"Dictation", meta, {Block{L"", e.text}},
                   {Btn{L"Delete", [sel]() { DeleteHist(sel); }, 2, IC_TRASH},
                    Btn{L"Copy", [text]() { WriteClipboardText(text); ShowToast(L"Copied to the clipboard"); }, 1, IC_COPY}},
                   2900);
    } else {
        DrawCard(detail.left, detail.top, detail.right, detail.bottom);
        DrawEmptyState(detail, IC_DOC, L"Select a dictation", L"Pick one on the left to read it, copy it, or delete it.", L"", nullptr, 0);
    }
}

static std::wstring SectionOf(const std::wstring& md, const wchar_t* h) { return ExtractSection(md, h); }
static void DrawMeetingsRecordings(int x0, int x1, int top, int bottom) {
    if (g_meets.empty()) {
        DrawEmptyState(RC(x0, top, x1, bottom), IC_PEOPLE, L"No meetings yet",
                       Nb(L"lily records when you press Ctrl+Alt+" + VkLabel(g_cfg.meetingKey) + L" or when a call starts. Transcripts stay on this computer for", g_cfg.meetingDays ? std::to_wstring(g_cfg.meetingDays) + L"\u00A0days." : std::wstring(L"as long as you keep them.")),
                       g_meetingRec ? L"Stop recording" : L"Start recording", []() { if (g_meetingRec) StopMeeting(); else StartMeeting(); }, 7100);
        return;
    }
    int listW = std::min(U(300), (x1 - x0) * 38 / 100), gap = U(16);
    RECT pane = RC(x0, top, x0 + listW, bottom);
    RECT detail = RC(x0 + listW + gap, top, x1, bottom);
    ListPane(pane, (int)g_meets.size(), U(66), g_meetScroll, 3000, [](int i) { g_meetSel = i; g_detailScroll = 0; },
             [](int i) { return L"Meeting " + g_meets[(size_t)i].title + L", " + g_meets[(size_t)i].when; }, g_meetSel,
             [&](int i, const RECT& ir, bool hot) {
        const MeetItem& m = g_meets[(size_t)i];
        std::wstring sum = SectionOf(m.text, L"Summary").empty() ? L"" : L" \u00B7 summary";
        DrawListItem(ir, i == g_meetSel, hot, m.title, L"Meeting" + sum, m.when, IC_PEOPLE);
    });
    if (g_meetSel < 0 || g_meetSel >= (int)g_meets.size()) {
        DrawCard(detail.left, detail.top, detail.right, detail.bottom);
        DrawEmptyState(detail, IC_DOC, L"Select a meeting", L"Pick one on the left to read the transcript and chapters.", L"", nullptr, 0);
        return;
    }
    const MeetItem& m = g_meets[(size_t)g_meetSel];
    std::vector<Block> blocks;
    std::wstring sum = SectionOf(m.text, L"Summary"), ch = SectionOf(m.text, L"Chapters"), notes = SectionOf(m.text, L"Notes"), tr = SectionOf(m.text, L"Transcript");
    if (!sum.empty()) blocks.push_back({L"SUMMARY", sum});
    if (!ch.empty()) blocks.push_back({L"CHAPTERS", ch});
    if (!notes.empty()) blocks.push_back({L"NOTES", notes});
    blocks.push_back({L"TRANSCRIPT", tr.empty() ? L"This meeting has no transcript. The recording may have been silent." : tr});
    int lines = 0;
    for (wchar_t c : tr) if (c == L'\n') lines++;
    std::wstring meta = m.when + L"  \u00B7  " + std::to_wstring(tr.empty() ? 0 : lines + 1) + L" lines  \u00B7  " + m.path.substr(m.path.find_last_of(L"\\/") + 1);
    int sel = g_meetSel;
    std::wstring path = m.path, trCopy = tr;
    std::vector<Btn> btns;
    btns.push_back(Btn{L"Delete", [sel]() { DeleteMeeting(sel); }, 2, IC_TRASH});
    btns.push_back(Btn{L"Open", [path]() { OpenFileIn(path, false); }, 0, IC_EXTERNAL});
    if (!g_cfg.summaryCmd.empty())
        btns.push_back(Btn{sum.empty() ? L"Summarize" : L"Summarize again", [path]() { ShowToast(L"Summarizing\u2026 this can take a minute"); StartSummary(path); }, 0, IC_SPARK});
    else
        btns.push_back(Btn{L"Copy prompt", [trCopy]() { WriteClipboardText(SummaryPrompt(trCopy)); ShowToast(L"Prompt copied. Paste it into any assistant."); }, 0, IC_COPY});
    DrawDetail(detail, m.title, meta, blocks, btns, 3900);
}

// ---- labs ------------------------------------------------------------------------------------------------------------------
struct Lab { const wchar_t* cat; const wchar_t* title; const wchar_t* desc; int icon; bool* flag; void (*enable)(); };
static void EnableSecond() { if (!g_cfg.hotkey2Vk) g_cfg.hotkey2Vk = VK_F10; }
static void EnableTerminal() { if (!g_cfg.terminalVk) g_cfg.terminalVk = VK_F11; }
static Lab g_labs[] = {
    {L"Dictation", L"Second dictation shortcut", L"Another key that dictates the same way. Set it in General once this is on.", IC_KEYBOARD, &g_cfg.labSecond, EnableSecond},
    {L"Dictation", L"Terminal dictation shortcut", L"A key that always pastes with Ctrl+Shift+V, for terminals lily does not recognise.", IC_TERMINAL, &g_cfg.labTerminal, EnableTerminal},
    {L"Output", L"Press Enter after pasting", L"Sends Enter once the text lands. Handy in chat boxes and prompts.", IC_ARROW, &g_cfg.labEnter, nullptr},
    {L"Output", L"Copy only, do not paste", L"Puts the text on the clipboard and leaves the pasting to you.", IC_COPY, &g_cfg.labCopy, nullptr},
    {L"Meetings", L"Summaries after meetings", L"Runs your summary command on every finished meeting. Set the command under Meetings.", IC_SPARK, &g_cfg.labSummary, nullptr},
    {L"Models", L"Transcribe dropped audio", L"Drop an audio or video file on the lily window and its text lands on your clipboard.", IC_DOWNLOAD, &g_cfg.labDrop, nullptr},
};
static const int kLabCount = (int)(sizeof(g_labs) / sizeof(g_labs[0]));
static int g_labCat = 0;
static std::wstring g_labFilter;
static const wchar_t* kLabCats[] = {L"All", L"Dictation", L"Output", L"Meetings", L"Models"};
static bool LabShown(const Lab& l, int cat, const std::wstring& filter, int tab) {
    if (tab == 1 && !*l.flag) return false;
    if (cat > 0 && wcscmp(l.cat, kLabCats[cat]) != 0) return false;
    if (!filter.empty()) {
        std::wstring hay = LowerW(std::wstring(l.title) + L" " + l.desc + L" " + l.cat);
        if (hay.find(LowerW(filter)) == std::wstring::npos) return false;
    }
    return true;
}
static void DrawLabsPage(int x0, int x1, int top, int bottom) {
    (void)bottom;
    int y = top;
    // category chips
    int cx = x0;
    for (int c = 0; c < 5; c++) {
        int n = 0;
        for (auto& l : g_labs) if (LabShown(l, c, g_labFilter, g_tab[PG_LABS])) n++;
        std::wstring label = kLabCats[c], count = std::to_wstring(n);
        int w = TextW(g_dc, label, g_fCapB) + TextW(g_dc, count, g_fCap) + U(34);
        RECT r = RC(cx, y, cx + w, y + U(32));
        int key = 6000 + c;
        bool on = g_labCat == c, hot = Hot(key);
        RRFill(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(16), Col(on ? g_P.navActive : (hot ? g_P.hover : g_P.card)));
        RRRing(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(16), on ? std::max(1.5f, Uf(1.5f)) : 1.0f, Col(on ? g_P.accent : g_P.border));
        Tx(label, r.left + U(14), r.top, w, U(32), g_fCapB, on ? g_P.textHi : g_P.muted);
        Tx(count, r.right - U(14) - TextW(g_dc, count, g_fCap), r.top, TextW(g_dc, count, g_fCap) + 2, U(32), g_fCap, g_P.muted, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        if (g_focusKey == key) FocusRing(r, U(16));
        int cc = c;
        AddHit(r, key, HK_CHIP, [cc]() { g_labCat = cc; });
        A11y(key, label + L", " + count, UIA_TabItemControlTypeId, on ? 1 : 0);
        cx += w + U(8);
    }
    y += U(48);
    int colW = (x1 - x0 - U(14)) / 2, cardH = U(124), n = 0, shown = 0;
    for (int i = 0; i < kLabCount; i++) {
        Lab& l = g_labs[i];
        if (!LabShown(l, g_labCat, g_labFilter, g_tab[PG_LABS])) continue;
        shown++;
        int col = n % 2, row = n / 2;
        RECT r = RC(x0 + col * (colW + U(14)), y + row * (cardH + U(14)), x0 + col * (colW + U(14)) + colW, y + row * (cardH + U(14)) + cardH);
        n++;
        int key = 6100 + i;
        bool hot = Hot(key);
        if (r.bottom < g_viewTop || r.top > g_viewBot) continue;
        DrawCard(r.left, r.top, r.right, r.bottom);
        if (hot) RRRing(UB, UW, UH, r.left, r.top, r.right, r.bottom, U(16), std::max(1.5f, Uf(1.5f)), Col(g_P.accent), 0.6f);
        RRFill(UB, UW, UH, r.left + U(18), r.top + U(18), r.left + U(58), r.top + U(58), U(12), Col(g_P.chip));
        DrawIcon(UB, UW, UH, l.icon, (float)r.left + Uf(38), (float)r.top + Uf(38), Uf(22), Col(g_P.accent));
        float& a = g_anim[key];
        float tgt = *l.flag ? 1.0f : 0.0f;
        a += (tgt - a) * 0.4f;
        if (fabsf(a - tgt) < 0.02f || g_reduceMotion) a = tgt;
        DrawToggle(r.right - U(20), r.top + U(38), a, hot, key);
        Tx(l.title, r.left + U(72), r.top + U(18), r.right - r.left - U(72) - U(84), U(24), g_fRow, g_P.textHi);
        Tx(l.cat, r.left + U(72), r.top + U(42), U(160), U(18), g_fCap, g_P.muted);
        Tx(l.desc, r.left + U(18), r.top + U(70), r.right - r.left - U(36), r.bottom - r.top - U(80), g_fBody, g_P.muted, DT_LEFT | DT_TOP | DT_WORDBREAK);
        if (g_focusKey == key) FocusRing(r, U(16));
        Lab* pl = &l;
        AddHit(r, key, HK_ROW, [pl]() { bool v = !*pl->flag; *pl->flag = v; if (v && pl->enable) pl->enable(); Changed(); });
        A11y(key, std::wstring(l.title), UIA_CheckBoxControlTypeId, *l.flag ? 1 : 0, std::wstring(l.desc));
    }
    int rows = (n + 1) / 2;
    g_contentH = U(48) + rows * (cardH + U(14));
    if (shown == 0) {
        RECT area = RC(x0, y, x1, y + U(360));
        if (g_tab[PG_LABS] == 1 && g_labFilter.empty() && g_labCat == 0)
            DrawEmptyState(area, IC_FLASK, L"Nothing turned on", L"Labs you switch on show up here. They are unfinished and can change.", L"Discover labs", []() { g_tab[PG_LABS] = 0; }, 7200);
        else
            DrawEmptyState(area, IC_SEARCH, L"No labs match", L"Try another word or another category.", L"Show all", []() { g_labCat = 0; g_labFilter.clear(); SetWindowTextW(EditOf(IDC_ED_LABS), L""); }, 7201);
        g_contentH = U(380);
    }
    g_contentH += U(12);
}

// the mark: five bars shaped like a spoken phrase, on an accent tile
static void DrawLogoMark(int x, int y, int size, bool shadow) {
    float k = size / 40.0f;
    int rad = (int)lroundf(12 * k);
    if (shadow) RRShadow(UB, UW, UH, x, y, x + size, y + size, rad, Col(g_P.shadow), g_P.dark ? 0.35f : 0.20f, (int)lroundf(8 * k), (int)lroundf(2 * k));
    RRFill(UB, UW, UH, x, y, x + size, y + size, rad, Col(g_P.accent));
    static const float hh[5] = {5.0f, 9.0f, 13.0f, 9.0f, 5.0f};
    float cx = x + size / 2.0f, cy = y + size / 2.0f;
    for (int i = 0; i < 5; i++) {
        float bx0 = cx + (i - 2) * 6.0f * k;
        BgRoundRect(UB, UW, UH, bx0 - 1.9f * k, cy - hh[i] * k, bx0 + 1.9f * k, cy + hh[i] * k, 1.9f * k, Rgb{255, 255, 255});
    }
}

// ---- welcome ---------------------------------------------------------------------------------------------------------------
static void DrawWelcome(int x0, int x1, int top, int bottom) {
    (void)bottom;
    int cx = (x0 + x1) / 2, y = top + U(8);
    DrawLogoMark(cx - U(44), y + U(8), U(88), true);
    y += U(130);
    Tx(L"lily is ready", cx - U(300), y, U(600), U(46), g_fHero, g_P.textHi, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    y += U(58);
    int mode = ModeOf(g_cfg.shortcutMode);
    std::wstring a = mode == 1 ? L"Tap" : L"Hold", key = VkLabel(g_cfg.hotkeyVk), b = mode == 1 ? L"anywhere to start, tap again to stop." : L"anywhere, then talk.";
    int aw = TextW(g_dc, a, g_fRow) + U(6), kw = KeycapW(key) + U(10), bw = TextW(g_dc, b, g_fRow);
    int sx = cx - (aw + kw + bw) / 2;
    Tx(a, sx, y, aw, U(32), g_fRow, g_P.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawKeycap(sx + aw + kw - U(10), y + U(16), key, false);
    Tx(b, sx + aw + kw, y, bw + U(6), U(32), g_fRow, g_P.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    y += U(52);
    std::wstring chip = L"Lives quietly in your system tray";
    int cw = TextW(g_dc, chip, g_fBody) + U(56);
    RRFill(UB, UW, UH, cx - cw / 2, y, cx + cw / 2, y + U(36), U(18), Col(g_P.chip));
    RRRing(UB, UW, UH, cx - cw / 2, y, cx + cw / 2, y + U(36), U(18), 1.0f, Col(g_P.border));
    BgDisc(UB, UW, UH, (float)(cx - cw / 2) + Uf(22), (float)y + Uf(18), Uf(3.5f), 1.0f, Col(g_P.accent), 1.0f);
    Tx(chip, cx - cw / 2 + U(38), y, cw - U(48), U(36), g_fBody, g_P.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    y += U(64);
    Tx(L"Open lily when your computer starts?", cx - U(330), y, U(430), U(40), g_fRow, g_P.textHi, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    bool on = g_cfg.startWithWindows;
    RECT br = RC(cx + U(114), y + U(2), cx + U(114) + ButtonW(on ? L"Launching at login" : L"Launch at login", on ? IC_CHECK : -1) , y + U(38));
    DrawButton(br, on ? L"Launching at login" : L"Launch at login", on ? 0 : 0, 7300, []() { g_cfg.startWithWindows = !g_cfg.startWithWindows; SetStartWithWindows(g_cfg.startWithWindows); Changed(); }, on ? IC_CHECK : -1);
    y += U(50);
    Tx(L"It is tiny. It naps in your tray until you press the shortcut.", cx - U(330), y, U(660), U(24), g_fBody, g_P.muted, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    y += U(56);
    int w1 = ButtonW(L"Try the bar", IC_PLAY), w2 = ButtonW(L"Start using lily", -1) + U(16);
    int bx = cx - (w1 + w2 + U(12)) / 2;
    DrawButton(RC(bx, y, bx + w1, y + U(42)), L"Try the bar", 0, 7301, []() { PreviewBar(); }, IC_PLAY);
    DrawButton(RC(bx + w1 + U(12), y, bx + w1 + U(12) + w2, y + U(42)), L"Start using lily", 1, 7302,
               []() { g_cfg.onboarded = true; Changed(); SwitchPage(PG_GENERAL); });
}
