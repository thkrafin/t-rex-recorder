param([switch]$Screenshots,[switch]$AutoHide)
$ErrorActionPreference='Stop'
Set-Location "$PSScriptRoot\.."
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class WindowCheck {
 [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
 [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h,out Rect r);
 [StructLayout(LayoutKind.Sequential)] public struct Rect {public int x,y,right,bottom;}
}
'@
$pipe=[IO.Pipes.NamedPipeServerStream]::new("gpu-rec-ipc",[IO.Pipes.PipeDirection]::InOut,1,[IO.Pipes.PipeTransmissionMode]::Byte,[IO.Pipes.PipeOptions]::Asynchronous)
function Push($msg){
 $b=[Text.Encoding]::UTF8.GetBytes($msg)
 $pipe.Write([bitconverter]::GetBytes($b.Length),0,4)
 $pipe.Write($b,0,$b.Length)
}
try{
 $connected=$pipe.BeginWaitForConnection($null,$null)
  $exe=if($Screenshots){'.\build-preview.exe'}else{'.\recorder-ui.exe'}
   if($AutoHide -or $Screenshots){
   $temp=New-Item -ItemType Directory -Path ("build-ui-test-"+[Guid]::NewGuid())
    Copy-Item $exe (Join-Path $temp.FullName 'recorder-ui.exe')
    if($AutoHide){Set-Content (Join-Path $temp.FullName 'hide-bar-while-recording.pref') '1'}
   $exe=Join-Path $temp.FullName 'recorder-ui.exe'
  }
  $p=Start-Process $exe -PassThru
 if(!$connected.AsyncWaitHandle.WaitOne(8000)){throw 'No UI connection'}
 $pipe.EndWaitForConnection($connected)
 $reader=[io.binaryreader]::new($pipe)
 $cmd=[text.encoding]::UTF8.GetString($reader.ReadBytes($reader.ReadInt32()))
 if(($cmd|ConvertFrom-Json).cmd -ne 'list'){throw $cmd}
 Push '{"fps":60,"mute":false,"camera":false,"system":true,"last":"","recording":false}'
 Start-Sleep -Milliseconds 1100
 $p.Refresh()
 $h=$p.MainWindowHandle
 $r=[WindowCheck+Rect]::new()
 if(![WindowCheck]::GetWindowRect($h,[ref]$r)){throw 'Missing window'}
  "Dock: $($r.right-$r.x) x $($r.bottom-$r.y)"
  if($AutoHide){
   foreach($state in 'true','false'){
    Push ('{"recording":'+$state+'}')
    Start-Sleep -Milliseconds 500
    if([WindowCheck]::IsWindowVisible($h) -ne ($state -eq 'false')){throw 'Auto-hide/restore failed'}
   }
  }
  if($Screenshots){
   New-Item -ItemType Directory -Force docs | Out-Null
   function Snapshot($name){
    $raw=Join-Path $temp.FullName 'build-preview.rgba'
    $size=Join-Path $temp.FullName 'build-preview.size'
    Start-Sleep -Milliseconds 500
    $rect=[WindowCheck+Rect]::new()
    [void][WindowCheck]::GetWindowRect($h,[ref]$rect)
    Push '{"snapshot":true}'
    $deadline=[DateTime]::UtcNow.AddSeconds(8)
    while(!(Test-Path $size)){
     if([DateTime]::UtcNow -gt $deadline){throw "Snapshot timed out: $name"}
     Start-Sleep -Milliseconds 100
    }
    .\ffmpeg.exe -v error -y -f rawvideo -pix_fmt rgba -s (Get-Content $size) -i $raw -frames:v 1 "docs/$name.png"
    if($LASTEXITCODE){throw "Snapshot conversion failed: $name"}
    Remove-Item $raw,$size
   }
   Snapshot 'dock'
   Push '{"fps":60,"mute":false,"camera":true,"system":true,"last":"","recording":true,"elapsed":83}'
   Snapshot 'recording'
   Push '{"fps":30,"mute":false,"camera":false,"system":true,"recording":false,"last":"","drops":0,"seconds":60,"encoder":"h264_texture_amf","ms":1.03,"sharp":false}'
   Push '{"controls":true}'
   Snapshot 'controls'
  }
 foreach($expected in $false,$true){
  Push '{"overlay":true}'
  Start-Sleep -Milliseconds 600
  if([WindowCheck]::IsWindowVisible($h) -ne $expected){throw "Expected visibility $expected"}
 }
 'UI handshake, hide and restore passed'
}finally{
 $pipe.Dispose()
  if($p -and !$p.WaitForExit(2500)){$p.Kill();$p.WaitForExit()}
  if($temp){Remove-Item -LiteralPath $temp.FullName -Recurse -Force}
}
