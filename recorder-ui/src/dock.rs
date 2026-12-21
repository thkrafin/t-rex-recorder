use super::{glass::*, native, preferences::Tab, Pane, Panel, HIDE_TO_TRAY};
use eframe::egui::{self, pos2, vec2, Align2, Color32 as Color, Rect, Sense, Stroke, StrokeKind, Ui};
use serde_json::json;
use std::sync::atomic::Ordering::SeqCst;

pub(super) const WIDTH: f32 = 650.;
pub(super) const COMPACT: f32 = 570.;
pub(super) const HEIGHT: f32 = 70.;

fn drag(ui: &mut Ui, width: f32) -> Rect {
    let (r, handle) = ui.allocate_exact_size(vec2(width, 44.), Sense::drag());
    let p = ui.painter();
    for x in [1., 6.] {
        for y in [-6., 0., 6.] { p.circle_filled(r.left_center() + vec2(x, y), 1.35, Color::from_white_alpha(107)); }
    }
    if handle.drag_started() { ui.ctx().send_viewport_cmd(egui::ViewportCommand::StartDrag); }
    handle.on_hover_cursor(egui::CursorIcon::Grab).on_hover_text("Drag T-Rex Recorder");
    r
}

impl Panel {
    fn source(&mut self, ui: &mut Ui) {
        let open = self.pane == Pane::Sources;
        let (r, b) = hit(ui, 138., 44., if open { ACTIVE } else { Color::from_white_alpha(11) });
        let name = self.status["source"].as_str().filter(|s| !s.is_empty()).unwrap_or("Source");
        let audio = self.status["audioOnly"] == true;
        let icon = if audio { Icon::Sound } else if self.status["window"] == true { Icon::Window } else { Icon::Screen };
        {
            let p = ui.painter();
            draw(p, icon, r.left_center() + vec2(18., 0.), TEXT);
            draw(p, if open { Icon::Up } else { Icon::Down }, r.right_center() - vec2(14., 0.), MUTED);
        }
        let area = Rect::from_min_max(r.min + vec2(35., 2.), r.max - vec2(25., 1.));
        let mut label = ui.new_child(egui::UiBuilder::new().max_rect(area).layout(egui::Layout::top_down(egui::Align::Min)));
        label.set_clip_rect(area.intersect(ui.clip_rect()));
        label.add(egui::Label::new(egui::RichText::new(if audio { "Audio only" } else { name }).font(bold(14.))).truncate().selectable(false));
        let sub = if self.status["replay"] == true { "Replay on" } else { "Replay off" };
        ui.painter().text(area.left_bottom() - vec2(0., 3.), Align2::LEFT_BOTTOM, sub, egui::FontId::proportional(11.5),
            if self.status["replay"] == true { MINT } else { MUTED });
        if b.on_hover_text(format!("{name}\nChoose display, window or region")).clicked() {
            if open { self.pane = Pane::Closed; } else {
                self.pane = Pane::Sources;
                self.send(json!({"cmd":"list"}));
            }
        }
    }

    fn device(&mut self, ui: &mut Ui, icon: Icon, compact: bool) {
        let (name, cmd, on, level) = match icon {
            Icon::Mic => ("Microphone", "mute", self.status["mute"] == false, Some(self.levels[0])),
            Icon::Sound => ("System audio", "system", self.status["system"] == true, Some(self.levels[1])),
            _ => ("Camera", "camera", self.status["camera"] == true, None),
        };
        let w = if compact { 50. } else if level.is_some() { 62. } else { 42. };
        let (r, b) = hit(ui, w, if compact { 38. } else { 44. }, if on { ACTIVE } else { Color::from_white_alpha(9) });
        let p = ui.painter();
        let c = if level.is_some() { r.left_center() + vec2(if compact { 15. } else { 19. }, 0.) } else { r.center() };
        draw(p, icon, c, if on { MINT } else { MUTED });
        if let Some(value) = level {
            let count = if compact { 16. } else { 24. };
            meter(p, Rect::from_center_size(c + vec2(14. + count * 0.5, 0.), vec2(count, 25.)), if on { value } else { 0. });
        }
        if !on {
            let slash = [c - vec2(10., 10.), c + vec2(10., 10.)];
            p.line_segment(slash, Stroke::new(4.5, Color::from_rgb(41, 46, 57)));
            p.line_segment(slash, Stroke::new(1.9, MUTED));
        }
        let mut tip = format!("{name} {}", if on { "on" } else { "off" });
        if matches!(icon, Icon::Mic) { tip.push_str(&format!("  ·  {}", self.shortcut("muteKey"))); }
        if matches!(icon, Icon::Video) && self.status["blur"] == true {
            tip.push('\n'); tip.push_str(self.blur_description());
        }
        if b.on_hover_text(tip).clicked() { self.send(json!({"cmd":cmd})); }
    }

