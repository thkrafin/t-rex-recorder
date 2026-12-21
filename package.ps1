param([switch]$Replace)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$archive = Join-Path $PSScriptRoot 'T-Rex-Recorder-win64.zip'
if ((Test-Path -LiteralPath $archive) -and !$Replace) {
    throw 'T-Rex-Recorder-win64.zip already exists. Use -Replace to publish a fresh build.'
}
# Ship only release files. No local settings, models downloaded by users, or recordings.
$payload = @(
    'T-Rex Recorder.cmd', 'recorder-ui.exe', 'runtime/bin/64bit/core-daemon.exe',
    'stage-runtime.ps1', 'recover.ps1', 'README.md',
    'assets/logo.ico', 'assets/logo.png', 'assets/circle.png',
    'assets/selfie-segmentation.onnx', 'assets/selfie-segmentation.LICENSE',
    'ffmpeg.exe', 'ffprobe.exe', 'ffplay.exe', 'assets/ffmpeg.LICENSE'
)
$partial = Join-Path $PSScriptRoot ('.package-' + [guid]::NewGuid() + '.zip')
try {
    tar.exe -acf $partial @payload
    if ($LASTEXITCODE) { throw 'Packaging failed; previous archive retained.' }
    if ($Replace -and (Test-Path -LiteralPath $archive)) {
        [IO.File]::Replace($partial, $archive, [NullString]::Value)
    } else {
        [IO.File]::Move($partial, $archive)
    }
    Get-Item -LiteralPath $archive
} finally {
    if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial }
}

# Single-file installer: [stub][zip payload]["TREXPKG1"][u64 payload size].
$stub = Join-Path $PSScriptRoot '.setup-stub.exe'
$setup = Join-Path $PSScriptRoot 'T-Rex-Recorder-Setup.exe'
$clang = Join-Path $PSScriptRoot 'llvm-mingw-20240619-ucrt-x86_64\bin\clang++.exe'
if (!(Test-Path -LiteralPath $clang)) { throw 'llvm-mingw toolchain is missing; run setup.ps1 first.' }
if (!(Test-Path -LiteralPath (Join-Path $PSScriptRoot 'ffmpeg.exe'))) { throw 'ffmpeg.exe is missing beside this script.' }
& $clang -O2 -std=c++20 -mwindows -static (Join-Path $PSScriptRoot 'installer.cpp') build-icon.o -o $stub -lshell32 -luser32
if ($LASTEXITCODE) { throw 'Installer stub build failed.' }
try {
    if (Test-Path -LiteralPath $setup) { Remove-Item -LiteralPath $setup -Force }
    $zipFile = Get-Item -LiteralPath $archive
    $stream = [IO.File]::Open($setup, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
    try {
        foreach ($part in @((Get-Item -LiteralPath $stub).FullName, $zipFile.FullName)) {
            $bytes = [IO.File]::ReadAllBytes($part)
            $stream.Write($bytes, 0, $bytes.Length)
        }
        $magic = [Text.Encoding]::ASCII.GetBytes('TREXPKG1')
        $stream.Write($magic, 0, $magic.Length)
        $size = [BitConverter]::GetBytes([uint64]$zipFile.Length)
        $stream.Write($size, 0, $size.Length)
    } finally {
        $stream.Dispose()
    }
} finally {
    Remove-Item -LiteralPath $stub -Force -ErrorAction SilentlyContinue
}
Get-Item -LiteralPath $setup
