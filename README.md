# WhisperCaption

A TVTest plugin that transcribes TVTest's playback audio with [whisper.cpp](https://github.com/ggml-org/whisper.cpp) inside the plugin, and shows the result in a transcription panel and as captions over the video. For Japanese, it can use [Parakeet](#parakeet-japanese) through [speech.cpp](https://github.com/nyosegawa/speech.cpp) instead, which is much faster on the CPU. No external server or Python is needed. It supports 64-bit TVTest on Windows 10/11.

The plugin's user interface is in Japanese. This README gives each UI label in Japanese followed by an English translation, for example 「文字起こし」 (Transcription).

## Requirements

- Visual Studio 2022 or later (Desktop development with C++). The CMake and Ninja that come with Visual Studio can be used
- To run on an NVIDIA GPU, CUDA Toolkit 12.x or later (the current ggml does not compile with 11.x)
- To run on an AMD or Intel GPU, including the integrated GPU of an APU such as the Radeon 780M, the [Vulkan SDK](https://vulkan.lunarg.com/sdk/home#windows) (only for building)

## Building

whisper.cpp is a git submodule. After cloning, run:

```bat
git submodule update --init
```

Run the following in the Visual Studio **x64 Native Tools Command Prompt**.

```bat
rem CPU only
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

rem NVIDIA GPU (CUDA). Set ARCHITECTURES for your GPU (86 for RTX 30 series / RTX A4000, 89 for RTX 40 series)
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGGML_CUDA=ON -DCMAKE_CUDA_ARCHITECTURES=86
cmake --build build

rem AMD / Intel GPU and APU (Vulkan). The Vulkan SDK installer sets VULKAN_SDK
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGGML_VULKAN=ON
cmake --build build
```

- With CUDA 12.9 and Visual Studio 2026, open the command prompt with the MSVC 14.44 toolset (`vcvars64.bat -vcvars_ver=14.44`), because CUDA 12.x does not support the latest MSVC
- To use whisper.cpp from another location, specify `-DWHISPER_CPP_DIR=...`
- To build in the Parakeet engine, extract speech.cpp's release for Windows ([`speech-0.18.1-windows-x64-vulkan.zip`](https://github.com/nyosegawa/speech.cpp/releases/tag/v0.18.1)) and specify the folder with `-DSPEECH_CPP_DIR=...`. Without it, the plugin is built for Whisper alone

After the build, `build\Plugins\` has the same layout as TVTest's Plugins folder.

```
build\Plugins\
  WhisperCaption.tvtp
  WhisperCaption\
    whisper.dll, ggml.dll, ggml-base.dll
    ggml-cpu-*.dll (CPU builds per instruction set; the one that fits the PC is chosen automatically)
    ggml-cuda.dll (CUDA build only)
    ggml-vulkan.dll (Vulkan build only)
    speech\ (with SPEECH_CPP_DIR only)
      speech.dll, ggml.dll, ggml-base.dll, ggml-cpu-*.dll, ggml-vulkan.dll
```

The plugin loads the ggml backends (CPU, CUDA and Vulkan) at run time (`GGML_BACKEND_DL`). Several CPU backends are built, one per instruction set (`GGML_CPU_ALL_VARIANTS`), and the one that fits the PC is chosen. The plugin therefore runs on CPUs other than the one it was built on.

## Installation

1. Exit TVTest and copy the contents of `build\Plugins\` into TVTest's `Plugins\` folder.
2. Put a model in `Plugins\WhisperCaption\`. The default is `ggml-large-v3-turbo-q5_0.bin`. You can get it with whisper.cpp's `models\download-ggml-model.cmd`.

The setup script does steps 1 and 2, and the setup for local translation, in one go. Exit TVTest before running it.

```bat
rem Copy the plugin and download the model
powershell -ExecutionPolicy Bypass -File scripts\setup.ps1 -Plugins "C:\TVTest\Plugins" -Build build

rem Also set up local translation (llama-server and TranslateGemma)
powershell -ExecutionPolicy Bypass -File scripts\setup.ps1 -Plugins "C:\TVTest\Plugins" -Build build -Translation

rem Local translation with PLaMo 3 Translate, which is fast on the CPU alone
powershell -ExecutionPolicy Bypass -File scripts\setup.ps1 -Plugins "C:\TVTest\Plugins" -Build build -Translation -TranslationModel plamo
```

- `-Parakeet` uses [Parakeet](#parakeet-japanese) in place of Whisper: it downloads `parakeet-tdt_ctc-0.6B-ja-Q8_0.gguf` (about 660 MB) and `silero-vad-309K-v6.2-F32.gguf` into `Plugins\WhisperCaption\`, and sets `Model` and `VadModel` in the ini. It needs a plugin built with `SPEECH_CPP_DIR`, such as the release zips, and `-Model` is ignored
- `-Model` selects the Whisper model (`large-v3-turbo-q5_0` (default), `large-v3-turbo-q8_0`, `large-v3-turbo`, `medium`, `small`). It also updates `Model` in the ini
- `-Translation` puts llama.cpp's llama-server (b13171) in `Plugins\WhisperCaption\llama-server\` and a translation model in `Plugins\WhisperCaption\`: TranslateGemma 4B (Q4_K_M, about 2.5 GB) by default, or [PLaMo 3 Translate 0.8B](#using-plamo-3-translate) (Q4_K_M, about 0.57 GB) with `-TranslationModel plamo`. It sets `Translate` to 1 and `TranslationFormat` to the model in the ini, and sets `TranslationServer` and `TranslationServerModel` (automatic server start)
- The llama-server build is chosen as follows: the CUDA 13.5 build if the NVIDIA driver is R580 or later, the CUDA 12.4 build for older drivers, and the Vulkan build for non-NVIDIA GPUs. You can also choose it with `-Backend cuda-13.5`, `cuda-12.4`, `vulkan` or `cpu`
- Downloaded files are checked against the SHA-256 values written in the script. Files that are already present are not downloaded again, so you can rerun the script if it stopped partway
- When updating the translation server, the script extracts the new files into a separate folder, checks the executable, and then switches over. The previous folder is kept as a single `llama-server-backup-<id>` in the same place, and older backups are deleted at the next update. If extracting or switching fails, the old folder is restored and the partly extracted folder is deleted
- Only the specified ini keys are rewritten; other lines and comments are kept. If there is no ini, the script creates one with only the keys it writes (other values use their defaults)

| Environment | Model |
|---|---|
| GPU (CUDA) | `large-v3-turbo-q5_0` (default), `large-v3-turbo` |
| GPU (Vulkan) | `large-v3-turbo-q5_0` (default). On an older or slower integrated GPU, `medium` or `small` |
| CPU only | `small` or `medium` (`base` and smaller are not accurate enough for Japanese) |

The CUDA build loads the CUDA runtime (`cudart64_12.dll`, `cublas64_12.dll`, `cublasLt64_12.dll`) from `Plugins\WhisperCaption\` and from the `bin` folders that the `CUDA_PATH` and `CUDA_PATH_V*` environment variables point to. Restart TVTest after installing the CUDA Toolkit. On a PC without the Toolkit, copy these DLLs into `Plugins\WhisperCaption\`.

On a PC without the CUDA runtime or an NVIDIA driver, the CUDA build automatically recognizes speech on the CPU. The status field shows 「認識中 (GPU)」 (Recognizing (GPU)) or 「認識中 (CPU)」 (Recognizing (CPU)), so you can see which one is in use. When running on the CPU, use a smaller model as shown in the table above.

The Vulkan build needs no extra runtime: it uses `vulkan-1.dll`, which comes with the graphics driver of AMD, Intel and NVIDIA GPUs. On a PC without a Vulkan-capable GPU or driver, it recognizes speech on the CPU. If the status field shows 「認識中 (CPU)」 on a PC with a GPU, update the graphics driver. On an APU, the integrated GPU uses part of the main memory as video memory, which the Whisper model and TranslateGemma for local translation share. For NVIDIA GPUs, use the CUDA build, which is usually faster there.

## Parakeet (Japanese)

A model file ending in `.gguf` is recognized with [speech.cpp](https://github.com/nyosegawa/speech.cpp) instead of whisper.cpp. It is meant for NVIDIA's Parakeet TDT-CTC 0.6B ja, a Japanese-only model, in speech.cpp's GGUF format ([sakasegawa/parakeet-tdt_ctc-0.6b-ja-GGUF](https://huggingface.co/sakasegawa/parakeet-tdt_ctc-0.6b-ja-GGUF)). Use `setup.ps1 -Parakeet`, or put the model and the Silero VAD model ([sakasegawa/silero-vad-GGUF](https://huggingface.co/sakasegawa/silero-vad-GGUF)) in `Plugins\WhisperCaption\` and choose the model in the settings dialog.

- In a 6-minute cooking program on a Ryzen 9 5900X with 4 threads, Parakeet took about 20 seconds against about 260 seconds for Whisper large-v3-turbo q5_0, with about the same accuracy. It runs well enough on the CPU alone. With `Gpu=1` it uses a GPU through Vulkan (NVIDIA, AMD and Intel), and the CPU when there is none.
- Silero VAD finds each utterance as the audio arrives, and each is recognized whole once it ends, so a caption appears about half a second after the speaker stops. There are no partial results (yellow text). Parakeet drops whole sentences from long stretches of speech, so an utterance is cut at `LengthMs`.
- speech.cpp and whisper.cpp each have their own ggml, whose DLLs have the same names. speech.cpp's are in `Plugins\WhisperCaption\speech\`, and one TVTest process can load only one of the two engines: after switching between a `.bin` and a `.gguf` model, restart TVTest.
- `Language`, `StepMs` and `SilenceLevel` are not used: the model recognizes Japanese only.
- Parakeet writes words for songs and sound effects too. An utterance is recognized only when a second Silero VAD with a stricter threshold (0.7) finds speech in it, which drops most of these but also some short interjections such as 「はあ」 or 「どうぞ」.
- Numbers said in a row can be joined: 「3、4cm」 becomes 「34cm」.
- Local translation works as with Whisper.

## Usage

Enable WhisperCaption in TVTest's plugin menu and open the 「文字起こし」 (Transcription) panel. Recognition starts when the status field changes from 「モデル読み込み中」 (Loading model) to 「認識中 (GPU)」 or 「認識中 (CPU)」. Disabling the plugin stops recognition and frees the model. Closing the panel alone does not stop it. The 「文字起こし」 tab appears only while the plugin is enabled, and comes to the front when you enable it.

「字幕」 (Captions) turns the captions over the video on and off. White text is a finalized sentence; yellow text is a partial result that may still change. You can select text in the panel's history and copy it with Ctrl+C. 「保存」 (Save) saves as TXT, SRT or WebVTT. Files are saved in UTF-8 and do not include partial results. Times in the panel history and in TXT are the time each utterance was received (PC clock, hours:minutes:seconds). Times in SRT and WebVTT are the elapsed time since the recognition session started (enabling, changing channels, 「クリア」 (Clear), and so on), so that they can be used as subtitles. Neither matches the PTS of a recorded file.

「一時停止」 (Pause) temporarily stops transcription. The status field shows 「一時停止中」 (Paused), and audio during the pause is not recognized. The history is kept, and partial results and the captions over the video are cleared. The model stays loaded, so pressing 「再開」 (Resume) restarts recognition at once and new text is appended to the same history. Time spent paused is included in the timestamps. Disabling the plugin cancels the pause.

You can also toggle the pause from the side bar. In TVTest's settings, add 「WhisperCaption : 文字起こし一時停止」 (WhisperCaption : Pause transcription) under 「サイドバー」 (Side bar). The icon shows as checked while paused, and cannot be pressed while the plugin is disabled. The same command is available for key assignment.

**The history lasts for one session.** It is cleared by 「クリア」, changing channels, changing the service or audio stream, resetting, and disabling (also while paused). Save anything you need beforehand.

## Local translation (optional)

Finalized captions can be sent to a [llama-server](https://github.com/ggml-org/llama.cpp/tree/master/tools/server) on the same PC and translated through the OpenAI-compatible `/v1/chat/completions`. It is disabled by default. Audio is never sent.

1. Prepare a GGUF model that accepts translation instructions in the normal chat format. Either let the plugin start the server (see "Automatic server start" below) or start it yourself, for example `llama-server.exe -m "D:\models\model.gguf" --host 127.0.0.1 --port 8080 --alias local`.
2. To translate English audio into Japanese, set 「言語」 (Language) to `en` in the plugin settings and turn on 「確定した文を翻訳する」 (Translate finalized sentences). The target language is `ja`, the port `8080` and the model name `local`. Match the port and model name to your server's settings.
3. Turning on 「原文も併記する」 (Also show the original) shows the original text on the upper line and the translation on the lower line. Original text of partial results is shown only in the panel.

You can also turn translation on and off with 「翻訳」 (Translate) in the panel, to the right of 「字幕」. It is the same setting as 「確定した文を翻訳する」 and is saved in the ini. Switching it does not restart recognition, and the history is kept. Turning it off shows sentences waiting for translation in the original language and stops an automatically started server to free GPU memory. Turning it on translates captions finalized from then on (with automatic start, they stay in the original language until the server is ready).

Translation runs in order, one finalized caption at a time. The history and TXT, SRT and WebVTT contain the processed captions according to the display settings. Times are those of the original utterance. Sentences still waiting for translation are not saved. Changing channels or clearing discards queued sentences and stale responses.

If the connection fails, times out (10 seconds) or returns a malformed response, 「翻訳失敗（原文）」 (Translation failed (original)) is shown and that sentence stays in the original language. When more than 4 sentences are queued, the older ones stay in the original language. The server address is fixed to `127.0.0.1`, and authentication is not supported. Models that need a dedicated prompt template may need adjustments on the server side.

### Automatic server start

If you set the path of `llama-server.exe` in 「自動起動」 (Auto start) and the model path in 「GGUF モデル」 (GGUF model), the plugin starts the server when translation starts (enabling the plugin, changing recognition settings) and stops it when the plugin is disabled or TVTest exits. The server also exits if TVTest terminates abnormally (a job object is used). If 「自動起動」 is empty, the plugin does not start a server and connects to one that is already running.

The command line is `"llama-server.exe" <launch arguments> -m "<model>" --host 127.0.0.1 --port <port> --alias "<model name>"`. The default for 「起動引数」 (Launch arguments) is `-c 2048 -np 1 -ngl 99 --jinja`; the plugin's values take precedence for `-m`, `--host`, `--port` and `--alias`. The server runs without a window at below-normal priority, and its output is written to `%TEMP%\WhisperCaption-llama-server.log` (overwritten at each start).

While the model is loading, the status field shows 「翻訳サーバー起動中」 (Starting translation server), and captions finalized meanwhile are shown in the original language. If the server exits partway or is not ready within 5 minutes, 「翻訳失敗（サーバー起動失敗・原文）」 (Translation failed (server failed to start, original)) is shown and later captions stay in the original language. Check the log for the cause. If another server is already running on the same port, the plugin connects to it.

### Using TranslateGemma

Tested with the [TranslateGemma 4B GGUF](https://huggingface.co/bullerwins/translategemma-4b-it-GGUF) and llama-server b13171. The server uses the template built into the GGUF. Remove the older English-to-Japanese-only `--chat-template-file`.

```bat
llama-server.exe -m "D:\models\translategemma-4b-it-Q4_K_M.gguf" --jinja --alias local --host 127.0.0.1 --port 18081 -c 2048 -np 1 -ngl 99
```

In this example, turn on 「確定した文を翻訳する」, choose 「TranslateGemma」 in 「形式」 (Format), and set the port to `18081`. For automatic start, set 「自動起動」 and 「GGUF モデル」; leaving 「起動引数」 at its default gives the same launch as above. The original text is sent as is, and the source and target languages are given in `chat_template_kwargs`. The source language is Whisper's recognition language (with `auto`, the language detected for that segment). For English programs, fixing it to `en` is recommended.

### Using PLaMo 3 Translate

[PLaMo 3 Translate 0.8B](https://huggingface.co/pfnet/plamo-3-translate-0.8b-GGUF) by Preferred Networks is a translation model about a fifth the size of TranslateGemma 4B. Tested with its Q4_K_M GGUF and llama-server b13171. On a Ryzen 9 5900X with the CPU alone, a caption took about 0.25 seconds against about 2 seconds with TranslateGemma 4B, in both directions between Japanese and English, and its translations of a cooking program were about as good, with fewer mistranslated ingredients but a few dropped words. It translates between Japanese, English and 51 other languages.

Choose 「PLaMo 3 Translate」 in 「形式」 (Format), or set `TranslationFormat=plamo` in the ini. The original text is sent as is, and the languages are given as `source_lang` and `target_lang` in `chat_template_kwargs`; with the recognition language `auto`, the source language is the one detected, and without one PLaMo detects it. The default 「起動引数」 works for it.

PLaMo 3 Translate is under the [PLaMo Community License](https://plamo.preferredai.jp/info/plamo-community-license-en): free for personal and other non-commercial use without registration, with conditions for commercial use.

### Sentence breaks and display time when translating

When translating, the plugin checks the volume of roughly the last 0.7 seconds (about 0.95 seconds if the inference interval is under 1 second), and about 1.1 seconds for utterances without sentence-ending punctuation or ending in "...". Sentences split within the same recognition segment are joined before translation. If the inference interval is 1 second or less and the speaker is still talking when the length limit is reached, the plugin waits for one more inference to catch the end of the sentence. If the speaker keeps talking beyond that, the sentence is finalized even mid-sentence.

「最低表示 (ms)」 (Minimum display (ms)) is how long a translated caption stays on the video before switching to the next one. The default is 1800 ms; 0 means no wait. When more than 4 captions are waiting to be shown, the older ones are skipped. The history and saved subtitles are not affected by this wait. Pausing, changing channels or turning captions off discards captions waiting to be shown.

## Settings

In TVTest's settings, select WhisperCaption under 「プラグイン」 (Plugins) and press 「設定...」 (Settings...) to open the settings dialog. You can change the model (the `.bin` files and the `parakeet*.gguf` files in the folder are listed), language, number of threads, GPU use, inference interval, finalize length, silence level, and whether captions are shown at startup. OK saves them to the ini. Out-of-range values are not saved, and the reason is shown next to the input field.

If you change recognition settings while recognizing, recognition restarts at once with the new settings (you are asked to confirm if there is history). If you change the folder, the model is loaded from the new folder, but DLLs such as whisper.dll that are already loaded stay in use until TVTest is restarted.

Settings are saved in `Plugins\WhisperCaption.ini`, next to the plugin. If the ini does not exist when TVTest loads the plugin, a file with the defaults and comments below is created. An existing ini is not changed, except that one with non-ASCII text in another encoding is converted to UTF-16. If you edit the ini by hand, restart TVTest. Every key is optional; omitted keys use their defaults.

The ini is created in UTF-16 (with BOM), so paths that contain Japanese can be written. If you create it yourself, UTF-16 with BOM is best; UTF-8 and Shift_JIS files are converted to it when the plugin loads. If the Plugins folder is not writable, the ini is not created and the plugin runs with the defaults.

The comments in the ini that the plugin creates are in Japanese; they are translated here.

```ini
[Settings]
; Model file name. A relative path is relative to Directory
Model=ggml-large-v3-turbo-q5_0.bin
; Silero VAD model with which Parakeet (parakeet*.gguf) finds the utterances
;VadModel=silero-vad-309K-v6.2-F32.gguf
; Folder that holds whisper.dll and the model. Default: WhisperCaption next to the plugin
;Directory=D:\whisper
; Recognition language. auto for automatic detection
Language=ja
; Number of inference threads. Default: half the logical cores (up to 8)
;Threads=4
; Whether to use the GPU (only with DLLs built with GPU support)
Gpu=1
; Inference interval (ms). Shorter gives faster partial results but more load
StepMs=1500
; Length (ms) at which a sentence is finalized even without a pause in speech
LengthMs=10000
; Volume treated as silence (RMS x 10000). Raise it if background music causes many misrecognitions
SilenceLevel=100
; Initial caption state
Overlay=1
; Local translation (1 to enable)
Translate=0
; Translation format. generic: sent with an instruction to translate / translategemma: TranslateGemma / plamo: PLaMo 3 Translate.
; TranslateGemma=1 of earlier versions is read as translategemma
TranslationFormat=generic
; Minimum display time of translated captions over the video (0-5000 ms)
MinimumCaptionMs=1800
TranslationPort=8080
TranslationModel=local
TargetLanguage=ja
; Also show the original text when translating
ShowOriginal=0
; Path of llama-server.exe. If set, it is started when translation starts and stopped at the end. A relative path is relative to Directory
;TranslationServer=D:\llama.cpp\llama-server.exe
; GGUF model used when starting the server
;TranslationServerModel=D:\models\translategemma-4b-it-Q4_K_M.gguf
; Extra arguments when starting the server. The plugin adds -m, --host, --port and --alias
TranslationServerArgs=-c 2048 -np 1 -ngl 99 --jinja
```

## How it works and caveats

- The 16-bit PCM received from TVTest's SetAudioCallback is mixed down to mono by averaging all channels (with spatial audio, all 24 channels of 22.2ch are received as is). The audio thread only writes into a 20-second buffer and never waits for recognition. When dual mono audio is mixed, select the audio on the TVTest side.
- A worker thread applies a low-pass filter, resamples to 16 kHz, and every `StepMs` recognizes a growing audio window with `whisper_full()` (the same method as whisper.cpp's `examples/stream`). The sentence is finalized when the last 0.7 seconds are quiet or `LengthMs` is reached, and the next window starts with the last 0.2 seconds kept.
- No inference runs when the whole window is below `SilenceLevel`. Segments with a high `no_speech` probability and non-speech tokens are removed. Text that Whisper is unsure of is also dropped when the window has next to no voice, and words that it repeats endlessly are shown once. When a stock phrase replaces the speech of a whole window, the text from before is used. Even so, background music and the like can still produce false output such as 「ご視聴ありがとうございました」 ("Thank you for watching"), and a faint sentence ending right after a cut at `LengthMs` can be lost.
- When changing channels or disabling, a running inference is interrupted with the abort callback.
- If inference cannot keep up with the audio, audio older than 20 seconds is discarded. If this continues, use a smaller model, the GPU, or a larger `StepMs`.
- Captions are positioned using TVTest's internal window class name `TVTest Video Container`. If they do not appear with a derived version or a special renderer, check the panel instead.

## Integration tests

A test host (`tests\Host.cpp`) loads the plugin, converts whisper.cpp's `samples\jfk.wav` to 48 kHz stereo, and feeds it in real time in 100 ms chunks. It checks:

- Loading the model
- Partial and finalized results
- History timestamps
- Clearing the history and recognizing again after a channel change
- Pause and resume (the panel button and the side bar command), and keeping the history's scroll position and selection
- The device shown in the status field (GPU / CPU)
- Disabling and shutdown

With `-DWHISPERCAPTION_TEST_SPEECH_MODEL` (a Parakeet model), `-DWHISPERCAPTION_TEST_SPEECH_VAD`, `-DWHISPERCAPTION_TEST_SPEECH_WAV` (16 kHz mono 16-bit Japanese speech) and `-DWHISPERCAPTION_TEST_SPEECH_EXPECT` (a word it contains), a build with `SPEECH_CPP_DIR` also runs the same test with Parakeet (`transcribe_speech`).

The CUDA and Vulkan builds also run a test that checks that recognition runs on the CPU (`transcribe_jfk_cpu`). The CUDA build hides the CUDA runtime for it. The Vulkan build turns the GPU off with `Gpu=0`, because the Vulkan driver cannot be hidden. With a large model, the CPU test takes a while.

GitHub Actions (`.github/workflows/ci.yml`) builds without CUDA on every pull request and push to master, and runs ctest with `ggml-base.en.bin` and 9 patterns of translation integration tests. Tests that use the GPU and translation with a real llama-server are not checked in CI.

## Releases

Pushing a tag that starts with `v` makes GitHub Actions (`.github/workflows/release.yml`) build the CPU, CUDA and Vulkan versions and publish a zip for each and `SHA256SUMS.txt` on GitHub Releases. Tags that contain `-`, such as `v1.0.0-beta1`, become pre-releases.

```bat
git tag v1.0.0
git push origin v1.0.0
```

All three are built with the Parakeet engine (speech.cpp 0.18.1, whose release zip is checked against its SHA-256). Each zip contains `Plugins\` (the plugin and DLLs, speech.cpp's in `Plugins\WhisperCaption\speech\`), `setup.ps1`, the README and the licenses. Running `setup.ps1 -Build .` in the extracted folder copies the plugin and downloads the model; add `-Parakeet` for Parakeet. The models are not included. The CUDA version is built with CUDA 12.9 and supports Turing (RTX 20) and later GPUs. The CUDA runtime is not included. The Vulkan version is built with Vulkan SDK 1.4.370.0 and uses the Vulkan driver of the GPU.

When the workflow is run manually from the Actions page, no Release is created, and the zips are kept as workflow artifacts.

No tuner is used. Configure with a model to run the tests with ctest.

The following tests run even without a model:

- `speech_check`: voices are told from noise, and repeated words are found and kept once
- `creates_default_ini`: the ini is created with the defaults if it does not exist, an existing ini is not changed, and a UTF-8 ini with Japanese text is converted to UTF-16
- `settings_dialog`: the settings dialog shows the defaults and the list of models, rejects out-of-range values, saves to the ini, and handles Cancel and 「既定値に戻す」 (Restore defaults)

```bat
cmake -B build -DWHISPERCAPTION_TEST_MODEL=D:\models\ggml-tiny.bin
cmake --build build
ctest --test-dir build --output-on-failure
```

The tests build a Plugins-like layout in `build\test\` and run there, so `build\Plugins\` is not changed.

The translation integration tests can be run with Python 3 after the model-configured build above. They connect to a local mock server and check Japanese responses and that the original text is shown for invalid responses.

```bat
python tests/translation.py build
python tests/translation.py build --both
python tests/translation.py build --failure
python tests/translation.py build --gemma --both
python tests/translation.py build --plamo
python tests/translation.py build --launch
python tests/translation.py build --launch --failure
```

`--launch` has the plugin start the script itself in place of llama-server, and checks the command line, waiting for loading, and exit when the plugin is disabled.

## Files

| Path | Contents |
|---|---|
| `src\` | The plugin (`WhisperCaption.cpp`), recognition (`Recognizer.cpp/.h`: the worker thread and the captions; `Engine.h`: the interface of a speech recognizer; `WhisperEngine.cpp`: whisper.cpp; `SpeechEngine.cpp`: speech.cpp and Parakeet), translation (`Translator.cpp`), settings and the settings dialog (`Settings.cpp/.h`, `WhisperCaption.rc`) |
| `sdk\TVTestPlugin.h` | TVTest plugin SDK header. A copy of `sdk/TVTestPlugin.h` from [nanaka5437/TVTest](https://github.com/nanaka5437/TVTest) (commit `b5a7a27d`); the header itself is CC0 |
| `third_party\whisper.cpp` | whisper.cpp (git submodule, MIT License) |
| `scripts\setup.ps1` | Downloads the Whisper or Parakeet model, llama-server and the translation model, and sets up the ini |
| `tests\` | Integration test host and ctest scripts |

## License

WhisperCaption is under the [MIT License](LICENSE). Bundled and referenced components follow these licenses:

- `sdk\TVTestPlugin.h`: CC0
- `third_party\whisper.cpp`: MIT
- speech.cpp (`Plugins\WhisperCaption\speech\` in the release zips): MIT (`LICENSE-speech.cpp`). Its ggml DLLs are under ggml's MIT License, as in `LICENSE-whisper.cpp`
- Parakeet TDT-CTC 0.6B ja (NVIDIA): CC-BY-4.0. Silero VAD: MIT. `setup.ps1` downloads them; they are not in the release zips
- PLaMo 3 Translate 0.8B (Preferred Networks): PLaMo Community License. `setup.ps1 -TranslationModel plamo` downloads it
- Trained whisper models (ggml format): follow the terms of each model's distributor
