use eframe::egui;
use serde_json::Value;
use std::{
    ffi::OsStr,
    fs, io,
    os::windows::{ffi::OsStrExt, process::CommandExt},
    path::{Path, PathBuf},
    process::{Command, Stdio},
    time::{SystemTime, UNIX_EPOCH},
};

const SIDECARS: [&str; 2] = [".trex.json", ".srt"];
const EXTENSIONS: [&str; 7] = ["mp4", "mkv", "m4a", "mka", "aac", "mp3", "wav"];

pub(super) struct Entry {
    pub path: String,
    pub key: String,
    pub size: String,
    modified: SystemTime,
}

pub(super) fn scan(folder: &str) -> Result<Vec<Entry>, String> {
    let mut entries = Vec::new();
    for item in fs::read_dir(folder).map_err(|e| format!("Can't open recordings: {e}"))? {
        let item = item.map_err(|e| e.to_string())?;
        let path = item.path();
        let Some(ext) = path.extension().and_then(OsStr::to_str) else { continue };
        if !EXTENSIONS.iter().any(|e| ext.eq_ignore_ascii_case(e)) {
            continue;
        }
        let Ok(meta) = item.metadata() else { continue };
        if meta.is_file() {
            entries.push(Entry {
                key: item.file_name().to_string_lossy().to_lowercase(),
                size: size(meta.len()),
                modified: meta.modified().unwrap_or(UNIX_EPOCH),
                path: path.to_string_lossy().into_owned(),
            });
        }
    }
    entries.sort_unstable_by(|a, b| b.modified.cmp(&a.modified).then_with(|| a.key.cmp(&b.key)));
    Ok(entries)
}

fn size(bytes: u64) -> String {
    let mb = bytes as f64 / 1_000_000.;
    if mb >= 1000. {
        format!("{:.2} GB", mb / 1000.)
    } else if mb >= 1. {
        format!("{mb:.1} MB")
    } else {
        format!("{} KB", bytes.div_ceil(1000))
    }
}

fn tool(name: &str) -> Result<Command, String> {
    let exe = std::env::current_exe().map_err(|e| e.to_string())?;
    let mut cmd = Command::new(exe.with_file_name(name));
    cmd.creation_flags(0x08000000)
        .stdin(Stdio::null())
        .args(["-v", "error", "-protocol_whitelist", "file"]);
    Ok(cmd)
}

fn run(cmd: &mut Command) -> Result<Vec<u8>, String> {
    let output = cmd.output().map_err(|e| format!("Can't run media tools: {e}"))?;
    if output.status.success() {
        Ok(output.stdout)
    } else {
        let error = String::from_utf8_lossy(&output.stderr);
        Err(error.lines().next().unwrap_or("Cannot read this recording").to_owned())
    }
}

pub(super) fn play(clip: &str, start: f64, length: Option<f64>) -> Result<(), String> {
    let name = Path::new(clip).file_name().unwrap_or_default().to_string_lossy();
    let mut player = tool("ffplay.exe")?;
    player.args(["-autoexit", "-x", "880", "-y", "495", "-window_title"])
        .arg(format!("{name}   |   Space: pause     A: audio track     Esc: close"));
    if start > 0. {
        player.arg("-ss").arg(start.to_string());
    }
    if let Some(length) = length {
        player.arg("-t").arg(length.to_string());
    }
    player.arg("-i").arg(clip).spawn().map(|_| ()).map_err(|e| format!("Can't open ffplay: {e}"))
}

pub(super) struct Info {
    pub duration: f64,
    pub video: bool,
    pub description: String,
}

