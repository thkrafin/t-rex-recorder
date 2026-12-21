use eframe::egui::{
    self, pos2, vec2, Align2, Color32 as C, FontId, Rect, Sense, Stroke, StrokeKind, TextureHandle,
};
use serde_json::{json, Value};
use std::{collections::HashMap, ffi::c_void, sync::atomic::Ordering};

const MINT: C = C::from_rgb(153, 241, 205);
const TEXT: C = C::from_rgb(235, 241, 248);
const MUTED: C = C::from_rgb(173, 188, 204);

// Previews stay on this machine, outside the scene and the JSON protocol.
// DWM composites the actual windows, including ones under other windows.
#[repr(C, packed)]
struct ThumbnailProperties {
    flags: u32,
    destination: [i32; 4],
    source: [i32; 4],
    opacity: u8,
    visible: i32,
    client_only: i32,
}

#[link(name = "dwmapi")]
extern "system" {
    fn DwmRegisterThumbnail(host: isize, window: isize, thumb: *mut isize) -> i32;
    fn DwmQueryThumbnailSourceSize(thumb: isize, size: *mut [i32; 2]) -> i32;
    fn DwmUpdateThumbnailProperties(thumb: isize, props: *const ThumbnailProperties) -> i32;
    fn DwmUnregisterThumbnail(thumb: isize) -> i32;
}

struct WindowPreview {
    handle: isize,
    size: egui::Vec2,
    last: Option<([i32; 4], [i32; 4])>,
    shown: bool,
}

impl Drop for WindowPreview {
    fn drop(&mut self) {
        unsafe { DwmUnregisterThumbnail(self.handle) };
    }
}

impl WindowPreview {
    fn new(window: isize) -> Option<Self> {
        let host = super::DOCK.load(Ordering::SeqCst);
        let mut handle = 0;
        if host == 0 || host == window || window == 0
            || unsafe { DwmRegisterThumbnail(host, window, &mut handle) } < 0
        {
            return None;
        }
        let mut size = [0; 2];
        let mut preview = Self {
            handle,
            size: egui::Vec2::ZERO,
            last: None,
            shown: false,
        };
        if unsafe { DwmQueryThumbnailSourceSize(handle, &mut size) } < 0
            || size[0] <= 0 || size[1] <= 0
        {
            return None;
        }
        preview.size = vec2(size[0] as f32, size[1] as f32);
        Some(preview)
    }

    fn show(&mut self, ui: &egui::Ui, frame: Rect) -> bool {
        // Native thumbnails don't inherit egui clipping. Clip both the source
        // and destination so a scrolling row never paints over the dock.
        let scale = (frame.width() / self.size.x).min(frame.height() / self.size.y);
        let full = Rect::from_center_size(frame.center(), self.size * scale);
        let clip = full.intersect(ui.clip_rect());
        if !clip.is_positive() {
            return false;
        }
        let px = ui.ctx().pixels_per_point();
        let edges = |r: Rect, origin: egui::Pos2, mul: f32| {
            let a = (r.min - origin) * mul;
            let b = (r.max - origin) * mul;
            [a.x, a.y, b.x, b.y].map(|x| x.round() as i32)
        };
        let dst = edges(clip, egui::Pos2::ZERO, px);
        let src = edges(clip, full.min, 1. / scale);
        if self.last != Some((dst, src)) {
            let props = ThumbnailProperties {
                flags: 1 | 2 | 4 | 8 | 16,
                destination: dst,
                source: src,
                opacity: 255,
                visible: 1,
                client_only: 0,
            };
            if unsafe { DwmUpdateThumbnailProperties(self.handle, &props) } < 0 {
                return false;
            }
            self.last = Some((dst, src));
        }
        self.shown = true;
        true
    }
}

#[repr(C)]
struct BitmapInfo {
    size: u32,
    width: i32,
    height: i32,
    planes: u16,
    depth: u16,
    fields_and_color: [u32; 7],
}

#[link(name = "user32")]
extern "system" {
    fn GetDC(hwnd: isize) -> isize;
    fn ReleaseDC(hwnd: isize, dc: isize) -> i32;
}
#[link(name = "gdi32")]
extern "system" {
    fn CreateCompatibleDC(dc: isize) -> isize;
    fn CreateCompatibleBitmap(dc: isize, w: i32, h: i32) -> isize;
    fn SelectObject(dc: isize, object: isize) -> isize;
    fn SetStretchBltMode(dc: isize, mode: i32) -> i32;
    fn StretchBlt(
        dst: isize, x: i32, y: i32, w: i32, h: i32,
        src: isize, sx: i32, sy: i32, sw: i32, sh: i32, op: u32,
    ) -> i32;
    fn GetDIBits(
        dc: isize, bmp: isize, first: u32, lines: u32, data: *mut c_void,
        info: *mut BitmapInfo, usage: u32,
    ) -> i32;
    fn DeleteObject(object: isize) -> i32;
    fn DeleteDC(dc: isize) -> i32;
}

