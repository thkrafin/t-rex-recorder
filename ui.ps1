$ErrorActionPreference='Stop'
Set-Location $PSScriptRoot
$env:Path="$PSScriptRoot\llvm-mingw-20240619-ucrt-x86_64\bin;$HOME\.cargo\bin;$env:Path"
cargo rustc --release --manifest-path recorder-ui/Cargo.toml --locked -- -C "link-arg=$PSScriptRoot\build-icon.o"
if ($LASTEXITCODE) {throw 'UI build failed'}
Copy-Item recorder-ui/target/release/recorder-ui.exe .
