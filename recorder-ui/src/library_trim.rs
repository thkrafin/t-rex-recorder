use super::{action, clock, media, poll, start_job, Job, MINT, MUTED};
use eframe::egui::{self, pos2, vec2, Color32 as C, Rect, Stroke, TextureHandle};
use std::{
    sync::mpsc::{channel, Receiver},
    thread,
    time::{Duration, Instant},
};

const TILES: usize = 8;
const SETTLE: Duration = Duration::from_millis(120);

#[derive(Clone, Copy)]
enum Grip {
    In,
    Out,
    Playhead,
}

pub(super) struct Editor {
    duration: f64,
    video: bool,
    start: f64,
    end: f64,
    pub head: f64,
    drag: Option<(Grip, f32)>,
    tiles: [Option<TextureHandle>; TILES],
    incoming: Receiver<(usize, egui::ColorImage)>,
    decoding: Option<Job<egui::ColorImage>>,
    requested: Option<f64>,
    changed: Instant,
    still: Option<TextureHandle>,
}

pub(super) enum Event {
    Back,
    Preview(f64, f64),
    Export(f64, f64),
}

impl Editor {
    pub fn new(ctx: &egui::Context, path: &str, info: &media::Info) -> Self {
        let (duration, video) = (info.duration, info.video);
        let (sender, incoming) = channel();
        let ctx = ctx.clone();
        let source = path.to_owned();
        // Seek independently, rather than decoding every frame of a long lecture.
        thread::spawn(move || {
            for i in 0..TILES {
                let at = i as f64 * duration / TILES as f64;
                if let Ok(image) = media::picture(&source, video, at, true) {
                    if sender.send((i, image)).is_err() {
                        break;
                    }
                    ctx.request_repaint();
                }
            }
        });
        Self {
            duration,
            video,
            start: 0.,
            end: duration,
            head: 0.,
            drag: None,
            tiles: Default::default(),
            incoming,
            decoding: None,
            requested: None,
            changed: Instant::now(),
            still: None,
        }
    }

    pub fn image(&mut self, ctx: &egui::Context, path: &str) -> Option<&TextureHandle> {
        while let Ok((i, image)) = self.incoming.try_recv() {
            self.tiles[i] = Some(ctx.load_texture("timeline", image, egui::TextureOptions::LINEAR));
        }
        if let Some(Ok(image)) = poll(&mut self.decoding) {
            if self.requested == Some(self.head) {
                self.still = Some(ctx.load_texture("scrub", image, egui::TextureOptions::LINEAR));
            }
        }
        // Only one full-size seek in flight, and none while the pointer is moving quickly.
        if self.decoding.is_none() && self.requested != Some(self.head) {
            let wait = SETTLE.saturating_sub(self.changed.elapsed());
            if wait.is_zero() {
                let path = path.to_owned();
                let at = self.head.min((self.duration - 0.1).max(0.));
                let video = self.video;
                self.requested = Some(self.head);
                self.decoding = Some(start_job(ctx, move || media::picture(&path, video, at, false)));
            } else {
                ctx.request_repaint_after(wait);
            }
        }
        let index = (self.head / self.duration * TILES as f64) as usize;
        self.still.as_ref().or(self.tiles[index.min(TILES - 1)].as_ref())
    }

    fn seek(&mut self, grip: Grip, seconds: f64) {
        let min = 0.05_f64.min(self.duration);
        let head = match grip {
            Grip::In => {
                self.start = seconds.clamp(0., (self.end - min).max(0.));
                self.start
            }
            Grip::Out => {
                self.end = seconds.clamp((self.start + min).min(self.duration), self.duration);
                self.end
            }
            Grip::Playhead => seconds.clamp(0., self.duration),
        };
        if self.head != head {
            self.head = head;
            self.changed = Instant::now();
            self.still = None;
        }
    }

