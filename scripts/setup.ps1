<#
.SYNOPSIS
WhisperCaption のモデル (Whisper または Parakeet) と、ローカル翻訳用の llama-server・翻訳モデルをダウンロードして設定します。

.DESCRIPTION
TVTest の Plugins フォルダーを指定して実行します。TVTest は終了しておいてください。

- Whisper のモデルを Plugins\WhisperCaption\ に置きます。
- -Parakeet を付けると、Whisper の代わりに Parakeet (日本語専用) のモデルと Silero VAD のモデルを
  Plugins\WhisperCaption\ に置き、Parakeet を使う設定を ini に書きます。
- -Translation を付けると、llama.cpp の llama-server を Plugins\WhisperCaption\llama-server\ に、
  翻訳モデルを Plugins\WhisperCaption\ に置き、翻訳と自動起動の設定を ini に書きます。翻訳モデルは
  -TranslationModel で選びます: translategemma (TranslateGemma 4B Q4_K_M、既定) か
  plamo (PLaMo 3 Translate 0.8B Q4_K_M。小さく、CPU だけでも速い)。
- -Build を付けると、ビルドした build\Plugins の中身 (WhisperCaption.tvtp と DLL、speech\ フォルダー) もコピーします。

ダウンロードしたファイルは、スクリプトに書いた SHA-256 と照合します。ハッシュが合うファイルが
すでにあれば取り直しません。ini は指定したキーだけを書き換え、ほかの行とコメントは残します。

.EXAMPLE
powershell -ExecutionPolicy Bypass -File scripts\setup.ps1 -Plugins "C:\TVTest\Plugins" -Translation

.EXAMPLE
powershell -ExecutionPolicy Bypass -File scripts\setup.ps1 -Plugins "C:\TVTest\Plugins" -Build build -Model small

