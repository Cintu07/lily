# lily

lily is a small dictation app for windows. it sits in the tray, you hold a key and talk, and the words land where your cursor is.

idle private memory measured about 5 mb on my machine, and the exe is about 570 kb. that is the reason the app exists. most dictation tools load a speech model into ram and keep it there. lily uses the recognizer windows already ships, so there is nothing to download and nothing to load at startup. a neural engine is there when you want better accuracy, and it only loads when you ask for it.

## quick start

you need windows 10 or 11, a microphone set as the default device, and a speech recognizer installed for your language (settings, time and language, speech).

1. build it or grab the exe from a ci run (see building below), then run `lily.exe`.
2. click in any text box.
3. hold `F9`, speak, and let go. the text is pasted at the cursor.
4. press `Esc` while holding `F9` to throw it away.

while you talk, a soft capsule slips in at the top of the screen. a blossom sits on the left and opens a little wider when you speak up. three silk ribbons flow across the rest of it and swell with your voice, with the loudest sound in the middle and older sound spreading outward. a few petals ride the ribbons. gold ribbons and a spinning blossom mean the text is being worked out. when the paste lands the badge turns leaf green with a tick and a small puff of petals flies off. a vermilion cross, with a short shake, means lily heard nothing. meetings turn the ribbons wisteria purple. clicks pass through the bar. the settings page can move it to the bottom, and the preview button on the dictate page plays the whole sequence without a mic.

![the bar in all of its states](docs/bar.png)

## look

the interface is a sakura theme, light pink by default. the page is a soft pink gradient with out of focus lights, a cherry branch loaded with blossoms comes in from the top right, and a smaller one climbs out of the sidebar corner. petals blow across the window on a light breeze. the big ones are blurred, the way a foreground petal is in an anime sky. everything is drawn with smooth edges.

![the settings window, day sakura](docs/ui-light.png)

the night version swaps the pinks for plum-black and keeps the same branch and petals.

![the settings window, night sakura](docs/ui-night.png)

colours keep one job each. pink is the main action, leaf green is success, gold is work in progress, vermilion is a problem and wisteria is a meeting. a screen has one filled pink button at most. hover is instant, and the sidebar and the buttons show a hand cursor. `theme` in `lily.ini` is `light`, `dark` or `auto`, and the settings page has a picker. `auto` follows the windows app mode. petals cost a timer tick and a back buffer, and they stop painting when the window is minimized.

`Ctrl+Alt+V` pastes the last dictation again. `Ctrl+Alt+M` starts or stops a meeting. `Ctrl+Alt+A` opens annotate. the tray menu has the same actions, plus a switch for tap to talk, where one press starts and the next press stops.

double click the tray icon to open the main window. it has six pages. they are dictate, history, output, engines, meetings, and settings. the settings page captures a new hotkey, can start lily when you sign in, and saves everything back to `lily.ini`, so you only edit the file by hand if you want to.

every dictation is appended to `history.txt` next to the exe with a timestamp in front of it. the history page lists dictations newest first, filters as you type, and copies or deletes the selected row. set `history_days` to drop older lines on start. the file is plain text.

## engines

the default engine is sapi, the windows recognizer. it is fast and it works offline. it is weak on accents and noisy rooms.

