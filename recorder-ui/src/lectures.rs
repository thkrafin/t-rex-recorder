use eframe::egui::{self, Button, Color32 as C, Label, RichText as Text, Ui};
use serde_json::Value;
use std::{fs, io, path::Path};

#[path = "lecture_transcription.rs"]
mod transcription;

const MINT: C = C::from_rgb(119, 235, 201);
const GOLD: C = C::from_rgb(249, 206, 124);
const PAGE: usize = 5;

struct Moment {
    millis: u64,
    note: bool,
    text: String,
    searchable: String,
}

impl Moment {
    fn new(millis: u64, text: String, note: bool) -> Self {
        Self { millis, note, searchable: text.to_lowercase(), text }
    }

    fn show(&self, ui: &mut Ui) -> bool {
        let t = self.millis / 1000;
        let time = format!("{:02}:{:02}:{:02}", t / 3600, t / 60 % 60, t % 60);
        let ink = if self.note { GOLD } else { MINT };
        let hint = "Play from here · Press A in the player to switch audio tracks";
        ui.horizontal(|ui| {
            let play = ui.add(
                Button::new(Text::new(time).monospace().size(12.0).color(ink))
                    .corner_radius(8)
                    .min_size(egui::vec2(78.0, 25.0))
                    .fill(ink.gamma_multiply(0.11))
                    .stroke(egui::Stroke::new(1.0, ink.gamma_multiply(0.22))),
            );
            if self.note {
                let (r, _) = ui.allocate_exact_size(egui::vec2(10.0, 14.0), egui::Sense::hover());
                ui.painter().add(egui::Shape::closed_line(
                    vec![r.left_top(), r.right_top(), r.right_bottom(), r.center() + egui::vec2(0.0, 3.0), r.left_bottom()],
                    egui::Stroke::new(1.4, GOLD),
                ));
            }
            let text = ui.add(Label::new(self.text.as_str()).wrap().sense(egui::Sense::click()))
                .on_hover_cursor(egui::CursorIcon::PointingHand);
            play.on_hover_text(hint).clicked() || text.on_hover_text(hint).clicked()
        })
        .inner
    }
}

fn timestamp(input: &str) -> Option<u64> {
    let (hours, rest) = input.split_once(':')?;
    let (minutes, rest) = rest.split_once(':')?;
    let (seconds, fraction) = rest.split_once([',', '.'])?;
    let h = hours.parse::<u32>().ok()? as u64;
    let m = minutes.parse::<u64>().ok()?;
    let s = seconds.parse::<u64>().ok()?;
    if m >= 60 || s >= 60 || fraction.len() != 3 {
        return None;
    }
    Some(((h * 60 + m) * 60 + s) * 1000 + fraction.parse::<u64>().ok()?)
}

fn srt(input: &str) -> impl Iterator<Item = Moment> + '_ {
    let mut lines = input.trim_start_matches('\u{feff}').lines();
    std::iter::from_fn(move || loop {
        let (start, end) = lines.find_map(|line| {
            let (a, b) = line.split_once("-->")?;
            Some((timestamp(a.trim())?, timestamp(b.split_whitespace().next()?)?))
        })?;
        let mut text = String::new();
        for line in lines.by_ref().map(str::trim).take_while(|s| !s.is_empty()) {
            if !text.is_empty() {
                text.push(' ');
            }
            text.push_str(line);
        }
        if end >= start && !text.is_empty() {
            return Some(Moment::new(start, text, false));
        }
    })
}

fn notes(input: &str) -> Result<Vec<Moment>, String> {
    let rows: Vec<Value> = serde_json::from_str(input.trim_start_matches('\u{feff}'))
        .map_err(|e| format!("Cannot read bookmarks: {e}"))?;
    rows.iter().map(|row| {
        let millis = row["seconds"].as_u64().and_then(|s| s.checked_mul(1000))
            .ok_or("Invalid bookmark time")?;
        let text = row["text"].as_str().unwrap_or_default().trim();
        let text = if text.is_empty() { "Bookmark" } else { text };
        Ok(Moment::new(millis, text.into(), true))
    }).collect()
}

fn filename(path: &str) -> &str {
    Path::new(path).file_name().and_then(|s| s.to_str()).unwrap_or(path)
}

