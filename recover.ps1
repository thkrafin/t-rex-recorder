param([Parameter(Mandatory)][string]$File)
$ErrorActionPreference='Stop'
$source=Get-Item -LiteralPath $File
$name=$source.BaseName+'.recovered.mkv'
$destination=if($source.Directory.Name -eq 'pending'){$source.Directory.Parent.FullName}else{$source.Directory.FullName}
$out=Join-Path $destination $name
if(Test-Path $out){throw "Already exists: $out"}
& "$PSScriptRoot\ffmpeg.exe" -nostdin -n -v warning -fflags +discardcorrupt -i $source.FullName -map 0 -c copy $out
if($LASTEXITCODE){throw "Incomplete recovery. Inspect $out. The original was retained."}
& "$PSScriptRoot\ffprobe.exe" -v error -show_entries format=duration,size -of compact $out
