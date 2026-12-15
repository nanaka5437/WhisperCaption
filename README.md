# WhisperCaption

TVTest の再生音声を [whisper.cpp](https://github.com/ggml-org/whisper.cpp) でプラグイン内で文字起こしし、文字起こしパネルと映像上の字幕に表示する TVTest プラグインです。外部サーバーや Python は不要です。対応するのは Windows 10/11 の 64 ビット版 TVTest です。

## 必要なもの

- Visual Studio 2022 以降（C++ デスクトップ開発）。CMake と Ninja は Visual Studio に同梱のものを使えます
- NVIDIA GPU で動かす場合は CUDA Toolkit 12.x 以降（11.x では現在の ggml をコンパイルできません）
- **Windows 空間オーディオを使う場合は TVTest 本体に [nanaka5437/TVTest@f1f9a335](https://github.com/nanaka5437/TVTest/commit/f1f9a335a14c3b991f9270299cca9de6518db3fd) の修正が必要です。** 修正がないと、プラグインを有効にしている間 TVTest の音が出なくなります

## ビルド

whisper.cpp は git submodule です。クローンしたら次を実行します。

```bat
git submodule update --init
```

Visual Studio の **x64 Native Tools コマンドプロンプト**で実行します。

```bat
rem CPU のみ
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

rem NVIDIA GPU (CUDA)。ARCHITECTURES は GPU に合わせる (RTX 30 系 / RTX A4000 は 86、RTX 40 系は 89)
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGGML_CUDA=ON -DCMAKE_CUDA_ARCHITECTURES=86
cmake --build build
```

- CUDA 12.9 と Visual Studio 2026 の組み合わせでは、MSVC 14.44 ツールセットでコマンドプロンプトを開きます（`vcvars64.bat -vcvars_ver=14.44`）。CUDA 12.x は最新の MSVC に対応していないためです
- NVIDIA 以外の GPU では `-DGGML_VULKAN=ON` を使います（Vulkan SDK が必要です。動作は未確認です）
- 別の場所にある whisper.cpp を使う場合は `-DWHISPER_CPP_DIR=...` を指定します

ビルドが終わると、`build\Plugins\` が TVTest の Plugins フォルダーと同じ構成になります。

```
build\Plugins\
  WhisperCaption.tvtp
  WhisperCaption\
    whisper.dll, ggml.dll, ggml-base.dll
    ggml-cpu-*.dll（命令セット別の CPU 版。PC に合うものが自動で選ばれます）
    ggml-cuda.dll（CUDA 版のみ）
```

ggml のバックエンド（CPU 版、CUDA 版）は、プラグインが実行時に読み込みます（`GGML_BACKEND_DL`）。CPU 版は命令セット別に複数作られ（`GGML_CPU_ALL_VARIANTS`）、PC に合うものが選ばれます。そのため、ビルドした PC と違う CPU でも動きます。

## インストール

1. TVTest を終了し、`build\Plugins\` の中身を TVTest の `Plugins\` フォルダーにコピーします。
2. モデルを `Plugins\WhisperCaption\` に置きます。既定は `ggml-large-v3-turbo-q5_0.bin` です。whisper.cpp の `models\download-ggml-model.cmd` で取得できます。

1 と 2、およびローカル翻訳の準備は、セットアップスクリプトでまとめて行えます。TVTest を終了してから実行してください。

```bat
rem プラグインのコピーとモデルの取得
powershell -ExecutionPolicy Bypass -File scripts\setup.ps1 -Plugins "C:\TVTest\Plugins" -Build build

rem ローカル翻訳（llama-server と TranslateGemma）も用意する
powershell -ExecutionPolicy Bypass -File scripts\setup.ps1 -Plugins "C:\TVTest\Plugins" -Build build -Translation
```

- `-Model` で Whisper のモデルを選べます（`large-v3-turbo-q5_0`（既定）、`large-v3-turbo-q8_0`、`large-v3-turbo`、`medium`、`small`）。ini の `Model` も書き換えます
- `-Translation` を付けると、llama.cpp の llama-server（b13171）を `Plugins\WhisperCaption\llama-server\` に、TranslateGemma 4B（Q4_K_M、約 2.5 GB）を `Plugins\WhisperCaption\` に置きます。ini の `Translate` と `TranslateGemma` を 1 にし、`TranslationServer` と `TranslationServerModel` を設定します（サーバーの自動起動）
- llama-server の種類は、NVIDIA のドライバーが R580 以降なら CUDA 13.5 版、それより前なら CUDA 12.4 版、NVIDIA 以外は Vulkan 版を選びます。`-Backend cuda-13.5`、`cuda-12.4`、`vulkan`、`cpu` で指定もできます
- ダウンロードしたファイルはスクリプトに書いた SHA-256 と照合します。同じファイルがあれば取り直さないので、途中で止まった場合も再実行できます
- 翻訳サーバーの更新時は、新しいファイルを別フォルダーに展開し、実行ファイルを確認してから切り替えます。直前の旧フォルダーは同じ場所の `llama-server-backup-<識別子>` に 1 つだけ残し、それより前のバックアップは次の更新で消します。展開や切り替えに失敗した場合は、旧フォルダーを元に戻し、展開途中のフォルダーを消します
- ini は指定したキーだけを書き換え、ほかの行とコメントは残します。ini がない場合は、書き込むキーだけの ini を作ります（ほかの値は既定値で動きます）

| 環境 | モデル |
|---|---|
| GPU（CUDA） | `large-v3-turbo-q5_0`（既定）、`large-v3-turbo` |
| CPU のみ | `small` または `medium`（`base` 以下は日本語の精度が不足します） |

CUDA 版は、CUDA ランタイム（`cudart64_12.dll`、`cublas64_12.dll`、`cublasLt64_12.dll`）を `Plugins\WhisperCaption\` と、環境変数 `CUDA_PATH` と `CUDA_PATH_V*` が指す `bin` フォルダーから読み込みます。CUDA Toolkit を入れたあとは TVTest を起動し直してください。Toolkit のない PC では、これらの DLL を `Plugins\WhisperCaption\` にコピーします。

CUDA ランタイムや NVIDIA のドライバーがない PC では、CUDA 版でも自動的に CPU で認識します。状態欄に「認識中 (GPU)」か「認識中 (CPU)」と表示されるので、どちらで動いているか確認できます。CPU で動くときは、上の表のように小さいモデルを使ってください。

## 使い方

TVTest のプラグインメニューで WhisperCaption を有効にし、パネルの「文字起こし」を開きます。状態欄が「モデル読み込み中」から「認識中 (GPU)」または「認識中 (CPU)」に変わると認識が始まります。プラグインを無効にすると認識が止まり、モデルが解放されます。パネルを閉じるだけでは止まりません。「文字起こし」のタブはプラグインが有効なときだけ表示され、有効にすると前面に出ます。

「字幕」で映像上の表示を切り替えます。白が確定した文、黄色が修正される可能性のある途中結果です。パネルの履歴は選択して Ctrl+C でコピーできます。「保存」で TXT、SRT、WebVTT のいずれかを選びます。UTF-8 で保存し、途中結果は含みません。パネルの履歴と TXT の時刻は、その発話を受け取った時刻（PC の時計、時:分:秒）です。SRT と WebVTT の時刻は、字幕として使えるように認識セッション開始（有効化、選局、「クリア」など）からの経過時間です。どちらも録画ファイルの PTS とは異なります。

「一時停止」で文字起こしを一時的に止めます。状態欄は「一時停止中」になり、その間の音声は認識しません。履歴は残り、途中結果と映像上の字幕は消えます。モデルは読み込んだままなので、「再開」を押すとすぐに認識が戻り、同じ履歴に続けて追記されます。一時停止していた時間も時刻に含まれます。プラグインを無効にすると一時停止は解除されます。

一時停止はサイドバーからも切り替えられます。TVTest の設定の「サイドバー」で「WhisperCaption : 文字起こし一時停止」を追加してください。一時停止中はアイコンがチェック状態になり、プラグインが無効なときは押せません。キー割り当てにも同じコマンドがあります。

**履歴はセッション単位です。** 「クリア」、選局、サービス・音声ストリームの変更、リセット、無効化で消去されます（一時停止中でも同じです）。必要な内容は事前に保存してください。

## ローカル翻訳（任意）

確定した字幕を同じ PC 上の [llama-server](https://github.com/ggml-org/llama.cpp/tree/master/tools/server) に送り、OpenAI 互換の `/v1/chat/completions` で翻訳できます。既定では無効です。音声は送信しません。

1. 通常のチャット形式で翻訳指示を受け付ける GGUF モデルを用意します。サーバーはプラグインに起動させるか（下記「サーバーの自動起動」）、別途起動します。別途起動する例は `llama-server.exe -m "D:\models\model.gguf" --host 127.0.0.1 --port 8080 --alias local` です。
2. 英語音声を日本語に訳す場合、プラグイン設定の「言語」を `en` にし、「確定した文を翻訳する」をオンにします。翻訳先は `ja`、ポートは `8080`、モデル名は `local` です。ポートとモデル名はサーバーの設定に合わせてください。
3. 「原文も併記する」をオンにすると、上段に原文、下段に訳文を表示します。途中結果の原文はパネルだけに表示します。

翻訳はパネルの「翻訳」（「字幕」の右）でもオン・オフできます。設定の「確定した文を翻訳する」と同じ設定で、ini に保存されます。切り替えても認識はやり直さず、履歴も残ります。オフにすると翻訳待ちの文は原文で出し、自動起動したサーバーも止めて GPU メモリを空けます。オンにすると、その後に確定した字幕から翻訳します（自動起動の場合はサーバーの準備ができるまで原文）。

翻訳は確定した字幕ごとに順番に実行します。履歴と TXT・SRT・WebVTT には処理済みの字幕が表示設定に従って入ります。時刻は元の発話のものです。翻訳待ちの文は保存されません。選局やクリアで処理待ちの文と古い応答を破棄します。

接続失敗、タイムアウト（10 秒）、応答形式の不備がある場合は「翻訳失敗（原文）」と表示し、その文は原文で残します。処理待ちが 4 件を超えると古い分は原文で残します。接続先は `127.0.0.1` 固定で認証には対応していません。専用の入力テンプレートが必要なモデルは、サーバー側で調整が必要な場合があります。

### サーバーの自動起動

設定の「自動起動」に `llama-server.exe` のパス、「GGUF モデル」にモデルのパスを指定すると、翻訳の開始時（プラグインの有効化、認識設定の変更）にプラグインがサーバーを起動し、無効化や TVTest の終了で止めます。TVTest が異常終了した場合もサーバーは終了します（ジョブオブジェクトを使用）。「自動起動」が空欄なら起動せず、起動済みのサーバーに接続します。

起動時のコマンドラインは `"llama-server.exe" <起動引数> -m "<モデル>" --host 127.0.0.1 --port <ポート> --alias "<モデル名>"` です。「起動引数」の既定は `-c 2048 -np 1 -ngl 99 --jinja` で、`-m`、`--host`、`--port`、`--alias` はプラグインの指定が優先されます。サーバーはウィンドウなし・通常より低い優先度で動き、出力は `%TEMP%\WhisperCaption-llama-server.log` に書かれます（起動ごとに上書き）。

モデルの読み込み中は状態欄に「翻訳サーバー起動中」と表示し、その間に確定した字幕は原文のまま出します。サーバーが途中で終了した場合や 5 分以内に準備ができない場合は「翻訳失敗（サーバー起動失敗・原文）」と表示し、以降の字幕は原文で残します。原因はログで確認してください。同じポートで別のサーバーが動いている場合は、そちらに接続します。

### TranslateGemma を使う場合

[TranslateGemma 4B の GGUF](https://huggingface.co/bullerwins/translategemma-4b-it-GGUF) と llama-server b13171 で確認しています。サーバーは GGUF 内蔵テンプレートを使います。以前の英日固定の `--chat-template-file` は外してください。

```bat
llama-server.exe -m "D:\models\translategemma-4b-it-Q4_K_M.gguf" --jinja --alias local --host 127.0.0.1 --port 18081 -c 2048 -np 1 -ngl 99
```

設定例では「確定した文を翻訳する」と「TranslateGemma 専用」を両方オンにし、ポートを `18081` にします。自動起動する場合は「自動起動」と「GGUF モデル」を指定し、「起動引数」は既定のままで上と同じ起動になります。原文をそのまま送り、`chat_template_kwargs` で翻訳元と翻訳先を指定します。翻訳元には Whisper の認識言語（`auto` のときはその区間の判定結果）を使います。英語の番組では `en` 固定がおすすめです。

### 翻訳時の区切りと表示時間

翻訳時は末尾約 0.7 秒（推論間隔が 1 秒未満の場合は約 0.95 秒）の音量を調べ、文末記号のない発話や「...」で終わる発話は約 1.1 秒分を調べます。同じ認識区間の途中で分割された文はつなげて訳します。推論間隔が 1 秒以下で長さ上限に達した時点でまだ発話中の場合、語尾を拾うためもう 1 回だけ推論を待ちます。それ以上話し続けた場合は途中でも確定します。

「最低表示 (ms)」は映像上の翻訳字幕が次の字幕に切り替わるまでの時間です。既定は 1800 ms、0 で待ち時間なしです。表示待ちが 4 件を超えると古い分を飛ばします。履歴と保存用字幕は表示待ちの影響を受けません。一時停止・選局・字幕オフで表示待ちを破棄します。

## 設定

TVTest の設定の「プラグイン」で WhisperCaption を選び、「設定...」を押すと設定ダイアログが開きます。モデル（フォルダー内の `.bin` を一覧表示）、言語、スレッド数、GPU の使用、推論の間隔、確定する長さ、無音とみなす音量、起動時の字幕表示を変更でき、OK で ini に保存されます。範囲外の値は保存されず、入力欄に理由が表示されます。

認識中に認識の設定を変えると、すぐに認識をやり直して反映します（履歴がある場合は確認します）。フォルダーを変えた場合、モデルは新しいフォルダーから読み込みますが、whisper.dll などの DLL は TVTest を再起動するまで読み込み済みのものを使います。

設定は、プラグインと同じ場所の `Plugins\WhisperCaption.ini` に保存されます。TVTest がプラグインを読み込んだとき ini がなければ、下記の既定値とコメントを書いたファイルを作成します。既存の ini は変更しません。ini を直接編集した場合は TVTest を再起動してください。キーはすべて省略でき、省略したキーには既定値が使われます。

ini は UTF-16（BOM 付き）で作成されるので、日本語を含むパスも書けます。自分で作成する場合も UTF-16 で保存してください（BOM のないファイルは Shift_JIS として読まれます）。Plugins フォルダーに書き込めない場合は作成されず、既定値で動作します。

```ini
[Settings]
; モデルのファイル名。相対パスは Directory からの位置
Model=ggml-large-v3-turbo-q5_0.bin
; whisper.dll とモデルのあるフォルダー。既定はプラグインと同じ場所の WhisperCaption
;Directory=D:\whisper
; 認識する言語。auto で自動判定
Language=ja
; 推論スレッド数。既定は論理コア数の半分（最大 8）
;Threads=4
; GPU を使うか（GPU 対応でビルドした DLL のみ有効）
Gpu=1
; 推論の間隔 (ms)。短いほど途中結果が速く出ますが負荷が上がります
StepMs=1500
; 発話の区切りがなくても確定する長さ (ms)
LengthMs=10000
; 無音とみなす音量 (RMS × 10000)。BGM で誤認識が多いときは上げます
SilenceLevel=100
; 字幕の初期状態
Overlay=1
; ローカル翻訳 (1 で有効)
Translate=0
; TranslateGemma 専用モード
TranslateGemma=0
; 映像上の翻訳字幕の最低表示時間 (0～5000 ms)
MinimumCaptionMs=1800
TranslationPort=8080
TranslationModel=local
TargetLanguage=ja
; 翻訳時に原文も併記
ShowOriginal=0
; llama-server.exe のパス。指定すると翻訳の開始時に起動し、終了時に止めます。相対パスは Directory からの位置
;TranslationServer=D:\llama.cpp\llama-server.exe
; 起動するときの GGUF モデル
;TranslationServerModel=D:\models\translategemma-4b-it-Q4_K_M.gguf
; 起動するときの追加の引数。-m、--host、--port、--alias はプラグインが付けます
TranslationServerArgs=-c 2048 -np 1 -ngl 99 --jinja
```

## 仕組みと注意点

- TVTest の SetAudioCallback から受け取った 16 bit PCM を全チャンネル平均でモノラル化します（空間オーディオでは 22.2ch の 24 チャンネルもそのまま受け取ります）。音声スレッドは 10 秒分のバッファに書き込むだけで、認識を待ちません。二重音声が混在するときは TVTest 側で音声を選択してください。
- ワーカースレッドがローパスフィルターを通して 16 kHz に変換し、`StepMs` ごとに、伸びていく音声ウィンドウを `whisper_full()` で認識します（whisper.cpp の `examples/stream` と同じ方式）。末尾 0.7 秒が静かになるか、`LengthMs` に達すると確定し、末尾 0.2 秒を残して次のウィンドウを始めます。
- ウィンドウ全体が `SilenceLevel` 未満のときは推論しません。`no_speech` 確率の高い区間と非音声トークンは除外します。それでも BGM などで「ご視聴ありがとうございました」のような誤出力が出ることがあります。
- 選局や無効化のときは、実行中の推論を abort コールバックで中断します。
- 推論が音声に追いつかないと、10 秒を超えた古い音声を破棄します。状態が続く場合は、より小さいモデル、GPU、または大きい `StepMs` を使ってください。
- 字幕は TVTest の内部ウィンドウクラス名 `TVTest Video Container` を使って位置を合わせます。派生版や特殊なレンダラーで表示できない場合はパネルで確認してください。

## 結合テスト

テスト用ホスト（`tests\Host.cpp`）がプラグインを読み込み、whisper.cpp の `samples\jfk.wav` を 48 kHz ステレオに変換して 100 ms ずつ実時間で流します。次の点を検査します。

- モデルの読み込み
- 途中結果と確定結果
- 履歴のタイムスタンプ
- 選局による履歴の消去と再認識
- 一時停止と再開（パネルのボタンとサイドバーのコマンド）、履歴のスクロール位置と選択の保持
- 状態欄のデバイス表示（GPU / CPU）
- 無効化と終了処理

CUDA 版では、CUDA ランタイムを隠して CPU で動くことを確かめるテスト（`transcribe_jfk_cpu`）も実行されます。大きいモデルでは CPU のテストに時間がかかります。

GitHub Actions（`.github/workflows/ci.yml`）では、プルリクエストと master への push のたびに CUDA なしでビルドし、`ggml-base.en.bin` を使った ctest と翻訳の結合テスト 7 パターンを実行します。GPU を使うテストと実際の llama-server での翻訳は CI では確認しません。

## リリース

`v` で始まるタグを push すると、GitHub Actions（`.github/workflows/release.yml`）が CPU 版と CUDA 版をビルドし、それぞれの zip と `SHA256SUMS.txt` を GitHub Releases に載せます。`v1.0.0-beta1` のように `-` を含むタグはプレリリースになります。

```bat
git tag v1.0.0
git push origin v1.0.0
```

zip には `Plugins\`（プラグインと DLL）、`setup.ps1`、README、ライセンスが入っています。展開したフォルダーで `setup.ps1 -Build .` を実行すると、プラグインのコピーとモデルのダウンロードができます。CUDA 版は CUDA 12.9 でビルドし、Turing（RTX 20）以降の GPU に対応します。CUDA ランタイムは同梱しません。

Actions の画面から手動で実行した場合は、Release は作らず、zip をワークフローの成果物として残します。

チューナーは使いません。モデルを指定して構成すると ctest で実行できます。

モデルを指定しなくても、次のテストは実行されます。

- `creates_default_ini`: ini がなければ既定値で作成されることと、既存の ini を変更しないこと
- `settings_dialog`: 設定ダイアログに既定値とモデルの一覧が表示されること、範囲外の値を拒否すること、ini に保存されること、キャンセルと「既定値に戻す」の動作

```bat
cmake -B build -DWHISPERCAPTION_TEST_MODEL=D:\models\ggml-tiny.bin
cmake --build build
ctest --test-dir build --output-on-failure
```

テストは `build\test\` に Plugins と同じ構成を作って実行するので、`build\Plugins\` は変更しません。

翻訳の結合テストは上記のモデル指定ビルド後に Python 3 で実行できます。ローカルの模擬サーバーに接続し、日本語の応答と不正な応答時の原文表示を検証します。

```bat
python tests/translation.py build
python tests/translation.py build --both
python tests/translation.py build --failure
python tests/translation.py build --gemma --both
python tests/translation.py build --launch
python tests/translation.py build --launch --failure
```

`--launch` はスクリプト自身を llama-server の代わりにプラグインに起動させ、コマンドライン、読み込み待ち、無効化時の終了を確認します。

## ファイル構成

| パス | 内容 |
|---|---|
| `src\` | プラグイン本体（`WhisperCaption.cpp`）、認識処理（`Recognizer.cpp/.h`）、翻訳（`Translator.cpp`）、設定と設定ダイアログ（`Settings.cpp/.h`、`WhisperCaption.rc`） |
| `sdk\TVTestPlugin.h` | TVTest プラグイン SDK のヘッダー。[nanaka5437/TVTest](https://github.com/nanaka5437/TVTest) の `sdk/TVTestPlugin.h`（コミット `b5a7a27d`）のコピーで、ヘッダー自体は CC0 です |
| `third_party\whisper.cpp` | whisper.cpp（git submodule、MIT ライセンス） |
| `scripts\setup.ps1` | モデルと llama-server・TranslateGemma のダウンロード、ini の設定 |
| `tests\` | 結合テスト用ホストと ctest 用スクリプト |

## ライセンス

WhisperCaption は [MIT ライセンス](LICENSE)です。同梱・参照しているものは次のライセンスに従います。

- `sdk\TVTestPlugin.h`: CC0
- `third_party\whisper.cpp`: MIT
- whisper の学習済みモデル（ggml 形式）: 各モデルの配布元の条件に従ってください
