# lily

lily is a small dictation app for Windows. It sits in the tray, you hold a key and talk, and the words land where your cursor is.

I measured about 5 MB of private memory at idle on my machine, and the exe is under half a megabyte. That number is the reason the app exists. Most dictation tools load a speech model into RAM and stay there. lily uses the recognizer Windows already ships, so there is nothing to download and nothing to load at startup.

## Quick start

You need Windows 10 or 11, a microphone set as the default device, and a speech recognizer installed for your language (Settings, Time and language, Speech).

1. Run `lily.exe`.
2. Click in any text box.
3. Hold `F9`, speak, and let go. The text is pasted at the cursor.
4. Press `Esc` while holding `F9` to throw a dictation away.

`Ctrl+Alt+V` pastes the last dictation again. The tray menu has the same action, plus a switch for tap to talk, where one press starts and the next press stops.

Every dictation is appended to `history.txt` next to the exe, with a timestamp in front of it. Tray, History viewer, opens a small window where you can search that file.

Double click the tray icon to open the main window. It has six pages. They are Dictate, History, Output, Engines, Meetings, and Settings. The settings page captures a new hotkey and saves everything back to `lily.ini`, so you do not have to edit the file by hand unless you want to.

## Two engines

The default engine is SAPI, the Windows recognizer. It is fast, it works offline, and it is weak on accents and noisy rooms. I use it for short messages at my desk and it is fine there.

The second engine is Whisper through sherpa-onnx. It is much better on real speech and it adds punctuation on its own. It also costs a few hundred MB of RAM while it is loaded, so it only loads on your first dictation and only if you ask for it. Set `engine=neural` in `lily.ini` to use it. The runtime and the tiny.en model do not live in this repo because of their size. Run `fetch-neural.ps1` once and it puts them in `sherpa\` and `models\` in that same folder.

Measured with a generated test wav, the neural engine took 0.4 seconds to transcribe 8 seconds of audio on my machine. The SAPI engine got the words too, but it split them into fragments and invented a stray capital letter in the middle. That file test is also how I found two bugs in the event loop, which I wrote about in the commit history.

## Commands

```
lily.exe --check
```
Prints the recognizer, the default microphone, and the engine setting. Start here if dictation does nothing.

```
lily.exe --test 20
```
Listens through the mic for 20 seconds and prints each finished phrase. Use this before blaming the hotkey.

```
lily.exe --transcribe file.wav
lily.exe --transcribe-neural file.wav
```
Prints a transcript of a media file to stdout. The first command uses SAPI, the second uses Whisper. Any format ffmpeg can decode works, so mp3 and mp4 audio are fine. lily looks for `ffmpeg.exe` next to itself first, then on your PATH. The `-WithFfmpeg` switch on the fetch script downloads a static build if you do not have one.

```
lily.exe --meeting-record 60
```
Records mic and system audio for 60 seconds, transcribes both tracks, and writes the result to `meetings\`. This is the same code path as the tray meeting toggle, exposed as a command so scripts can drive it.

```
lily.exe mcp
```
Starts the MCP server described below.

## Settings

Settings live in `lily.ini` in the same folder. The file is created on first run with comments on every key.

| Key | Default | What it does |
| --- | --- | --- |
| `hotkey` | `F9` | Hold to talk key. `F1` to `F12`, `SPACE`, `RCONTROL`, `CAPSLOCK`, or one plain key work. |
| `mode` | `hold` | Set to `tap` and one press starts dictation, the next press stops it. |
| `engine` | `sapi` | Set to `neural` for the sherpa-onnx Whisper backend. |
| `settle_ms` | `350` | Wait after key release for the last words to arrive. Raise it if sentence endings get clipped. |
| `restore_clipboard` | `1` | Put back what was on the clipboard before the paste. Skipped if you copied something new in the meantime. |
| `append_space` | `1` | Add one space after each dictation. |
| `spoken_punctuation` | `1` | Turn the words period, comma, question mark, and new line into the real things. |
| `remove_fillers` | `1` | Drop standalone um and uh. |
| `smart_capitalize` | `1` | Capitalize sentence starts and the word I. |
| `api_enabled` | `1` | Run the local HTTP API described below. |
| `api_port` | `17890` | Port for that API, bound to 127.0.0.1 only. |
| `neural_model_dir` | `models\sherpa-whisper-tiny.en` | Where the Whisper model files live. |
| `neural_threads` | `2` | Threads for the neural engine. |
| `neural_language` | `en` | Language hint passed to Whisper. |
| `script` | empty | A command that reads the dictation on stdin and writes the replacement on stdout. `%IN%` and `%OUT%` name temp files if you would rather work with files. |

Word fixes live in text files in the same folder, one rule per line in the form `from => to`.

- `replacements.txt` applies to every dictation.
- `vocabulary.txt` is the same format, meant for names and jargon the recognizer keeps getting wrong.
- `replacements-chrome.exe.txt` applies only when Chrome has focus. Name the file after the exe of the app you want to special case.

The output steps run in this order. Replacements first, then vocabulary, per app rules, spoken punctuation, filler removal, capitalization, and your script last. History stores the result after all of them.

## MCP server

`lily.exe mcp` serves the transcripts on this machine over stdio. It is read only and it makes no network calls.

Tools are `list_meetings`, `list_dictations`, `search_transcripts`, `get_transcript`, `get_meeting_notes`, and `get_chapters`. Search is BM25 with a small stemmer and prefix matching, so `running` finds `run` and the typo `dictaton` still finds `dictation` by prefix. Resources are `lily://dictation/<id>` and `lily://meeting/<id>`, returned as Markdown.

