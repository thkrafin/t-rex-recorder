use eframe::egui::{
    self, pos2, vec2, Align2, Color32 as Color, FontFamily, FontId, Painter, Pos2, Rect, Response,
    Sense, Stroke, StrokeKind, Ui,
};

pub(super) const TEXT: Color = Color::from_rgb(246, 248, 253);
pub(super) const MUTED: Color = Color::from_rgb(177, 185, 202);
pub(super) const MINT: Color = Color::from_rgb(124, 239, 204);
pub(super) const GOLD: Color = Color::from_rgb(249, 208, 126);
pub(super) const RED: Color = Color::from_rgb(255, 113, 122);
pub(super) const ACTIVE: Color = Color::from_rgb(37, 71, 68);

pub(super) fn bold(size: f32) -> FontId {
    FontId::new(size, FontFamily::Name("semibold".into()))
}

pub(super) fn configure(ctx: &egui::Context) {
    let mut fonts = egui::FontDefinitions::default();
    let strong = bold(14.).family;
    fonts.families.insert(strong.clone(), fonts.families[&FontFamily::Proportional].clone());
    if let Some(root) = std::env::var_os("WINDIR") {
        let dir = std::path::Path::new(&root).join("Fonts");
        for (family, name) in [(FontFamily::Proportional, "segoeui.ttf"), (strong, "seguisb.ttf")] {
            if let Ok(bytes) = std::fs::read(dir.join(name)) {
                fonts.font_data.insert(name.into(), egui::FontData::from_owned(bytes).into());
                fonts.families.get_mut(&family).unwrap().insert(0, name.into());
            }
        }
    }
    ctx.set_fonts(fonts);
    ctx.style_mut(|style| {
        use egui::TextStyle::*;
        style.text_styles.insert(Heading, bold(21.));
        style.text_styles.insert(Body, FontId::proportional(14.));
        style.text_styles.insert(Button, bold(13.5));
        style.text_styles.insert(Small, FontId::proportional(12.));
        style.spacing.item_spacing = vec2(7., 7.);
        style.spacing.button_padding = vec2(10., 5.);
        style.spacing.interact_size.y = 26.;
        style.spacing.combo_height = 196.;
        style.animation_time = 0.15;
        let v = &mut style.visuals;
        *v = egui::Visuals::dark();
        v.widgets.noninteractive.fg_stroke.color = TEXT;
        v.widgets.noninteractive.bg_stroke = Stroke::new(1., Color::from_white_alpha(19));
        v.widgets.inactive.weak_bg_fill = Color::from_rgb(48, 55, 68);
        v.widgets.inactive.bg_fill = Color::from_rgb(53, 61, 77);
        v.widgets.inactive.fg_stroke.color = TEXT;
        v.widgets.hovered.weak_bg_fill = Color::from_rgb(63, 74, 90);
        v.widgets.active.weak_bg_fill = ACTIVE;
        v.widgets.hovered.bg_stroke = Stroke::new(1., Color::from_white_alpha(52));
        v.widgets.active.bg_stroke = Stroke::new(1., MINT);
        for w in [&mut v.widgets.inactive, &mut v.widgets.hovered, &mut v.widgets.active, &mut v.widgets.open] {
            w.corner_radius = 8.into();
        }
        v.extreme_bg_color = Color::from_rgb(17, 22, 32);
        v.window_fill = Color::from_rgb(33, 39, 51);
        v.window_stroke = Stroke::new(1., Color::from_white_alpha(40));
        v.window_corner_radius = 12.into();
        v.selection.bg_fill = ACTIVE;
        v.selection.stroke = Stroke::new(1., MINT);
        v.hyperlink_color = MINT;
    });
}

// A translucent base keeps desktop acrylic visible; the upper reflected light
// fades before the settings surface, even without the OS compositor effect.
pub(super) fn surface(p: &Painter, rect: Rect, acrylic: bool) {
    let tint = Color::from_rgba_unmultiplied(19, 24, 36, if acrylic { 199 } else { 247 });
    p.rect_filled(rect, 22, tint);
    let mut mesh = egui::Mesh::default();
    let top = rect.top() + 1.;
    let bottom = rect.bottom().min(top + 104.);
    let shine = |a: u8| Color::from_rgba_unmultiplied(186, 209, 243, a);
    // Quadrant steps hug the curved glass rather than drawing a square highlight.
    for i in 0..=10 {
        let angle = i as f32 * std::f32::consts::FRAC_PI_2 / 10.;
        let inset = 1. + 21. * (1. - angle.sin());
        let y = top + 21. * (1. - angle.cos());
        mesh.colored_vertex(pos2(rect.left() + inset, y), shine(34 - i));
        mesh.colored_vertex(pos2(rect.right() - inset, y), shine(21 - i));
    }
    mesh.colored_vertex(pos2(rect.left() + 22., bottom), Color::TRANSPARENT);
    mesh.colored_vertex(pos2(rect.right() - 22., bottom), Color::TRANSPARENT);
    for i in 0..11 {
        let j = i * 2;
        mesh.add_triangle(j, j + 1, j + 2);
        mesh.add_triangle(j + 1, j + 3, j + 2);
    }
    p.add(egui::Shape::mesh(mesh));
    for (inset, radius, width, alpha) in [(0., 22, 1.1, 132), (1.2, 21, 1.5, 23), (2.8, 20, 2., 7)] {
        p.rect_stroke(rect.shrink(inset), radius,
            Stroke::new(width, Color::from_rgba_unmultiplied(255, 212, 126, alpha)), StrokeKind::Inside);
    }
    p.hline(rect.left() + 22. ..= rect.right() - 22., top + 0.25, Stroke::new(0.75, Color::from_white_alpha(66)));
}

