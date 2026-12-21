<img src="assets/logo.png" width="100" alt="T-Rex Recorder logo">

# T-Rex Recorder

A Windows 11 screen and class recorder with a floating webcam, instant replay, a C++20 capture daemon and a Rust desktop dock.

Choose a monitor or window, turn on the audio sources you need, and press **Record**. Use **Class** for long lectures or **Sharp Demo** for fast-moving demos and code walkthroughs. If you miss the start of a moment, **Alt+F10** saves the recent replay without stopping your recording.

## Screenshots

**Floating dock** — choose a source, toggle mic, system audio and webcam, or start recording.

![T-Rex Recorder floating dock](docs/dock.png)

**Recording** — the stop button shows elapsed time. Hide the dock with Alt+Z.

![Recording timer with webcam enabled](docs/recording.png)

**More controls** — switch presets, save a replay, check performance or trim the last clip.

![Presets, telemetry, replay and clip trimming](docs/controls.png)

*Screenshots show the actual Windows UI with sample recording and telemetry data.*

## Windows x64 preview

1. Install [OBS Studio 33.0.3 x64](https://github.com/obsproject/obs-studio/releases/tag/33.0.3) in its default location. OBS does not need to be open.
2. Download **T-Rex-Recorder-win64.zip** from [Releases](https://github.com/thkrafin/t-rex-recorder/releases), extract it to a writable folder and double-click **T-Rex Recorder.cmd**. On first launch this stages the required OBS components locally.
3. For trimming and file recovery, place `ffmpeg.exe` and `ffprobe.exe` from [FFmpeg](https://ffmpeg.org/download.html) beside `recorder-ui.exe`.

Tested on AMD Ryzen 7 PRO 5850U with Radeon graphics. Webcam compositing was tested with a synthetic feed. Physical webcam capture, extended audio synchronization, NVIDIA and Intel hardware remain unverified.

The dock starts in Class mode with **replay enabled, system sound and mic on, and webcam off**. Green controls are on. Drag the dinosaur to move the dock. Choose **••• → Quit** to stop the daemon and close the UI.

| Action | Control |
|---|---|
| Record / finish | Red button or Alt+F9 |
| Save recent replay | Alt+F10 |
| Mic | Mic or Alt+F8 |
| Hide / restore | Minus, Alt+Z or left-click the tray dinosaur |
| Choose monitor/window | Screen or Window |
| Webcam | Cam, then drag the bubble. Scroll to resize, right-click to mirror. Snap near the work-area edges. |
| Class / Sharp Demo | **•••**, while stopped. Switching resets replay. |
| Trim / copy | **•••** → last saved path → enter in/out in seconds. Export uses keyframe cuts to MKV. Copy places a file reference on the Windows clipboard. |

Finished files: `Clips\`. During recording files live in `Clips\pending\`. Normal completion renames them on the same volume. Folder budget is 40 GB by default, with a 1 GiB free-space reserve. Budget checks are periodic; replay, final fragments and trim can overshoot. No automatic deletion.

Class uses 1920×1080, 30 encoded fps, 5 Mbps video, 160 kbps mixed AAC (~2.3 GB/hour), system gain 0.72 and mic AGC. Sharp Demo uses 60 fps and 18 Mbps (~8.2 GB/hour). An input smaller than 1080p is scaled, not sharpened. With shared replay encoding a new recording can wait for the next keyframe; start just before the lecture. MP4 uses `frag_keyframe+empty_moov+default_base_moof`. Fragmentation reduces loss, but can't preserve unwritten or damaged data. To salvage a partial recording **after stopping the daemon** (replace the example path with your folder):

```powershell
cd 'Q:\T-Rex Recorder'
powershell -ExecutionPolicy Bypass -File .\recover.ps1 '.\Clips\pending\YOUR-FILE.mp4'
```

## Build and run

Windows 11 x64. The local build uses Rust stable `x86_64-pc-windows-gnu`, Cargo, LLVM-MinGW UCRT 20240619, OBS Studio **33.0.3 x64** installed at `C:\Program Files\obs-studio`, matching libobs headers and import library, nlohmann/json 3.12.0, FFmpeg/ffprobe, no vendor SDK. The locally staged OBS modules implement WGC, DXGI, DirectShow, WASAPI, filters, hardware encoders, x264 and the FFmpeg mux/replay worker. OBS is GPL software; see [OBS licensing](https://github.com/obsproject/obs-studio/blob/master/COPYING) and applicable FFmpeg/dependency licenses before distributing. OBS does not need to be running.

From source, install OBS and Rust first. `setup.ps1` fetches pinned local dependencies and builds both binaries. If the upstream FFmpeg release archive has rotated, supply trusted `ffmpeg.exe` and `ffprobe.exe` in the repo root. Runtime files are staged from the installed OBS version, not linked to its GUI.

```powershell
cd 'Q:\T-Rex Recorder'
powershell -ExecutionPolicy Bypass -File .\setup.ps1
# Incremental daemon and Cargo release builds:
powershell -ExecutionPolicy Bypass -File .\build.ps1
powershell -ExecutionPolicy Bypass -File .\ui.ps1
.\recorder-ui.exe
```

From a stopped session (one daemon per pipe):

```powershell
$core = '.\runtime\bin\64bit\core-daemon.exe'
& $core --caps                 # encoder IDs, target keys, camera names
& $core --record 30            # 30 s with mic and system sound
& $core --record 30 --camera   # add webcam
& $core                        # headless replay, global hotkeys, Ctrl+C to quit
& $core --ui                   # daemon plus dock
```

Optional CMake build after dependency staging (`setup.ps1`). CMake 3.24+, Ninja; `vcpkg.json` supplies nlohmann/json if using `-DCMAKE_TOOLCHAIN_FILE=.../scripts/buildsystems/vcpkg.cmake`; otherwise the local header is used.

```powershell
$env:Path="$PWD\cmake-3.31.6-windows-x86_64\bin;$PWD\llvm-mingw-20240619-ucrt-x86_64\bin;$PWD;$env:Path"
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_RC_COMPILER=windres -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## Settings and diagnostics

Edit `settings.json` while stopped. `target` indexes `--caps` sources from zero. `dxgi:true` forces monitor duplication. `split:true` puts system and mic on tracks 1 and 2; many players play only one at once. `micGain` and `desktopGain` are linear. `agc` and `gate` are mic controls. For per-process sound add `audioWindow` with the exact JSON window key from `--caps`. `container` is `mp4` or `mkv`. `seconds` accepts 15–600; `memoryMB` is the OBS compressed-packet budget, not a process RAM ceiling. Long buffers can hit the byte cap early; displayed duration estimates warm-up. `toggle`, `save`, `muteKey`, `overlay` are Windows virtual-key numbers with Alt. Set `encoders` to an ordered list of IDs from `--caps` for custom codec preferences. Defaults: texture H.264 AMF → NVENC → QSV → software x264.

`core-daemon/` owns media, timing, hotkeys and the camera preview HWND. `recorder-ui/` is eframe/glow with a Windows tray icon. The local named pipe `\\.\pipe\gpu-rec-ipc` carries little-endian u32 byte lengths plus UTF-8 JSON, one UI at a time. Send `{"cmd":"list"}`, `{"cmd":"select","index":0}`, `{"cmd":"preset","sharp":true}` or `toggle`, `mute`, `system`, `camera`, `save`, `overlay`, `quit`. Status is pushed approximately once a second. No frames traverse IPC. Hiding suspends ordinary dock rendering; the IPC listener and replay engine remain active.

```powershell
# Synthetic test: generated background plus moving logo, no camera/mic input.
.\runtime\bin\64bit\core-daemon.exe --self-test
powershell -ExecutionPolicy Bypass -File .\tests\ui-smoke.ps1
.\ffprobe.exe -v error -show_entries stream=codec_name,width,height,avg_frame_rate,duration -of compact 'Clips\YOUR-FILE.mp4'
```

On Ryzen 5850U: check the console for `h264_texture_amf` and D3D11 NV12. Watch Task Manager → GPU → Video Encode and shared GPU memory. Leave headroom for the desktop and browser on 16 GB shared RAM. Use Class mode or 1280×720 if lagged frames rise after warmup. Avoid simultaneous GPU capture tools. For black frames, check protected content, display rotation, overlays/MPO, HDR and the Radeon driver; try SDR and the other capture backend. Output is SDR Rec.709, not HDR passthrough. Validate a short sample with the intended webcam and audio devices before long sessions. OBS supplies timestamp alignment/resampling; the app does not guarantee sample-perfect sync or a dedicated audio-master clock.
