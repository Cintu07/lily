# lily

lily is a small dictation app for windows. it sits in the tray, you hold a key and talk, and the words land where your cursor is.

i measured about 5 mb of private memory at idle on my machine, the exe is under half a megabyte, and that number is the reason the app exists. most dictation tools load a speech model into ram and stay there. lily uses the recognizer windows already ships, so there is nothing to download and nothing to load at startup.

## quick start

you need windows 10 or 11, a microphone set as the default device, and a speech recognizer installed for your language (settings, time and language, speech).

1. run `lily.exe`.
2. click in any text box.
3. hold `F9`, speak, and let go. the text is pasted at the cursor.
4. press `Esc` while holding `F9` to throw a dictation away.

`Ctrl+Alt+V` pastes the last dictation again. the tray menu has the same action, plus a switch for tap to talk, where one press starts and the next press stops.

every dictation is appended to `history.txt` next to the exe, with a timestamp in front of it. tray, history viewer, opens a small window where you can search that file.

double click the tray icon to open the main window. it has six pages. they are dictate, history, output, engines, meetings, and settings. the settings page captures a new hotkey and saves everything back to `lily.ini`, so you do not have to edit the file by hand unless you want to.

## two engines

the default engine is sapi, the windows recognizer. it is fast, it works offline, and it is weak on accents and noisy rooms. i use it for short messages at my desk and it is fine there.

the second engine is whisper through sherpa-onnx. it is much better on real speech and it adds punctuation on its own. it also costs a few hundred mb of ram while it is loaded, so it only loads on your first dictation and only if you ask for it. set `engine=neural` in `lily.ini` to use it. the runtime and the tiny.en model do not live in this repo because of their size. run `fetch-neural.ps1` once and it puts them in `sherpa\` and `models\` in that same folder.

the engines page also picks the recognition language. with sapi, lily looks for an installed recognizer token for that language. it uses it when one exists. when no matching token is installed it falls back to the system default and keeps working. with the neural engine the language becomes the whisper hint, and changing the picker rebuilds the recognizer so the next dictation uses the new language.

measured with a generated test wav, the neural engine took 0.4 seconds to transcribe 8 seconds of audio on my machine. the sapi engine got the words too, but it split them into fragments and invented a stray capital letter in the middle. that file test is also how i found two bugs in the event loop, which i wrote about in the commit history.

## commands

```
lily.exe --check
```
prints the recognizer, the default microphone, and the engine setting. start here if dictation does nothing.

```
lily.exe --test 20
```
listens through the mic for 20 seconds and prints each finished phrase. use this before blaming the hotkey.

```
lily.exe --transcribe file.wav
lily.exe --transcribe-neural file.wav
```
prints a transcript of a media file to stdout. the first command uses sapi, the second uses whisper. any format ffmpeg can decode works, so mp3 and mp4 audio are fine. lily looks for `ffmpeg.exe` next to itself first, then on your path. the `-WithFfmpeg` switch on the fetch script downloads a static build if you do not have one.

```
lily.exe --meeting-record 60
```
records mic and system audio for 60 seconds, transcribes both tracks, and writes the result to `meetings\`. this is the same code path as the tray meeting toggle, exposed as a command so scripts can drive it.

```
lily.exe mcp
```
starts the mcp server described below.

## settings

settings live in `lily.ini` in the same folder. the file is created on first run with comments on every key.

| key | default | what it does |
| --- | --- | --- |
| `hotkey` | `F9` | hold to talk key. `F1` to `F12`, `SPACE`, `RCONTROL`, `CAPSLOCK`, or one plain key work. |
| `mode` | `hold` | set to `tap` and one press starts dictation, the next press stops it. |
| `engine` | `sapi` | set to `neural` for the sherpa-onnx whisper backend. |
| `language` | empty | recognition language code such as `en-US` or `es-ES`. empty means the system default recognizer. the engines page has a picker for the common ones. |
| `grammar` | `basic` | transcript cleanup level. `raw` keeps the recognised words as they are. `basic` runs spoken punctuation, filler removal, and capitalization. `polished` adds repeated word removal, common filler phrase removal, and a final full stop when one is missing. |
| `settle_ms` | `350` | wait after key release for the last words to arrive. raise it if sentence endings get clipped. |
| `restore_clipboard` | `1` | put back what was on the clipboard before the paste. skipped if you copied something new in the meantime. |
| `append_space` | `1` | add one space after each dictation. |
| `spoken_punctuation` | `1` | turn the words period, comma, question mark, and new line into the real things. |
| `remove_fillers` | `1` | drop standalone um and uh. |
| `smart_capitalize` | `1` | capitalize sentence starts and the word i. |
| `api_enabled` | `1` | run the local http api described below. |
| `api_port` | `17890` | port for that api, bound to 127.0.0.1 only. |
| `neural_model_dir` | `models\sherpa-whisper-tiny.en` | where the whisper model files live. |
| `neural_threads` | `2` | threads for the neural engine. |
| `neural_language` | `en` | language hint passed to whisper. |
| `script` | empty | a command that reads the dictation on stdin and writes the replacement on stdout. `%IN%` and `%OUT%` name temp files if you would rather work with files. |

word fixes live in text files in the same folder, one rule per line in the form `from => to`.

- `replacements.txt` applies to every dictation.
- `vocabulary.txt` is the same format, meant for names and jargon the recognizer keeps getting wrong.
- `replacements-chrome.exe.txt` applies only when chrome has focus. name the file after the exe of the app you want to special case.

the output steps run in this order. replacements first, then vocabulary, per app rules, spoken punctuation, filler removal, capitalization, and your script last. history stores the result after all of them.

## mcp server

`lily.exe mcp` serves the transcripts on this machine over stdio. it is read only and it makes no network calls.

tools are `list_meetings`, `list_dictations`, `search_transcripts`, `get_transcript`, `get_meeting_notes`, and `get_chapters`. search is bm25 with a small stemmer and prefix matching, so `running` finds `run` and the typo `dictaton` still finds `dictation` by prefix. resources are `lily://dictation/<id>` and `lily://meeting/<id>`, returned as markdown.

