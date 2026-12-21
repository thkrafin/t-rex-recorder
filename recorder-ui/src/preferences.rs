use super::{glass::*, Panel, Pane, HIDE_PREF, TRAY_PREF, AUTO_HIDE, HIDE_TO_TRAY};
use eframe::egui::{self, vec2, Align2, Color32 as Color, RichText, Ui};
use serde_json::json;
use std::sync::atomic::Ordering::SeqCst;

#[derive(Clone, Copy, Default, PartialEq, Eq, Hash)]
pub(super) enum Tab {
    #[default]
    Recording, Timing, Audio, Camera, Replay, Shortcuts, Library, Lectures, Advanced,
}

const TABS: [(Tab, Icon, &str); 9] = [
    (Tab::Recording, Icon::Screen, "Recording"), (Tab::Timing, Icon::Clock, "Timing"),
    (Tab::Audio, Icon::Mic, "Audio"), (Tab::Camera, Icon::Video, "Camera"),
    (Tab::Replay, Icon::Replay, "Replay"), (Tab::Shortcuts, Icon::Keyboard, "Shortcuts"),
    (Tab::Library, Icon::Folder, "Library"), (Tab::Lectures, Icon::Lecture, "Lectures"),
    (Tab::Advanced, Icon::Settings, "Advanced"),
];

const SHORTCUTS: [(&str, &str, u64); 6] = [
    ("toggle", "Start or stop recording", 120), ("pause", "Pause or resume", 118),
    ("bookmark", "Add bookmark", 66), ("save", "Save instant replay", 121),
    ("muteKey", "Mute or unmute microphone", 119), ("overlay", "Hide or restore dock", 90),
];

fn key_name(key: u64) -> String {
    match key {
        112..=123 => format!("F{}", key - 111),
        48..=57 | 65..=90 => (key as u8 as char).to_string(),
        _ => format!("VK {key}"),
    }
}

fn row(ui: &mut Ui, label: &str, controls: impl FnOnce(&mut Ui)) {
    ui.horizontal(|ui| {
        ui.add_sized([163., 28.], egui::Label::new(label).halign(egui::Align::Min));
        controls(ui);
    });
}

fn help(ui: &mut Ui, message: &str) {
    ui.label(RichText::new(message).size(13.).color(MUTED));
}

fn group(ui: &mut Ui, controls: impl FnOnce(&mut Ui)) {
    egui::Frame::new().corner_radius(14).fill(Color::from_white_alpha(10))
        .inner_margin(12).show(ui, |ui| {
            ui.set_min_width(ui.available_width());
            controls(ui);
        });
}

fn choice(ui: &mut Ui, selected: bool, title: &str) -> bool {
    ui.add(egui::Button::new(RichText::new(title).color(if selected { MINT } else { TEXT }))
        .fill(if selected { ACTIVE } else { Color::from_white_alpha(10) })).clicked() && !selected
}

fn clock_after(minutes: u64) -> String {
    #[repr(C)]
    struct SystemTime {
        year: u16, month: u16, weekday: u16, day: u16,
        hour: u16, minute: u16, second: u16, ms: u16,
    }
    #[link(name = "kernel32")]
    extern "system" {
        fn GetSystemTimeAsFileTime(value: *mut u64);
        fn FileTimeToSystemTime(value: *const u64, time: *mut SystemTime) -> i32;
        fn SystemTimeToTzSpecificLocalTime(zone: *const std::ffi::c_void, utc: *const SystemTime, local: *mut SystemTime) -> i32;
    }
    unsafe {
        let mut stamp = 0;
        GetSystemTimeAsFileTime(&mut stamp);
        stamp += minutes * 600_000_000;
        let mut utc = std::mem::zeroed();
        let mut local = std::mem::zeroed();
        if FileTimeToSystemTime(&stamp, &mut utc) == 0 ||
            SystemTimeToTzSpecificLocalTime(std::ptr::null(), &utc, &mut local) == 0 {
            return String::new();
        }
        format!("{:04}-{:02}-{:02} {:02}:{:02}", local.year, local.month, local.day, local.hour, local.minute)
    }
}

#[derive(Default)]
pub(super) struct Preferences {
    pub(super) tab: Tab,
    minutes: u32,
    start: String,
    stop: String,
}

impl Panel {
    pub(super) fn shortcut(&self, action: &str) -> String {
        let key = self.status["hotkeys"][action].as_u64().unwrap_or_else(|| {
            SHORTCUTS.iter().find(|entry| entry.0 == action).unwrap().2
        });
        format!("Alt+{}", key_name(key))
    }

