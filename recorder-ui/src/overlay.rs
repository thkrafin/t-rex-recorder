#[path = "dock.rs"]
mod dock;
#[path = "glass.rs"]
mod glass;
#[path = "lectures.rs"]
mod lectures;
#[path = "library.rs"]
mod library;
#[path = "native.rs"]
mod native;
#[path = "preferences.rs"]
mod preferences;
#[path = "sources.rs"]
mod sources;

use eframe::egui::{self, vec2, Align, Color32 as Color, Rect, Stroke, Ui, UiBuilder, ViewportCommand as V};
use glass::{GOLD, RED};
use serde_json::{json, Value};
use std::{
    fs::{self, File},
    io::{Read, Write},
    os::windows::{io::AsRawHandle, process::CommandExt},
    path::Path,
    process::Command,
    sync::{atomic::{AtomicBool, AtomicIsize, Ordering::SeqCst}, Arc, Mutex},
    thread,
    time::Duration,
};
use tray_icon::{MouseButton, MouseButtonState, TrayIcon, TrayIconBuilder, TrayIconEvent};

const PIPE: &str = r"\\.\pipe\gpu-rec-ipc";
const HIDE_PREF: &str = "hide-bar-while-recording.pref";
const TRAY_PREF: &str = "minimize-to-tray.pref";
static DOCK: AtomicIsize = AtomicIsize::new(0);
static AUTO_HIDE: AtomicBool = AtomicBool::new(false);
static HIDE_TO_TRAY: AtomicBool = AtomicBool::new(false);

fn connect() -> std::io::Result<File> {
    let dir = std::env::current_exe()?.parent().unwrap().to_owned();
    std::env::set_current_dir(&dir)?;
    let open = || fs::OpenOptions::new().read(true).write(true).open(PIPE);
    match open() {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            let mut daemon = Command::new(dir.join("runtime/bin/64bit/core-daemon.exe"))
                .creation_flags(0x08000000).spawn()?;
            for _ in 0..150 {
                if let Ok(pipe) = open() { return Ok(pipe); }
                if daemon.try_wait()?.is_some() { break; }
                thread::sleep(Duration::from_millis(100));
            }
            Err(std::io::Error::new(std::io::ErrorKind::TimedOut, "Recorder startup failed"))
        }
        result => result,
    }
}

#[link(name = "kernel32")]
extern "system" {
    fn PeekNamedPipe(h: *mut std::ffi::c_void, buf: *mut u8, size: u32, read: *mut u32,
        available: *mut u32, left: *mut u32) -> i32;
}

// Coalesce telemetry while hidden or during a native folder dialog. Keep
// errors and library publications distinct from high-frequency meter updates.
#[derive(Default)]
struct Inbox {
    status: Option<Value>,
    devices: Option<Value>,
    levels: Option<[f32; 2]>,
    error: Option<String>,
    published: Option<String>,
    #[cfg(feature = "screenshots")]
    preview: Vec<Value>,
}

fn publication<'a>(previous: Option<&str>, packet: &'a Value) -> Option<&'a str> {
    let current = packet["last"].as_str()?;
    let recovered = packet["recovery"].as_str().is_some_and(|s| !s.is_empty());
    (!current.is_empty() && previous != Some(current) && (previous.is_some() || recovered)).then_some(current)
}

