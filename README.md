<img src="assets/logo.png" width="100" alt="T-Rex Recorder logo">

# T-Rex Recorder

A Windows 11 screen and class recorder with a floating webcam, instant replay, a C++20 capture daemon and a Rust desktop dock.

Choose a monitor or window, turn on the audio sources you need, and press **Record**. Use **Class** for long lectures or **Sharp Demo** for fast-moving demos and code walkthroughs. If you miss the start of a moment, **Alt+F10** saves the recent replay without stopping your recording.

## Screenshots

**Floating dock** — choose a source, toggle mic, system audio and webcam, or start recording.

![T-Rex Recorder floating dock](docs/dock.png)

**Recording** — the compact dock shows the `Stop` button with a running timer, mic/system meters, pause and bookmark buttons, a quick-note field, `−` minimize, and a chevron menu for hide-to-tray. Hide the dock with Alt+Z.

![Recording timer with webcam enabled](docs/recording.png)

**More controls** — switch presets, save a replay, check performance, trim from the Library, or search lecture notes.

![Presets, telemetry, replay and clip trimming](docs/controls.png)

*Screenshots show the actual Windows UI with sample recording and telemetry data.*

## Windows x64 preview

1. Install [OBS Studio 33.0.3 x64](https://github.com/obsproject/obs-studio/releases/tag/33.0.3) in its default location. OBS does not need to be open.
2. Download **T-Rex-Recorder-Setup.exe** from [Releases](https://github.com/thkrafin/t-rex-recorder/releases) and run it once. One file does everything: it installs to `%LOCALAPPDATA%\T-Rex Recorder`, adds a desktop shortcut (an existing shortcut is never replaced) and starts the recorder. On first launch this stages the required OBS components locally; quit with **••• → Quit**.
3. For a portable copy instead, download **T-Rex-Recorder-win64.zip**, extract it to a writable folder and double-click **T-Rex Recorder.cmd**. Both packages already include `ffmpeg.exe`, `ffprobe.exe` and `ffplay.exe` (trimming, file recovery and playback use them).

Tested on AMD Ryzen 7 PRO 5850U with Radeon graphics. Webcam compositing was tested with a synthetic feed. Physical webcam capture, extended audio synchronization, NVIDIA and Intel hardware remain unverified.

The dock starts in Class mode with **replay enabled, system sound and mic on, and webcam off**. Green controls are on. Drag the dinosaur to move the dock. Choose **••• → Quit** to stop the daemon and close the UI.

Recording is resumable: pause and resume from the dock or Alt+F7; paused time is excluded from elapsed time, replay and bookmarks. A **3-second countdown** can be set before recording, and an **auto-stop duration** or a scheduled start/stop can bound a session. **Audio-only** recordings save as `.mka` without a video stream and pause/resume the same way. Camera **background blur** (when the optional ONNX model and runtime are present) blurs behind a detected person and falls back to a centered portrait blur. Area captures support click **highlight** and **zoom** effects. The daemon reports partial `micLevel`/`systemLevel` packets about every 80 ms, and `cmd:list` returns capture targets plus microphone and speaker devices.

| Action | Control |
|---|---|
| Record / finish | Red button or Alt+F9 |
| Save recent replay | Alt+F10 |
| Mic | Mic or Alt+F8 |
| Pause / resume | Alt+F7 (recording and shared replay freeze together) |
| Bookmark | Alt+B (timestamped note saved beside the recording) |
| Minimize / hide / restore | `−` minimizes to the taskbar. The chevron menu (▼) offers **Minimize to taskbar**, **Hide to tray**, and **Quit** — Hide to tray is distinct from `−` minimize. Alt+Z or a click on the tray dinosaur restores it. |
| Auto-hide | **Advanced → Hide when recording**. The dock returns when recording stops unless you manually changed its visibility. Hotkeys and webcam stay active. |
| Choose monitor/window | Open the source picker. For a region, choose Draw area, drag a rectangle, then resize from its edges or corners. Press Enter or click the size banner to apply. Esc cancels. |
| Games | Use borderless fullscreen for the top-right webcam preview. Exclusive fullscreen can hide Windows overlays. The recorder composites the webcam separately. |
| Webcam | Cam, then drag the center to move. Drag the lower-right edge or scroll to resize (96–480 px); right-click to mirror. |
| Webcam frame | **Camera → Webcam frame**: Plain circle, Nord blue ring, Gruvbox amber double border, or Tokyo Night violet-gradient rounded square. Live changes also appear in recordings. Set `"cameraFrame":"Nord"` in `settings.json` to change the startup default. |
| Class / Sharp Demo | **Recording** tab, while stopped. Switching resets replay. |
| Output size and rate | **Recording → Resolution** (720p / 1080p) and **Frame rate** (30 fps / 60 fps). Choose after the quality preset to override its default rate. Changes apply to recording and replay and reset the replay buffer. |
| Save folder | **Recording → Save recordings to** while stopped. Applies to new recordings and replay exports and is remembered locally. Changing folders resets the replay buffer. |
| Audio only | **Recording → Audio only** records mic/system audio as `.mka` with no video. |
| Countdown / auto-stop | **Timing → Countdown** (off, 3 s, 5 s, 10 s) and **Auto-stop** (off, 30 min, 1 hour, 2 hours) bound a session. Scheduled start/stop can also be set from the Timing tab. |
| Highlight / zoom | **Recording → Highlight cursor** and **Auto-zoom on clicks** draw a cursor halo and pulse on click, and zoom in on window and area captures. |
| Blur | **Camera → Background blur**. Requires `assets/selfie-segmentation.onnx` and an x64 `onnxruntime.dll` (v1.12+) beside `core-daemon.exe`; without them it falls back to a centered portrait blur. |
| Library | The **Library** tab lists recordings with thumbnails. Play or seek with `ffplay`, rename (`.trex.json` and `.srt` sidecars move with the clip), copy the file to the clipboard, or open its folder. The completion card after a recording opens the same actions for the last clip. **Trim** opens a visual timeline editor: drag the handles to set in/out, click the strip to seek, then export a re-encoded cut (exact, non-keyframe boundaries, all audio tracks kept) next to the original. |
| Lectures | The **Lectures** tab shows bookmarks and notes from the `.trex.json` sidecar and searchable `.srt` transcript cues; clicking a moment seeks playback with `ffplay`. Offline transcription is optional and user-initiated: **Install Whisper · 152 MB** downloads whisper.cpp plus the multilingual Base model (SHA-256 verified, nothing uploaded), then generates the `.srt` locally. |
| Speech profile | **Audio → Speech profile** → Auto / Built-in / AirPods / Original. Auto matches the mic; Built-in and AirPods apply noise suppression, Original skips speech processing. |

Finished files default to `Clips\`. During recording files live in `pending\` inside the selected save folder. Normal completion renames them on the same volume. Folder budget is 40 GB by default, with a 1 GiB free-space reserve. Budget checks are periodic; replay, final fragments and trim can overshoot. No automatic deletion.

Class uses 1920×1080, 30 encoded fps, 5 Mbps video, 160 kbps mixed AAC (~2.3 GB/hour), system gain 0.72 and mic AGC. Sharp Demo uses 60 fps and 18 Mbps (~8.2 GB/hour). An input smaller than 1080p is scaled, not sharpened. With shared replay encoding a new recording can wait for the next keyframe; start just before the lecture. MP4 uses `frag_keyframe+empty_moov+default_base_moof`. Fragmentation reduces loss, but can't preserve unwritten or damaged data.

On startup the daemon automatically re-exports interrupted recordings left in `pending\` (MP4/MKV/MKA) with FFmpeg and moves the recovered file beside `pending\` as `*.recovered.mkv` (or `.recovered.mka` for audio-only), keeping the original as `*.original`. To salvage one file manually **after stopping the daemon**:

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

### Smaller recordings

Choose **Recording → Space Saver** for slides, code and lectures. Start at 1080p / 30 fps (~1.33 GB/hour), or use 720p / 30 fps (~0.79 GB/hour) for larger text. Estimates include one 160 kbps audio track. The lower H.264 bitrate can soften fast scrolling and motion. Use Class or Sharp demo for motion or instant replay.

Space Saver checks the encoder at startup, then releases the replay buffer and stops idle encoding. Capture and audio monitoring remain active. For voice-only sessions select Audio only as well (~72 MB/hour).

## Settings and diagnostics

Edit `settings.json` while stopped. `target` indexes `--caps` sources from zero. `dxgi:true` forces monitor duplication. `split:true` puts system and mic on tracks 1 and 2; many players play only one at once. `micGain` and `desktopGain` are linear. `agc` and `gate` are mic controls. `micProfile` is `Auto`, `Built-in`, `AirPods`, or `Original`. For per-process sound add `audioWindow` with the exact JSON window key from `--caps`. `container` is `mp4` or `mkv`. `seconds` accepts 15–600; `memoryMB` is the OBS compressed-packet budget, not a process RAM ceiling. Long buffers can hit the byte cap early; displayed duration estimates warm-up. `toggle`, `save`, `muteKey`, `overlay`, `pause`, `bookmark` are Windows virtual-key numbers with Alt. `audioOnly`, `highlight`, `zoom`, `blur`, `countdown`, and `duration` are recording options. Set `encoders` to an ordered list of IDs from `--caps` for custom codec preferences. Defaults: texture H.264 AMF → NVENC → QSV → software x264.

### Microphone speech profiles

`micProfile` in `settings.json` (also selectable from the UI preferences) shapes what the viewer hears. The chain always runs denoise → optional gate → tone → dynamics → ceiling:

- **Auto** (default) — resolves to `AirPods` when the active mic looks hands-free (name contains `AirPods`, `Hands-Free`, `HFP`, `Bluetooth` or `headset`), otherwise `Built-in`. It never falls back to raw audio.
- **Built-in** — the laptop array mic: RNNoise removes steady room, fan and hum noise (measured 31 dB down on a synthetic room-noise bed, versus 6 dB for Speex), a gentle brightness lift (low +1 / mid +2.5 / high +3 dB) counters the array's dull top end, then 3:1 compression at −18 dB with +4 dB makeup and a −1 dB ceiling keep the level broadcast-steady.
- **AirPods** — a hands-free mic is hollow and band-limited, so it keeps RNNoise but gets a presence-forward tone (low +2 / mid +4 / high +1.5 dB) and stronger 4:1 compression at −22 dB with +6 dB makeup to fill out the thin signal. The Speex denoiser stays available in the filter for anyone who prefers its gentler, artifact-free style on Bluetooth speech.
- **Original** — raw mic, no filters (the optional noise gate still applies if `gate:true`).

Windows puts the AirPods microphone in narrowband hands-free mode while it is connected; for the cleanest lecture capture, wear the AirPods for playback and record with `Built-in`. Changing the profile mid-session rebuilds the chain immediately. To normalize an uploaded copy to platform loudness:

```powershell
ffmpeg -i input.mp4 -c:v copy -af loudnorm=I=-16:TP=-1.5:LRA=11 -c:a aac -b:a 192k -movflags +faststart output.mp4
```

`core-daemon/` owns media, timing, hotkeys and the camera preview HWND. `recorder-ui/` is eframe/glow with a Windows tray icon. The local named pipe `\\.\pipe\gpu-rec-ipc` carries little-endian u32 byte lengths plus UTF-8 JSON, one UI at a time. Send `{"cmd":"list"}`, `{"cmd":"select","index":0}`, `{"cmd":"preset","sharp":true}` or `toggle`, `pause`, `bookmark`, `device`, `option`, `schedule`, `hotkey`, `mute`, `system`, `camera`, `save`, `overlay`, `quit`. Status is pushed approximately once a second, with partial `micLevel`/`systemLevel` packets about every 80 ms. Status includes `paused`, `remaining`, `diskWarning`, `countdown`, `counting`, `duration`, `scheduleStart`, `scheduleStop`, `hotkeys`, `hotkeyError`, `audioOnly`, `highlight`, `zoom`, `blur`, `blurStatus`, `micDevice`, `systemDevice`, `processAudio`, `marks`, and `recovery`. No frames traverse IPC. Hiding suspends ordinary dock rendering; the IPC listener and replay engine remain active.

```powershell
# Synthetic test: generated background plus moving logo, no camera/mic input.
# Exercises pause/resume at 30 and 60 fps, audio-only .mka, bookmarks, and recovery.
.\runtime\bin\64bit\core-daemon.exe --self-test
.\runtime\bin\64bit\core-daemon.exe --self-test-controls
powershell -ExecutionPolicy Bypass -File .\tests\ui-smoke.ps1
.\ffprobe.exe -v error -show_entries stream=codec_name,width,height,avg_frame_rate,duration -of compact 'Clips\YOUR-FILE.mp4'
```

On Ryzen 5850U: check the console for `h264_texture_amf` and D3D11 NV12. Watch Task Manager → GPU → Video Encode and shared GPU memory. Leave headroom for the desktop and browser on 16 GB shared RAM. Use Class mode or 1280×720 if lagged frames rise after warmup. Avoid simultaneous GPU capture tools. For black frames, check protected content, display rotation, overlays/MPO, HDR and the Radeon driver; try SDR and the other capture backend. Output is SDR Rec.709, not HDR passthrough. Validate a short sample with the intended webcam and audio devices before long sessions. OBS supplies timestamp alignment/resampling; the app does not guarantee sample-perfect sync or a dedicated audio-master clock.
