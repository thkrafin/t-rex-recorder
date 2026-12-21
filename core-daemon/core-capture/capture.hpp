#pragma once
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A00000B
#endif
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <objbase.h>
#include <obs.h>
#include <windows.h>
#if __has_include(<nlohmann/json.hpp>)
#include <nlohmann/json.hpp>
#else
#include <json.hpp>
#endif
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <util/windows/window-helpers.h>
using J = nlohmann::json;
using namespace std::chrono_literals;
using std::string;
namespace fs = std::filesystem;
inline void check(bool ok, string what) {
  if (!ok)
    throw std::runtime_error(what);
}
template <auto release> struct Drop {
  template <class T> void operator()(T *p) const { release(p); }
};
template <auto release, class T> auto own(T *p) {
  check(p != nullptr, "libobs creation failed; inspect log");
  return std::unique_ptr<T, Drop<release>>(p);
}
inline auto settings(J j) {
  return own<obs_data_release>(obs_data_create_from_json(j.dump().c_str()));
}
inline auto source(const char *type, const char *name, J j) {
  auto s = settings(j);
  return own<obs_source_release>(
      obs_source_create(type, name, s.get(), nullptr));
}
#include "focus.hpp"
#include "guide.hpp"

struct Runtime {
  Runtime() {
    auto hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    check(SUCCEEDED(hr), "CoInitializeEx " + std::to_string(hr));
    if (!obs_startup("en-US", nullptr, nullptr)) {
      CoUninitialize();
      throw std::runtime_error("obs_startup");
    }
  }
  ~Runtime() {
    for (int i = 0; i < 3; i++)
      obs_set_output_source(i, nullptr);
    obs_shutdown();
    CoUninitialize();
  }
  void setup(J cfg) {
    obs_audio_info a{48000, SPEAKERS_STEREO};
    check(obs_reset_audio(&a), "audio reset");
    obs_video_info v{};
    v.graphics_module = "libobs-d3d11.dll";
    v.fps_num = cfg.value("fps", 60);
    v.fps_den = 1;
    v.base_width = v.output_width = cfg.value("width", 1920);
    v.base_height = v.output_height = cfg.value("height", 1080);
    v.output_format = VIDEO_FORMAT_NV12;
    v.gpu_conversion = true;
    v.colorspace = VIDEO_CS_709;
    v.range = VIDEO_RANGE_PARTIAL;
    v.scale_type = OBS_SCALE_BILINEAR;
    check(obs_reset_video(&v) == OBS_VIDEO_SUCCESS, "D3D11 reset");
    for (string id :
         {"win-capture", "win-wasapi", "image-source", "win-dshow",
          "obs-filters", "obs-ffmpeg", "obs-nvenc", "obs-qsv11", "obs-x264"}) {
      if (id == "obs-nvenc") {
        wchar_t system[MAX_PATH]{};
        if (GetSystemDirectoryW(system, MAX_PATH) &&
            GetFileAttributesW((fs::path(system) / "nvEncodeAPI64.dll").c_str()) ==
                INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND)
          continue;
      }
      auto dir = fs::absolute("../../core/" + id);
      obs_module_t *m = nullptr;
      if (obs_open_module(&m, (dir / (id + ".dll")).string().c_str(),
                          (dir / "data").string().c_str()) != 0 ||
          !obs_init_module(m))
        std::cerr << "Unavailable: " << id << "\n";
    }
    obs_post_load_modules();
    CaptureFocus::registerType();
  }
};
// Match win-capture's device interface ID, including its fallback on virtual
// displays. Never infer physical coordinates from the localized OBS label.
inline HMONITOR captureMonitor(const string &key) {
  struct Search {
    const string &key;
    HMONITOR result = nullptr;
  } search{key};
  EnumDisplayMonitors(
      nullptr, nullptr,
      [](HMONITOR monitor, HDC, LPRECT, LPARAM p) -> BOOL {
        auto &s = *reinterpret_cast<Search *>(p);
        MONITORINFOEXA info{};
        info.cbSize = sizeof(info);
        DISPLAY_DEVICEA device{};
        device.cb = sizeof(device);
        if (GetMonitorInfoA(monitor, &info) &&
            (s.key == info.szDevice ||
             (EnumDisplayDevicesA(info.szDevice, 0, &device,
                                  EDD_GET_DEVICE_INTERFACE_NAME) &&
              s.key == device.DeviceID))) {
          s.result = monitor;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.result;
}

inline HWND captureWindow(const string &key) {
  char *cls = nullptr, *title = nullptr, *exe = nullptr;
  ms_build_window_strings(key.c_str(), &cls, &title, &exe);
  HWND hwnd = ms_find_window_top_level(INCLUDE_MINIMIZED, WINDOW_PRIORITY_TITLE,
                                      cls, title, exe);
  if (hwnd) {
    DWORD affinity = 0;
    dstr actual{};
    // Title matching alone can also find another application. Don't offer a
    // preview or capture for that ambiguous key or for a protected surface.
    if (!ms_get_window_exe(&actual, hwnd) || dstr_cmpi(&actual, exe) ||
        !dstr_cmpi(&actual, "recorder-ui.exe") ||
        (GetWindowDisplayAffinity(hwnd, &affinity) && affinity))
      hwnd = nullptr;
    dstr_free(&actual);
  }
  bfree(cls);
  bfree(title);
  bfree(exe);
  return hwnd;
}

inline J targets() {
  J out = J::array();
  for (bool w : {false, true}) {
    auto id =
        obs_get_latest_input_type_id(w ? "window_capture" : "monitor_capture");
    if (!id)
      continue;
    auto props = own<obs_properties_destroy>(obs_get_source_properties(id));
    auto p = obs_properties_get(props.get(), w ? "window" : "monitor_id");
    if (!p)
      continue;
    for (size_t i = 0; i < obs_property_list_item_count(p); i++) {
      string key = obs_property_list_item_string(p, i);
      if (key.empty() || key == "invalid")
        continue;
      J target = {{"window", w}, {"key", key},
                  {"name", obs_property_list_item_name(p, i)}};
      if (w) {
        HWND hwnd = captureWindow(key);
        if (!hwnd)
          continue;
        target["hwnd"] = reinterpret_cast<uintptr_t>(hwnd);
      } else {
        MONITORINFO info{sizeof(info)};
        auto monitor = captureMonitor(key);
        if (!monitor || !GetMonitorInfoW(monitor, &info))
          continue;
        auto r = info.rcMonitor;
        target["x"] = r.left;
        target["y"] = r.top;
        target["width"] = r.right - r.left;
        target["height"] = r.bottom - r.top;
      }
      out.push_back(std::move(target));
    }
  }
  return out;
}
struct Capture {
  decltype(own<obs_scene_release>(obs_scene_create(nullptr))) scene;
  string method;
  CaptureGuide picker, indicator;
  J pending;
  HMONITOR monitor = nullptr;
  CaptureFocus *focus = nullptr; // Owned by the screen source in scene.
  bool pressed = false;

  static HMONITOR display(const J &t, RECT &rect) {
    check(!t.at("window").get<bool>(), "Choose a display for an area");
    auto m = captureMonitor(t.at("key"));
    MONITORINFO info{sizeof(info)};
    check(m && GetMonitorInfoW(m, &info), "Display disconnected");
    rect = info.rcMonitor;
    check(rect.left == t.at("x") && rect.top == t.at("y") &&
              rect.right - rect.left == t.at("width") &&
              rect.bottom - rect.top == t.at("height"),
          "Display layout changed. Reopen the source picker.");
    return m;
  }
  void region(J t) {
    RECT screen{};
    display(t, screen);
    pending = std::move(t);
    picker.open(screen, true);
  }
  J takeRegion() {
    // A background daemon may not be allowed to take keyboard focus.
    if (picker.hwnd && (GetAsyncKeyState(VK_ESCAPE) & 0x8000))
      picker.close();
    if (!picker.accepted)
      return {};
    picker.accepted = false;
    auto r = picker.area;
    pending["region"] = {{"left", r.left}, {"top", r.top},
                         {"right", r.right}, {"bottom", r.bottom}};
    pending["name"] = "Area  ·  " + std::to_string(r.right - r.left) + " × " +
                      std::to_string(r.bottom - r.top);
    return std::move(pending);
  }

  static bool client(HWND hwnd, RECT &r) {
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || !GetClientRect(hwnd, &r) ||
        IsRectEmpty(&r))
      return false;
    MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT *>(&r), 2);
    return true;
  }

  void select(const J &t, bool dxgi = false) {
    picker.close();
    bool w = t.at("window");
    check(!w || (!dxgi && !t.contains("region")), "Choose a display");
    RECT screen{}, area{};
    HWND window = nullptr;
    HMONITOR nextMonitor = nullptr;
    if (w) {
      window = captureWindow(t.at("key"));
      check(window && reinterpret_cast<uintptr_t>(window) == t.at("hwnd"),
            "Window changed. Reopen the source picker.");
      check(client(window, screen), "Restore this window before capturing it.");
    } else {
      nextMonitor = display(t, screen);
      if (t.contains("region")) {
        auto &r = t.at("region");
        area = {r.at("left"), r.at("top"), r.at("right"), r.at("bottom")};
        check(area.left >= 0 && area.top >= 0 &&
                  area.right <= screen.right - screen.left &&
                  area.bottom <= screen.bottom - screen.top &&
                  area.right - area.left >= CaptureGuide::minimum &&
                  area.bottom - area.top >= CaptureGuide::minimum,
              "Invalid capture area");
      }
    }
    auto type =
        obs_get_latest_input_type_id(w ? "window_capture" : "monitor_capture");
    auto next = own<obs_scene_release>(obs_scene_create_private("Canvas"));
    auto src = source(type, "Screen",
                      {{w ? "window" : "monitor_id", t.at("key")},
                       {"method", dxgi ? 1 : 2},
                       {"priority", int(WINDOW_PRIORITY_TITLE)},
                       {"client_area", true},
                       {"cursor", true},
                       {"capture_cursor", true},
                       {"force_sdr", true}});
    // Prime off-air: publishing the scene to make OBS initialize capture
    // would briefly put the entire monitor into the replay/recording.
    obs_source_inc_showing(src.get());
    std::unique_ptr<obs_source_t, Drop<obs_source_dec_showing>> showing(src.get());
    for (int i = 0; i < 60 && !obs_source_get_width(src.get()); i++)
      Sleep(50);
    if (!obs_source_get_width(src.get())) {
      if (!w && !dxgi) {
        showing.reset();
        src.reset();
        return select(t, true);
      }
      throw std::runtime_error("Capture unavailable");
    }
    auto filter = source("trex_capture_focus", "Capture area", J::object());
    auto f = static_cast<CaptureFocus *>(obs_obj_get_data(filter.get()));
    check(f, "Capture effect unavailable");
    f->window = window;
    if (window)
      GetWindowThreadProcessId(window, &f->pid);
    if (!IsRectEmpty(&area)) {
      f->area = area;
      f->displayWidth = screen.right - screen.left;
      f->displayHeight = screen.bottom - screen.top;
      check(f->displayWidth == obs_source_get_width(src.get()) &&
                f->displayHeight == obs_source_get_height(src.get()),
            "Display resolution changed. Reselect the area.");
      OffsetRect(&area, screen.left, screen.top);
      screen = area;
    }
    obs_source_filter_add(src.get(), filter.get());
    check(obs_filter_get_parent(filter.get()) == src.get(), "Capture area filter");
    auto item = obs_scene_add(next.get(), src.get());
    check(item, "scene add");
    obs_video_info v{};
    check(obs_get_video_info(&v), "video info");
    vec2 bounds{};
    bounds.x = float(v.base_width);
    bounds.y = float(v.base_height);
    obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
    obs_sceneitem_set_bounds(item, &bounds);
    indicator.open(screen, false);
    obs_set_output_source(0, obs_scene_get_source(next.get()));
    scene = std::move(next);
    monitor = nextMonitor;
    focus = f;
    pressed = false;
    method = dxgi ? "DXGI" : "WGC";
  }

  void tick(bool highlight, bool zoom) {
    if (!focus)
      return;
    auto &f = *focus;
    RECT screen{};
    bool active = !picker.hwnd;
    if (f.window) {
      active = active && client(f.window, screen) &&
               GetAncestor(GetForegroundWindow(), GA_ROOT) == f.window;
    } else {
      MONITORINFO info{sizeof(info)};
      active = active && GetMonitorInfoW(monitor, &info);
      screen = info.rcMonitor;
      if (f.displayWidth) {
        active = active && screen.right - screen.left == LONG(f.displayWidth) &&
                 screen.bottom - screen.top == LONG(f.displayHeight);
        auto r = f.area;
        OffsetRect(&r, screen.left, screen.top);
        screen = r;
      }
    }
    indicator.place(screen, active);
    bool down = (highlight || zoom) &&
                ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000);
    bool click = down && !pressed;
    pressed = down;
    CURSORINFO cursor{sizeof(cursor)};
    bool inside = active && (highlight || zoom) && GetCursorInfo(&cursor) &&
                  (cursor.flags & CURSOR_SHOWING) && PtInRect(&screen, cursor.ptScreenPos);
    if (inside) {
      HWND at = GetAncestor(WindowFromPoint(cursor.ptScreenPos), GA_ROOT);
      DWORD affinity = 0;
      inside = (!f.window || at == f.window) &&
               !(at && GetWindowDisplayAffinity(at, &affinity) && affinity);
    }
    std::lock_guard guard(f.lock);
    auto &s = f.input;
    s.visible = inside;
    s.highlight = highlight;
    s.zoom = zoom;
    if (!active || !(highlight || zoom))
      s.click = 0;
    if (inside) {
      s.x = float(cursor.ptScreenPos.x - screen.left) / (screen.right - screen.left);
      s.y = float(cursor.ptScreenPos.y - screen.top) / (screen.bottom - screen.top);
      if (click) {
        s.clickX = s.x;
        s.clickY = s.y;
        s.click = GetTickCount64();
      }
    }
  }
};