the second engine runs speech models through sherpa-onnx. set `engine=neural` in `lily.ini`, or pick it on the engines page. any folder inside `models\` that holds an encoder, a decoder and a tokens file shows up in the model picker. a joiner file means the model is a parakeet style transducer. everything else is treated as whisper. int8 files win over fp32 ones when both are there.

i measured these on my machine, transcribing a 10 second clip from a cold start with the `--transcribe-neural` command. memory is the private peak of the process.

| model | download | time | private peak |
| --- | --- | --- | --- |
| whisper tiny.en | 100 mb | 1.5 s | 285 mb |
| whisper base.en | 150 mb | 2.0 s | 478 mb |
| parakeet tdt 0.6b v2 | 630 mb | 5.7 s | 951 mb |

all three got the test sentences right and base added a comma that tiny left out. every model in that table is english only, and the multilingual whisper models are not wired up yet.

the neural files stay out of the repo. `fetch-neural.ps1` downloads them.

```
.\fetch-neural.ps1                     # tiny.en, the default
.\fetch-neural.ps1 -Model base.en
.\fetch-neural.ps1 -Model small.en
.\fetch-neural.ps1 -Model parakeet
```

the engines page also picks the recognition language. sapi looks for an installed recognizer token for that language and uses it when one exists, and falls back to the system default when none does. a whisper model takes the language as its hint. changing the language or the model rebuilds the recognizer, so the next dictation uses it.

in neural mode the mic is captured with waveIn at 16 khz mono, and the whole utterance goes to the model when you let go. there is no streaming yet, so the live words in the pill only show up with sapi.

## transcript grammar

the output page has a grammar picker. `raw` keeps the words exactly as recognized. `basic` is the default and runs spoken punctuation, filler removal, and capitalization. `polished` adds repeated word removal, drops a few filler phrases such as "you know", and adds a final full stop when one is missing.

the steps run in a fixed order. replacements first, then vocabulary, per app rules, spoken punctuation, filler removal, capitalization, the grammar level, and your script last. history stores the result after all of them.

word fixes live in text files in the same folder, one rule per line in the form `from => to`.

- `replacements.txt` applies to every dictation.
- `vocabulary.txt` is the same format, meant for names and jargon the recognizer keeps getting wrong.
- `replacements-chrome.exe.txt` applies only while chrome has focus. name the file after the exe of the app you want to special case.

## meetings

start a recording from the tray, the meetings page, or `Ctrl+Alt+M`. lily captures your mic through waveIn and system audio through wasapi loopback at the same time. when you stop, each track is split into speech segments, every segment is transcribed, and the audio is deleted. what stays is one markdown file in `meetings\`.

```
Meeting 20261207-101500

## Transcript
[00:03] you: good morning everyone
[00:09] them: we need to ship the release by friday
[00:21] you: i will send the notes after the call

## Notes
Possible action items (keyword match):
- [00:09] them: we need to ship the release by friday
- [00:21] you: i will send the notes after the call
```

`you` is the mic and `them` is whatever the pc played, so a call in a browser or a meeting app gets labels without a diarization model. people who share one channel are not told apart. the notes section is a keyword pass for phrases like "we need to" and "by friday", so treat it as a hint and not a summary.

timestamps come from speech detection on the neural engine, so they mark where each segment starts. with sapi they come from the stream position at recognition time, which lands a little after the phrase begins.

## annotate

`Ctrl+Alt+A` freezes the screen and lets you draw on it while you talk. enter saves a bmp of the marked up screen plus a markdown note with the transcript in `annotations\`. esc cancels. the voice note is transcribed by a child process, so the drawing never waits on the recognizer.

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
prints a transcript of a media file to stdout. the first uses sapi. the second uses the neural engine. `--segments` prints `[mm:ss] text` lines instead of one block. anything that is not a wav goes through ffmpeg. lily looks for `ffmpeg.exe` next to itself first, then on your path, and `fetch-neural.ps1 -WithFfmpeg` downloads a static build if you have none.

```
lily.exe --meeting-record 60
```
records mic and system audio for 60 seconds and writes the meeting file. this is the same code path as the tray toggle.

```
lily.exe --selftest
```
runs the text pipeline, search, parsers, speech detection, and file helpers against fixed inputs. it opens no window and no audio device. ci runs it on every push.

```
lily.exe --render-pill bar.bmp
lily.exe --render-ui folder
```
draw the bar states and every settings page to image files without showing anything. the settings window is created far outside every monitor for this. that is how the interface gets checked on a machine with no screen to spare and no microphone to speak into, which includes the ci runner, though ci does not render it today.

```
lily.exe mcp
```
starts the mcp server described below.

## settings

`lily.ini` sits next to the exe. it is created on first run. every key has a comment.

| key | default | what it does |
| --- | --- | --- |
| `hotkey` | `F9` | hold to talk key. `F1` to `F12`, `SPACE`, `RCONTROL`, `CAPSLOCK`, or one plain key work. |
| `mode` | `hold` | set to `tap` and one press starts dictation, the next press stops it. |
| `engine` | `sapi` | set to `neural` for sherpa-onnx. |
| `neural_model` | `sherpa-whisper-tiny.en` | folder name inside `models\`. |
| `language` | empty | recognition language such as `en-US` or `es-ES`. empty means the system default. |
| `grammar` | `basic` | `raw`, `basic`, or `polished`. see transcript grammar above. |
| `settle_ms` | `350` | wait after key release for the last words to arrive. raise it if sentence endings get clipped. |
| `restore_clipboard` | `1` | put back what was on the clipboard before the paste. skipped if you copied something new in the meantime. |
| `append_space` | `1` | add one space after each dictation. |
| `spoken_punctuation` | `1` | turn the words period, comma, question mark, and new line into the real things. |
| `remove_fillers` | `1` | drop standalone um and uh. |
| `smart_capitalize` | `1` | capitalize sentence starts and the word i. |
| `theme` | `light` | `light` (day sakura), `dark` (night sakura), or `auto` to follow windows. |
| `pill_position` | `top` | `top` or `bottom`. where the capsule appears. |
| `start_with_windows` | `0` | add lily to the per user run key. the settings page writes it. |
| `history_days` | `0` | drop history lines older than this many days on start. 0 keeps everything. |
| `api_enabled` | `1` | run the local http api described below. |
| `api_port` | `17890` | port for that api, bound to 127.0.0.1 only. |
| `neural_threads` | `2` | threads for the neural engine. |
| `neural_language` | `en` | language hint passed to whisper. |
| `ffmpeg_path` | empty | full path to ffmpeg. empty means next to the exe, then the path. |
| `script` | empty | a command that reads the dictation on stdin and writes the replacement on stdout. `%IN%` and `%OUT%` name temp files if you would rather work with files. |

## mcp server

`lily.exe mcp` serves the transcripts on this machine over stdio. it is read only. it makes no network calls.

tools are `list_meetings`, `list_dictations`, `search_transcripts`, `get_transcript`, `get_meeting_notes`, and `get_chapters`. chapters are always empty for now. search is bm25 with a small stemmer and prefix matching. `running` finds `run`, and `ship` finds `shipped`, but a misspelling does not match. resources are `lily://dictation/<id>` and `lily://meeting/<id>`, returned as markdown.