.EXAMPLE
powershell -ExecutionPolicy Bypass -File scripts\setup.ps1 -Plugins "C:\TVTest\Plugins" -Build build -Parakeet
#>
[CmdletBinding()]
param(
    # TVTest の Plugins フォルダー
    [Parameter(Mandatory)][string]$Plugins,
    # Whisper のモデル。GPU なら large-v3-turbo-q5_0、CPU だけなら small か medium
    [ValidateSet('large-v3-turbo-q5_0', 'large-v3-turbo-q8_0', 'large-v3-turbo', 'medium', 'small')]
    [string]$Model = 'large-v3-turbo-q5_0',
    # Whisper の代わりに Parakeet (日本語専用) を使う。-Model は無視する
    [switch]$Parakeet,
    # llama-server と翻訳モデルも用意し、翻訳を有効にする
    [switch]$Translation,
    # 翻訳モデル。plamo は PLaMo Community License (商用利用には条件あり)
    [ValidateSet('translategemma', 'plamo')]
    [string]$TranslationModel = 'translategemma',
    # llama-server の種類。auto は NVIDIA のドライバーから CUDA 13.5 / 12.4 を選び、それ以外は Vulkan
    [ValidateSet('auto', 'cuda-13.5', 'cuda-12.4', 'vulkan', 'cpu')]
    [string]$Backend = 'auto',
    # ビルドフォルダー (例: build)。指定すると build\Plugins の中身をコピーする
    [string]$Build
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

# Pinned downloads. Update the build and the hashes together.
$LlamaBuild = 'b13171'
$LlamaRelease = "https://github.com/ggml-org/llama.cpp/releases/download/$LlamaBuild"
$WhisperModels = @{
    'large-v3-turbo-q5_0' = '394221709cd5ad1f40c46e6031ca61bce88931e6e088c188294c6d5a55ffa7e2'
    'large-v3-turbo-q8_0' = '317eb69c11673c9de1e1f0d459b253999804ec71ac4c23c17ecf5fbe24e259a1'
    'large-v3-turbo'      = '1fc70f774d38eb169993ac391eea357ef47c88757ef72ee5943879b7e8e2bc69'
    'medium'              = '6c14d5adee5f86394037b4e4e8b59f1673b6cee10e3cf0b11bbdbee79c156208'
    'small'               = '1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b'
}
# Parakeet TDT-CTC 0.6B ja (NVIDIA, CC-BY-4.0) and Silero VAD (MIT) in speech.cpp's GGUF format, at pinned revisions.
$ParakeetModels = @(
    @{ Name = 'parakeet-tdt_ctc-0.6B-ja-Q8_0.gguf'
       Url  = 'https://huggingface.co/sakasegawa/parakeet-tdt_ctc-0.6b-ja-GGUF/resolve/a9bbd064d7bfb57804f5a919bb0446292e600e0d/parakeet-tdt_ctc-0.6B-ja-Q8_0.gguf'
       Hash = '6ff90c5240f0778dfb44816916eb3c8e634645e120170d6ae43c0f50a11d79d0' },
    @{ Name = 'silero-vad-309K-v6.2-F32.gguf'
       Url  = 'https://huggingface.co/sakasegawa/silero-vad-GGUF/resolve/7fcb7aa2a70c312f8579fc987b3e1cdecf9321ca/silero-vad-309K-v6.2-F32.gguf'
       Hash = '2fc312514e5fc4fa4ffd02b25c76a4853fa4130e8fb9777d01502183b01238cb' }
)
$LlamaPackages = @{
    'cuda-13.5' = @(
        @{ Name = "llama-$LlamaBuild-bin-win-cuda-13.5-x64.zip"; Hash = 'a3dda258640781774c571ad944708a854f8058970c5a64494c8e9af7d13b106a' },
        @{ Name = 'cudart-llama-bin-win-cuda-13.5-x64.zip'; Hash = 'c2bf4cc202bfbaaa7a0b75f5082457c3811326947bb216059b72839d844e9cba' })
    'cuda-12.4' = @(
        @{ Name = "llama-$LlamaBuild-bin-win-cuda-12.4-x64.zip"; Hash = 'eeb76673d161f9711eccc069628d922ed2e21447f9204908a8b51c48bf07207b' },
        @{ Name = 'cudart-llama-bin-win-cuda-12.4-x64.zip'; Hash = '8c79a9b226de4b3cacfd1f83d24f962d0773be79f1e7b75c6af4ded7e32ae1d6' })
    'vulkan'    = @(
        @{ Name = "llama-$LlamaBuild-bin-win-vulkan-x64.zip"; Hash = '71436f810fce3195ce5f90603184cc14da31f5401c60d1624ef8c723ff74a0cd' })
    'cpu'       = @(
        @{ Name = "llama-$LlamaBuild-bin-win-cpu-x64.zip"; Hash = '5d91f747a77f5418ba825ec7f6b7a51c31fdbada720a51ad6ba3c3982525fbef' })
}
$TranslationModels = @{
    'translategemma' = @{
        Label = 'TranslateGemma'
        Name  = 'translategemma-4b-it-Q4_K_M.gguf'
        Url   = 'https://huggingface.co/bullerwins/translategemma-4b-it-GGUF/resolve/main/translategemma-4b-it-Q4_K_M.gguf'
        Hash  = '7f7357c14abd9da4eb200b38b05da502cd6e10d7e1d403fbc9f78c19f3209b72'
    }
    'plamo' = @{
        Label = 'PLaMo 3 Translate'
        Name  = 'plamo-3-translate-0.8b-Q4_K_M.gguf'
        Url   = 'https://huggingface.co/pfnet/plamo-3-translate-0.8b-GGUF/resolve/437115d67f543bcf630eac1cdc0735f8cdee4b2e/plamo-3-translate-0.8b-Q4_K_M.gguf'
        Hash  = '70891ec70dc7ab4205745a38307867c2881b99239f20327927633abfe4bc9ec6'
    }
}

function Test-Hash([string]$Path, [string]$Hash) {
    (Test-Path -LiteralPath $Path) -and (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -eq $Hash
}

# Downloads to Path, unless a file with the hash is there. A partial download
# (.part) is resumed, and the file is renamed only after the hash matches.
function Get-Verified([string]$Url, [string]$Path, [string]$Hash) {
    if (Test-Hash $Path $Hash) {
        Write-Host "  そのまま使います: $(Split-Path $Path -Leaf)"
        return
    }
    Write-Host "  ダウンロード中: $(Split-Path $Path -Leaf)"
    $part = "$Path.part"
    & curl.exe -fL --retry 3 -C - -s -S -o $part $Url
    if ($LASTEXITCODE -ne 0) {
        # A server that cannot resume answers with an error: start over once.
        Remove-Item -LiteralPath $part -ErrorAction SilentlyContinue
        & curl.exe -fL --retry 3 -s -S -o $part $Url
        if ($LASTEXITCODE -ne 0) { throw "ダウンロードに失敗しました: $Url" }
    }
    if (-not (Test-Hash $part $Hash)) {
        Remove-Item -LiteralPath $part
        throw "SHA-256 が一致しません: $Url"
    }
    Move-Item -LiteralPath $part -Destination $Path -Force
}

function Select-Backend {
    if ($Backend -ne 'auto') { return $Backend }
    $smi = Get-Command nvidia-smi.exe -ErrorAction SilentlyContinue
    if ($smi) {
        $driver = (& $smi.Source --query-gpu=driver_version --format=csv,noheader 2>$null | Select-Object -First 1)
        if ($driver -match '^(\d+)') {
            # CUDA 13 needs the R580 driver or later.
            if ([int]$Matches[1] -ge 580) { return 'cuda-13.5' }
            return 'cuda-12.4'
        }
    }
    return 'vulkan'
}

# The ini is UTF-16. The profile API keeps the encoding and the other lines.
Add-Type -Namespace WhisperCaptionSetup -Name Profile -MemberDefinition @'
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern bool WritePrivateProfileString(string section, string key, string value, string file);
[DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
public static extern uint GetPrivateProfileString(string section, string key, string fallback, System.Text.StringBuilder value, uint size, string file);
'@
function Set-IniValues([string]$Ini, [System.Collections.Specialized.OrderedDictionary]$Values) {
    if (-not (Test-Path -LiteralPath $Ini)) {
        # UTF-16 with a BOM, as the plugin writes it, so that non-ASCII paths work.
        [IO.File]::WriteAllText($Ini, "[Settings]`r`n", [Text.UnicodeEncoding]::new($false, $true))
    }
    foreach ($key in $Values.Keys) {
        # $null deletes the key. PowerShell would pass it as "", which writes an empty value.
        $value = if ($null -eq $Values[$key]) { [NullString]::Value } else { $Values[$key] }
        if (-not [WhisperCaptionSetup.Profile]::WritePrivateProfileString('Settings', $key, $value, $Ini)) {
            throw "ini に書き込めませんでした: $Ini"
        }
        if ($null -eq $Values[$key]) { Write-Host "  $key (削除)" } else { Write-Host "  $key=$($Values[$key])" }
    }
}

$Plugins = (Resolve-Path -LiteralPath $Plugins).Path
$folder = Join-Path $Plugins 'WhisperCaption'
$ini = Join-Path $Plugins 'WhisperCaption.ini'
New-Item -ItemType Directory -Force -Path $folder | Out-Null

$running = Get-Process TVTest -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -and $_.Path.StartsWith((Split-Path $Plugins -Parent) + '\', [StringComparison]::OrdinalIgnoreCase) }
if ($running) { throw "この Plugins フォルダーの TVTest が起動しています。終了してから実行してください。" }

if ($Build) {
    Write-Host "プラグインをコピーします"
    $source = Join-Path (Resolve-Path -LiteralPath $Build).Path 'Plugins'
    if (-not (Test-Path -LiteralPath (Join-Path $source 'WhisperCaption.tvtp'))) { throw "ビルド結果がありません: $source" }
    Copy-Item -LiteralPath (Join-Path $source 'WhisperCaption.tvtp') -Destination $Plugins -Force
    Get-ChildItem -LiteralPath (Join-Path $source 'WhisperCaption') -Filter '*.dll' -File |
        Copy-Item -Destination $folder -Force
    # speech.cpp's DLLs (Parakeet) have a folder of their own: its ggml is not whisper.cpp's.
    $speech = Join-Path $source 'WhisperCaption\speech'
    if (Test-Path -LiteralPath (Join-Path $speech 'speech.dll')) {
        $speechDest = Join-Path $folder 'speech'
        New-Item -ItemType Directory -Force -Path $speechDest | Out-Null
        Get-ChildItem -LiteralPath $speech -Filter '*.dll' -File |
            Copy-Item -Destination $speechDest -Force
    }
}

if ($Parakeet) {
    if (-not (Test-Path -LiteralPath (Join-Path $folder 'speech\speech.dll'))) {
        throw "Parakeet 用の speech.dll がありません: $(Join-Path $folder 'speech')。Parakeet に対応したプラグインを -Build でコピーしてください。"
    }
    Write-Host "Parakeet と Silero VAD のモデル"
    foreach ($file in $ParakeetModels) {
        Get-Verified $file.Url (Join-Path $folder $file.Name) $file.Hash
    }
    $settings = [ordered]@{ Model = $ParakeetModels[0].Name; VadModel = $ParakeetModels[1].Name }
} else {
    Write-Host "Whisper のモデル ($Model)"
    $modelFile = "ggml-$Model.bin"
    Get-Verified "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/$modelFile" (Join-Path $folder $modelFile) $WhisperModels[$Model]
    $settings = [ordered]@{ Model = $modelFile }
}

if ($Translation) {
    $kind = Select-Backend
    Write-Host "llama-server ($LlamaBuild, $kind)"
    $server = Join-Path $folder 'llama-server'
    $stamp = Join-Path $server 'WhisperCaption-setup.txt'
    $version = "$LlamaBuild $kind"
    if ((Test-Path -LiteralPath $stamp) -and (Get-Content -LiteralPath $stamp -Raw).Trim() -eq $version -and
            (Test-Path -LiteralPath (Join-Path $server 'llama-server.exe'))) {
        Write-Host "  そのまま使います: $version"
    } else {
        $download = Join-Path $folder 'llama-server-download'
        New-Item -ItemType Directory -Force -Path $download | Out-Null
        foreach ($package in $LlamaPackages[$kind]) {
            Get-Verified "$LlamaRelease/$($package.Name)" (Join-Path $download $package.Name) $package.Hash
        }
        # Stage on the same volume. Directory.Move fails if the destination already exists.
        $id = [guid]::NewGuid().ToString('N')
        $stage = Join-Path $folder "llama-server-new-$id"
        $backup = Join-Path $folder "llama-server-backup-$id"
        New-Item -ItemType Directory -Path $stage | Out-Null
        $existing = Test-Path -LiteralPath $server -PathType Container
        $moved = $false
        try {
            foreach ($package in $LlamaPackages[$kind]) {
                Expand-Archive -LiteralPath (Join-Path $download $package.Name) -DestinationPath $stage -Force
            }
            if (-not (Test-Path -LiteralPath (Join-Path $stage 'llama-server.exe') -PathType Leaf)) {
                throw "展開したフォルダーに llama-server.exe がありません: $stage"
            }
            Set-Content -LiteralPath (Join-Path $stage 'WhisperCaption-setup.txt') -Value $version -Encoding ASCII
            if ($existing) {
                [IO.Directory]::Move($server, $backup)
                $moved = $true
            }
            [IO.Directory]::Move($stage, $server)
        } catch {
            # Put the previous installation back and leave nothing half-made behind.
            if ($moved) {
                try {
                    [IO.Directory]::Move($backup, $server)
                } catch {
                    Write-Warning "旧フォルダーの復元に失敗しました: $backup ($_)"
                }
            }
            if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction Continue }
            throw
        }
        # Keep only the installation this update replaced, and drop what earlier failed runs left.
        Get-ChildItem -LiteralPath $folder -Directory |
            Where-Object { ($_.Name -like 'llama-server-backup-*' -or $_.Name -like 'llama-server-new-*') -and $_.FullName -ne $backup } |
            ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force -ErrorAction Continue }
        if ($existing) { Write-Host "  旧フォルダーを保存しました: $backup" }
        foreach ($package in $LlamaPackages[$kind]) {
            Remove-Item -LiteralPath (Join-Path $download $package.Name) -ErrorAction Continue
        }
        Write-Host "  展開しました: $server"
    }

    $translator = $TranslationModels[$TranslationModel]
    Write-Host $translator.Label
    $gguf = Join-Path $folder $translator.Name
    Get-Verified $translator.Url $gguf $translator.Hash

    $settings['Translate'] = '1'
    $settings['TranslationFormat'] = $TranslationModel
    $settings['TranslateGemma'] = $null # Replaced by TranslationFormat
    $settings['TranslationServer'] = Join-Path $server 'llama-server.exe'
    $settings['TranslationServerModel'] = $gguf
}

# The plugin looks for a relative Model in Directory, when the ini has one. The models are in $folder.
$directory = [Text.StringBuilder]::new(1024)
[void][WhisperCaptionSetup.Profile]::GetPrivateProfileString('Settings', 'Directory', '', $directory, 1024, $ini)
if ($directory.Length -and $directory.ToString().TrimEnd('\') -ne $folder) {
    foreach ($key in 'Model', 'VadModel') {
        if ($settings.Contains($key)) { $settings[$key] = Join-Path $folder $settings[$key] }
    }
}

Write-Host "設定を書き込みます: $ini"
Set-IniValues $ini $settings
Write-Host "完了しました。TVTest を起動して WhisperCaption を有効にしてください。"