    fn record_button(&mut self, ui: &mut Ui) {
        let recording = self.recording();
        let counting = self.number("counting");
        let (r, b) = hit(ui, if recording { 88. } else { 120. }, 44., Color::TRANSPARENT);
        let p = ui.painter();
        let fill = if b.is_pointer_button_down_on() { Color::from_rgb(185, 46, 61) }
            else if b.hovered() { Color::from_rgb(245, 78, 94) } else { Color::from_rgb(222, 54, 70) };
        p.rect_filled(r.expand(2.), 23, Color::from_rgba_unmultiplied(255, 80, 91, 30));
        p.rect_filled(r, 22, fill);
        p.rect_stroke(r, 22, Stroke::new(1., Color::from_white_alpha(67)), StrokeKind::Inside);
        let shortcut = self.shortcut("toggle");
        let label = if recording { "Stop".to_owned() } else if counting > 0 { format!("Cancel  {counting}") } else { "Record".to_owned() };
        let icon = if recording || counting > 0 { Icon::Stop } else { Icon::Record };
        let offset = if recording { 21. } else { 25. };
        draw(p, icon, r.left_center() + vec2(offset, 0.), Color::WHITE);
        p.text(r.left_center() + vec2(offset + 15., 0.), Align2::LEFT_CENTER, &label, bold(16.), Color::WHITE);
        if b.on_hover_text(format!("{label}  ·  {shortcut}")).clicked() { self.send(json!({"cmd":"toggle"})); }
    }

    fn live(&mut self, ui: &mut Ui) {
        let paused = self.status["paused"] == true;
        let time = self.number("elapsed");
        let r = drag(ui, 116.);
        let dot = r.left_center() + vec2(20., 0.);
        let color = if paused { GOLD } else { RED };
        let p = ui.painter();
        p.circle_filled(dot, 9., color.gamma_multiply(0.16));
        p.circle_filled(dot, 4.5, color);
        p.text(r.right_center(), Align2::RIGHT_CENTER,
            format!("{:02}:{:02}:{:02}", time / 3600, time / 60 % 60, time % 60),
            egui::FontId::monospace(16.), if paused { GOLD } else { TEXT });
        self.device(ui, Icon::Mic, true);
        self.device(ui, Icon::Sound, true);
        let (icon, action) = if paused { (Icon::Resume, "Resume") } else { (Icon::Pause, "Pause") };
        if icon_button(ui, 34., icon, paused, format!("{action}  ·  {}", self.shortcut("pause"))) {
            self.send(json!({"cmd":"pause"}));
        }
        let marks = self.number("marks");
        if icon_button(ui, 34., Icon::Bookmark, false, format!("Bookmark  ·  {}\n{marks} markers", self.shortcut("bookmark"))) {
            self.send(json!({"cmd":"bookmark", "text":""}));
        }
        if marks > 0 {
            ui.painter().text(ui.cursor().left_center() - vec2(10., 14.), Align2::RIGHT_CENTER, marks.to_string(), bold(10.), MINT);
        }
        if icon_button(ui, 34., Icon::Note, self.pane == Pane::Note, "Quick note") {
            self.pane = if self.pane == Pane::Note { Pane::Closed } else { Pane::Note };
            self.focus_note = self.pane == Pane::Note;
        }
    }