point a client at it like this.

```json
{
  "mcpServers": {
    "lily": { "command": "C:\\path\\to\\lily.exe", "args": ["mcp"] }
  }
}
```

meetings are plain text or markdown files in `meetings\`, a folder lily creates beside itself. the file name without its extension becomes the meeting id, and the first line becomes the title. start a recording from the tray (`Ctrl+Alt+M` works too) and lily captures your mic through wavein and system audio through wasapi loopback at the same time. when you stop, both tracks are transcribed, the audio is deleted, and the markdown file is what stays. two headings carry the two voices, so a search can tell your words from theirs.

## local api

lily runs a small http api on 127.0.0.1, port 17890 by default. it is off the network by construction, since it only binds the loopback interface, but it still asks for a token. the token is generated into `lily-token.txt` on first run. send it as the `X-lily-Token` header.

routes are `GET /status`, `GET /last`, `GET /history?q=search`, and `POST /paste-last`. the history route takes the same search words as the mcp search. i use it from small scripts on the same machine. nothing on this list sends audio or text anywhere.

## building

you need zig on your path. nothing else. there is no rust toolchain, no msvc, and no package manager step.

```
powershell -ExecutionPolicy Bypass -File .\fetch-neural.ps1
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

the first command downloads the sherpa-onnx runtime into `sherpa\` and the whisper tiny.en int8 model into `models\`. skip it and lily still builds and runs on sapi. you only lose the neural engine. the build script checks for `sherpa\c-api.h` and stops with a message if the header is missing, because the neural code will not compile without it.

`build.ps1` writes `lily.exe` in this folder. `python make_icon.py` regenerates `lily.ico` if you change the tray icon.

the sherpa-onnx header in `sherpa\c-api.h` comes from the sherpa-onnx project at k2-fsa, apache 2.0. the wav test files i used while developing are not in this repo.

## how it works

a low level keyboard hook watches for the hotkey. on key down it switches the recognizer on and shows a small pill at the bottom of the screen with the live hypothesis. on key up it waits `settle_ms`, then takes the finished phrases, runs the output steps, puts the result on the clipboard, and sends `Ctrl+V` to the focused window. your previous clipboard contents come back after half a second unless the clipboard sequence changed in the meantime.

recognition events arrive through `ISpRecoContext::GetEvents`. the notify message itself carries no useful parameters, which cost me an evening. the dictation grammar also needs `SetDictationState`, and cycling the recognizer to inactive during startup makes file input end after the first segment. both of those are in the commit history with the test that caught them.

in neural mode the mic is captured with wavein at 16 khz mono instead of sapi. on key release the buffer goes to sherpa-onnx in one call. that is less smooth than streaming, and it is the main reason the bigger streaming models are still on the roadmap.

## limits and roadmap

windows only today. no port exists yet. the audio and hotkey code is win32 throughout, and i have not paid for a mac to port it to.

accuracy follows the engine. sapi is basic. whisper tiny.en is good for clear speech and it still misses quiet words at the end of a breath. a larger model helps, at a larger ram cost.

file transcription goes through ffmpeg when the input is not already a wav file, so containers are covered as far as your ffmpeg build covers them. the decoded wav is written to `cache\` and deleted after use.

annotate (`Ctrl+Alt+A` or the tray) freezes the screen and lets you draw on it while you talk. enter saves a bmp of the marked up screen plus a markdown note with the transcript in `annotations\`. esc throws it away. the voice note is transcribed by a child process, so the drawing ui never waits on the recognizer.

still to do is a model picker in the settings window for larger sherpa models such as parakeet. speaker labels in meeting transcripts come after that. macos and linux ports come last. the mcp and api pieces are done, and meeting files written by the recorder show up in both without any extra work.

the license is mit, and the terms are in the license file in this repo.
