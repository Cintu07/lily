# lily

lily is a small dictation app for windows. it sits in the tray, you hold a key and talk, and the words land where your cursor is.

idle private memory measures about 5 mb and the exe is about 960 kb. that is the reason the app exists. most dictation tools load a speech model into ram and keep it there, so you pay for it all day whether you dictate or not. lily uses the recognizer windows already ships. there is nothing to download. nothing loads at startup. a neural engine is there when you want better accuracy, and it loads on first use and unloads again after it sits idle.

![the settings window, day sakura](docs/general-light.png)

## quick start

you need windows 10 or 11, a microphone, and a speech recognizer installed for your language (settings, time and language, speech).

1. build it or grab the exe from a ci run (see building), then run `lily.exe`. the first run opens a welcome screen.
2. click in any text box.
3. hold `F9`, speak, and let go. the text is pasted at the cursor.
4. press `Esc` while holding `F9` to throw it away.

## the bar

while you talk, a soft capsule slips in at the top of the screen. a blossom sits on the left and opens a little wider when you speak up. three ribbons flow across the rest. they swell with your voice, loudest in the middle, with older sound spreading outward. a few petals ride along. gold ribbons and a spinning blossom mean the text is being worked out. when the paste lands, the badge turns green with a tick and a puff of petals flies off. a red cross with a short shake means lily heard nothing. meetings turn the ribbons purple. clicks pass through the bar and it never takes focus. it follows the theme and scales with the display.

![the bar in all of its states](docs/bar.png)

## the window

double click the tray icon, or pick open lily. the sidebar has seven pages. they are general, output, history, meetings, annotate, engines and labs. settings apply and save the moment you change them, so there is no save button.

every screen is built from the same few parts, so once you know one you know all of them. the window also describes itself to screen readers through ui automation. each switch, button, tab, list item and text box has a name, a role and its help text, and rows scrolled out of view stay reachable. a row has an icon, a title, one line of help and a control on the right. a switch flips on a click anywhere in its row. a value opens a list. a key cap records a new key. the whole window works from the keyboard. tab or shift tab moves a visible ring between things, enter or space uses the one with the ring, arrows move through lists and dropdowns, and escape closes them.

![the output page with the live try box](docs/output.png)

the look is a sakura theme, light pink by default. the page is a soft pink gradient with out of focus lights. a cherry branch comes in from the top right and a smaller one runs along the sidebar. petals drift across on a light breeze, and the large ones are blurred the way a foreground petal is in an anime sky. shapes and icons are drawn with smooth edges at the real pixel size of your display. the night version keeps all of it in plum and dark.

![the settings window, night sakura](docs/general-night.png)

colours keep one job each, which makes a screen easy to read at a glance. pink is the main action, green is success, gold is work in progress, red is a problem or a recording, and purple is a meeting. hover is instant, controls show a hand cursor, and destructive buttons are red. deleting a dictation or a meeting shows an undo for a few seconds instead of asking first.

petals only move while the window is in front, and half as often when the pointer is still. if windows is set to show no animations, they hold still and the switches snap. a frame takes about 8 ms. an idle window costs nothing.

## shortcuts and the microphone

the main shortcut has three modes. hold to talk, tap to start and tap again to stop, or hold to talk and tap twice to lock the mic on until the next tap. any key works, modifiers included. `Left Alt` works, and lily stops the menu bar from opening when you let go.

`Ctrl+Alt+V` pastes the last dictation again, `Ctrl+Alt+M` starts or stops a meeting and `Ctrl+Alt+A` opens annotate. each letter can be changed. while you record a new key, every key goes to lily and nothing reaches the app underneath, so the recording ends when the window loses focus, when you close it, and after eight seconds.

pick a microphone by name. lily skips a bluetooth headset that would drop to call quality and uses another mic. keep the mic ready opens the device ahead of time, so the neural engine starts at once and the first word is never clipped. windows shows the mic as in use while that is on, and sapi manages its own input and ignores it. the microphone choice applies to both engines. a soft chime or a click can mark the start, the paste and an empty result. the speakers can mute while you talk.