#[derive(Copy, Clone)]
pub(super) enum Icon {
    Screen, Window, Mic, Sound, Video, More, Down, Up, Minus, Tray, Pause, Resume,
    Bookmark, Note, Clock, Replay, Keyboard, Folder, Lecture, Settings, Power, Close,
    Refresh, Check, Record, Stop,
}

pub(super) fn draw(p: &Painter, icon: Icon, c: Pos2, color: Color) {
    let at = |x, y| c + vec2(x, y);
    let pen = Stroke::new(1.75, color);
    let line = |x, y, a, b| { p.line_segment([at(x, y), at(a, b)], pen); };
    let frame = |x, y, w, h, r: u8| {
        p.rect_stroke(Rect::from_center_size(at(x, y), vec2(w, h)), r, pen, StrokeKind::Middle);
    };
    let path = |points: &[(f32, f32)]| {
        p.add(egui::Shape::line(points.iter().map(|&(x, y)| at(x, y)).collect(), pen));
    };
    use Icon::*;
    match icon {
        Screen => {
            frame(0., -1.5, 19., 13., 3);
            line(0., 5., 0., 8.); line(-5., 8., 5., 8.);
        }
        Window => {
            frame(0., 0., 19., 15., 3); line(-9., -3., 9., -3.);
            p.circle_filled(at(-6., -5.5), 0.85, color);
        }
        Mic => {
            frame(0., -3., 7., 12., 4);
            path(&[(-7., -1.), (-6.6, 2.), (-5., 4.), (-3., 5.5), (0., 6.), (3., 5.5), (5., 4.), (6.6, 2.), (7., -1.)]);
            line(0., 6., 0., 9.); line(-4., 9., 4., 9.);
        }
        Sound => {
            path(&[(-9., -3.5), (-5., -3.5), (0., -8.), (0., 8.), (-5., 3.5), (-9., 3.5), (-9., -3.5)]);
            path(&[(3., -3.6), (4.4, -2.), (4.8, 0.), (4.4, 2.), (3., 3.6)]);
            path(&[(6., -7.), (8.4, -4.), (9.2, 0.), (8.4, 4.), (6., 7.)]);
        }
        Video => {
            frame(-3., 0., 14., 13., 3);
            path(&[(4., -3.), (10., -6.5), (10., 6.5), (4., 3.)]);
        }
        More => for x in [-7., 0., 7.] { p.circle_filled(at(x, 0.), 2., color); },
        Down => path(&[(-5., -2.5), (0., 2.5), (5., -2.5)]),
        Up => path(&[(-5., 2.5), (0., -2.5), (5., 2.5)]),
        Minus => line(-7., 0., 7., 0.),
        Tray => {
            path(&[(-9., 3.), (-9., 7.), (9., 7.), (9., 3.)]);
            line(0., -9., 0., 2.); path(&[(-5., -3.), (0., 2.), (5., -3.)]);
        }
        Pause => for x in [-4., 4.] {
            p.rect_filled(Rect::from_center_size(at(x, 0.), vec2(4., 15.)), 2, color);
        },
        Resume => { p.add(egui::Shape::convex_polygon(vec![at(-5., -8.), at(8., 0.), at(-5., 8.)], color, Stroke::NONE)); }
        Bookmark => path(&[(-6., 9.), (-6., -7.), (-4., -9.), (4., -9.), (6., -7.), (6., 9.), (0., 5.), (-6., 9.)]),
        Note => {
            path(&[(0., -8.), (-7., -8.), (-9., -6.), (-9., 7.), (-7., 9.), (6., 9.), (8., 7.), (8., 0.)]);
            path(&[(-3.5, 3.5), (-2.5, -1.), (6., -9.5), (9.5, -6.), (1., 2.5), (-3.5, 3.5)]);
        }
        Clock => { p.circle_stroke(c, 8.5, pen); path(&[(0., -5.5), (0., 0.), (4., 2.5)]); }
        Replay | Refresh => {
            path(&[(-8., -1.), (-6., -5.), (-3., -7.), (1., -8.), (5., -7.), (8., -4.), (9., 0.), (8., 4.), (5., 7.), (1., 8.), (-3., 7.), (-6., 5.)]);
            path(&[(-9., -7.), (-8., -1.), (-2., -2.)]);
            if matches!(icon, Replay) { path(&[(0., -4.), (0., 0.), (3., 2.)]); }
        }
        Keyboard => {
            frame(0., 0., 20., 14., 3);
            for y in [-3., 0.] { for x in [-6., -2., 2., 6.] { p.circle_filled(at(x, y), 0.9, color); } }
            line(-5., 3.5, 5., 3.5);
        }
        Folder => path(&[(-9., -7.), (-3., -7.), (0., -4.), (9., -4.), (9., 7.), (-9., 7.), (-9., -7.)]),
        Lecture => {
            path(&[(-10., -3.), (0., -8.), (10., -3.), (0., 2.), (-10., -3.)]);
            path(&[(-6., -1.), (-6., 5.), (0., 8.), (6., 5.), (6., -1.)]);
            line(10., -3., 10., 4.);
        }
        Settings => for (x, y) in [(-3., -6.), (4., 0.), (-4., 6.)] {
            line(-9., y, x - 2., y); line(x + 2., y, 9., y); p.circle_stroke(at(x, y), 2., pen);
        },
        Power => {
            path(&[(-4., -7.), (-7., -4.), (-8., 0.), (-7., 4.), (-4., 7.), (0., 8.), (4., 7.), (7., 4.), (8., 0.), (7., -4.), (4., -7.)]);
            line(0., -10., 0., 0.);
        }
        Close => { line(-5., -5., 5., 5.); line(-5., 5., 5., -5.); }
        Check => path(&[(-6., 0.), (-2., 4.), (6., -5.)]),
        Record => { p.circle_filled(c, 6., color); }
        Stop => { p.rect_filled(Rect::from_center_size(c, vec2(12., 12.)), 3, color); }
    }
}

