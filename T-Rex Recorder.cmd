@echo off
cd /d "%~dp0"
if not exist "runtime\bin\64bit\obs.dll" (
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0stage-runtime.ps1"
  if errorlevel 1 (
    pause
    exit /b 1
  )
)
start "T-Rex Recorder" /min "runtime\bin\64bit\core-daemon.exe" --ui