    fn timeline(&mut self, ui: &mut egui::Ui) {
        let (area, response) = ui.allocate_exact_size(vec2(ui.available_width(), 52.), egui::Sense::click_and_drag());
        let strip = area.shrink2(vec2(9., 5.));
        let duration = self.duration;
        let x = |s: f64| strip.left() + (s / duration) as f32 * strip.width();
        let grip_at = |point: egui::Pos2| {
            let left = point.x - x(self.start);
            let right = point.x - x(self.end);
            if left.abs().min(right.abs()) > 10. {
                (Grip::Playhead, 0.)
            } else if left.abs() <= right.abs() {
                (Grip::In, left)
            } else {
                (Grip::Out, right)
            }
        };
        if response.hovered() {
            if let Some(pos) = response.hover_pos() {
                ui.ctx().set_cursor_icon(match grip_at(pos).0 {
                    Grip::Playhead => egui::CursorIcon::PointingHand,
                    _ => egui::CursorIcon::ResizeHorizontal,
                });
            }
        }
        if response.drag_started() {
            self.drag = ui.input(|i| i.pointer.press_origin()).map(grip_at);
            response.request_focus();
        }
        if let Some(pos) = response.interact_pointer_pos() {
            if response.clicked() {
                response.request_focus();
                self.seek(Grip::Playhead, ((pos.x - strip.left()) / strip.width()) as f64 * duration);
            } else if let Some((grip, offset)) = self.drag {
                self.seek(grip, ((pos.x - offset - strip.left()) / strip.width()) as f64 * duration);
            }
        }
        if response.drag_stopped() || !ui.input(|i| i.pointer.primary_down()) {
            self.drag = None;
        }

        let painter = ui.painter();
        painter.rect_filled(strip, 6, C::from_black_alpha(90));
        for (i, tile) in self.tiles.iter().enumerate() {
            let width = strip.width() / TILES as f32;
            let rect = Rect::from_min_size(strip.min + vec2(i as f32 * width, 0.), vec2(width, strip.height()));
            if let Some(texture) = tile {
                painter.image(texture.id(), rect, Rect::from_min_max(pos2(0., 0.), pos2(1., 1.)), C::WHITE);
            }
            if i > 0 {
                painter.vline(rect.left(), rect.y_range(), Stroke::new(1., C::from_black_alpha(130)));
            }
        }
        let (left, right, head) = (x(self.start), x(self.end), x(self.head));
        for (a, b) in [(strip.left(), left), (right, strip.right())] {
            painter.rect_filled(Rect::from_x_y_ranges(a..=b, strip.y_range()), 0, C::from_black_alpha(175));
        }
        for y in [strip.top(), strip.bottom()] {
            painter.hline(left..=right, y, Stroke::new(2., MINT));
        }
        for handle in [left, right] {
            let grip = Rect::from_center_size(pos2(handle, strip.center().y), vec2(12., strip.height() + 4.));
            painter.rect_filled(grip, 5, MINT);
            painter.vline(handle, grip.top() + 12.0..=grip.bottom() - 12.0, Stroke::new(2., C::from_rgb(30, 68, 59)));
        }
        painter.vline(head, strip.y_range(), Stroke::new(1.5, C::WHITE));
        painter.circle_filled(pos2(head, strip.top()), 4., C::WHITE);
    }

    pub fn show(&mut self, ui: &mut egui::Ui, busy: bool) -> Option<Event> {
        self.timeline(ui);
        let mut event = None;
        ui.horizontal(|ui| {
            for (label, grip, time) in [("In", Grip::In, self.start), ("Out", Grip::Out, self.end)] {
                ui.label(egui::RichText::new(label).color(MUTED));
                let mut seconds = time;
                let fine = egui::DragValue::new(&mut seconds)
                    .speed(0.1)
                    .range(0.0..=self.duration)
                    .custom_formatter(|value, _| clock(value, true))
                    .custom_parser(|text| text.split(':').try_fold(0., |s, p| Some(s * 60. + p.parse::<f64>().ok()?)));
                if ui.add(fine).on_hover_text("Drag for fine adjustments or type a time").changed() && seconds.is_finite() {
                    self.seek(grip, seconds);
                }
            }
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if ui.add(action("Reset", false)).clicked() {
                    self.end = self.duration;
                    self.seek(Grip::In, 0.);
                }
                ui.label(egui::RichText::new(format!("{} selected", clock(self.end - self.start, true))).color(MINT));
            });
        });
        ui.horizontal(|ui| {
            if ui.add(action("Back to library", false)).clicked() {
                event = Some(Event::Back);
            }
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let length = self.end - self.start;
                if ui.add_enabled(!busy, action("Export copy", true))
                    .on_hover_text("Save a new file beside the original, keeping separate audio tracks")
                    .clicked()
                {
                    event = Some(Event::Export(self.start, length));
                }
                if ui.add(action("Preview cut", false)).clicked() {
                    event = Some(Event::Preview(self.start, length));
                }
            });
        });
        event
    }
}