fn listen(mut input: File, ctx: egui::Context, inbox: Arc<Mutex<Inbox>>) {
    use std::ptr::null_mut;
    let mut recording = false;
    let mut last_levels = None;
    let mut previous: Option<String> = None;
    let mut data = Vec::new();
    loop {
        // A blocking read on a synchronous pipe can serialize a concurrent UI write.
        let mut available = 0;
        if unsafe { PeekNamedPipe(input.as_raw_handle(), null_mut(), 0, null_mut(), &mut available, null_mut()) } == 0 { break; }
        if available < 4 {
            thread::sleep(Duration::from_millis(35));
            continue;
        }
        let mut size = [0; 4];
        if input.read_exact(&mut size).is_err() { break; }
        let len = u32::from_le_bytes(size) as usize;
        if len > 131072 { break; }
        data.resize(len, 0);
        if input.read_exact(&mut data).is_err() { break; }
        let Ok(packet) = serde_json::from_slice::<Value>(&data) else { break; };
        if packet["overlay"] == true {
            native::toggle(&ctx);
            continue;
        }
        if let Some(active) = packet["recording"].as_bool() {
            if active != recording {
                recording = active;
                native::recording_changed(&ctx, active);
            }
        }
        let rendering = native::rendering();
        let mut pending = inbox.lock().unwrap();
        if let Some(error) = packet["error"].as_str().filter(|e| !e.is_empty()) {
            pending.error = Some(error.to_owned());
        }
        if packet["targets"].is_array() {
            pending.devices = Some(packet);
        } else if let (Some(mic), Some(system)) = (packet["micLevel"].as_f64(), packet["systemLevel"].as_f64()) {
            let levels = [mic as f32, system as f32];
            let steps = levels.map(|v| (v * 100.).ceil() as u8);
            pending.levels = Some(levels);
            if last_levels == Some(steps) { continue; }
            last_levels = Some(steps);
        } else if packet["recording"].is_boolean() || packet["last"].is_string() {
            // Full status packet: daemon sends it every frame. `last` is
            // present but empty until the first recording is saved; a
            // packet without it is still a status update (e.g. the
            // synthetic smoke-test packets).
            if let Some(path) = packet["last"].as_str() {
                if let Some(saved) = publication(previous.as_deref(), &packet) {
                    pending.published = Some(saved.to_owned());
                }
                if previous.as_deref() != Some(path) { previous = Some(path.to_owned()); }
            }
            pending.status = Some(packet);
        } else {
            #[cfg(feature = "screenshots")]
            pending.preview.push(packet);
        }
        drop(pending);
        if rendering { ctx.request_repaint(); }
    }
    native::close();
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Pane { Closed, Sources, Preferences, Saved, Window, Note }

struct Panel {
    pane: Pane,
    logo: egui::TextureHandle,
    _tray: TrayIcon,
    pipe: File,
    inbox: Arc<Mutex<Inbox>>,
    status: Value,
    devices: Value,
    levels: [f32; 2],
    note: String,
    focus_note: bool,
    error: String,
    notice: String,
    bounds: (egui::Vec2, f32),
    prefs: preferences::Preferences,
    library: library::Library,
    lectures: lectures::Lectures,
    sources: sources::Sources,
    #[cfg(feature = "screenshots")]
    click: Option<egui::Pos2>,
}

impl Panel {
    fn send(&mut self, v: Value) {
        let mut msg = vec![0; 4];
        serde_json::to_writer(&mut msg, &v).unwrap();
        let len = (msg.len() - 4) as u32;
        msg[..4].copy_from_slice(&len.to_le_bytes());
        if self.pipe.write_all(&msg).is_err() { self.error = "Recorder disconnected".into(); }
    }

    fn text(&self, key: &str) -> &str { self.status[key].as_str().unwrap_or("") }
    fn number(&self, key: &str) -> u64 { self.status[key].as_u64().unwrap_or(0) }
    fn recording(&self) -> bool { self.status["recording"] == true }

    fn save_pref(&mut self, path: &str, flag: &AtomicBool, on: bool) {
        let saved = if on { fs::write(path, b"1") } else { fs::remove_file(path) };
        match saved {
            Ok(()) => flag.store(on, SeqCst),
            Err(e) => self.error = format!("Could not save preference: {e}"),
        }
    }

    fn receive(&mut self, ctx: &egui::Context) {
        let incoming = std::mem::take(&mut *self.inbox.lock().unwrap());
        if let Some(devices) = incoming.devices { self.devices = devices; }
        if let Some(levels) = incoming.levels { self.levels = levels; }
        if let Some(error) = incoming.error { self.error = error; }
        if let Some(status) = incoming.status {
            let was_recording = self.recording();
            for key in ["recovery", "hotkeyError"] {
                if let Some(message) = status[key].as_str().filter(|s| !s.is_empty()) {
                    if self.text(key) != message { self.notice = message.to_owned(); }
                } else if self.notice == self.text(key) { self.notice.clear(); }
            }
            self.status = status;
            if !was_recording && self.recording() {
                self.pane = Pane::Closed;
                self.note.clear();
            } else if was_recording && !self.recording() && self.pane == Pane::Note {
                self.pane = Pane::Closed;
            }
        }
        if let Some(path) = incoming.published {
            if Path::new(&path).is_file() {
                self.library.saved(&path);
                self.pane = Pane::Saved;
            } else {
                self.error = format!("Saved file is no longer available: {path}");
            }
        }
        #[cfg(feature = "screenshots")]
        for event in incoming.preview {
            if event["snapshot"] == true {
                ctx.send_viewport_cmd(V::Screenshot(Default::default()));
                ctx.request_repaint();
            }
            if let (Some(x), Some(y)) = (event["click"][0].as_f64(), event["click"][1].as_f64()) {
                self.click = Some(egui::pos2(x as f32, y as f32));
                ctx.request_repaint();
            }
            if event["controls"] == true { self.select_tab(preferences::Tab::Recording); }
            if event["trim"] == true {
                self.select_tab(preferences::Tab::Library);
                self.library.preview_trim();
            }
        }
        #[cfg(not(feature = "screenshots"))]
        let _ = ctx;
    }

    fn warning(&self) -> Option<(&str, Color, bool)> {
        if !self.error.is_empty() { Some((&self.error, RED, true)) }
        else if !self.text("diskWarning").is_empty() { Some((self.text("diskWarning"), GOLD, false)) }
        else if !self.notice.is_empty() { Some((&self.notice, GOLD, true)) }
        else { None }
    }

    fn dimensions(&self) -> egui::Vec2 {
        let width = if self.recording() { dock::COMPACT } else { dock::WIDTH };
        let (width, extra) = match self.pane {
            Pane::Closed => (width, 0.),
            Pane::Preferences => (744., 416.),
            Pane::Sources => (dock::WIDTH, 416.),
            Pane::Saved => (dock::WIDTH, 238.),
            Pane::Note => (width, 60.),
            Pane::Window => (width, 96.),
        };
        vec2(width, dock::HEIGHT + extra + if self.warning().is_some() { 34. } else { 0. })
    }

    fn content(&mut self, ui: &mut Ui) {
        let screen = ui.max_rect();
        glass::surface(ui.painter(), screen);
        let width = if self.recording() { dock::COMPACT } else { dock::WIDTH };
        let dock = Rect::from_min_size(screen.min + vec2((screen.width() - width) * 0.5 + 12., 0.), vec2(width - 24., dock::HEIGHT));
        self.dock(&mut ui.new_child(UiBuilder::new().max_rect(dock).layout(egui::Layout::left_to_right(Align::Center))));
        let mut y = dock.bottom();
        if let Some((warning, color, dismiss)) = self.warning() {
            let r = Rect::from_min_size(egui::pos2(screen.left() + 20., y), vec2(screen.width() - 40., 26.));
            let mut bar = ui.new_child(UiBuilder::new().max_rect(r).layout(egui::Layout::left_to_right(Align::Center)));
            let label = egui::Label::new(egui::RichText::new(warning).color(color)).truncate();
            bar.add_sized([r.width() - 38., 26.], label).on_hover_text(warning);
            if dismiss && glass::icon_button(&mut bar, 26., glass::Icon::Close, false, "Dismiss") {
                if !self.error.is_empty() { self.error.clear(); } else { self.notice.clear(); }
            }
            y += 34.;
        }
        if self.pane == Pane::Closed { return; }
        ui.painter().hline(screen.left() + 18. ..= screen.right() - 18., y, Stroke::new(1., Color::from_white_alpha(24)));
        let inset = if self.pane == Pane::Preferences { 16. } else { ((screen.width() - 524.) * 0.5).max(16.) };
        let r = Rect::from_min_max(egui::pos2(screen.left() + inset, y + 12.), screen.max - vec2(inset, 14.));
        if !r.is_positive() { return; }
        let mut child = ui.new_child(UiBuilder::new().max_rect(r));
        match self.pane {
            Pane::Closed => (),
            Pane::Preferences => self.preferences(&mut child),
            Pane::Window => self.window_menu(&mut child),
            Pane::Note => self.note_editor(&mut child),
            Pane::Saved => self.saved(&mut child),
            Pane::Sources => {
                child.horizontal(|ui| {
                    ui.heading("Capture source");
                    if glass::icon_button(ui, 34., glass::Icon::Refresh, false, "Refresh sources") { self.send(json!({"cmd":"list"})); }
                });
                egui::ScrollArea::vertical().show(&mut child, |ui| {
                    if let Some(cmd) = self.sources.show(ui, &self.devices["targets"]) {
                        self.pane = Pane::Closed;
                        self.sources.clear();
                        self.send(cmd);
                    }
                });
            }
        }
    }
}

impl eframe::App for Panel {
    fn clear_color(&self, _: &egui::Visuals) -> [f32; 4] { [0.; 4] }

    #[cfg(feature = "screenshots")]
    fn raw_input_hook(&mut self, _: &egui::Context, input: &mut egui::RawInput) {
        if let Some(pos) = self.click.take() {
            input.events.push(egui::Event::PointerMoved(pos));
            for pressed in [true, false] {
                input.events.push(egui::Event::PointerButton { pos, button: egui::PointerButton::Primary, pressed, modifiers: Default::default() });
            }
            input.events.push(egui::Event::PointerGone);
        }
    }

    fn update(&mut self, ctx: &egui::Context, _: &mut eframe::Frame) {
        if !native::rendering() { return; }
        #[cfg(feature = "screenshots")]
        ctx.input(|input| {
            for event in &input.events {
                if let egui::Event::Screenshot { image, .. } = event {
                    let raw: Vec<u8> = image.pixels.iter().flat_map(|p| p.to_srgba_unmultiplied()).collect();
                    fs::write("build-preview.rgba", raw).unwrap();
                    fs::write("build-preview.size", format!("{}x{}", image.width(), image.height())).unwrap();
                }
            }
        });
        self.receive(ctx);
        if !ctx.wants_keyboard_input() && ctx.input(|i| i.key_pressed(egui::Key::Escape)) { self.pane = Pane::Closed; }
        egui::CentralPanel::default().frame(egui::Frame::NONE).show(ctx, |ui| self.content(ui));
        if self.pane != Pane::Sources { self.sources.clear(); }
        let size = self.dimensions();
        let scale = ctx.pixels_per_point();
        if self.bounds != (size, scale) {
            self.bounds = (size, scale);
            ctx.send_viewport_cmd(V::InnerSize(size));
            native::fit(size, scale);
            ctx.request_repaint();
        }
    }
}

pub fn run() -> eframe::Result {
    const LOGO: &[u8] = include_bytes!("../../assets/logo.rgba");
    let opts = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_icon(egui::IconData { rgba: LOGO.to_vec(), width: 64, height: 64 })
            .with_decorations(false).with_always_on_top().with_transparent(true)
            .with_taskbar(true).with_resizable(false).with_inner_size([dock::WIDTH, dock::HEIGHT]),
        ..Default::default()
    };
    eframe::run_native("T-Rex Recorder", opts, Box::new(|cc| {
        let excluded = native::install(cc)?;
        let pipe = connect()?;
        glass::configure(&cc.egui_ctx);
        AUTO_HIDE.store(Path::new(HIDE_PREF).is_file(), SeqCst);
        HIDE_TO_TRAY.store(Path::new(TRAY_PREF).is_file(), SeqCst);
        let ctx = cc.egui_ctx.clone();
        TrayIconEvent::set_event_handler(Some(move |event| {
            if matches!(event, TrayIconEvent::Click { button: MouseButton::Left, button_state: MouseButtonState::Up, .. }) {
                native::toggle(&ctx);
            }
        }));
        let icon = tray_icon::Icon::from_rgba(LOGO.to_vec(), 64, 64)?;
        let tray = TrayIconBuilder::new().with_tooltip("T-Rex Recorder").with_icon(icon).build()?;
        let inbox = Arc::new(Mutex::new(Inbox::default()));
        let (input, ctx, pending) = (pipe.try_clone()?, cc.egui_ctx.clone(), inbox.clone());
        thread::spawn(move || listen(input, ctx, pending));
        let mut app = Panel {
            pane: Pane::Closed,
            logo: cc.egui_ctx.load_texture("T-Rex", egui::ColorImage::from_rgba_unmultiplied([64, 64], LOGO), Default::default()),
            _tray: tray, pipe, inbox, status: Value::Null, devices: Value::Null, levels: [0.; 2],
            note: String::new(), focus_note: false,
            error: if excluded { String::new() } else { "Windows could not exclude the dock from capture. Hide it before recording.".into() },
            notice: String::new(), bounds: Default::default(), prefs: Default::default(), library: Default::default(),
            lectures: Default::default(), sources: Default::default(),
            #[cfg(feature = "screenshots")]
            click: None,
        };
        app.send(json!({"cmd":"list"}));
        Ok(Box::new(app))
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn completion_requires_a_new_publication_not_a_stop_or_reconnect() {
        let old = json!({"recording": false, "last": "old.mp4"});
        assert!(publication(None, &old).is_none());
        assert!(publication(Some("old.mp4"), &old).is_none());
        assert!(publication(Some("old.mp4"), &json!({"last":"", "error":"Disk full"})).is_none());
        assert_eq!(publication(Some("old.mp4"), &json!({"last": "lecture.mka"})), Some("lecture.mka"));
        assert_eq!(publication(None, &json!({"last": "lecture.mkv", "recovery":"Recovered 1 clip"})), Some("lecture.mkv"));
    }
}
