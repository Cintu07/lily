# Install lily for the current user. No admin rights needed.
# Copies the exe and whatever neural files sit beside it into
# %LOCALAPPDATA%\lily and adds a Start menu shortcut.
#
#   .\install.ps1              install or update
#   .\install.ps1 -Uninstall   remove the folder, the shortcut and the sign-in entry
param(
    [switch]$Uninstall
)
$ErrorActionPreference = 'Stop'
$target = Join-Path $env:LOCALAPPDATA 'lily'
$shortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'lily.lnk'

if ($Uninstall) {
    Get-Process -Name lily -ErrorAction SilentlyContinue | Stop-Process -Force
    Remove-Item $shortcut -Force -ErrorAction SilentlyContinue
    Remove-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' -Name 'lily' -ErrorAction SilentlyContinue
    if (Test-Path $target) { Remove-Item $target -Recurse -Force }
    Write-Host 'lily removed. your history and settings went with the folder.'
    return
}

$src = $PSScriptRoot
if (-not (Test-Path (Join-Path $src 'lily.exe'))) {
    throw 'lily.exe is not here yet. run build.ps1 first.'
}
Get-Process -Name lily -ErrorAction SilentlyContinue | Stop-Process -Force
New-Item -ItemType Directory -Force $target | Out-Null
foreach ($f in 'lily.exe', 'lily.ico', 'ffmpeg.exe', 'fetch-neural.ps1') {
    $p = Join-Path $src $f
    if (Test-Path $p) { Copy-Item $p $target -Force }
}
foreach ($d in 'sherpa', 'models') {
    $p = Join-Path $src $d
    if (Test-Path $p) { Copy-Item $p $target -Recurse -Force }
}
$shell = New-Object -ComObject WScript.Shell
$lnk = $shell.CreateShortcut($shortcut)
$lnk.TargetPath = Join-Path $target 'lily.exe'
$lnk.WorkingDirectory = $target
$icon = Join-Path $target 'lily.ico'
if (Test-Path $icon) { $lnk.IconLocation = $icon }
$lnk.Save()
Write-Host "installed to $target"
Write-Host 'start it from the Start menu. turn on start at sign in from the settings page.'
