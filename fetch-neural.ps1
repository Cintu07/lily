# Download the sherpa-onnx runtime and the Whisper tiny.en model.
# Everything lands in sherpa\ and models\ next to this script.
# Run once. Skip it and Lily still builds and runs on the SAPI engine.
param(
    [switch]$RuntimeOnly,
    [switch]$WithFfmpeg
)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    New-Item -ItemType Directory -Force sherpa | Out-Null

    $runtimeDll = 'sherpa\sherpa-onnx-c-api.dll'
    if (-not (Test-Path $runtimeDll)) {
        $tar = Join-Path $env:TEMP 'lily-sherpa-runtime.tar.bz2'
        $url = 'https://github.com/k2-fsa/sherpa-onnx/releases/download/v2.0.3/sherpa-onnx-v2.0.3-win-x64-shared-MD-Release-no-tts.tar.bz2'
        Write-Host 'Downloading sherpa-onnx runtime (about 25 MB)...'
        curl.exe -L -o $tar $url
        if ($LASTEXITCODE -ne 0) { throw "runtime download failed ($LASTEXITCODE)" }
        $extract = Join-Path $env:TEMP 'lily-sherpa-extract'
        if (Test-Path $extract) { Remove-Item $extract -Recurse -Force }
        New-Item -ItemType Directory -Force $extract | Out-Null
        tar.exe -xjf $tar -C $extract
        if ($LASTEXITCODE -ne 0) { throw "runtime extract failed ($LASTEXITCODE)" }
        Get-ChildItem $extract -Recurse -Filter '*.dll' |
            Where-Object { $_.Name -in @('sherpa-onnx-c-api.dll', 'onnxruntime.dll', 'onnxruntime_providers_shared.dll') } |
            ForEach-Object { Copy-Item $_.FullName 'sherpa\' -Force }
        $header = Get-ChildItem $extract -Recurse -Filter 'c-api.h' | Select-Object -First 1
        if ($header) { Copy-Item $header.FullName 'sherpa\c-api.h' -Force }
        Remove-Item $tar -Force -ErrorAction SilentlyContinue
        Remove-Item $extract -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host 'Runtime installed into sherpa\'
    } else {
        Write-Host 'Runtime already present, skipping download'
    }

    if (-not $RuntimeOnly) {
        $modelDir = 'models\sherpa-whisper-tiny.en'
        New-Item -ItemType Directory -Force $modelDir | Out-Null
        $base = 'https://huggingface.co/csukuangfj/sherpa-onnx-whisper-tiny.en/resolve/main'
        foreach ($f in @('tiny.en-encoder.int8.onnx', 'tiny.en-decoder.int8.onnx', 'tiny.en-tokens.txt')) {
            if (Test-Path "$modelDir\$f") { continue }
            Write-Host "Downloading $f..."
            curl.exe -sL -o "$modelDir\$f" "$base/$f"
            if ($LASTEXITCODE -ne 0) { throw "model download failed for $f ($LASTEXITCODE)" }
        }
        Write-Host 'Whisper tiny.en model installed into models\'
    }

    if ($WithFfmpeg -and -not (Test-Path 'ffmpeg.exe')) {
        Write-Host 'Downloading ffmpeg essentials build (about 90 MB)...'
        $zip = Join-Path $env:TEMP 'lily-ffmpeg.zip'
        curl.exe -L -o $zip 'https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-essentials.zip'
        if ($LASTEXITCODE -ne 0) { throw "ffmpeg download failed ($LASTEXITCODE)" }
        $extract = Join-Path $env:TEMP 'lily-ffmpeg-extract'
        if (Test-Path $extract) { Remove-Item $extract -Recurse -Force }
        Expand-Archive $zip $extract
        $ff = Get-ChildItem $extract -Recurse -Filter 'ffmpeg.exe' | Select-Object -First 1
        if (-not $ff) { throw 'ffmpeg.exe not found in archive' }
        Copy-Item $ff.FullName 'ffmpeg.exe' -Force
        Remove-Item $zip -Force -ErrorAction SilentlyContinue
        Remove-Item $extract -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host 'ffmpeg.exe installed next to lily.exe'
    }
    Write-Host 'Done. Run build.ps1, then set engine=neural in lily.ini if you want Whisper.'
} finally {
    Pop-Location
}