in terminals lily pastes with `Ctrl+Shift+V`, because `Ctrl+V` does nothing there. windows terminal, cmd, powershell, wezterm, alacritty and a few others are recognised.

## output steps

what you say passes through these steps before it is pasted. the order is fixed. the try box on the output page runs them live on whatever you type.

1. replacements, from `replacements.txt`
2. vocabulary, from `vocabulary.txt`
3. per app rules, from `replacements-<app>.exe.txt`
4. spoken punctuation, such as period, comma and new line
5. filler words, such as um and uh
6. repeats and self corrections
7. numbers, emails and links
8. capitalization
9. the grammar level, raw, basic or polished
10. your script, last

self corrections are a heuristic, so check them in the try box before you rely on them. the words after "no wait" replace the same number of words before it, up to four, stopping at a conjunction or a clause break. "meet at three no wait four and bring snacks" becomes "meet at four and bring snacks". "scratch that" drops the clause before it. a repeated word is collapsed, except for ones people repeat on purpose such as "very very".

numbers, emails and links are written the way you would type them. "twenty five percent" becomes `25%`, "three point one four" becomes `3.14`, "twenty twenty six" becomes `2026`, "john dot smith at gmail dot com" becomes `john.smith@gmail.com`, and "github dot com slash lily" becomes `github.com/lily`. single digits stay as words. "one of the five dogs" is left alone.

word fixes live in text files next to the exe, one rule per line in the form `from => to`. `replacements-chrome.exe.txt` applies only while chrome has focus, and the output page has a button that opens the folder.

the script step runs a command that reads the text on stdin and writes the replacement on stdout. `%IN%` and `%OUT%` name temp files if you would rather work with files. dictate without processing skips every step.

## history

every dictation is appended to `history.txt` with a timestamp and the app it was dictated into. the history page lists them newest first. type to filter, select one to read it, copy it or delete it. set the keep time in the header. the file is plain text. each dictation is one line, with line breaks stored as `\n`.

## engines

sapi is the default engine. it is the recognizer that ships with windows. it is fast, it works offline, and it is weak on accents and noisy rooms.

the second engine runs speech models through sherpa-onnx. pick it on the engines page. tiny.en is the default model. any folder inside `models\` that holds an encoder, a decoder and a tokens file shows up in the model picker. a joiner file means the model is a parakeet style transducer. everything else is treated as whisper. int8 files win over fp32 ones when both are there.

i measured these on my machine, transcribing a 10 second clip from a cold start with the `--transcribe-neural` command. memory is the private peak of the process.

| model | download | time | private peak |
| --- | --- | --- | --- |
| whisper tiny.en | 100 mb | 1.5 s | 285 mb |
| whisper base.en | 150 mb | 2.0 s | 478 mb |
| parakeet tdt 0.6b v2 | 630 mb | 5.7 s | 951 mb |

all three got the test sentences right and base added a comma that tiny left out. every model in that table is english only, and the multilingual whisper models are not wired up yet.

neural files stay out of the repo. `fetch-neural.ps1` downloads them.

```
.\fetch-neural.ps1                     # tiny.en, the default
.\fetch-neural.ps1 -Model base.en
.\fetch-neural.ps1 -Model small.en
.\fetch-neural.ps1 -Model parakeet
```

the neural model is freed after it sits unused for five minutes by default, and the next dictation loads it again. it can also transcribe an audio file. with the dropped audio lab on, you can drop one on the window instead.

in neural mode the mic is captured at 16 khz mono and the whole utterance goes to the model when you let go. there is no streaming yet, so live words only show up with sapi.

## meetings

start a recording from the tray, the meetings page or `Ctrl+Alt+M`. lily captures your mic and the system audio at the same time. when you stop, each track is split into speech segments, every segment is transcribed, and the audio is deleted unless you chose to keep it. one markdown file stays in `meetings\`.

```
Meeting 20261207-101500