#[derive(Default)]
pub(super) struct Lectures {
    clip: String,
    moments: Vec<Moment>,
    query: String,
    notes_only: bool,
    results: Vec<usize>,
    offset: usize,
    transcript_cues: Option<usize>,
    warnings: Vec<String>,
    error: Option<String>,
    installed: Option<bool>,
    job: Option<transcription::Job>,
}

impl Lectures {
    fn load(&mut self) {
        self.moments.clear();
        self.warnings.clear();
        self.transcript_cues = None;
        if !self.clip.is_empty() {
            match fs::read_to_string(format!("{}.trex.json", self.clip)) {
                Ok(raw) => match notes(&raw) {
                    Ok(rows) => self.moments = rows,
                    Err(e) => self.warnings.push(e),
                },
                Err(e) if e.kind() == io::ErrorKind::NotFound => (),
                Err(e) => self.warnings.push(format!("Cannot open bookmarks: {e}")),
            }
            match fs::read_to_string(format!("{}.srt", self.clip)) {
                Ok(raw) => {
                    let before = self.moments.len();
                    self.moments.extend(srt(&raw));
                    self.transcript_cues = Some(self.moments.len() - before);
                    if before == self.moments.len() {
                        self.warnings.push("No readable cues. Fix or remove the .srt file and reload.".into());
                    }
                }
                Err(e) if e.kind() == io::ErrorKind::NotFound => (),
                Err(e) => {
                    self.transcript_cues = Some(0);
                    self.warnings.push(format!("Cannot open transcript: {e}"));
                }
            }
            self.moments.sort_by_key(|m| m.millis);
        }
        self.filter();
    }

    fn filter(&mut self) {
        let query = self.query.trim().to_lowercase();
        self.offset = 0;
        self.results.clear();
        self.results.extend(self.moments.iter().enumerate().filter_map(|(i, m)| {
            ((!self.notes_only || m.note) && m.searchable.contains(&query)).then_some(i)
        }));
    }

    fn controls(&mut self, ui: &mut Ui) {
        if let Some(job) = &mut self.job {
            ui.horizontal(|ui| {
                ui.spinner();
                ui.label(&job.status);
                if let Some(path) = job.target.clone() {
                    if ui.button("Cancel").clicked() {
                        job.cancel();
                    }
                    if path.as_ref() != self.clip.as_str() {
                        ui.add(Label::new(filename(&path)).truncate());
                    }
                }
            });
            return;
        }
        if let Some(cues) = self.transcript_cues {
            if cues == 0 {
                return;
            }
            ui.horizontal(|ui| {
                ui.label(Text::new(format!("SRT · {cues} cues")).color(MINT));
                if ui.button("Copy transcript").clicked() {
                    let mut text = String::new();
                    for moment in self.moments.iter().filter(|m| !m.note) {
                        text.push_str(&moment.text);
                        text.push('\n');
                    }
                    ui.ctx().copy_text(text);
                }
            });
            return;
        }
        let installed = *self.installed.get_or_insert_with(transcription::installed);
        ui.horizontal_wrapped(|ui| {
            if installed {
                if ui.add_enabled(!self.clip.is_empty(), Button::new(Text::new("Transcribe").color(MINT)))
                    .on_hover_text("Detect the spoken language and save an SRT beside the recording")
                    .clicked()
                {
                    self.error = None;
                    self.job = Some(transcription::Job::start(Some(&self.clip), ui.ctx().clone()));
                }
                ui.small("Multilingual · Runs offline on this PC");
            }
            if !installed || self.error.is_some() {
                let label = if installed { "Reinstall · 152 MB" } else { "Install Whisper · 152 MB" };
                if ui.button(Text::new(label).color(MINT))
                    .on_hover_text("Download whisper.cpp and the multilingual Base model from GitHub and Hugging Face")
                    .clicked()
                {
                    self.error = None;
                    self.job = Some(transcription::Job::start(None, ui.ctx().clone()));
                }
                if !installed {
                    ui.small("Offline transcription · No audio uploads");
                }
            }
        });
    }