pub(super) fn inspect(path: &str) -> Result<Info, String> {
    let data = run(tool("ffprobe.exe")?.args([
        "-show_entries",
        "format=duration,size:stream=codec_type,height,avg_frame_rate,sample_rate:stream_disposition=attached_pic",
        "-of", "json", "-i", path,
    ]))?;
    let json: Value = serde_json::from_slice(&data).map_err(|e| e.to_string())?;
    let format = &json["format"];
    let duration = format["duration"].as_str().and_then(|v| v.parse::<f64>().ok())
        .filter(|s| s.is_finite() && *s > 0.).ok_or("No playable duration found")?;
    let bytes = format["size"].as_str().and_then(|v| v.parse().ok()).ok_or("Missing recording size")?;
    let streams = json["streams"].as_array().ok_or("No media streams")?;
    let video = streams.iter().find(|s| s["codec_type"] == "video" && s["disposition"]["attached_pic"] != 1);
    let detail = if let Some(stream) = video {
        let mut detail = format!("{}p", stream["height"]);
        if let Some((n, d)) = stream["avg_frame_rate"].as_str().and_then(|rate| rate.split_once('/')) {
            if let (Ok(n), Ok(d)) = (n.parse::<f64>(), d.parse::<f64>()) {
                if d > 0. && n > 0. {
                    detail.push_str(&format!("  ·  {:.0} fps", n / d));
                }
            }
        }
        detail
    } else {
        let audio = streams.iter().find(|s| s["codec_type"] == "audio").ok_or("No audio or video")?;
        let rate = audio["sample_rate"].as_str().and_then(|v| v.parse::<f64>().ok());
        rate.map_or_else(|| "Audio".to_owned(), |hz| format!("Audio  ·  {} kHz", hz / 1000.))
    };
    let ext = Path::new(path).extension().unwrap_or_default().to_string_lossy().to_ascii_uppercase();
    Ok(Info {
        duration,
        video: video.is_some(),
        description: format!("{detail}  ·  {ext}  ·  {}", size(bytes)),
    })
}

// Decode just one seek point. Audio-only clips get a real waveform rather than a generic icon.
pub(super) fn picture(path: &str, video: bool, seconds: f64, tile: bool) -> Result<egui::ColorImage, String> {
    let (w, h) = if tile { (128, 72) } else { (320, 180) };
    let mut cmd = tool("ffmpeg.exe")?;
    cmd.args(["-nostdin", "-threads", "1", "-ss"]).arg(seconds.to_string());
    if !video {
        cmd.args(["-t", "6"]);
    }
    cmd.arg("-i").arg(path);
    if video {
        cmd.args(["-map", "0:V:0", "-vf"]).arg(format!(
            "scale={w}:{h}:force_original_aspect_ratio=decrease,pad={w}:{h}:(ow-iw)/2:(oh-ih)/2"
        ));
    } else {
        cmd.arg("-filter_complex").arg(format!(
            "[0:a:0]aformat=channel_layouts=mono,showwavespic=s={w}x{h}:colors=0x9bf4c8:scale=sqrt[pic]"
        )).args(["-map", "[pic]"]);
    }
    let rgb = run(cmd.args(["-frames:v", "1", "-threads", "1", "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1"]))?;
    if rgb.len() != w * h * 3 {
        return Err("No image at this position".into());
    }
    Ok(egui::ColorImage::from_rgb([w, h], &rgb))
}

// Unlike std::fs::rename on Windows, MoveFileW never replaces an existing destination.
fn move_new(from: &Path, to: &Path) -> io::Result<()> {
    #[link(name = "kernel32")]
    extern "system" {
        fn MoveFileW(from: *const u16, to: *const u16) -> i32;
    }
    let wide = |path: &Path| path.as_os_str().encode_wide().chain([0]).collect::<Vec<_>>();
    let (src, dst) = (wide(from), wide(to));
    if unsafe { MoveFileW(src.as_ptr(), dst.as_ptr()) } == 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}

fn sidecar(path: &Path, suffix: &str) -> PathBuf {
    let mut full = path.as_os_str().to_owned();
    full.push(suffix);
    full.into()
}

fn occupied(path: &Path) -> io::Result<bool> {
    for suffix in SIDECARS {
        if sidecar(path, suffix).try_exists()? {
            return Ok(true);
        }
    }
    path.try_exists()
}

