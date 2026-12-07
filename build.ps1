# Build Lily with Zig's C++ compiler (no MSVC / Rust needed).
# Requires: zig on PATH. Output: lily.exe (Windows x64, GUI subsystem).
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    zig c++ -target x86_64-windows-gnu -Os -s -DUNICODE -D_UNICODE `
        '-Wl,--subsystem,windows' -o lily.exe main.cpp `
        -lole32 -loleaut32 -luuid -luser32 -lgdi32 -lshell32 -ladvapi32 -lws2_32 -lwinmm -lcomdlg32 -ldwmapi -luiautomationcore -lm
    if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
    $size = (Get-Item lily.exe).Length
    Write-Host "lily.exe built: $([math]::Round($size/1KB,1)) KB"
} finally {
    Pop-Location
}
