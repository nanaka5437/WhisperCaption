# Exercise the installer offline with a miniature package and model files.
$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ('WhisperCaption-' + [guid]::NewGuid().ToString('N'))
$folder = Join-Path $root 'WhisperCaption'
$server = Join-Path $folder 'llama-server'
$download = Join-Path $folder 'llama-server-download'
function Get-Leftovers($Pattern) { @(Get-ChildItem -LiteralPath $folder -Directory -Filter $Pattern) }
try {
    New-Item -ItemType Directory -Path $server, $download -Force | Out-Null
    Set-Content -LiteralPath (Join-Path $server 'custom.txt') -Value 'keep'
    Set-Content -LiteralPath (Join-Path $download 'custom.txt') -Value 'keep'
    # Left by an earlier run that was interrupted.
    New-Item -ItemType Directory -Path (Join-Path $folder 'llama-server-new-stale') | Out-Null
    $exe = Join-Path $root 'llama-server.exe'
    Set-Content -LiteralPath $exe -Value 'fixture'
    $setup = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\scripts\setup.ps1') -Raw
    # Replace only the downloader so the real update logic handles the test zip.
    $setup = $setup -replace '(?s)function Get-Verified.*?\r?\n}', @'
function Get-Verified($Url, $Path, $Hash) {
    if ($Path.EndsWith('.zip')) {
        Compress-Archive -LiteralPath $fixture -DestinationPath $Path -Force
    }
}
'@
    if ($setup.Contains('curl.exe')) { throw 'Downloader replacement failed' }

    # 1. A package without llama-server.exe is refused, and its staging folder removed.
    $fixture = Join-Path $server 'custom.txt'
    try {
        & ([scriptblock]::Create($setup)) -Plugins $root -Translation -Backend cpu
        throw 'Accepted an incomplete package'
    } catch {
        if ($_.Exception.Message -notlike '*llama-server.exe*') { throw }
    }
    if (!(Test-Path "$server\custom.txt") -or (Get-Leftovers 'llama-server-backup-*')) { throw 'Original changed' }
    if ((Get-Leftovers 'llama-server-new-*').Count -ne 1) { throw 'Staging folder left behind' }

    # 2. A failure after the old folder was backed up puts it back.
    $fixture = $exe
    $broken = $setup.Replace('[IO.Directory]::Move($stage, $server)', "throw 'Switch failed'")
    if ($broken -eq $setup) { throw 'Switch replacement failed' }
    try {
        & ([scriptblock]::Create($broken)) -Plugins $root -Translation -Backend cpu
        throw 'Expected a switch failure'
    } catch {
        if ($_.Exception.Message -ne 'Switch failed') { throw }
    }
    if (!(Test-Path "$server\custom.txt") -or (Get-Leftovers 'llama-server-backup-*')) { throw 'Rollback failed' }
    if ((Get-Leftovers 'llama-server-new-*').Count -ne 1) { throw 'Staging folder left behind' }

    # 3. An update keeps the previous folder and removes the stale staging folder.
    & ([scriptblock]::Create($setup)) -Plugins $root -Translation -Backend cpu
    if (!(Test-Path "$server\llama-server.exe") -or !(Test-Path "$download\custom.txt")) { throw 'Update failed' }
    $backups = Get-Leftovers 'llama-server-backup-*'
    if ($backups.Count -ne 1 -or !(Test-Path "$($backups[0].FullName)\custom.txt")) { throw 'Backup failed' }
    if (Get-Leftovers 'llama-server-new-*') { throw 'Stale staging folder kept' }

    # 4. The next update replaces that backup, so backups do not pile up.
    Set-Content -LiteralPath "$server\WhisperCaption-setup.txt" -Value 'older' -Encoding ASCII
    & ([scriptblock]::Create($setup)) -Plugins $root -Translation -Backend cpu
    $backups = Get-Leftovers 'llama-server-backup-*'
    if ($backups.Count -ne 1 -or !(Test-Path "$($backups[0].FullName)\llama-server.exe") -or
        (Test-Path "$($backups[0].FullName)\custom.txt")) { throw 'Older backup kept' }

    # 5. The model is a file name, or a full path when the ini has another Directory.
    $ini = Join-Path $root 'WhisperCaption.ini'
    if ([IO.File]::ReadAllText($ini) -notmatch '(?m)^Model=ggml-small\.bin\r?$') {
        & ([scriptblock]::Create($setup)) -Plugins $root -Model small
    }
    if ([IO.File]::ReadAllText($ini) -notmatch '(?m)^Model=ggml-small\.bin\r?$') { throw 'Model is not a file name' }
    [IO.File]::WriteAllText($ini, "[Settings]`r`nDirectory=$root\models`r`n", [Text.Encoding]::Unicode)
    & ([scriptblock]::Create($setup)) -Plugins $root -Model small
    if (-not [IO.File]::ReadAllText($ini).Contains("Model=$folder\ggml-small.bin")) { throw 'Model is not found from Directory' }
    Write-Host 'PASS'
} finally {
    if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}
