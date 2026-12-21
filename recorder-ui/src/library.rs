#[path = "library_media.rs"]
mod media;
#[path = "library_trim.rs"]
mod trim;

use eframe::egui::{self, vec2, Color32 as C, RichText as Text, Stroke, TextureHandle};
use std::{
    path::Path,
    process::Command,
    sync::mpsc::{channel, Receiver, TryRecvError},
    thread,
};

const MINT: C = C::from_rgb(155, 244, 205);
const MUTED: C = C::from_rgb(181, 194, 208);
const ALERT: C = C::from_rgb(255, 184, 159);

type Job<T> = Receiver<Result<T, String>>;

fn start_job<T, F>(ctx: &egui::Context, work: F) -> Job<T>
where
    T: Send + 'static,
    F: FnOnce() -> Result<T, String> + Send + 'static,
{
    let (sender, receiver) = channel();
    let ctx = ctx.clone();
    thread::spawn(move || {
        if sender.send(work()).is_ok() {
            ctx.request_repaint();
        }
    });
    receiver
}

fn poll<T>(job: &mut Option<Job<T>>) -> Option<Result<T, String>> {
    let value = match job.as_ref()?.try_recv() {
        Ok(result) => result,
        Err(TryRecvError::Empty) => return None,
        Err(TryRecvError::Disconnected) => Err("Media worker stopped unexpectedly".into()),
    };
    *job = None;
    Some(value)
}

pub(super) fn play_at(clip: &str, seconds: f64) -> Result<(), String> {
    media::play(clip, seconds, None)
}

fn action(label: &str, primary: bool) -> egui::Button<'static> {
    let text = Text::new(label).size(12.5).color(if primary { MINT } else { C::from_gray(233) });
    egui::Button::new(text)
        .corner_radius(8)
        .min_size(vec2(0., 26.))
        .fill(if primary { C::from_rgba_unmultiplied(92, 227, 169, 35) } else { C::from_white_alpha(12) })
        .stroke(Stroke::new(1., if primary { C::from_rgba_unmultiplied(115, 242, 183, 72) } else { C::from_white_alpha(26) }))
}

