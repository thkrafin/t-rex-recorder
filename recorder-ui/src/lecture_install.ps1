# Embedded by the UI. No recording path or content is passed to this installer.
$ErrorActionPreference = 'Stop'
$root = (Get-Location).Path
$stage = Join-Path $root ('.whisper-install-' + [guid]::NewGuid().ToString('N'))
function Download($url, $file, $sha256) {
    & (Join-Path $env:SystemRoot 'System32\curl.exe') -q -fsSL --proto '=https' --proto-redir '=https' --connect-timeout 20 --max-time 900 -o $file $url
    if ($LASTEXITCODE) { throw 'Download failed. Check your internet connection.' }
    if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $sha256) {
        throw 'Download failed SHA-256 validation. Nothing was installed.'
    }
}
try {
    [IO.Directory]::CreateDirectory($stage) | Out-Null
    $zip = Join-Path $stage 'whisper.zip'
    Download 'https://github.com/ggml-org/whisper.cpp/releases/download/v1.8.6/whisper-bin-x64.zip' $zip 'b07ea0b1b4115a38e1a7b07debf581f0b77d999925f8acb8f39d322b0ba0a822'
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, (Join-Path $stage 'cli'))
    $cli = Get-ChildItem -LiteralPath $stage -Recurse -File -Filter 'whisper-cli.exe' | Select-Object -First 1
    if (!$cli) { throw 'Whisper CLI was not found in the package.' }
    & $cli.FullName --help
    if ($LASTEXITCODE) { throw 'Whisper could not start. Check the Visual C++ x64 runtime.' }

    $model = Join-Path $stage 'ggml-base.bin'
    Download 'https://huggingface.co/ggerganov/whisper.cpp/resolve/5359861c739e955e79d9a303bcbc70fb988958b1/ggml-base.bin' $model '60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe'
    $target = Join-Path $root 'whisper'
    [IO.Directory]::CreateDirectory($target) | Out-Null
    Get-ChildItem -LiteralPath $cli.DirectoryName -File -Filter '*.dll' | Copy-Item -Destination $target -Force
    Move-Item -LiteralPath $model -Destination (Join-Path $target 'ggml-base.bin') -Force
    Move-Item -LiteralPath $cli.FullName -Destination (Join-Path $target 'whisper-cli.exe') -Force
} catch {
    [Console]::Out.WriteLine($_.Exception.Message)
    exit 1
} finally {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
}
