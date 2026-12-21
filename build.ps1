$ErrorActionPreference='Stop'
Set-Location $PSScriptRoot
$env:Path="$PSScriptRoot\llvm-mingw-20240619-ucrt-x86_64\bin;$HOME\.cargo\bin;$env:Path"
$obs='C:\Program Files\obs-studio'
if (!(Test-Path runtime)) {
  robocopy "$obs\bin\64bit" runtime\bin\64bit *.dll obs-*-test.exe obs-ffmpeg-mux.exe /NFL /NDL /NJH /NJS
  robocopy "$obs\data\libobs" runtime\data\libobs /E /NFL /NDL /NJH /NJS
  foreach ($name in 'obs-ffmpeg','image-source','win-capture','win-wasapi','win-dshow','obs-filters','obs-qsv11','obs-nvenc','obs-x264') {
    robocopy "$obs\core\$name" "runtime\core\$name" /E /XF *.pdb /NFL /NDL /NJH /NJS
  }
}
gendef runtime\bin\64bit\obs.dll
llvm-dlltool -m i386:x86-64 -d obs.def -l obs.lib
windres assets/logo.rc -O coff -o build-icon.o
clang++ -std=c++20 -O1 -static -I. -Icore-daemon '-Iobs-studio-33.0.3/libobs' core-daemon/cli-daemon/main.cpp build-icon.o obs.lib -lole32 -ladvapi32 -lgdi32 -o runtime/bin/64bit/core-daemon.exe
if ($LASTEXITCODE) {throw 'C++ build failed'}
