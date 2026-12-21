use eframe::egui::{self, ViewportCommand as V};
use serde_json::{json, Value};
use std::{
    io::{Read, Write},
    os::windows::process::CommandExt,
    process::Command,
    sync::{
        atomic::{AtomicBool, Ordering::SeqCst},
        mpsc::{channel, Receiver, Sender},
        Arc,
    },
    thread,
};
use tray_icon::{MouseButton, MouseButtonState, TrayIcon, TrayIconBuilder, TrayIconEvent};

const PIPE: &str = r"\\.\pipe\gpu-rec-ipc";
fn connect() -> std::io::Result<std::fs::File> {
    let dir = std::env::current_exe()?.parent().unwrap().to_owned();
    std::env::set_current_dir(&dir)?;
    let open = || {
        std::fs::OpenOptions::new()
            .read(true)
            .write(true)
            .open(PIPE)
    };
    match open() {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            let mut daemon = Command::new(dir.join("runtime/bin/64bit/core-daemon.exe"))
                .creation_flags(0x08000000)
                .spawn()?;
            for _ in 0..150 {
                if let Ok(pipe) = open() {
                    return Ok(pipe);
                }
                if daemon.try_wait()?.is_some() {
                    break;
                }
                thread::sleep(std::time::Duration::from_millis(100));
            }
            Err(std::io::Error::new(
                std::io::ErrorKind::TimedOut,
                "Recorder startup failed",
            ))
        }
        result => result,
    }
}
static DOCK: std::sync::atomic::AtomicIsize = std::sync::atomic::AtomicIsize::new(0);
#[link(name = "user32")]
extern "system" {
    fn ShowWindowAsync(hwnd: isize, cmd: i32) -> i32;
    fn PostMessageW(hwnd: isize, msg: u32, w: usize, l: isize) -> i32;
}
#[link(name = "kernel32")]
extern "system" {
    fn PeekNamedPipe(
        h: *mut std::ffi::c_void,
        buf: *mut u8,
        size: u32,
        read: *mut u32,
        available: *mut u32,
        left: *mut u32,
    ) -> i32;
}
fn show(ctx: &egui::Context, visible: &AtomicBool) {
    let on = !visible.fetch_xor(true, SeqCst);
    // A hidden winit window cannot process a new frame to unhide itself.
    unsafe {
        ShowWindowAsync(DOCK.load(SeqCst), if on { 5 } else { 0 });
    }
    if on {
        ctx.send_viewport_cmd(V::Focus);
        ctx.request_repaint();
    }
}
fn listen(
    mut input: std::fs::File,
    ctx: egui::Context,
    visible: Arc<AtomicBool>,
    events: Sender<Value>,
) {
    loop {
        // A blocking read on a synchronous pipe can serialize a concurrent UI write.
        use std::{os::windows::io::AsRawHandle, ptr::null_mut};
        let mut available = 0;
        if unsafe {
            PeekNamedPipe(
                input.as_raw_handle(),
                null_mut(),
                0,
                null_mut(),
                &mut available,
                null_mut(),
            )
        } == 0
        {
            break;
        }
        if available < 4 {
            thread::sleep(std::time::Duration::from_millis(60));
            continue;
        }
        let mut size = [0; 4];
        if input.read_exact(&mut size).is_err() {
            break;
        }
        let len = u32::from_le_bytes(size) as usize;
        if len > 131072 {
            break;
        }
        let mut data = vec![0; len];
        if input.read_exact(&mut data).is_err() {
            break;
        }
        let Ok(v) = serde_json::from_slice::<Value>(&data) else {
            break;
        };
        if v["overlay"] == true {
            show(&ctx, &visible);
            continue;
        }
        if visible.load(SeqCst) || v["fps"].is_null() || v["error"].is_string() {
            if events.send(v).is_err() {
                return;
            }
            if visible.load(SeqCst) {
                ctx.request_repaint();
            }
        }
    }
    unsafe {
        PostMessageW(DOCK.load(SeqCst), 0x10, 0, 0);
    }
}
struct Panel {
    pane: u8,
    logo: egui::TextureHandle,
    _tray: TrayIcon,
    visible: Arc<AtomicBool>,
    pipe: std::fs::File,
    rx: Receiver<Value>,
    tx: Sender<Value>,
    status: Value,
    targets: Value,
    note: String,
    start: f64,
    end: f64,
    clip: String,
    previous: String,
    busy: bool,
}
impl Panel {
    fn send(&mut self, v: Value) {
        let data = v.to_string();
        let mut msg = (data.len() as u32).to_le_bytes().to_vec();
        msg.extend(data.as_bytes());
        if self.pipe.write_all(&msg).is_err() {
            self.note = "Daemon disconnected".into();
        }
    }
    fn trim(&mut self, ctx: egui::Context) {
        let (file, tx, start, duration) = (
            self.clip.clone(),
            self.tx.clone(),
            self.start,
            self.end - self.start,
        );
        if duration <= 0.0 {
            self.note = "End must follow start".into();
            return;
        }
        self.busy = true;
        thread::spawn(move || {
            let dst = std::path::Path::new(&file).with_extension(format!(
                "cut-{}.mkv",
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .unwrap()
                    .as_millis()
            ));
            let temp = dst.with_extension("partial.mkv");
            let result = Command::new(".\\ffmpeg.exe")
                .creation_flags(0x08000000)
                .args([
                    "-nostdin",
                    "-n",
                    "-ss",
                    &start.to_string(),
                    "-i",
                    &file,
                    "-t",
                    &duration.to_string(),
                    "-map",
                    "0",
                    "-c",
                    "copy",
                    "-avoid_negative_ts",
                    "make_zero",
                ])
                .arg(&temp)
                .status();
            let ok = result.is_ok_and(|s| s.success()) && std::fs::rename(&temp, &dst).is_ok();
            if !ok {
                let _ = std::fs::remove_file(temp);
            }
            let _ = tx
                .send(json!({"trim":if ok{dst.to_string_lossy().into_owned()}else{String::new()}}));
            ctx.request_repaint();
        });
    }
}
impl eframe::App for Panel {
    fn clear_color(&self, _: &egui::Visuals) -> [f32; 4] {
        [0.; 4]
    }
    fn update(&mut self, ctx: &egui::Context, _: &mut eframe::Frame) {
        if !self.visible.load(SeqCst) {
            return;
        }
        let old = self.pane;
        #[cfg(feature = "screenshots")]
        ctx.input(|input| {
            for event in &input.events {
                if let egui::Event::Screenshot { image, .. } = event {
                    let raw: Vec<u8> = image
                        .pixels
                        .iter()
                        .flat_map(|p| p.to_srgba_unmultiplied())
                        .collect();
                    std::fs::write("build-preview.rgba", raw).unwrap();
                    std::fs::write(
                        "build-preview.size",
                        format!("{}x{}", image.width(), image.height()),
                    )
                    .unwrap();
                }
            }
        });
        while let Ok(v) = self.rx.try_recv() {
            #[cfg(feature = "screenshots")]
            if v["snapshot"] == true {
                ctx.send_viewport_cmd(V::Screenshot(Default::default()));
                ctx.request_repaint();
            }
            #[cfg(feature = "screenshots")]
            if v["controls"] == true {
                self.pane = 2;
            }
            if let Some(e) = v["error"].as_str() {
                self.note = e.into();
                self.pane = 2;
            }
            if let Some(p) = v["trim"].as_str() {
                self.busy = false;
                if !p.is_empty() {
                    self.clip = p.into();
                    self.note = "Trim saved".into();
                } else {
                    self.note = "Trim failed".into();
                }
            }
            if v["targets"].is_array() {
                self.targets = v["targets"].clone();
            }
            if let Some(p) = v["last"].as_str() {
                if p != self.previous {
                    self.previous = p.into();
                    self.clip = p.into();
                    self.note = "Saved".into();
                }
                self.status = v;
            }
        }
        use egui::{vec2, Button, Color32 as C, RichText as Text};
        let surface = egui::Frame::new()
            .fill(C::from_rgba_unmultiplied(17, 22, 29, 247))
            .stroke(egui::Stroke::new(1_f32, C::from_gray(68)))
            .corner_radius(28)
            .inner_margin(10);
        egui::CentralPanel::default()
            .frame(surface)
            .show(ctx, |ui| {
                ui.spacing_mut().item_spacing = vec2(6., 8.);
                let s = self.status.clone();
                let recording = s["recording"] == true;
                let t = s["elapsed"].as_u64().unwrap_or(0);
                let mint = C::from_rgb(155, 244, 200);
                let button = |name: &str, on: bool| {
                    Button::new(Text::new(name).size(13.).color(if on {
                        mint
                    } else {
                        C::from_gray(182)
                    }))
                    .fill(if on {
                        C::from_rgb(34, 59, 54)
                    } else {
                        C::from_rgb(38, 43, 52)
                    })
                    .corner_radius(17)
                };
                ui.horizontal(|ui| {
                    let logo = ui.add(
                        egui::Image::new((self.logo.id(), vec2(40., 40.)))
                            .sense(egui::Sense::drag()),
                    );
                    if logo.drag_started() {
                        ctx.send_viewport_cmd(V::StartDrag);
                    }
                    if ui
                        .add_sized(
                            [78., 38.],
                            button(
                                if s["window"] == true {
                                    "Window"
                                } else {
                                    "Screen"
                                },
                                false,
                            ),
                        )
                        .clicked()
                    {
                        self.pane = if self.pane == 1 { 0 } else { 1 };
                        self.send(json!({"cmd":"list"}));
                    }
                    for (name, cmd, on, width) in [
                        ("Mic", "mute", s["mute"] == false, 48.),
                        ("Sound", "system", s["system"] == true, 62.),
                        ("Cam", "camera", s["camera"] == true, 52.),
                    ] {
                        if ui
                            .add_sized([width, 38.], button(name, on))
                            .on_hover_text(if on {
                                "On · click to disable"
                            } else {
                                "Off · click to enable"
                            })
                            .clicked()
                        {
                            self.send(json!({"cmd":cmd}));
                        }
                    }
                    let label = if recording {
                        format!("Stop  {:02}:{:02}:{:02}", t / 3600, t / 60 % 60, t % 60)
                    } else {
                        "Record".to_owned()
                    };
                    if ui
                        .add_sized(
                            [115., 38.],
                            Button::new(Text::new(label).strong().color(C::WHITE))
                                .fill(C::from_rgb(215, 53, 68))
                                .corner_radius(19),
                        )
                        .clicked()
                    {
                        self.send(json!({"cmd":"toggle"}));
                    }
                    if ui
                        .add_sized([36., 38.], button("•••", self.pane == 2))
                        .clicked()
                    {
                        self.pane = if self.pane == 2 { 0 } else { 2 };
                    }
                    if ui.add_sized([32., 38.], button("−", false)).clicked() {
                        show(ctx, &self.visible);
                    }
                });
                if self.pane == 0 {
                    return;
                }
                if self.pane == 1 {
                    ui.label(s["source"].as_str().unwrap_or("Choose source"));
                    egui::ScrollArea::vertical()
                        .max_height(176.)
                        .show(ui, |ui| {
                            if let Some(items) = self.targets.clone().as_array() {
                                for (i, item) in items.iter().enumerate() {
                                    let kind = if item["window"] == true {
                                        "Window"
                                    } else {
                                        "Screen"
                                    };
                                    if ui
                                        .add_sized(
                                            [500., 26.],
                                            Button::new(format!(
                                                "{}   {}",
                                                kind,
                                                item["name"].as_str().unwrap_or("")
                                            ))
                                            .truncate(),
                                        )
                                        .clicked()
                                    {
                                        self.send(json!({"cmd":"select","index":i}));
                                        self.pane = 0;
                                    }
                                }
                            }
                        });
                    return;
                }
                ui.horizontal(|ui| {
                    ui.add_enabled_ui(!recording, |ui| {
                        for (name, demo) in [("Class · 1080p30", false), ("Sharp Demo · 60", true)]
                        {
                            if ui
                                .add_sized([132., 30.], button(name, s["sharp"] == demo))
                                .clicked()
                            {
                                self.send(json!({"cmd":"preset","sharp":demo}));
                            }
                        }
                    });
                    if ui.button("Save replay").clicked() {
                        self.send(json!({"cmd":"save"}));
                    }
                    if ui.button("Quit").clicked() {
                        self.send(json!({"cmd":"quit"}));
                    }
                });
                ui.monospace(format!(
                    "{:.1} fps   {:.2} ms   {} lagged   {}   ~{} s",
                    s["fps"].as_f64().unwrap_or(0.),
                    s["ms"].as_f64().unwrap_or(0.),
                    s["drops"],
                    s["encoder"].as_str().unwrap_or("Connecting"),
                    s["seconds"]
                ));
                ui.separator();
                ui.label("Last clip  /  keyframe trim");
                ui.add(egui::TextEdit::singleline(&mut self.clip).desired_width(424.));
                ui.horizontal(|ui| {
                    ui.add(
                        egui::DragValue::new(&mut self.start)
                            .range(0.0..=86400.)
                            .prefix("In ")
                            .suffix(" s"),
                    );
                    ui.add(
                        egui::DragValue::new(&mut self.end)
                            .range(0.0..=86400.)
                            .prefix("Out ")
                            .suffix(" s"),
                    );
                    let ready = std::path::Path::new(&self.clip).is_file();
                    if ui
                        .add_enabled(ready && !self.busy, egui::Button::new("Export"))
                        .clicked()
                    {
                        self.trim(ctx.clone());
                    }
                    if ui
                        .add_enabled(ready, egui::Button::new("Copy video"))
                        .clicked()
                    {
                        self.note = if clipboard_win::Clipboard::new_attempts(5)
                            .and_then(|_guard| clipboard_win::raw::set_file_list(&[&self.clip]))
                            .is_ok()
                        {
                            "File copied"
                        } else {
                            "Clipboard busy"
                        }
                        .into();
                    }
                });
                ui.label(&self.note);
            });
        if self.pane != old {
            ctx.send_viewport_cmd(V::InnerSize(vec2(
                534.,
                if self.pane == 0 { 62. } else { 306. },
            )));
        }
    }
}
pub fn run() -> eframe::Result {
    const LOGO: &[u8] = include_bytes!("../../assets/logo.rgba");
    let opts = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_icon(egui::IconData {
                rgba: LOGO.to_vec(),
                width: 64,
                height: 64,
            })
            .with_decorations(false)
            .with_always_on_top()
            .with_transparent(true)
            .with_resizable(false)
            .with_inner_size([534., 62.]),
        ..Default::default()
    };
    eframe::run_native(
        "T-Rex Recorder",
        opts,
        Box::new(|cc| {
            use raw_window_handle::{HasWindowHandle, RawWindowHandle};
            #[link(name = "user32")]
            extern "system" {
                fn SetWindowDisplayAffinity(hwnd: isize, affinity: u32) -> i32;
            }
            if let Ok(handle) = cc.window_handle() {
                if let RawWindowHandle::Win32(raw) = handle.as_raw() {
                    DOCK.store(raw.hwnd.get(), SeqCst);
                    unsafe {
                        SetWindowDisplayAffinity(raw.hwnd.get(), 0x11);
                    }
                }
            }
            let pipe = connect()?;
            let visible = Arc::new(AtomicBool::new(true));
            let (tx, rx) = channel();
            let (ctx, v) = (cc.egui_ctx.clone(), visible.clone());
            TrayIconEvent::set_event_handler(Some(move |e| {
                if matches!(
                    e,
                    TrayIconEvent::Click {
                        button: MouseButton::Left,
                        button_state: MouseButtonState::Up,
                        ..
                    }
                ) {
                    show(&ctx, &v);
                }
            }));
            let icon = tray_icon::Icon::from_rgba(LOGO.to_vec(), 64, 64)?;
            let tray = TrayIconBuilder::new()
                .with_tooltip("T-Rex Recorder")
                .with_icon(icon)
                .build()?;
            let (input, ctx, v, events) = (
                pipe.try_clone()?,
                cc.egui_ctx.clone(),
                visible.clone(),
                tx.clone(),
            );
            thread::spawn(move || listen(input, ctx, v, events));
            let mut app = Panel {
                pane: 0,
                logo: cc.egui_ctx.load_texture(
                    "T-Rex",
                    egui::ColorImage::from_rgba_unmultiplied([64, 64], LOGO),
                    Default::default(),
                ),
                _tray: tray,
                visible,
                pipe,
                rx,
                tx,
                status: Value::Null,
                targets: Value::Null,
                note: "Hotkeys: Alt + function key".into(),
                start: 0.,
                end: 10.,
                clip: String::new(),
                previous: String::new(),
                busy: false,
            };
            app.send(json!({"cmd":"list"}));
            Ok(Box::new(app))
        }),
    )
}