```json
{
  "mcpServers": {
    "lily": { "command": "C:\\path\\to\\lily.exe", "args": ["mcp"] }
  }
}
```

meeting ids are the file name without its extension and the title is the first line, so any markdown file you drop into `meetings\` is served too.

## local api

lily runs a small http api on 127.0.0.1, port 17890 by default. it only binds the loopback interface and it still asks for a token. the token is generated into `lily-token.txt` on first run. send it in the `x-lily-token` header.

routes are `GET /status`, `GET /last`, `GET /history?q=search`, and `POST /paste-last`. all return json. the history route uses the same search as the mcp tool. nothing here sends audio or text off the machine.

## building

you need zig on your path. that is all. no rust toolchain, no msvc, no package manager step.

```
powershell -ExecutionPolicy Bypass -File .\fetch-neural.ps1
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

the fetch script downloads the sherpa-onnx runtime into `sherpa\` and a model into `models\`. the build needs `sherpa\c-api.h` from that runtime, so `fetch-neural.ps1 -RuntimeOnly` is the minimum. skip the model and lily still runs on sapi.

`build.ps1` writes `lily.exe` in this folder. it takes a few seconds. `python make_icon.py` regenerates `lily.ico`.

to install for your user, run `install.ps1`. it copies the exe, the neural files, and a start menu shortcut into `%LOCALAPPDATA%\lily`. `install.ps1 -Uninstall` removes all of it, including history and settings.

every push builds on a windows runner, runs `--selftest`, and uploads the exe as a build artifact.

the sherpa-onnx header in `sherpa\c-api.h` comes from the sherpa-onnx project at k2-fsa, apache 2.0.

## how it works

a low level keyboard hook watches for the hotkey. key down switches the recognizer on and shows the pill. key up waits `settle_ms`, takes the finished phrases, runs the output steps, puts the result on the clipboard, and sends `Ctrl+V` to the focused window. your old clipboard contents come back 600 ms later. if the clipboard changed in the meantime they stay gone, on purpose.

sapi events come through `ISpRecoContext::GetEvents`. the window notification carries no event data, so reading it directly gets you nothing. the dictation grammar also needs `SetDictationState` and not `SetGrammarState`. both are in the commit history with the test that caught them.

## limits

windows only. the audio and hotkey code is win32 throughout, so nothing carries over to another os without a rewrite of those two parts, and the settings window is plain gdi, which would also need replacing.

sapi accuracy is basic and the neural engine does not stream. the whisper `.en` models and parakeet only do english, so a language picked for them has no effect.

speakers are told apart by channel only. two people on the same side of a call both show up as `them`, which is fine for a one on one and not great for a group call where five people talk through the same speakers.

multilingual whisper models are not wired up yet. streaming recognition for live words in neural mode is not there either, and neither is a diarization model for speakers who share a channel. nothing exists for macos or linux, and a port would start by replacing the win32 hotkey and audio code.

the license is mit, and the terms are in the license file in this repo.