// Downsample on the device before readback. No full-resolution desktop
// buffer, image file, or capture of a window's occluding neighbours.
fn display_preview(ctx: &egui::Context, rect: [i32; 4]) -> Option<TextureHandle> {
    let [x, y, width, height] = rect;
    if width <= 0 || height <= 0 {
        return None;
    }
    let scale = (320. / width as f32).min(180. / height as f32);
    let w = (width as f32 * scale).round().max(1.) as i32;
    let h = (height as f32 * scale).round().max(1.) as i32;
    let mut info = BitmapInfo {
        size: 40,
        width: w,
        height: -h,
        planes: 1,
        depth: 32,
        fields_and_color: [0; 7],
    };
    let mut bytes = vec![0u8; (w * h * 4) as usize];
    unsafe {
        let screen = GetDC(0);
        if screen == 0 {
            return None;
        }
        let dc = CreateCompatibleDC(screen);
        let bitmap = CreateCompatibleBitmap(screen, w, h);
        let old = SelectObject(dc, bitmap);
        SetStretchBltMode(dc, 4); // HALFTONE
        let copied = old != 0
            && StretchBlt(dc, 0, 0, w, h, screen, x, y, width, height, 0x00CC0020) != 0;
        SelectObject(dc, old);
        let ok = copied && GetDIBits(
            dc, bitmap, 0, h as u32, bytes.as_mut_ptr().cast(), &mut info, 0,
        ) == h;
        DeleteObject(bitmap);
        DeleteDC(dc);
        ReleaseDC(0, screen);
        if !ok {
            return None;
        }
    }
    for bgra in bytes.chunks_exact_mut(4) {
        bgra.swap(0, 2);
        bgra[3] = 255;
    }
    let image = egui::ColorImage::from_rgba_premultiplied([w as usize, h as usize], &bytes);
    Some(ctx.load_texture("Display preview", image, egui::TextureOptions::LINEAR))
}

#[derive(Default)]
pub(super) struct Sources {
    displays: HashMap<[i32; 4], Option<TextureHandle>>,
    windows: HashMap<isize, WindowPreview>,
}

impl Sources {
    pub(super) fn clear(&mut self) {
        self.windows.clear();
        self.displays.clear();
    }

    fn preview(&mut self, ui: &egui::Ui, frame: Rect, item: &Value) {
        if !ui.is_rect_visible(frame) {
            return;
        }
        let p = ui.painter();
        p.rect_filled(frame, 7, C::from_black_alpha(70));
        let inset = frame.shrink(3.);
        if item["window"] == true {
            if let Some(window) = item["hwnd"].as_u64().map(|v| v as isize) {
                if let std::collections::hash_map::Entry::Vacant(entry) = self.windows.entry(window) {
                    if let Some(preview) = WindowPreview::new(window) {
                        entry.insert(preview);
                    }
                }
                if self.windows.get_mut(&window).is_some_and(|v| v.show(ui, inset)) {
                    return;
                }
            }
        } else {
            let rect = ["x", "y", "width", "height"].map(|key| {
                item[key].as_i64().and_then(|v| i32::try_from(v).ok()).unwrap_or(0)
            });
            if let Some(texture) = self.displays.entry(rect).or_insert_with(|| display_preview(ui.ctx(), rect)) {
                let size = texture.size_vec2();
                let scale = (inset.width() / size.x).min(inset.height() / size.y);
                p.image(
                    texture.id(), Rect::from_center_size(inset.center(), size * scale),
                    Rect::from_min_max(pos2(0., 0.), pos2(1., 1.)), C::WHITE,
                );
                return;
            }
        }
        p.text(frame.center(), Align2::CENTER_CENTER, "Preview unavailable", FontId::proportional(12.), MUTED);
    }