Point a client at it like this.

```json
{
  "mcpServers": {
    "lily": { "command": "C:\\path\\to\\lily.exe", "args": ["mcp"] }
  }
}
```

Meetings are plain text or Markdown files in `meetings\`, a folder lily creates beside itself. The file name without its extension becomes the meeting id, and the first line becomes the title. Start a recording from the tray (`Ctrl+Alt+M` works too) and lily captures your mic through waveIn and system audio through WASAPI loopback at the same time. When you stop, both tracks are transcribed, the audio is deleted, and the Markdown file is what stays. Two headings carry the two voices, so a search can tell your words from theirs.

## Local API

lily runs a small HTTP API on 127.0.0.1, port 17890 by default. It is off the network by construction, since it only binds the loopback interface, but it still asks for a token. The token is generated into `lily-token.txt` on first run. Send it as the `X-lily-Token` header.

Routes are `GET /status`, `GET /last`, `GET /history?q=search`, and `POST /paste-last`. The history route takes the same search words as the MCP search. I use it from small scripts on the same machine. Nothing on this list sends audio or text anywhere.

## Building

You need Zig on your PATH. Nothing else. There is no Rust toolchain, no MSVC, and no package manager step.

```
powershell -ExecutionPolicy Bypass -File .\fetch-neural.ps1
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

The first command downloads the sherpa-onnx runtime into `sherpa\` and the Whisper tiny.en int8 model into `models\`. Skip it and lily still builds and runs on SAPI. You only lose the neural engine. The build script checks for `sherpa\c-api.h` and stops with a message if the header is missing, because the neural code will not compile without it.

`build.ps1` writes `lily.exe` in this folder. `python make_icon.py` regenerates `lily.ico` if you change the tray icon.

The sherpa-onnx header in `sherpa\c-api.h` comes from the sherpa-onnx project at k2-fsa, Apache 2.0. The wav test files I used while developing are not in this repo.

## How it works

A low level keyboard hook watches for the hotkey. On key down it switches the recognizer on and shows a small pill at the bottom of the screen with the live hypothesis. On key up it waits `settle_ms`, then takes the finished phrases, runs the output steps, puts the result on the clipboard, and sends `Ctrl+V` to the focused window. Your previous clipboard contents come back after half a second unless the clipboard sequence changed in the meantime.

Recognition events arrive through `ISpRecoContext::GetEvents`. The notify message itself carries no useful parameters, which cost me an evening. The dictation grammar also needs `SetDictationState`, and cycling the recognizer to inactive during startup makes file input end after the first segment. Both of those are in the commit history with the test that caught them.

In neural mode the mic is captured with waveIn at 16 kHz mono instead of SAPI. On key release the buffer goes to sherpa-onnx in one call. That is less smooth than streaming, and it is the main reason the bigger streaming models are still on the roadmap.

## Limits and roadmap

Windows only today. The audio and hotkey code is Win32 throughout, and I have not paid for a Mac to port it to.

Accuracy follows the engine. SAPI is basic. Whisper tiny.en is good for clear speech and it still misses quiet words at the end of a breath. A larger model helps, at a larger RAM cost.

File transcription goes through ffmpeg when the input is not already a wav file, so containers are covered as far as your ffmpeg build covers them. The decoded wav is written to `cache\` and deleted after use.

Annotate (`Ctrl+Alt+A` or the tray) freezes the screen and lets you draw on it while you talk. Enter saves a BMP of the marked up screen plus a Markdown note with the transcript in `annotations\`. Esc throws it away. The voice note is transcribed by a child process, so the drawing UI never waits on the recognizer.

Still to do is a model picker in the settings window for larger sherpa models such as Parakeet. Speaker labels in meeting transcripts come after that. macOS and Linux ports come last. The MCP and API pieces are done, and meeting files written by the recorder show up in both without any extra work.

The license is MIT, and the terms are in the LICENSE file in this repo.