    pub(super) fn dock(&mut self, ui: &mut Ui) {
        ui.spacing_mut().item_spacing.x = 6.;
        let live = self.recording();
        if live { self.live(ui); } else {
            let r = drag(ui, 50.);
            ui.painter().image(self.logo.id(), Rect::from_center_size(r.center() + vec2(6., 0.), vec2(44., 44.)),
                Rect::from_min_max(pos2(0., 0.), pos2(1., 1.)), Color::WHITE);
            self.source(ui);
            self.device(ui, Icon::Mic, false);
            self.device(ui, Icon::Sound, false);
            self.device(ui, Icon::Video, false);
        }
        self.record_button(ui);
        let prefs = self.pane == Pane::Preferences;
        if icon_button(ui, if live { 34. } else { 40. }, Icon::More, prefs, "Settings, recordings and lectures") {
            if prefs { self.pane = Pane::Closed; } else { self.select_tab(self.prefs.tab); }
        }
        let tray = HIDE_TO_TRAY.load(SeqCst);
        let (icon, label) = if tray { (Icon::Tray, "Hide to tray") } else { (Icon::Minus, "Minimize to taskbar") };
        if icon_button(ui, if live { 30. } else { 34. }, icon, false, format!("{label}  ·  {} to restore", self.shortcut("overlay"))) {
            native::minimize(tray);
        }
        let open = self.pane == Pane::Window;
        if icon_button(ui, if live { 22. } else { 30. }, if open { Icon::Up } else { Icon::Down }, open, "Minimize, hide or quit") {
            self.pane = if open { Pane::Closed } else { Pane::Window };
        }
    }

    pub(super) fn window_menu(&mut self, ui: &mut Ui) {
        ui.horizontal(|ui| {
            if item(ui, Icon::Minus, "Minimize to taskbar", false, 197.).clicked() {
                self.pane = Pane::Closed;
                native::minimize(false);
            }
            if item(ui, Icon::Tray, "Hide to tray", false, 156.).clicked() {
                self.pane = Pane::Closed;
                native::minimize(true);
            }
            if item(ui, Icon::Power, "Quit", false, 99.).clicked() { self.send(json!({"cmd":"quit"})); }
        });
        self.auto_hide_switch(ui);
    }

    pub(super) fn note_editor(&mut self, ui: &mut Ui) {
        ui.horizontal(|ui| {
            let edit = ui.add(egui::TextEdit::singleline(&mut self.note).desired_width(375.).char_limit(240).hint_text("Add a note at the current time…"));
            if std::mem::take(&mut self.focus_note) { edit.request_focus(); }
            let enter = edit.lost_focus() && ui.input(|i| i.key_pressed(egui::Key::Enter));
            let valid = !self.note.trim().is_empty();
            if ui.add_enabled(valid, egui::Button::new("Add note")).clicked() || (valid && enter) {
                self.send(json!({"cmd":"bookmark", "text":self.note.trim()}));
                self.note.clear();
                self.pane = Pane::Closed;
            }
            if icon_button(ui, 30., Icon::Close, false, "Close") { self.pane = Pane::Closed; }
        });
    }

    pub(super) fn saved(&mut self, ui: &mut Ui) {
        ui.horizontal(|ui| {
            if item(ui, Icon::Folder, "Library", false, 115.).clicked() { self.select_tab(Tab::Library); }
            if item(ui, Icon::Lecture, "Lecture notes", false, 151.).clicked() { self.select_tab(Tab::Lectures); }
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if icon_button(ui, 32., Icon::Close, false, "Dismiss") { self.pane = Pane::Closed; }
            });
        });
        egui::ScrollArea::vertical().show(ui, |ui| {
            if self.library.show(ui, self.status["folder"].as_str().unwrap_or("Clips"), true) {
                self.select_tab(Tab::Library);
            }
        });
    }
}
