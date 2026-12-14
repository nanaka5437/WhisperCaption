# Exercise the installer offline with a miniature package and model files.
$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ('WhisperCaption-' + [guid]::NewGuid().ToString('N'))
$folder = Join-Path $root 'WhisperCaption'
$server = Join-Path $folder 'llama-server'
$download = Join-Path $folder 'llama-server-download'
New-Item -ItemType Directory -Path $server, $download -Force | Out-Null
Set-Content -LiteralPath (Join-Path $server 'custom.txt') -Value 'keep'
Set-Content -LiteralPath (Join-Path $download 'custom.txt') -Value 'keep'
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
$fixture = Join-Path $server 'custom.txt'
try {
    & ([scriptblock]::Create($setup)) -Plugins $root -Translation -Backend cpu
    throw 'Accepted an incomplete package'
} catch {
    if ($_.Exception.Message -notlike '*llama-server.exe*') { throw }
}
if (!(Test-Path "$server\custom.txt") -or (Test-Path "$folder\llama-server-backup-*")) { throw 'Original changed' }
$fixture = $exe
# Simulate failure after the old directory was backed up.
$broken = $setup.Replace('[IO.Directory]::Move($stage, $server)', "throw 'Switch failed'")
try {
    & ([scriptblock]::Create($broken)) -Plugins $root -Translation -Backend cpu
    throw 'Expected a switch failure'
} catch {
    if ($_.Exception.Message -ne 'Switch failed') { throw }
}
if (!(Test-Path "$server\custom.txt") -or (Test-Path "$folder\llama-server-backup-*")) { throw 'Rollback failed' }
& ([scriptblock]::Create($setup)) -Plugins $root -Translation -Backend cpu
if (!(Test-Path "$server\llama-server.exe") -or !(Test-Path "$folder\llama-server-backup-*\custom.txt") -or
    !(Test-Path "$download\custom.txt")) { throw 'Update or backup failed' }
Write-Host "PASS $root"
