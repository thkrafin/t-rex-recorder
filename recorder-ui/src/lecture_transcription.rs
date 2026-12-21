use std::{
    fs,
    io::{BufRead, BufReader, Write},
    os::windows::{fs::OpenOptionsExt, process::CommandExt},
    path::Path,
    process::{Command, Stdio},
    sync::{
        mpsc::{self, Receiver, RecvTimeoutError, Sender},
        Arc,
    },
    thread,
    time::{Duration, SystemTime, UNIX_EPOCH},
};

const CLI: &str = "whisper/whisper-cli.exe";
const MODEL: &str = "whisper/ggml-base.bin";

pub(super) fn installed() -> bool {
    Path::new(CLI).is_file() && Path::new(MODEL).is_file()
}

fn hidden(path: impl AsRef<Path>) -> Command {
    let mut cmd = Command::new(path.as_ref());
    cmd.creation_flags(0x08000000).stdin(Stdio::null());
    cmd
}

fn install() -> Result<(), String> {
    let shell = Path::new(&std::env::var_os("SystemRoot").ok_or("Windows folder not found")?)
        .join("System32/WindowsPowerShell/v1.0/powershell.exe");
    let result = hidden(shell)
        .args(["-NoProfile", "-NonInteractive", "-Command", include_str!("lecture_install.ps1")])
        .output()
        .map_err(|e| format!("Cannot start the Whisper installer: {e}"))?;
    if result.status.success() && installed() {
        return Ok(());
    }
    Err(String::from_utf8_lossy(&result.stdout)
        .lines()
        .last()
        .unwrap_or("Cannot install Whisper. Check PowerShell and app folder permissions.")
        .to_owned())
}

enum Update {
    Status(String),
    Finished(Result<(), String>),
}

pub(super) struct Job {
    pub target: Option<Arc<str>>,
    pub status: String,
    updates: Receiver<Update>,
    stop: Option<Sender<()>>,
}

impl Job {
    pub fn start(target: Option<&str>, ctx: eframe::egui::Context) -> Self {
        let (tx, updates) = mpsc::channel();
        let (stop, cancel) = mpsc::channel();
        let target = target.map(Arc::<str>::from);
        let file = target.clone();
        thread::spawn(move || {
            let result = match file {
                Some(path) => transcribe(&path, &tx, &cancel),
                None => install(),
            };
            let _ = tx.send(Update::Finished(result));
            ctx.request_repaint();
        });
        Self {
            status: if target.is_some() {
                "Preparing audio…"
            } else {
                "Downloading and verifying Whisper…"
            }
            .into(),
            updates,
            stop: target.as_ref().map(|_| stop),
            target,
        }
    }

    pub fn poll(&mut self) -> Option<Result<(), String>> {
        loop {
            match self.updates.try_recv() {
                Ok(Update::Status(s)) => self.status = s,
                Ok(Update::Finished(result)) => return Some(result),
                Err(mpsc::TryRecvError::Empty) => return None,
                Err(mpsc::TryRecvError::Disconnected) => return Some(Err("Speech worker stopped".into())),
            }
        }
    }

    pub fn cancel(&mut self) {
        if let Some(stop) = self.stop.take() {
            let _ = stop.send(());
        }
    }
}

// Drain Whisper's diagnostic pipe while waiting so long lectures never block on a full pipe.
fn run(cmd: &mut Command, stage: &str, tx: &Sender<Update>, cancel: &Receiver<()>) -> Result<(), String> {
    let mut child = cmd
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("{stage}: {e}"))?;
    let stderr = child.stderr.take().unwrap();
    thread::scope(|scope| {
        scope.spawn(move || {
            for line in BufReader::new(stderr).split(b'\n').map_while(Result::ok) {
                if let Some((_, percent)) = String::from_utf8_lossy(&line).split_once("progress = ") {
                    let _ = tx.send(Update::Status(format!("Transcribing · {}", percent.trim())));
                }
            }
        });
        loop {
            match child.try_wait() {
                Ok(Some(code)) if code.success() => return Ok(()),
                Ok(Some(code)) => return Err(format!("{stage} ({code})")),
                Ok(None) => (),
                Err(e) => return Err(format!("{stage}: {e}")),
            }
            if !matches!(cancel.recv_timeout(Duration::from_millis(200)), Err(RecvTimeoutError::Timeout)) {
                let _ = child.kill();
                let _ = child.wait();
                return Err("Transcription cancelled".into());
            }
        }
    })
}

fn transcribe(clip: &str, tx: &Sender<Update>, cancel: &Receiver<()>) -> Result<(), String> {
    // Preserve the source name until its sidecar is committed, even if Library is open.
    let _source = fs::OpenOptions::new()
        .read(true)
        .share_mode(1) // FILE_SHARE_READ
        .open(clip)
        .map_err(|e| format!("Cannot open recording: {e}"))?;
    let probe = hidden("./ffprobe.exe")
        .args(["-v", "error", "-protocol_whitelist", "file", "-select_streams", "a",
            "-show_entries", "stream=index", "-of", "csv=p=0", "-i", clip])
        .output()
        .map_err(|e| format!("Cannot start FFprobe: {e}"))?;
    if !probe.status.success() {
        return Err("FFprobe could not read this recording".into());
    }
    let tracks = String::from_utf8_lossy(&probe.stdout)
        .lines()
        .filter(|s| !s.trim().is_empty())
        .count();
    if tracks == 0 {
        return Err("This recording has no audio track".into());
    }

    let app = std::env::current_exe().map_err(|e| e.to_string())?;
    let root = app.parent().unwrap();
    let stamp = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_nanos();
    let work = root.join("whisper").join(format!("lecture-{}-{stamp}", std::process::id()));
    fs::create_dir(&work).map_err(|e| format!("Cannot create audio workspace: {e}"))?;
    let result = (|| {
        let mut decode = hidden(root.join("ffmpeg.exe"));
        decode.args(["-v", "error", "-nostdin", "-protocol_whitelist", "file", "-i", clip]);
        if tracks > 1 {
            // Desktop and microphone normally occupy separate tracks.
            decode
                .arg("-filter_complex")
                .arg(format!("amix=inputs={tracks}:duration=longest[mix]"))
                .args(["-map", "[mix]"]);
        }
        decode.args(["-vn", "-ac", "1", "-ar", "16000", "-c:a", "pcm_s16le"]).arg(work.join("audio.wav"));
        run(&mut decode, "Cannot extract audio with FFmpeg", tx, cancel)?;

        let _ = tx.send(Update::Status("Transcribing locally…".into()));
        // Use ASCII paths relative to the workspace, including for non-ASCII user folders.
        let mut whisper = hidden(root.join(CLI));
        whisper.current_dir(&work).args([
            "-m", "../ggml-base.bin", "-f", "audio.wav", "-l", "auto", "-ml", "64", "-sow",
            "-pp", "-osrt", "-of", "transcript",
        ]);
        run(&mut whisper, "Whisper failed", tx, cancel)?;
        let data = fs::read_to_string(work.join("transcript.srt"))
            .map_err(|e| format!("Whisper produced no readable transcript: {e}"))?;
        if super::srt(&data).next().is_none() {
            return Err("No speech detected in this recording".into());
        }
        let path = format!("{clip}.srt");
        let mut out = fs::File::create_new(&path).map_err(|e| format!("Cannot create transcript: {e}"))?;
        if let Err(e) = out.write_all(data.as_bytes()) {
            drop(out);
            let _ = fs::remove_file(path);
            return Err(format!("Cannot save transcript: {e}"));
        }
        Ok(())
    })();
    let _ = fs::remove_dir_all(work);
    result
}
