# Download the sherpa-onnx runtime and a speech model for the neural engine.
# Everything lands in sherpa\ and models\ next to this script.
# Run once. Skip it and lily still builds and runs on the SAPI engine.
#
#   .\fetch-neural.ps1                       whisper tiny.en (100 MB, the default)
#   .\fetch-neural.ps1 -Model base.en        whisper base.en (150 MB)
#   .\fetch-neural.ps1 -Model small.en       whisper small.en (360 MB)
#   .\fetch-neural.ps1 -Model parakeet       parakeet tdt 0.6b v2 int8 (630 MB, english)
#   .\fetch-neural.ps1 -RuntimeOnly          just the runtime and header, used by CI
#   .\fetch-neural.ps1 -WithFfmpeg           also drop a static ffmpeg.exe next to lily.exe
param(
    [ValidateSet('tiny.en', 'base.en', 'small.en', 'parakeet')]
    [string]$Model = 'tiny.en',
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
        Write-Host 'downloading sherpa-onnx runtime (about 25 MB)...'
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
        Write-Host 'runtime installed into sherpa\'
    } else {
        Write-Host 'runtime already present, skipping download'
    }

    if (-not $RuntimeOnly) {
        if ($Model -eq 'parakeet') {
            $dir = 'models\sherpa-parakeet-tdt-0.6b-v2'
            $base = 'https://huggingface.co/csukuangfj/sherpa-onnx-nemo-parakeet-tdt-0.6b-v2-int8/resolve/main'
            $files = @('encoder.int8.onnx', 'decoder.int8.onnx', 'joiner.int8.onnx', 'tokens.txt')
        } else {
            $dir = "models\sherpa-whisper-$Model"
            $base = "https://huggingface.co/csukuangfj/sherpa-onnx-whisper-$Model/resolve/main"
            $files = @("$Model-encoder.int8.onnx", "$Model-decoder.int8.onnx", "$Model-tokens.txt")
        }
        New-Item -ItemType Directory -Force $dir | Out-Null
        foreach ($f in $files) {
            if (Test-Path "$dir\$f") { continue }
            Write-Host "downloading $f..."
            curl.exe -L --fail -o "$dir\$f" "$base/$f"
            if ($LASTEXITCODE -ne 0) {
                Remove-Item "$dir\$f" -Force -ErrorAction SilentlyContinue
                throw "model download failed for $f ($LASTEXITCODE)"
            }
        }
        $name = Split-Path $dir -Leaf
        Write-Host "model installed in $dir. pick it on the engines page, or set neural_model=$name in lily.ini"
    }

    if ($WithFfmpeg -and -not (Test-Path 'ffmpeg.exe')) {
        Write-Host 'downloading ffmpeg essentials build (about 90 MB)...'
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
    Write-Host 'done. run build.ps1, then set engine=neural in lily.ini if you want the neural engine.'
} finally {
    Pop-Location
}
