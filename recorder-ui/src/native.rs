use super::{AUTO_HIDE, DOCK};
use eframe::egui::{self, ViewportCommand as V};
use std::sync::atomic::{AtomicBool, Ordering::SeqCst};

#[repr(C)]
#[derive(Default)]
struct Rect { left: i32, top: i32, right: i32, bottom: i32 }
#[repr(C)]
#[derive(Default)]
struct MonitorInfo { size: u32, monitor: Rect, work: Rect, flags: u32 }

#[link(name = "user32")]
extern "system" {
    fn ShowWindowAsync(hwnd: isize, cmd: i32) -> i32;
    fn IsIconic(hwnd: isize) -> i32;
    fn PostMessageW(hwnd: isize, msg: u32, w: usize, l: isize) -> i32;
    fn SetWindowDisplayAffinity(hwnd: isize, affinity: u32) -> i32;
    fn MonitorFromWindow(hwnd: isize, flags: u32) -> isize;
    fn GetMonitorInfoW(handle: isize, info: *mut MonitorInfo) -> i32;
    fn GetWindowRect(hwnd: isize, rect: *mut Rect) -> i32;
    fn SetWindowPos(hwnd: isize, after: isize, x: i32, y: i32, w: i32, h: i32, flags: u32) -> i32;
    fn SetWindowRgn(hwnd: isize, region: isize, redraw: i32) -> i32;
}
#[link(name = "gdi32")]
extern "system" {
    fn CreateRoundRectRgn(left: i32, top: i32, right: i32, bottom: i32, width: i32, height: i32) -> isize;
    fn DeleteObject(handle: isize) -> i32;
}

static VISIBLE: AtomicBool = AtomicBool::new(true);
static AUTO_HIDDEN: AtomicBool = AtomicBool::new(false);

pub(super) fn install(cc: &eframe::CreationContext<'_>) -> Result<bool, raw_window_handle::HandleError> {
    use raw_window_handle::{HasWindowHandle, RawWindowHandle};
    let RawWindowHandle::Win32(handle) = cc.window_handle()?.as_raw() else {
        return Err(raw_window_handle::HandleError::NotSupported);
    };
    let hwnd = handle.hwnd.get();
    DOCK.store(hwnd, SeqCst);
    Ok(unsafe { SetWindowDisplayAffinity(hwnd, 0x11) != 0 })
}

pub(super) fn rendering() -> bool {
    VISIBLE.load(SeqCst) && unsafe { IsIconic(DOCK.load(SeqCst)) == 0 }
}

pub(super) fn minimize(tray: bool) {
    AUTO_HIDDEN.store(false, SeqCst);
    VISIBLE.store(!tray, SeqCst);
    unsafe { ShowWindowAsync(DOCK.load(SeqCst), if tray { 0 } else { 6 }); }
}

// A hidden winit window cannot process a new frame to unhide itself.
// Alt+Z hides to the tray; taskbar minimize is a separate, explicit
// dock/menu choice (SW_SHOWMINIMIZE), so the two stay distinct.
pub(super) fn toggle(ctx: &egui::Context) {
    if rendering() {
        minimize(true);
    } else {
        AUTO_HIDDEN.store(false, SeqCst);
        VISIBLE.store(true, SeqCst);
        unsafe { ShowWindowAsync(DOCK.load(SeqCst), 9); }
        ctx.send_viewport_cmd(V::Focus);
        ctx.request_repaint();
    }
}

pub(super) fn recording_changed(ctx: &egui::Context, recording: bool) {
    if recording && AUTO_HIDE.load(SeqCst) && rendering() {
        VISIBLE.store(false, SeqCst);
        AUTO_HIDDEN.store(true, SeqCst);
        unsafe { ShowWindowAsync(DOCK.load(SeqCst), 0); }
    } else if !recording && AUTO_HIDDEN.swap(false, SeqCst) {
        VISIBLE.store(true, SeqCst);
        unsafe { ShowWindowAsync(DOCK.load(SeqCst), 4); }
        ctx.request_repaint();
    }
}

pub(super) fn close() {
    unsafe { PostMessageW(DOCK.load(SeqCst), 0x10, 0, 0); }
}

// Keep an expanded panel in the same monitor's work area, including negative
// coordinates. The compositor blurs the entire native region, not the egui shape.
pub(super) fn fit(size: egui::Vec2, scale: f32) {
    let hwnd = DOCK.load(SeqCst);
    let w = (size.x * scale).round() as i32;
    let h = (size.y * scale).round() as i32;
    let diameter = (44. * scale).round() as i32;
    let mut info = MonitorInfo { size: std::mem::size_of::<MonitorInfo>() as u32, ..Default::default() };
    let mut rect = Rect::default();
    unsafe {
        if GetMonitorInfoW(MonitorFromWindow(hwnd, 2), &mut info) != 0 && GetWindowRect(hwnd, &mut rect) != 0 {
            let area = info.work;
            let x = rect.left.min(area.right - w).max(area.left);
            let y = rect.top.min(area.bottom - h).max(area.top);
            if x != rect.left || y != rect.top {
                SetWindowPos(hwnd, 0, x, y, 0, 0, 0x15); // no size, z-order or activation change
            }
        }
        let region = CreateRoundRectRgn(0, 0, w + 1, h + 1, diameter, diameter);
        if region != 0 && SetWindowRgn(hwnd, region, 1) == 0 {
            DeleteObject(region); // on success the OS owns the region
        }
    }
}