pub(super) fn rename(path: &str, name: &str) -> Result<String, String> {
    let name = name.trim();
    if name.is_empty() || name.ends_with('.') || name.contains(['\\', '/', ':', '*', '?', '"', '<', '>', '|'])
        || name.chars().any(char::is_control)
    {
        return Err("Enter a valid filename without a folder or extension".into());
    }
    let src = Path::new(path);
    let ext = src.extension().and_then(OsStr::to_str).ok_or("Missing recording extension")?;
    let base = Path::new(name);
    let dst = if base.extension().and_then(OsStr::to_str).is_some_and(|candidate| candidate.eq_ignore_ascii_case(ext)) {
        src.with_file_name(name)
    } else {
        src.with_file_name(format!("{name}.{ext}"))
    };
    if dst == src {
        return Ok(path.to_owned());
    }
    let target = dst.to_string_lossy().into_owned();
    if !path.eq_ignore_ascii_case(&target) && occupied(&dst).map_err(|e| e.to_string())? {
        return Err("That name already has a recording or notes".into());
    }
    let mut moves = vec![(src.to_owned(), dst.clone())];
    for suffix in SIDECARS {
        let old = sidecar(src, suffix);
        if old.try_exists().map_err(|e| e.to_string())? {
            moves.push((old, sidecar(&dst, suffix)));
        }
    }
    for (i, (from, to)) in moves.iter().enumerate() {
        if let Err(e) = move_new(from, to) {
            let mut restored = true;
            for (old, new) in moves[..i].iter().rev() {
                restored &= move_new(new, old).is_ok();
            }
            return Err(if !restored {
                "Rename interrupted. Check the recording and notes in the folder.".into()
            } else if e.raw_os_error() == Some(32) {
                "File in use. Close playback or wait for transcription to finish.".into()
            } else {
                format!("Can't rename: {e}")
            });
        }
    }
    Ok(target)
}

pub(super) fn export(clip: &str, video: bool, start: f64, length: f64) -> Result<String, String> {
    let src = Path::new(clip);
    let ext = src.extension().and_then(OsStr::to_str).ok_or("Missing file extension")?;
    let stem = src.file_stem().unwrap_or_default().to_string_lossy();
    let stamp = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_nanos();
    let stage = src.with_file_name(format!(".trex-trim-{}-{stamp}", std::process::id()));
    let temp = stage.join(format!("cut.{ext}"));
    // Re-encode to honor non-keyframe boundaries and retain all separate audio tracks.
    let mut cmd = tool("ffmpeg.exe")?;
    cmd.args(["-nostdin", "-n", "-threads", "2", "-ss"]).arg(start.to_string())
        .arg("-i").arg(clip).arg("-t").arg(length.to_string())
        .args(["-map_chapters", "-1", "-abort_on", "empty_output+empty_output_stream"]);
    if video {
        cmd.args(["-map", "0:V:0", "-c:v", "libx264", "-threads:v", "2", "-preset", "veryfast", "-crf", "18"]);
    }
    cmd.args(["-map", "0:a?"]);
    match ext.to_ascii_lowercase().as_str() {
        "mp3" => cmd.args(["-c:a", "libmp3lame", "-q:a", "2"]),
        "wav" => cmd.args(["-c:a", "pcm_s16le"]),
        _ => cmd.args(["-c:a", "aac", "-b:a", "192k"]),
    };
    fs::create_dir(&stage).map_err(|e| format!("Can't prepare export: {e}"))?;
    let result = run(cmd.arg(&temp)).and_then(|_| {
        let mut counter = 1;
        loop {
            let suffix = if counter == 1 { String::new() } else { format!(" ({counter})") };
            let dst = src.with_file_name(format!("{stem} - Trim{suffix}.{ext}"));
            if !occupied(&dst).map_err(|e| e.to_string())? {
                move_new(&temp, &dst).map_err(|e| format!("Can't save trim: {e}"))?;
                return Ok(dst.to_string_lossy().into_owned());
            }
            counter += 1;
        }
    });
    if result.is_err() {
        let _ = fs::remove_file(&temp);
    }
    let _ = fs::remove_dir(stage);
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rename_keeps_lecture_files_together_without_replacing_orphaned_notes() {
        let dir = std::env::temp_dir().join(format!("trex-rename-{}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        let original = dir.join("Seminar 1.m4a");
        let renamed = dir.join("Résumé & review.m4a");
        let path = original.to_str().unwrap();
        fs::write(&original, b"recording").unwrap();
        for suffix in SIDECARS {
            fs::write(sidecar(&original, suffix), suffix).unwrap();
        }
        let existing = sidecar(&renamed, ".trex.json");
        fs::write(&existing, b"other notes").unwrap();
        assert!(rename(path, "Résumé & review").is_err());
        assert_eq!(fs::read(&existing).unwrap(), b"other notes");
        assert!(!renamed.exists());
        fs::remove_file(existing).unwrap();
        rename(path, "Résumé & review").unwrap();
        assert_eq!(fs::read(&renamed).unwrap(), b"recording");
        assert!(!original.exists());
        for suffix in SIDECARS {
            assert_eq!(fs::read_to_string(sidecar(&renamed, suffix)).unwrap(), suffix);
            assert!(!sidecar(&original, suffix).exists());
        }
        fs::remove_dir_all(dir).unwrap();
    }
}