## Transcript
[00:03] you: good morning everyone
[00:09] them: we need to ship the release by friday
[00:21] you: i will send the notes after the call

## Chapters
- [00:03] Good morning everyone

## Notes
Possible action items (keyword match):
- [00:09] them: we need to ship the release by friday

## Summary
Release ships friday. Notes go out after the call.
```

`you` is the mic and `them` is whatever the pc played. a call in a browser or a meeting app gets labels without a diarization model. people who share one channel are not told apart. chapters start after a pause of 45 seconds, or after five minutes at the next short pause. the notes section is a keyword pass for phrases like "we need to" and "by friday", so treat it as a hint.

summaries come from you. point the summary command at anything that reads a transcript on stdin and prints a summary, such as a local model or a cli, and the summarize button runs it. or copy the prompt and paste it into any assistant. an agent connected over mcp can write one with `set_summary`. with the summaries lab on, the command runs after every meeting.

lily can tell when a call starts. when zoom, teams, slack, discord, webex, skype, whatsapp, telegram or signal starts using the mic, it asks whether to record, records on its own and stops when the call ends, or does nothing. i could not test this against a live call, so treat it as untested.

the settings tab keeps meetings for a set time, saves the audio if you want it, names each file after what was said first, and can put chapters and notes in a second file.

![the meetings page](docs/meetings.png)

## annotate

`Ctrl+Alt+A` freezes the screen and lets you draw on it while you talk. enter saves a bmp of the marked up screen plus a markdown note with the transcript in `annotations\`. esc cancels. the voice note is transcribed by a child process, so the drawing never waits on the recognizer. old pictures are deleted. it covers every monitor.

## labs

six features that are not finished sit behind switches on the labs page. all six start off. a second dictation key, a terminal key that always pastes with `Ctrl+Shift+V`, enter after pasting, copy only, summaries after meetings, and transcribe dropped audio. turning one on shows its extra settings where they belong, for example the second key appears in general.

## commands

```
lily.exe --check
```
prints the recognizer, the default microphone, the engine, and which neural files were found. start here if dictation does nothing.

```
lily.exe --test 20
```
listens through the mic for 20 seconds and prints each finished phrase. use this before blaming the hotkey.

```
lily.exe --transcribe file.mp3
lily.exe --transcribe-neural file.mp3
lily.exe --segments --transcribe-neural file.mp3
```
prints a transcript of a media file to stdout. the first uses sapi and the second the neural engine. `--segments` prints `[mm:ss] text` lines instead of one block. other formats go through ffmpeg. lily looks for `ffmpeg.exe` next to itself first, then on your path, and `fetch-neural.ps1 -WithFfmpeg` downloads a static build if you have none.

```
lily.exe --meeting-record 60
```
records mic and system audio for 60 seconds and writes the meeting file. it is the same code path as the tray toggle.

```
lily.exe --selftest
lily.exe --ui-test
```
the first runs the text steps, the key state machines, history lines, meeting files, search and parsers against fixed inputs, 72 checks, with no window and no audio device. the second opens the real settings window far outside every monitor and drives it with synthetic clicks, typed text and key presses, 33 checks, and times one frame. it writes to a scratch ini and never touches yours.

`test-uia.ps1` starts the window with `--ui-hold`, which keeps it alive far outside every monitor, and reads it through the ui automation client built into windows. it selects tabs, toggles a switch, opens a dropdown and reads history entries, 24 checks. `test-mcp.ps1` starts the mcp server on a made up meeting in a scratch folder, asks it for chapters, saves a summary through `set_summary`, and checks the file.

```
lily.exe --render-pill bar.bmp
lily.exe --render-ui folder
lily.exe --ui-scale=1.5 --render-ui folder
```
draw the bar states and every settings screen to image files without showing anything. `--ui-scale` draws at that scale, and `--theme-dark` draws the night version. that is how the interface gets checked on a machine with no screen to spare and no microphone to speak into. the screenshots above come from it.

```
lily.exe mcp
```
starts the mcp server described below.

## settings

`lily.ini` sits next to the exe. the settings window writes it, and you can edit it by hand while lily is closed.

| key | default | what it does |
| --- | --- | --- |
| `hotkey` | `F9` | the dictation key. `F1` to `F24`, a letter or digit, or a name such as `LALT`, `RCONTROL`, `SPACE`, `CAPSLOCK`, `INSERT`. |
| `mode` | `hold` | `hold`, `tap`, or `double` for hold with a double tap to lock. |
| `paste_last_key`, `meeting_key`, `annotate_key` | `V`, `M`, `A` | the key in `Ctrl+Alt+<key>`. |
| `microphone` | empty | a device name as windows shows it. empty means the system default. |
| `keep_mic_warm` | `0` | keep the device open so dictation starts at once. |
| `avoid_bluetooth` | `1` | skip a headset that would drop to call quality. |
| `sounds`, `sound_volume` | `off`, `50` | `off`, `chime` or `click`, and a volume from 0 to 100. |
| `mute_media` | `0` | mute the speakers while you talk. |
| `engine` | `sapi` | `neural` for sherpa-onnx. |
| `neural_model` | `sherpa-whisper-tiny.en` | folder name inside `models\`. |
| `idle_unload_min` | `5` | free the neural model after this many idle minutes, 0 never. |
| `language` | empty | recognition language such as `en-US` or `es-ES`. empty means the system default. |
| `grammar` | `basic` | `raw`, `basic` or `polished`. |
| `settle_ms` | `350` | wait after key release for the last words to arrive. raise it if sentence endings get clipped. |
| `restore_clipboard` | `1` | put back what was on the clipboard before the paste. skipped if you copied something new in the meantime. |
| `append_space` | `1` | add one space after each dictation. |
| `terminal_paste` | `1` | paste with `Ctrl+Shift+V` in terminals. |
| `spoken_punctuation`, `remove_fillers`, `fix_corrections`, `spoken_numbers`, `smart_capitalize` | `1` | the output steps. |
| `dictate_raw` | `0` | paste exactly what was heard, with no steps. |
| `script` | empty | the script step. |
| `theme` | `light` | `light`, `dark`, or `auto` to follow windows. |
| `pill_position` | `top` | `top` or `bottom`. where the bar appears. |
| `start_with_windows` | `0` | add lily to the per user run key. |
| `history_days` | `0` | drop history lines older than this many days. 0 keeps everything. |
| `meetings` | `1` | turn meeting recording on or off. |
| `calls` | `ask` | `ask`, `always` or `never`, for call detection. |
| `speaker_names`, `live_chapters` | `1` | label lines you and them, and write chapters. |
| `summary_cmd` | empty | the command that summarizes a transcript. |
| `meeting_days`, `annotate_days` | `0`, `30` | delete older files. 0 keeps everything. |
| `keep_meeting_audio`, `descriptive_names`, `separate_notes` | `0` | meeting file options. |
| `meetings_dir` | next to the exe | where meeting files go. |
| `annotate` | `1` | turn annotate on or off. |
| `api_enabled`, `api_port` | `1`, `17890` | the local api below, bound to 127.0.0.1 only. |
| `lab_second`, `lab_terminal`, `lab_enter`, `lab_copy`, `lab_summary`, `lab_drop` | `0` | the labs. `hotkey2` and `terminal_hotkey` hold their keys. |
| `neural_threads`, `neural_language` | `2`, `en` | threads for the neural engine, and the language hint for whisper. |
| `ffmpeg_path` | empty | full path to ffmpeg. empty means next to the exe, then the path. |

## mcp server

`lily.exe mcp` serves the transcripts on this machine over stdio. it makes no network calls and writes nothing except the summary an agent asks it to save.

tools are `list_meetings`, `list_dictations`, `search_transcripts`, `get_transcript`, `get_meeting_notes`, `get_chapters` and `set_summary`. search is bm25 with a small stemmer and prefix matching. `running` finds `run`, and `ship` finds `shipped`, but a misspelling does not match. `get_chapters` returns the start time and title of each chapter. resources are `lily://dictation/<id>` and `lily://meeting/<id>`, returned as markdown.