fn clock(seconds: f64, precise: bool) -> String {
    let tenths = if precise { (seconds * 10.).round() as u64 } else { seconds.round() as u64 * 10 };
    let s = tenths / 10;
    let mut value = format!("{:02}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60);
    if precise {
        value.push('.');
        value.push(char::from(b'0' + (tenths % 10) as u8));
    }
    value
}

fn message(ui: &mut egui::Ui, text: &str, color: C) {
    ui.add(egui::Label::new(Text::new(text).color(color).size(12.)).truncate()).on_hover_text(text);
}

struct Clip {
    path: String,
    info: Option<media::Info>,
    poster: Option<TextureHandle>,
    loading: Option<Job<(media::Info, Result<egui::ColorImage, String>)>>,
    error: Option<String>,
    name: Option<String>,
    editor: Option<trim::Editor>,
}

impl Clip {
    fn new(path: String) -> Self {
        Self { path, info: None, poster: None, loading: None, error: None, name: None, editor: None }
    }

    fn prepare(&mut self, ctx: &egui::Context, trim: bool) {
        if self.info.is_none() && self.error.is_none() && self.loading.is_none() {
            let path = self.path.clone();
            self.loading = Some(start_job(ctx, move || {
                let info = media::inspect(&path)?;
                let time = if info.video && info.duration >= 1. { (info.duration * 0.15).min(4.) } else { 0. };
                let image = media::picture(&path, info.video, time, false);
                Ok((info, image))
            }));
        }
        if let Some(result) = poll(&mut self.loading) {
            match result {
                Ok((info, image)) => {
                    self.info = Some(info);
                    match image {
                        Ok(image) => self.poster = Some(ctx.load_texture("recording", image, egui::TextureOptions::LINEAR)),
                        Err(error) => self.error = Some(error),
                    }
                }
                Err(error) => self.error = Some(error),
            }
        }
        if trim && self.editor.is_none() {
            if let Some(info) = &self.info {
                self.editor = Some(trim::Editor::new(ctx, &self.path, info));
            }
        }
    }

    fn thumbnail(&mut self, ui: &mut egui::Ui, width: f32) -> bool {
        let size = vec2(width, width * 9. / 16.);
        let (rect, response) = ui.allocate_exact_size(size, egui::Sense::click());
        let time = self.editor.as_ref().map(|e| e.head);
        let image = self.editor.as_mut().and_then(|e| e.image(ui.ctx(), &self.path)).or(self.poster.as_ref());
        ui.painter().rect_filled(rect, 10, C::from_black_alpha(105));
        if let Some(texture) = image {
            egui::Image::new((texture.id(), size)).corner_radius(10).paint_at(ui, rect);
        } else if self.loading.is_some() {
            ui.put(egui::Rect::from_center_size(rect.center(), vec2(20., 20.)), egui::Spinner::new());
        }
        let painter = ui.painter();
        if self.loading.is_none() && (time.is_none() || response.hovered()) {
            let c = rect.center();
            let accent = if response.hovered() { MINT } else { C::WHITE };
            painter.circle_filled(c, 17., C::from_black_alpha(155));
            painter.circle_stroke(c, 17., Stroke::new(1., C::from_white_alpha(110)));
            painter.add(egui::Shape::convex_polygon(
                vec![c + vec2(-4., -7.), c + vec2(7., 0.), c + vec2(-4., 7.)], accent, Stroke::NONE,
            ));
        }
        if let Some(info) = &self.info {
            let duration = clock(time.unwrap_or(info.duration), time.is_some() || info.duration < 1.);
            let galley = painter.layout_no_wrap(duration, egui::FontId::monospace(11.), C::WHITE);
            let at = rect.right_bottom() - galley.size() - vec2(8., 6.);
            painter.rect_filled(egui::Rect::from_min_size(at, galley.size()).expand2(vec2(4., 2.)), 4, C::from_black_alpha(186));
            painter.galley(at, galley, C::WHITE);
        }
        let hint = if time.is_some() { "Play from here" } else { "Play recording" };
        response.on_hover_cursor(egui::CursorIcon::PointingHand)
            .on_hover_text(self.error.as_deref().unwrap_or(hint)).clicked()
    }
}

#[derive(Default)]
pub(super) struct Library {
    clip: Option<Clip>,
    folder: String,
    files: Vec<media::Entry>,
    filtered: Vec<usize>,
    search: String,
    scan: Option<Job<Vec<media::Entry>>>,
    scan_error: Option<String>,
    stale: bool,
    trimming: bool,
    export: Option<Job<(String, String)>>,
    notice: Option<Result<String, String>>,
}

impl Library {
    pub(super) fn selected(&self) -> Option<&str> {
        self.clip.as_ref().map(|clip| clip.path.as_str())
    }

    pub(super) fn saved(&mut self, path: &str) {
        if path.is_empty() {
            return;
        }
        self.clip = Some(Clip::new(path.to_owned()));
        self.trimming = false;
        self.notice = None;
        self.search.clear();
        self.stale = true;
    }

    #[cfg(feature = "screenshots")]
    pub(super) fn preview_trim(&mut self) {
        self.trimming = self.clip.is_some();
    }

    fn filter(&mut self) {
        self.filtered.clear();
        let query = self.search.trim().to_lowercase();
        self.filtered.extend(self.files.iter().enumerate().filter_map(|(i, f)| f.key.contains(&query).then_some(i)));
    }

    fn refresh(&mut self, ctx: &egui::Context, folder: &str) {
        if self.folder != folder || self.stale {
            if self.folder != folder {
                self.files.clear();
                self.filtered.clear();
                self.folder = folder.to_owned();
            }
            self.scan_error = None;
            self.stale = false;
            let path = self.folder.clone();
            self.scan = Some(start_job(ctx, move || media::scan(&path)));
        }
        if let Some(result) = poll(&mut self.scan) {
            match result {
                Err(error) => self.scan_error = Some(error),
                Ok(files) => {
                    self.files = files;
                    self.filter();
                    let found = self.selected().is_some_and(|path| self.files.iter().any(|e| Path::new(&e.path) == Path::new(path)));
                    if !found {
                        self.clip = self.files.first().map(|entry| Clip::new(entry.path.clone()));
                        self.trimming = false;
                    }
                }
            }
        }
    }

    fn recordings(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            let input = egui::TextEdit::singleline(&mut self.search)
                .hint_text("Search recordings by name or format")
                .desired_width(ui.available_width() - 152.);
            if ui.add(input).changed() {
                self.filter();
            }
            ui.label(Text::new(format!("{} clips", self.filtered.len())).size(12.).color(MUTED));
            if ui.add_enabled(self.scan.is_none(), action("Refresh", false)).clicked() {
                self.stale = true;
            }
        });
        if let Some(error) = &self.scan_error {
            message(ui, error, ALERT);
        } else if self.filtered.is_empty() {
            let label = if self.scan.is_some() {
                "Looking for recordings…"
            } else if self.files.is_empty() {
                "Your recordings and instant replays will appear here."
            } else {
                "No matching recordings. Try another search."
            };
            message(ui, label, MUTED);
        }
        egui::ScrollArea::vertical().id_salt("recordings").max_height(137.)
            .show_rows(ui, 26., self.filtered.len(), |ui, range| {
                for row in range {
                    let file = &self.files[self.filtered[row]];
                    let selected = self.clip.as_ref().is_some_and(|clip| Path::new(&clip.path) == Path::new(&file.path));
                    let name = Path::new(&file.path).file_name().unwrap_or_default().to_string_lossy();
                    ui.horizontal(|ui| {
                        let button = egui::Button::new(Text::new(name.as_ref()).size(13.).color(if selected { MINT } else { C::from_gray(226) }))
                            .fill(if selected { C::from_rgba_unmultiplied(100, 235, 184, 28) } else { C::from_white_alpha(8) })
                            .stroke(Stroke::NONE).corner_radius(7).truncate();
                        let response = ui.add_sized([ui.available_width() - 86., 26.], button).on_hover_text(&file.path);
                        ui.label(Text::new(&file.size).size(12.).color(MUTED));
                        if response.clicked() && !selected {
                            self.clip = Some(Clip::new(file.path.clone()));
                            self.notice = None;
                        }
                        if response.double_clicked() {
                            self.notice = play_at(&file.path, 0.).err().map(Err);
                        }
                    });
                }
            });
    }

    fn card(&mut self, ui: &mut egui::Ui, compact: bool) -> bool {
        let Some(clip) = &mut self.clip else { return false };
        let trimming = self.trimming && !compact;
        clip.prepare(ui.ctx(), trimming);
        let mut expand = false;
        let mut play = false;
        let mut save_name = false;
        let mut cancel = false;
        let edit_id = ui.make_persistent_id("recording-name");
        let frame = egui::Frame::new().inner_margin(10).corner_radius(15)
            .fill(C::from_rgba_unmultiplied(23, 35, 45, 120))
            .stroke(Stroke::new(1., C::from_white_alpha(35)));
        frame.show(ui, |ui| {
            ui.spacing_mut().item_spacing = vec2(8., 5.);
            ui.horizontal_top(|ui| {
                let width = (ui.available_width() * 0.32).min(174.);
                play = clip.thumbnail(ui, width);
                ui.allocate_ui_with_layout(vec2(ui.available_width(), 0.), egui::Layout::top_down(egui::Align::Min), |ui| {
                    ui.spacing_mut().button_padding = vec2(7., 4.);
                    ui.spacing_mut().item_spacing = vec2(5., 4.);
                    ui.horizontal(|ui| {
                        if compact {
                            let (r, _) = ui.allocate_exact_size(vec2(16., 16.), egui::Sense::hover());
                            let c = r.center();
                            ui.painter().circle_filled(c, 8., MINT);
                            ui.painter().add(egui::Shape::line(
                                vec![c + vec2(-4., 0.), c + vec2(-1., 3.), c + vec2(4., -3.)],
                                Stroke::new(1.8, C::from_rgb(19, 58, 49)),
                            ));
                        }
                        let title = if compact { "Recording saved" } else if trimming { "Trim recording" } else { "Selected recording" };
                        ui.label(Text::new(title).size(12.5).color(MINT).strong());
                        if compact {
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                if ui.link("Library ›").clicked() {
                                    expand = true;
                                }
                            });
                        }
                    });
                    if let Some(name) = &mut clip.name {
                        ui.horizontal(|ui| {
                            let input = egui::TextEdit::singleline(name).id(edit_id).desired_width(ui.available_width() - 125.);
                            let response = ui.add(input);
                            save_name = ui.add(action("Save", true)).clicked() || (response.lost_focus() && ui.input(|i| i.key_pressed(egui::Key::Enter)));
                            cancel = ui.add(action("Cancel", false)).clicked() || ui.input(|i| i.key_pressed(egui::Key::Escape));
                        });
                    } else {
                        let stem = Path::new(&clip.path).file_stem().unwrap_or_default().to_string_lossy();
                        ui.add(egui::Label::new(Text::new(stem.as_ref()).size(16.).color(C::WHITE).strong()).truncate()).on_hover_text(&clip.path);
                    }
                    if let Some(info) = &clip.info {
                        message(ui, &info.description, MUTED);
                    } else if let Some(error) = &clip.error {
                        message(ui, error, ALERT);
                    } else {
                        message(ui, "Reading recording…", MUTED);
                    }
                    if trimming {
                        message(ui, "Drag the mint handles to trim. Click the strip to seek.", MUTED);
                    } else if clip.name.is_none() {
                        ui.horizontal(|ui| {
                            play |= ui.add(action("Play", true)).on_hover_text("Space pauses · A switches audio tracks").clicked();
                            if ui.add_enabled(clip.info.is_some(), action("Trim", false)).clicked() {
                                self.trimming = true;
                                self.notice = None;
                                expand = compact;
                            }
                            if ui.add(action("Copy", false)).on_hover_text("Copy the file for pasting into Explorer or chat").clicked() {
                                let path = clip.path.replace('/', "\\");
                                self.notice = Some(clipboard_win::Clipboard::new_attempts(5)
                                    .and_then(|_guard| clipboard_win::raw::set_file_list(&[&path]))
                                    .map(|_| "File copied".into()).map_err(|_| "Clipboard busy. Try again.".into()));
                            }
                            if ui.add_enabled(self.export.is_none() && clip.loading.is_none(), action("Rename", false)).clicked() {
                                clip.name = Some(Path::new(&clip.path).file_stem().unwrap_or_default().to_string_lossy().into_owned());
                                self.notice = None;
                                ui.memory_mut(|mem| mem.request_focus(edit_id));
                            }
                            if ui.add(action("Open folder", false)).clicked() {
                                let folder = Path::new(&clip.path).parent().unwrap_or_else(|| Path::new("."));
                                let folder = folder.to_string_lossy().replace('/', "\\");
                                self.notice = Command::new("explorer.exe").arg(folder).spawn().err().map(|e| Err(e.to_string()));
                            }
                        });
                    }
                });
            });
        });
        if play {
            let position = clip.editor.as_ref().map_or(0., |editor| editor.head);
            self.notice = play_at(&clip.path, position).err().map(Err);
        }
        if cancel {
            clip.name = None;
            self.notice = None;
        } else if save_name {
            if let Some(name) = &clip.name {
                match media::rename(&clip.path, name) {
                    Ok(new_path) => {
                        clip.path = new_path;
                        clip.name = None;
                        self.notice = Some(Ok("Recording renamed".into()));
                        self.search.clear();
                        self.stale = true;
                    }
                    Err(error) => self.notice = Some(Err(error)),
                }
            }
        }
        if trimming {
            if let Some(editor) = &mut clip.editor {
                match editor.show(ui, self.export.is_some()) {
                    Some(trim::Event::Back) => {
                        self.trimming = false;
                        clip.editor = None;
                        self.notice = None;
                    }
                    Some(trim::Event::Preview(start, length)) => {
                        self.notice = media::play(&clip.path, start, Some(length)).err().map(Err);
                    }
                    Some(trim::Event::Export(start, length)) => {
                        let source = clip.path.clone();
                        let video = clip.info.as_ref().is_some_and(|info| info.video);
                        self.notice = None;
                        self.export = Some(start_job(ui.ctx(), move || {
                            let copy = media::export(&source, video, start, length)?;
                            Ok((source, copy))
                        }));
                    }
                    None => {}
                }
            } else if ui.add(action("Back to library", false)).clicked() {
                self.trimming = false;
            }
        }
        expand
    }

    pub(super) fn show(&mut self, ui: &mut egui::Ui, folder: &str, compact: bool) -> bool {
        if let Some(result) = poll(&mut self.export) {
            match result {
                Ok((source, copy)) => {
                    if self.selected() == Some(source.as_str()) {
                        self.saved(&copy);
                    }
                    self.stale = true;
                    self.notice = Some(Ok(format!("Trim saved · {}", Path::new(&copy).file_name().unwrap_or_default().to_string_lossy())));
                }
                Err(error) => self.notice = Some(Err(error)),
            }
        }
        if !compact && !self.trimming {
            self.refresh(ui.ctx(), folder);
        }
        let expand = self.card(ui, compact);
        if let Some(notice) = &self.notice {
            match notice {
                Ok(text) => message(ui, text, MINT),
                Err(text) => message(ui, text, ALERT),
            }
        } else if self.export.is_some() {
            ui.horizontal(|ui| {
                ui.spinner();
                message(ui, "Exporting a copy. Keep T-Rex open until it finishes.", MUTED);
            });
        }
        if !compact && !self.trimming {
            self.recordings(ui);
        }
        expand
    }
}