pub(super) fn hit(ui: &mut Ui, w: f32, h: f32, fill: Color) -> (Rect, Response) {
    let (rect, response) = ui.allocate_exact_size(vec2(w, h), Sense::click());
    let r = (h * 0.33) as u8;
    let p = ui.painter();
    p.rect_filled(rect, r, fill);
    if response.hovered() || response.has_focus() {
        p.rect_filled(rect, r, Color::from_white_alpha(if response.is_pointer_button_down_on() { 37 } else { 19 }));
        ui.ctx().set_cursor_icon(egui::CursorIcon::PointingHand);
    }
    if response.has_focus() {
        p.rect_stroke(rect, r, Stroke::new(1., MINT), StrokeKind::Inside);
    }
    (rect, response)
}

pub(super) fn icon_button(ui: &mut Ui, w: f32, icon: Icon, selected: bool, tip: impl Into<egui::WidgetText>) -> bool {
    let (r, b) = hit(ui, w, 38., if selected { ACTIVE } else { Color::TRANSPARENT });
    draw(ui.painter(), icon, r.center(), if selected { MINT } else { TEXT });
    b.on_hover_text(tip).clicked()
}

pub(super) fn item(ui: &mut Ui, icon: Icon, title: &str, selected: bool, w: f32) -> Response {
    let (r, b) = hit(ui, w, 31., if selected { ACTIVE } else { Color::TRANSPARENT });
    let c = if selected { MINT } else { MUTED };
    draw(ui.painter(), icon, r.left_center() + vec2(18., 0.), c);
    ui.painter().text(r.left_center() + vec2(37., 0.), Align2::LEFT_CENTER, title, bold(14.), c);
    b
}

pub(super) fn switch(ui: &mut Ui, on: bool, label: &str) -> bool {
    let (rect, response) = ui.allocate_exact_size(vec2(40., 24.), Sense::click());
    let t = ui.ctx().animate_bool(response.id, on);
    let p = ui.painter();
    p.rect_filled(rect, 12, if on { MINT } else { Color::from_gray(89) });
    p.circle_filled(rect.left_center() + vec2(12. + t * 16., 0.), 9., if on { ACTIVE } else { TEXT });
    if response.hovered() || response.has_focus() {
        p.rect_stroke(rect.expand(1.), 13, Stroke::new(1., TEXT), StrokeKind::Outside);
    }
    response.on_hover_text(label).clicked()
}

pub(super) fn meter(p: &Painter, r: Rect, level: f32) {
    let count = (r.width() / 4.) as usize;
    for i in 0..count {
        let threshold = i as f32 / count as f32;
        let x = r.left() + 2. + 4. * i as f32;
        let height = r.height() * (0.28 + 0.72 * threshold);
        let color = if level <= threshold { Color::from_white_alpha(57) }
            else if threshold > 0.95 { RED } else if threshold >= 0.8 { GOLD } else { MINT };
        p.rect_filled(Rect::from_center_size(pos2(x, r.center().y), vec2(2.5, height)), 2, color);
    }
}
