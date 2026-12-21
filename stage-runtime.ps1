$ErrorActionPreference='Stop'
Set-Location $PSScriptRoot
$obs=Join-Path $env:ProgramFiles 'obs-studio'
$dll=Join-Path $obs 'bin\64bit\obs.dll'
if (!(Test-Path $dll) -or (Get-Item $dll).VersionInfo.ProductVersion -notmatch '^33\.0\.3\b') {
    throw 'Install OBS Studio 33.0.3 x64 in the default location first.'
}
function Stage([string]$folder,[string[]]$files) {
    robocopy "$obs\$folder" "runtime\$folder" @files /E /XF *.pdb /NFL /NDL /NJH /NJS /R:1 /W:1
    if ($LASTEXITCODE -ge 8) { throw "Failed to copy $folder" }
}
Stage 'data\libobs' @('*')
foreach ($name in 'obs-ffmpeg','image-source','win-capture','win-wasapi','win-dshow','obs-filters','obs-qsv11','obs-nvenc','obs-x264') {
    Stage "core\$name" @('*')
}
Stage 'bin\64bit' @('*.dll','obs-*-test.exe','obs-ffmpeg-mux.exe')
exit 0