```json
{
  "mcpServers": {
    "lily": { "command": "C:\\path\\to\\lily.exe", "args": ["mcp"] }
  }
}
```

meeting ids are the file name without its extension and the title is the first line, so any markdown file you drop into `meetings\` is served too.

## local api

lily runs a small http api on 127.0.0.1, port 17890 by default. it only binds the loopback interface and it still asks for a token. the token is in `lily-token.txt`. send it in the `x-lily-token` header.

routes are `GET /status`, `GET /last`, `GET /history?q=search`, and `POST /paste-last`. all return json. the history route uses the same search as the mcp tool. nothing here leaves the machine.

## building

you need zig on your path. that is all. no rust toolchain, no msvc, no package manager step.

```
powershell -ExecutionPolicy Bypass -File .\fetch-neural.ps1
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

the fetch script downloads the sherpa-onnx runtime into `sherpa\` and a model into `models\`. the build needs `sherpa\c-api.h` from that runtime, so `fetch-neural.ps1 -RuntimeOnly` is the minimum. without a model lily runs on sapi.

`build.ps1` writes `lily.exe` in this folder in a few seconds. `python make_icon.py` regenerates `lily.ico`.

to install for your user, run `install.ps1`. it copies the exe, the neural files, and a start menu shortcut into `%LOCALAPPDATA%\lily`. `install.ps1 -Uninstall` removes all of it, including history and settings.

every push builds on a windows runner, runs `--selftest`, `--ui-test`, `test-uia.ps1` and `test-mcp.ps1`, and uploads the exe as a build artifact.

the sherpa-onnx header in `sherpa\c-api.h` comes from the sherpa-onnx project at k2-fsa, apache 2.0.

the code is `main.cpp`, `textsteps.h` for the text steps that need no windows calls, and four `ui_*.inc` files for the settings window. one holds state and drawing, one the row kit, one the pages, and one the window itself.

## how it works

a keyboard hook watches for the shortcuts. a small state machine per key turns key events into start, finish and cancel. key down switches the recognizer on and shows the bar. key up waits `settle_ms`, takes the finished phrases, runs the output steps, puts the result on the clipboard, and sends `Ctrl+V` to the focused window. your old clipboard contents come back 600 ms later. if the clipboard changed in the meantime they stay gone, on purpose.

sapi events come through `ISpRecoContext::GetEvents`. the window notification carries no event data, so reading it directly gets you nothing. the dictation grammar also needs `SetDictationState` and not `SetGrammarState`. both are in the commit history with the test that caught them.

the settings window has no child controls except its text boxes. each frame rebuilds a list of rows, lays them out into cards, and draws every shape into one pixel buffer with signed distance coverage. text goes on top through gdi, and the buffer is copied to the window once.

## limits

windows only. the audio, hotkey and window code is win32 throughout, so nothing carries over to another os without a rewrite of those parts.

the accessibility tree has been checked with the ui automation client in powershell, not yet with narrator or nvda, so expect rough edges there. tab order follows the screen from top to bottom.

sapi accuracy is basic and the neural engine does not stream. the whisper `.en` models and parakeet only do english, so a language picked for them has no effect.

speakers are told apart by channel only. two people on the same side of a call both show up as `them`, which is fine for a one on one and not great for a group call where five people talk through the same speakers. call detection is untested against a live call.

multilingual whisper models are not wired up yet, and neither is streaming recognition for live words in neural mode, a diarization model for speakers who share a channel, or a version for macos and linux.

the license is mit, and the terms are in the license file in this repo.
