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
