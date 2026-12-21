#pragma once
#include "capture.hpp"
struct Camera {
  decltype(source("", "", {})) cam;
  std::unique_ptr<obs_display_t, Drop<obs_display_destroy>> display;
  obs_sceneitem_t *item = nullptr;
  HWND hwnd = nullptr;
  int side = 184;
  int pixels = 0;
  std::atomic<bool> mirror = true;
  static void draw(void *p, uint32_t, uint32_t) {
    auto &self = *static_cast<Camera *>(p);
    float s = float(obs_source_get_width(self.cam.get()));
    if (!s)
      return;
    gs_projection_push();
    gs_ortho(0, s, 0, s, -100, 100);
    gs_matrix_push();
    if (self.mirror) {
      gs_matrix_translate3f(s, 0, 0);
      gs_matrix_scale3f(-1, 1, 1);
    }
    obs_source_video_render(self.cam.get());
    gs_matrix_pop();
    gs_projection_pop();
  }
  void position() {
    if (!item || !hwnd || !pixels)
      return;
    RECT r{};
    GetWindowRect(hwnd, &r);
    MONITORINFO m{sizeof(m)};
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &m))
      return;
    auto a = m.rcMonitor;
    obs_video_info v{};
    if (!obs_get_video_info(&v))
      return;
    float w = float(a.right - a.left), h = float(a.bottom - a.top);
    float size = side * v.base_height / h;
    float x = std::clamp((r.left - a.left) * v.base_width / w, 0.f,
                         std::max(0.f, v.base_width - size));
    float y = std::clamp((r.top - a.top) * v.base_height / h, 0.f,
                         std::max(0.f, v.base_height - size));
    float scale = size / pixels;
    vec2 pos{}, factor{};
    pos.x = x + size / 2;
    pos.y = y + size / 2;
    factor.x = mirror ? -scale : scale;
    factor.y = scale;
    obs_sceneitem_defer_update_begin(item);
    obs_sceneitem_set_alignment(item, OBS_ALIGN_CENTER);
    obs_sceneitem_set_pos(item, &pos);
    obs_sceneitem_set_scale(item, &factor);
    obs_sceneitem_defer_update_end(item);
  }
  void attach(obs_scene_t *scene) {
    item = obs_scene_add(scene, cam.get());
    check(item, "camera scene");
    if (!pixels) {
      vec2 parking{};
      parking.x = -16384.f;
      obs_sceneitem_set_pos(item, &parking);
    }
    position();
  }
  static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    auto self = reinterpret_cast<Camera *>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!self)
      return DefWindowProcW(h, msg, w, l);
    if (msg == WM_LBUTTONDOWN) {
      ReleaseCapture();
      SendMessageW(h, WM_NCLBUTTONDOWN, HTCAPTION, 0);
      return 0;
    }
    if (msg == WM_RBUTTONUP) {
      self->mirror = !self->mirror;
      self->position();
      return 0;
    }
    if (msg == WM_MOUSEWHEEL) {
      self->resize(std::clamp(
          self->side + (GET_WHEEL_DELTA_WPARAM(w) > 0 ? 16 : -16), 96, 480));
      return 0;
    }
    if (msg == WM_MOVING) {
      auto r = reinterpret_cast<RECT *>(l);
      MONITORINFO m{sizeof(m)};
      if (GetMonitorInfoW(MonitorFromRect(r, MONITOR_DEFAULTTONEAREST), &m)) {
        auto a = m.rcWork;
        for (auto d : {a.left + 12 - r->left, a.right - 12 - r->right})
          if (std::abs(d) < 24)
            OffsetRect(r, d, 0);
        for (auto d : {a.top + 12 - r->top, a.bottom - 12 - r->bottom})
          if (std::abs(d) < 24)
            OffsetRect(r, 0, d);
      }
      return TRUE;
    }
    if (msg == WM_MOVE)
      self->position();
    if (msg == WM_CLOSE)
      return 0;
    return DefWindowProcW(h, msg, w, l);
  }
  void resize(int n) {
    side = n;
    auto region = CreateEllipticRgn(0, 0, n, n);
    if (region && !SetWindowRgn(hwnd, region, FALSE))
      DeleteObject(region);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, n, n, SWP_NOMOVE | SWP_NOACTIVATE);
    obs_display_resize(display.get(), n, n);
    position();
  }
  void open(obs_scene_t *scene, fs::path root, bool synthetic = false) {
    if (synthetic) {
      cam = source("image_source", "Test camera",
                   {{"file", (root / "assets/logo.png").generic_string()}});
    } else {
      auto props =
          own<obs_properties_destroy>(obs_get_source_properties("dshow_input"));
      auto devices = obs_properties_get(props.get(), "video_device_id");
      check(devices, "Camera list");
      string id;
      for (size_t i = 0; i < obs_property_list_item_count(devices); i++) {
        string name = obs_property_list_item_name(devices, i);
        if (name.find("IR ") != string::npos ||
            name.find("Virtual") != string::npos)
          continue;
        id = obs_property_list_item_string(devices, i);
        if (!id.empty())
          break;
      }
      check(!id.empty(), "No RGB webcam");
      cam = source("dshow_input", "Webcam",
                   {{"video_device_id", id}, {"active", true}});
    }
    obs_source_set_audio_mixers(cam.get(), 0);
    // Keep DirectShow active while negotiating the first sample, without
    // flashing an uncropped full-size frame in the recording.
    attach(scene);
    for (int i = 0; i < 100 && !obs_source_get_width(cam.get()); i++)
      Sleep(50);
    int width = obs_source_get_width(cam.get()),
        height = obs_source_get_height(cam.get());
    int d = std::min(width, height);
    check(d > 0, "Camera unavailable: check privacy settings");
    pixels = d;
    auto crop = source("crop_filter", "Square",
                       {{"relative", false},
                        {"left", (width - d) / 2},
                        {"top", (height - d) / 2},
                        {"cx", d},
                        {"cy", d}});
    obs_source_filter_add(cam.get(), crop.get());
    auto mask =
        source(obs_get_latest_input_type_id("mask_filter"), "Circle",
               {{"image_path", (root / "assets/circle.png").generic_string()},
                {"stretch", true}});
    obs_source_filter_add(cam.get(), mask.get());
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = proc;
    cls.lpszClassName = L"TRexBubble";
    cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32646));
    check(RegisterClassW(&cls) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS,
          "camera class");
    hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
                           cls.lpszClassName, L"T-Rex Camera", WS_POPUP,
                           GetSystemMetrics(SM_CXSCREEN) - side - 24,
                           GetSystemMetrics(SM_CYSCREEN) - side - 80, side,
                           side, nullptr, nullptr, cls.hInstance, nullptr);
    check(hwnd, "camera preview");
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    check(SetWindowDisplayAffinity(hwnd, 0x11), "Camera capture exclusion");
    gs_init_data init{};
    init.window.hwnd = hwnd;
    init.cx = init.cy = side;
    init.format = GS_BGRA;
    init.num_backbuffers = 2;
    display = own<obs_display_destroy>(obs_display_create(&init, 0));
    obs_display_add_draw_callback(display.get(), draw, this);
    resize(side);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  }
  ~Camera() {
    if (display) {
      obs_display_remove_draw_callback(display.get(), draw, this);
      display.reset();
    }
    if (hwnd)
      DestroyWindow(hwnd);
    if (item)
      obs_sceneitem_remove(item);
  }
};
