$ErrorActionPreference='Stop'
Set-Location $PSScriptRoot
function Download($url,$name,$hash){
    if(!(Test-Path $name)){
        curl.exe -fLsS $url -o $name
        if($LASTEXITCODE){throw "Download failed: $name"}
    }
    if((Get-FileHash $name).Hash -ne $hash){throw "Unexpected SHA256: $name"}
}
$tool='llvm-mingw-20240619-ucrt-x86_64'
Download "https://github.com/mstorsjo/llvm-mingw/releases/download/20240619/$tool.zip" 'tool.zip' '810703594A7E3EEA03385B5329C7EA3BD65F5E496B44CF1B68C17FF436D265E7'
Download 'https://codeload.github.com/obsproject/obs-studio/tar.gz/refs/tags/33.0.3' 'obs.tar.gz' 'B0EFF217A972E1DD9951CE24D66595C723DDE847461B16DE07EB33D75EC34659'
Download 'https://raw.githubusercontent.com/nlohmann/json/v3.12.0/single_include/nlohmann/json.hpp' 'json.hpp' 'AAF127C04CB31C406E5B04A63F1AE89369FCCDE6D8FA7CDDA1ED4F32DFC5DE63'
if(!(Test-Path $tool)){
    tar -xf tool.zip
    if($LASTEXITCODE){throw 'Extracting LLVM failed'}
}
if(!(Test-Path obs-studio-33.0.3/libobs/obs.h)){
    tar -xf obs.tar.gz obs-studio-33.0.3/libobs
    if($LASTEXITCODE){throw 'Extracting libobs failed'}
}
# Supply the compiler-runtime and exception-unwinding archive names expected by Rust GNU.
Copy-Item "$tool/lib/clang/18/lib/windows/libclang_rt.builtins-x86_64.a" "$tool/x86_64-w64-mingw32/lib/libgcc.a"
Copy-Item "$tool/x86_64-w64-mingw32/lib/libunwind.a" "$tool/x86_64-w64-mingw32/lib/libgcc_eh.a"
$missing = @('ffmpeg.exe','ffprobe.exe','ffplay.exe' | Where-Object {!(Test-Path $_)} | ForEach-Object {"*/bin/$_"})
if($missing.Count){
    Download 'https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-essentials.zip' 'ffmpeg.zip' 'B9BBBB3ACECE000CBEEC994F856649354E52C773807841E78908374B24D658FD'
    tar.exe -xf ffmpeg.zip --strip-components 2 @missing
    if($LASTEXITCODE){throw 'Extracting FFmpeg failed'}
}
& .\build.ps1
& .\ui.ps1