    pub(super) fn select_tab(&mut self, tab: Tab) {
        self.pane = Pane::Preferences;
        self.prefs.tab = tab;
        match tab {
            Tab::Audio => self.send(json!({"cmd":"list"})),
            Tab::Timing => {
                self.prefs.minutes = (self.number("duration") / 60).max(1) as u32;
                self.prefs.start = self.text("scheduleStart").to_owned();
                self.prefs.stop = self.text("scheduleStop").to_owned();
            }
            _ => {}
        }
    }

    pub(super) fn preferences(&mut self, ui: &mut Ui) {
        use Tab::*;
        ui.horizontal_top(|ui| {
            let h = ui.available_height();
            ui.spacing_mut().item_spacing.x = 14.;
            ui.vertical(|ui| {
                ui.set_width(144.);
                ui.spacing_mut().item_spacing.y = 4.;
                for (tab, icon, title) in TABS {
                    if matches!(tab, Library | Advanced) { ui.separator(); }
                    if item(ui, icon, title, tab == self.prefs.tab, 144.).clicked() {
                        self.select_tab(tab);
                    }
                }
                ui.add_space(3.);
                if item(ui, Icon::Power, "Quit", false, 144.).on_hover_text("Quit T-Rex Recorder").clicked() {
                    self.send(json!({"cmd":"quit"}));
                }
            });
            ui.vertical(|ui| {
                ui.set_width(554.);
                ui.set_max_height(h);
                let tab = self.prefs.tab;
                ui.horizontal(|ui| {
                    ui.heading(TABS.iter().find(|entry| entry.0 == tab).unwrap().2);
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if matches!(tab, Recording | Timing | Advanced) { self.storage(ui); }
                        if tab == Audio && icon_button(ui, 32., Icon::Refresh, false, "Refresh audio devices") {
                            self.send(json!({"cmd":"list"}));
                        }
                    });
                });
                egui::ScrollArea::vertical().id_salt(tab).auto_shrink([false, false]).show(ui, |ui| {
                    match tab {
                        Recording => self.recording_controls(ui),
                        Timing => self.timing(ui),
                        Audio => self.audio(ui),
                        Camera => self.camera(ui),
                        Replay => self.replay(ui),
                        Shortcuts => self.shortcuts(ui),
                        Library => { self.library.show(ui, self.status["folder"].as_str().unwrap_or("Clips"), false); }
                        Lectures => self.lectures.show(ui, self.library.selected()),
                        Advanced => self.advanced(ui),
                    }
                });
            });
        });
    }

    fn storage(&self, ui: &mut Ui) {
        if let Some(secs) = self.status["remaining"].as_u64() {
            let message = if secs < 60 { "Less than a minute left".to_owned() }
                else { format!("~{} h {:02} min available", secs / 3600, secs / 60 % 60) };
            ui.label(RichText::new(message).color(if secs < 900 { GOLD } else { MINT }).size(13.))
                .on_hover_text("Estimated from available storage and the recording budget.");
        }
    }

    fn option(&mut self, ui: &mut Ui, key: &str, title: &str) {
        row(ui, title, |ui| {
            let on = self.status[key] == true;
            if switch(ui, on, title) { self.send(json!({"cmd":"option", "key":key, "value":!on})); }
        });
    }

    fn options(&mut self, ui: &mut Ui, key: &str, title: &str, choices: &[(u64, &str)]) {
        row(ui, title, |ui| {
            for &(value, label) in choices {
                if choice(ui, self.number(key) == value, label) {
                    self.send(json!({"cmd":"option", "key":key, "value":value}));
                }
            }
        });
    }

    fn recording_controls(&mut self, ui: &mut Ui) {
        let editable = !self.recording() && self.number("counting") == 0;
        let video = self.status["audioOnly"] != true;
        let height = self.status["height"].as_u64().unwrap_or(1080);
        let fps = self.status["encodedFps"].as_u64().unwrap_or(30);
        ui.add_enabled_ui(editable && video, |ui| {
            ui.horizontal(|ui| {
                let width = (ui.available_width() - 2. * ui.spacing().item_spacing.x) / 3.;
                let audio = self.status["audioKbps"].as_u64().unwrap_or(160);
                for (sharp, saver, name, rate, key, fallback) in [
                    (false, true, "Space Saver", 30, "saverKbps", if height == 720 {1600} else {2800}),
                    (false, false, "Class & meetings", 30, "classKbps", 5000),
                    (true, false, "Sharp demo", 60, "demoKbps", 18000),
                ] {
                    let selected = (self.status["sharp"] == true) == sharp && (self.status["saver"] == true) == saver;
                    let size = (self.status[key].as_u64().unwrap_or(fallback) + audio) as f64 * 0.00045;
                    let (r, button) = hit(ui, width, 78., if selected { ACTIVE } else { Color::from_rgb(36, 42, 54) });
                    let p = ui.painter();
                    let text = if selected { MINT } else { TEXT };
                    p.text(r.min + vec2(11., 8.), Align2::LEFT_TOP, name, bold(14.), text);
                    let shown = if selected { fps } else { rate };
                    p.text(r.min + vec2(11., 30.), Align2::LEFT_TOP,
                        format!("{height}p  ·  {shown} fps"), egui::FontId::proportional(12.), MUTED);
                    p.text(r.min + vec2(11., 50.), Align2::LEFT_TOP,
                        format!("~{size:.1} GB / hour"), bold(12.), text);
                    if selected { draw(p, Icon::Check, r.right_top() + vec2(-16., 18.), MINT); }
                    if button.clicked() && (!selected || fps != rate) { self.send(json!({"cmd":"preset", "sharp":sharp,"saver":saver})); }
                }
            });
            group(ui, |ui| {
                row(ui, "Resolution", |ui| {
                    for (h, name) in [(720, "1280 × 720"), (1080, "1920 × 1080")] {
                        if choice(ui, height == h, name) { self.send(json!({"cmd":"resolution", "height":h})); }
                    }
                });
                row(ui, "Frame rate", |ui| {
                    for (rate, title) in [(30, "30 fps"), (60, "60 fps")] {
                        if choice(ui, fps == rate, title) { self.send(json!({"cmd":"fps", "value":rate})); }
                    }
                });
            });
        });
        ui.add_enabled_ui(editable, |ui| {
            group(ui, |ui| {
                row(ui, "Save recordings to", |ui| {
                    let folder = self.status["folder"].as_str().unwrap_or("Clips");
                    if ui.button("Change…").clicked() {
                        if let Some(path) = rfd::FileDialog::new().set_directory(folder).set_title("Recordings and replays").pick_folder() {
                            self.send(json!({"cmd":"folder", "path":path}));
                        }
                    } else { ui.add(egui::Label::new(folder).truncate()).on_hover_text(folder); }
                });
                self.option(ui, "audioOnly", "Audio only");
                if !video { help(ui, "Audio only saves a smaller AAC recording (~72 MB / h)."); }
            });
        });
        if editable && video {
            help(ui, if self.status["saver"] == true { "Space Saver: replay off. Use 30 fps for clearer text at this bitrate." }
                else { "Space Saver turns off instant replay to reduce idle CPU and memory use." });
        }
        else { help(ui, "Stop recording or cancel the countdown to change video settings."); }
        group(ui, |ui| {
            self.option(ui, "highlight", "Highlight cursor");
            self.option(ui, "zoom", "Auto-zoom on clicks");
        });
    }

    fn timing(&mut self, ui: &mut Ui) {
        group(ui, |ui| {
            ui.add_enabled_ui(!self.recording() && self.number("counting") == 0, |ui| {
                self.options(ui, "countdown", "Countdown", &[(0,"Off"), (3,"3 s"), (5,"5 s"), (10,"10 s")]);
            });
            self.options(ui, "duration", "Auto-stop", &[(0,"Off"), (1800,"30 min"), (3600,"1 hour"), (7200,"2 hours")]);
            row(ui, "Custom duration", |ui| {
                ui.add(egui::DragValue::new(&mut self.prefs.minutes).range(1..=1440).suffix(" min"));
                if ui.button("Apply").clicked() {
                    self.send(json!({"cmd":"option", "key":"duration", "value":self.prefs.minutes * 60}));
                }
                let seconds = self.number("duration");
                if seconds > 0 { help(ui, &format!("Stops after {} min", seconds / 60)); }
            });
        });
        group(ui, |ui| {
            ui.label(RichText::new("Schedule").font(bold(15.)));
            help(ui, "Local time • Keep T-Rex running and your computer awake.");
            for start in [true, false] {
                let (label, field, minutes) = if start { ("Start", &mut self.prefs.start, 5) } else { ("Stop", &mut self.prefs.stop, 65) };
                row(ui, label, |ui| {
                    ui.add(egui::TextEdit::singleline(field).desired_width(172.).char_limit(16).hint_text("YYYY-MM-DD HH:MM"));
                    if ui.small_button(format!("+{minutes} min")).on_hover_text("From now").clicked() { *field = clock_after(minutes); }
                });
            }
            let has_schedule = !self.text("scheduleStart").is_empty() || !self.text("scheduleStop").is_empty();
            ui.horizontal(|ui| {
                if ui.add_enabled(!self.prefs.start.is_empty() || !self.prefs.stop.is_empty(), egui::Button::new("Set schedule")).clicked() {
                    self.send(json!({"cmd":"schedule", "start":self.prefs.start.trim(), "stop":self.prefs.stop.trim()}));
                }
                if ui.add_enabled(has_schedule, egui::Button::new("Cancel schedule")).clicked() {
                    self.send(json!({"cmd":"schedule", "start":"", "stop":""}));
                    self.prefs.start.clear(); self.prefs.stop.clear();
                }
            });
            for (key, action) in [("scheduleStart", "Starts"), ("scheduleStop", "Stops")] {
                let value = self.text(key);
                if !value.is_empty() { ui.colored_label(MINT, format!("{action} {value}")); }
            }
        });
    }

    fn audio(&mut self, ui: &mut Ui) {
        for (mic, title, devices, key) in [(true, "Microphone", "mics", "micDevice"), (false, "System sound", "speakers", "systemDevice")] {
            group(ui, |ui| {
                let enabled = if mic { self.status["mute"] == false } else { self.status["system"] == true };
                row(ui, title, |ui| {
                    if switch(ui, enabled, title) {
                        self.send(json!({"cmd":if mic {"mute"} else {"system"}}));
                    }
                    let (rect, _) = ui.allocate_exact_size(vec2(242., 25.), egui::Sense::hover());
                    meter(ui.painter(), rect, if enabled { self.levels[usize::from(!mic)] } else { 0. });
                });
                let process_audio = !mic && self.status["processAudio"] == true;
                let mut choice = None;
                let entries = self.devices[devices].as_array().map_or(&[][..], |entries| entries.as_slice());
                let id = self.status[key].as_str().unwrap_or("default");
                let current = entries.iter().find(|d| d["id"] == id).and_then(|d| d["name"].as_str()).unwrap_or("Device unavailable");
                ui.add_enabled_ui(!process_audio, |ui| {
                    egui::ComboBox::from_id_salt(key).width(ui.available_width()).truncate()
                        .selected_text(if process_audio { "Application audio" } else { current })
                        .show_ui(ui, |ui| {
                            for device in entries {
                                if ui.selectable_label(device["id"] == id, device["name"].as_str().unwrap_or("")).clicked() {
                                    choice = Some(json!({"cmd":"device", "mic":mic, "id":device["id"]}));
                                }
                            }
                        });
                });
                if let Some(cmd) = choice { self.send(cmd); }
                if mic { self.speech_profile(ui); }
                if process_audio { help(ui, "Application audio bypasses the speaker device."); }
            });
        }
        help(ui, "Speak or play audio to check live levels. Refresh after connecting a device.");
    }

    fn speech_profile(&mut self, ui: &mut Ui) {
        row(ui, "Speech profile", |ui| {
            for name in ["Auto", "Built-in", "AirPods", "Original"] {
                let selected = self.status["micProfile"].as_str().unwrap_or("Auto") == name;
                if choice(ui, selected, name) {
                    self.send(json!({"cmd":"micProfile", "value":name}));
                }
            }
        });
        let effective = self.text("effectiveMicProfile");
        if self.status["micProfile"].as_str().unwrap_or("Auto") == "Auto" && !effective.is_empty() {
            help(ui, &format!("Auto selected {effective} for this mic."));
        } else {
            help(ui, "Auto matches the mic. Original skips speech processing.");
        }
        help(ui, "The AirPods mic can switch playback to lower-quality hands-free audio. For stereo playback, select the built-in mic and listen through AirPods.");
    }

    pub(super) fn blur_description(&self) -> &'static str {
        match self.text("blurStatus") {
            "loading" => "Loading background segmentation…",
            "person" => "Person detection active",
            "center" => "Center blur • Portrait fallback. Install x64 onnxruntime.dll v1.12+ beside core-daemon.exe for person detection.",
            _ => "Blur inactive • Enable the camera to use background blur.",
        }
    }

    fn camera(&mut self, ui: &mut Ui) {
        group(ui, |ui| {
            row(ui, "Webcam", |ui| {
                if switch(ui, self.status["camera"] == true, "Webcam") { self.send(json!({"cmd":"camera"})); }
            });
            self.option(ui, "blur", "Background blur");
            if self.status["blur"] == true { help(ui, self.blur_description()); }
        });
        group(ui, |ui| {
            ui.label("Webcam frame");
            ui.horizontal(|ui| {
                for name in ["Plain", "Nord", "Gruvbox", "Tokyo Night"] {
                    if choice(ui, self.text("frame") == name, name) { self.send(json!({"cmd":"frame", "name":name})); }
                }
            });
        });
    }

    fn replay(&mut self, ui: &mut Ui) {
        let active = self.status["replay"] == true;
        let seconds = self.number("seconds");
        group(ui, |ui| {
            ui.colored_label(if active { MINT } else { MUTED }, if active {
                format!("Buffering in the background • up to {seconds} seconds ready")
            } else { "Replay buffer inactive".to_owned() });
            // The daemon suspends the replay buffer while paused, so a
            // paused take has nothing replayable even if it was buffered.
            let saveable = active && seconds > 0 && self.status["paused"] != true && self.status["audioOnly"] != true;
            if ui.add_enabled(saveable, egui::Button::new(format!("Save replay    {}", self.shortcut("save")))).clicked() {
                self.send(json!({"cmd":"save"}));
            }
            if self.status["saver"] == true {
                help(ui, "Choose Class & meetings or Sharp demo under Recording to enable instant replay.");
            } else if self.status["paused"] == true {
                help(ui, "Resume recording to save a replay.");
            } else if self.status["audioOnly"] == true {
                help(ui, "Audio-only recordings have no replay buffer. Turn off Audio only to enable replay.");
            } else {
                help(ui, "Replays are saved to your recordings folder and appear in Library.");
            }
        });
    }

    fn shortcuts(&mut self, ui: &mut Ui) {
        help(ui, "Global shortcuts work even while the dock is hidden.");
        group(ui, |ui| {
            for (action, label, default) in SHORTCUTS {
                ui.horizontal(|ui| {
                    ui.add_sized([252., 28.], egui::Label::new(label).halign(egui::Align::Min));
                    let current = self.status["hotkeys"][action].as_u64().unwrap_or(default);
                    let mut key = current;
                    ui.label("Alt +");
                    egui::ComboBox::from_id_salt(action).selected_text(key_name(current)).show_ui(ui, |ui| {
                        for vk in (112..=123).chain(65..=90).chain(48..=57) {
                            ui.selectable_value(&mut key, vk, key_name(vk));
                        }
                    });
                    if ui.add_enabled(current != default, egui::Button::new("Reset")).clicked() { key = default; }
                    if key != current { self.send(json!({"cmd":"hotkey", "action":action, "key":key})); }
                });
            }
        });
        if !self.text("hotkeyError").is_empty() { ui.colored_label(GOLD, self.text("hotkeyError")); }
    }

    pub(super) fn auto_hide_switch(&mut self, ui: &mut Ui) {
        row(ui, "Hide when recording", |ui| {
            let hide = AUTO_HIDE.load(SeqCst);
            if switch(ui, hide, "Restore automatically on stop") {
                self.save_pref(HIDE_PREF, &AUTO_HIDE, !hide);
            }
            help(ui, &format!("{} to restore", self.shortcut("overlay")));
        });
    }

    fn advanced(&mut self, ui: &mut Ui) {
        group(ui, |ui| {
            self.auto_hide_switch(ui);
            row(ui, "Minimize button", |ui| {
                let hide = HIDE_TO_TRAY.load(SeqCst);
                for (tray, text) in [(false, "Minimize to taskbar"), (true, "Hide to tray")] {
                    if choice(ui, hide == tray, text) { self.save_pref(TRAY_PREF, &HIDE_TO_TRAY, tray); }
                }
            });
        });
        group(ui, |ui| {
            ui.label(RichText::new("Diagnostics").font(bold(16.)));
            if self.number("drops") > 0 { ui.colored_label(GOLD, "Performance issue detected • Some frames were delayed."); }
            else if self.status["fps"].is_number() { ui.colored_label(MINT, "No lagged frames reported"); }
            ui.label(format!("{:.1} fps   ·   {:.2} ms / frame   ·   {} lagged frames",
                self.status["fps"].as_f64().unwrap_or(0.), self.status["ms"].as_f64().unwrap_or(0.), self.number("drops")));
            help(ui, self.text("encoder"));
            if !self.text("recovery").is_empty() { ui.label(self.text("recovery")); }
        });
    }
}