    fn card(&mut self, ui: &mut egui::Ui, width: f32, i: usize, item: &Value) -> Option<Value> {
        let window = item["window"] == true;
        let name = item["name"].as_str().unwrap_or_default();
        let (rect, _) = ui.allocate_exact_size(vec2(width, 132.), Sense::hover());
        if !ui.is_rect_visible(rect) {
            return None;
        }
        let frame = Rect::from_min_size(rect.min + vec2(6., 6.), vec2(width - 12., 82.));
        let mut action = None;
        let main = if window {
            rect
        } else {
            Rect::from_min_max(rect.min, pos2(rect.right(), frame.bottom() + 18.))
        };
        let response = ui.interact(main, ui.id().with(("target", i)), Sense::click())
            .on_hover_cursor(egui::CursorIcon::PointingHand)
            .on_hover_text(name);
        response.widget_info(|| egui::WidgetInfo::labeled(egui::WidgetType::Button, true, name));
        if response.clicked() {
            action = Some(json!({"cmd":"select", "index":i}));
        }
        let over = response.hovered() || response.has_focus();
        let p = ui.painter();
        p.rect_filled(rect, 12, C::from_white_alpha(if over { 24 } else { 10 }));
        p.rect_stroke(rect, 12, Stroke::new(1., if over { MINT } else { C::from_white_alpha(32) }), StrokeKind::Inside);
        self.preview(ui, frame, item);
        let (title, subtitle) = if window {
            let (app, title) = name.strip_prefix('[').and_then(|s| s.split_once("]: ")).unwrap_or(("Window", name));
            (if title.is_empty() { app } else { title }, app.trim_end_matches(".exe"))
        } else {
            (name, "")
        };
        let label = |y, text: &str, size, color| {
            let mut job = egui::text::LayoutJob::simple(
                text.into(), FontId::proportional(size), color, width - 18.,
            );
            job.wrap.max_rows = 1;
            job.wrap.break_anywhere = true;
            let galley = ui.fonts(|fonts| fonts.layout_job(job));
            p.galley(pos2(rect.left() + 9., y), galley, color);
        };
        label(frame.bottom() + 3., title, 12., if over { MINT } else { TEXT });
        if window {
            label(frame.bottom() + 20., subtitle, 11., MUTED);
        } else {
            let region = Rect::from_min_max(
                pos2(rect.left() + 4., main.bottom()), rect.max - vec2(4., 3.),
            );
            let draw = ui.interact(region, ui.id().with(("region", i)), Sense::click())
                .on_hover_cursor(egui::CursorIcon::Crosshair)
                .on_hover_text("Drag on this display to record just an area. Esc cancels.");
            draw.widget_info(|| egui::WidgetInfo::labeled(egui::WidgetType::Button, true, "Draw area"));
            let lit = draw.hovered() || draw.has_focus();
            p.rect_filled(region, 8, MINT.gamma_multiply(if lit { 0.18 } else { 0.07 }));
            let center = region.center();
            let origin = center - vec2(39., 5.);
            for x in [0., 12.] {
                for y in [0., 10.] {
                    let a = origin + vec2(x, y);
                    let edge = Stroke::new(1.2, MINT);
                    p.line_segment([a, a + vec2(if x == 0. { 4. } else { -4. }, 0.)], edge);
                    p.line_segment([a, a + vec2(0., if y == 0. { 3. } else { -3. })], edge);
                }
            }
            p.text(center + vec2(8., 0.), Align2::CENTER_CENTER, "Draw area", FontId::proportional(12.), MINT);
            if draw.clicked() {
                action = Some(json!({"cmd":"select", "index":i, "region":true}));
            }
        }
        action
    }

    pub(super) fn show(&mut self, ui: &mut egui::Ui, targets: &Value) -> Option<Value> {
        for preview in self.windows.values_mut() {
            preview.shown = false;
        }
        let mut command = None;
        let items = targets.as_array().map_or(&[][..], Vec::as_slice);
        if items.is_empty() {
            ui.label(if targets.is_array() { "No sources available" } else { "Finding displays and windows…" });
        }
        let gap = 8.;
        let columns = if ui.available_width() >= 480. { 3 } else { 2 };
        let width = ((ui.available_width() + gap) / columns as f32 - gap).floor();
        for (window, heading) in [(false, "Displays"), (true, "Windows")] {
            let mut group = items.iter().enumerate().filter(|(_, v)| v["window"] == window).peekable();
            if group.peek().is_none() {
                continue;
            }
            ui.horizontal(|ui| {
                ui.strong(heading);
                if !window {
                    ui.label(egui::RichText::new("Draw an area, drag its edges, then press Enter to apply.").color(MUTED).size(12.));
                }
            });
            while group.peek().is_some() {
                ui.horizontal(|ui| {
                    ui.spacing_mut().item_spacing.x = gap;
                    for (i, item) in group.by_ref().take(columns) {
                        if let Some(selection) = self.card(ui, width, i, item) {
                            command = Some(selection);
                        }
                    }
                });
            }
        }
        self.windows.retain(|_, preview| preview.shown);
        command
    }
}