    pub(super) fn show(&mut self, ui: &mut Ui, clip: Option<&str>) {
        let clip = clip.unwrap_or_default();
        if self.clip != clip {
            self.clip.clear();
            self.clip.push_str(clip);
            self.query.clear();
            self.notes_only = false;
            self.error = None;
            self.load();
        }
        if let Some(result) = self.job.as_mut().and_then(transcription::Job::poll) {
            let target = self.job.take().unwrap().target;
            match result {
                Ok(()) if target.is_none() => self.installed = Some(true),
                Ok(()) if target.as_deref() == Some(clip) => self.load(),
                Ok(()) => (),
                Err(e) => {
                    self.installed = None;
                    self.error = Some(match target {
                        Some(path) => format!("{} · {e}", filename(&path)),
                        None => e,
                    });
                }
            }
        }
        ui.spacing_mut().item_spacing = egui::vec2(8.0, 6.0);
        egui::Frame::new()
            .corner_radius(14)
            .inner_margin(11)
            .fill(C::from_white_alpha(9))
            .stroke(egui::Stroke::new(1.0, C::from_white_alpha(24)))
            .show(ui, |ui| {
                ui.set_width(ui.available_width());
                if clip.is_empty() {
                    ui.label("Choose a recording in Library to review its timeline.");
                } else {
                    ui.horizontal(|ui| {
                        if ui.small_button("Reload").on_hover_text("Read bookmarks and subtitles again").clicked() {
                            self.error = None;
                            self.installed = None;
                            self.load();
                        }
                        ui.add(Label::new(Text::new(filename(clip)).strong().size(15.0)).truncate())
                            .on_hover_text(clip);
                    });
                }
                self.controls(ui);
            });
        for warning in self.warnings.iter().chain(&self.error) {
            ui.colored_label(GOLD, warning);
        }
        if clip.is_empty() {
            return;
        }
        if self.moments.is_empty() {
            ui.add_space(8.0);
            ui.strong("No moments yet");
            ui.weak("Mark a moment or add a note while recording, or transcribe this file to search the spoken words.");
            return;
        }
        ui.horizontal(|ui| {
            let search = ui.add(egui::TextEdit::singleline(&mut self.query)
                .hint_text("Search speech, notes and bookmarks")
                .desired_width((ui.available_width() - 190.0).max(130.0)));
            let toggle = ui.toggle_value(&mut self.notes_only, "Notes & marks");
            let clear = ui.add_enabled(!self.query.is_empty(), Button::new("Clear"));
            if clear.clicked() {
                self.query.clear();
            }
            if search.changed() || toggle.clicked() || clear.clicked() {
                self.filter();
            }
        });
        let count = self.results.len();
        if count == 0 {
            ui.weak("No matches. Try another word or change the filter.");
            return;
        }
        ui.horizontal(|ui| {
            if count > PAGE {
                if ui.add_enabled(self.offset > 0, Button::new("Previous").small()).clicked() {
                    self.offset -= PAGE;
                }
                let mut page = self.offset / PAGE + 1;
                if ui.add(egui::Slider::new(&mut page, 1..=count.div_ceil(PAGE)).show_value(false))
                    .on_hover_text("Scrub through results")
                    .changed()
                {
                    self.offset = (page - 1) * PAGE;
                }
                if ui.add_enabled(self.offset + PAGE < count, Button::new("Next").small()).clicked() {
                    self.offset += PAGE;
                }
                ui.small(format!("{}–{} of {count}", self.offset + 1, (self.offset + PAGE).min(count)));
            }
            ui.weak("Click a time to play");
        });
        for &i in &self.results[self.offset..(self.offset + PAGE).min(count)] {
            let moment = &self.moments[i];
            if moment.show(ui) {
                self.error = super::library::play_at(clip, moment.millis as f64 / 1000.0).err();
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn multiline_subtitles_preserve_fractional_seek_times() {
        let raw = "\u{feff}1\r\n01:02:03,450 --> 01:02:06,000\r\n first\r\n example\r\n\r\n2\r\n01:02:06,100 --> 01:02:07,000\r\nnext";
        let cues: Vec<_> = srt(raw).map(|m| (m.millis, m.text)).collect();
        assert_eq!(cues, [(3_723_450, "first example".into()), (3_726_100, "next".into())]);
    }

    #[test]
    fn notes_filter_keeps_the_correct_hit_when_speech_also_matches() {
        let mut view = Lectures::default();
        view.moments = notes(r#"[{"seconds":4,"text":""},{"seconds":9,"text":"Résumé"}]"#).unwrap();
        view.moments.push(Moment::new(12000, "résumé".into(), false));
        view.query = " RÉSUMÉ ".into();
        view.notes_only = true;
        view.filter();
        assert_eq!(view.results, [1]);
        assert_eq!(view.moments[view.results[0]].millis, 9000);
        view.query = "bookmark".into();
        view.filter();
        assert_eq!(view.results, [0]);
    }
}
