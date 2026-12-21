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
      auto dir = fs::absolute("../../core/" + id);
      obs_module_t *m = nullptr;
      if (obs_open_module(&m, (dir / (id + ".dll")).string().c_str(),
                          (dir / "data").string().c_str()) != 0 ||
          !obs_init_module(m))
        std::cerr << "Unavailable: " << id << "\n";
    }
    obs_post_load_modules();
  }
};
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
      if (!key.empty() && key != "invalid")
        out.push_back({{"window", w},
                       {"key", key},
                       {"name", obs_property_list_item_name(p, i)}});
    }
  }
  return out;
}
struct Capture {
  decltype(own<obs_scene_release>(obs_scene_create(nullptr))) scene;
  string method;
  void select(J t, bool dxgi = false) {
    bool w = t.at("window");
    check(!w || !dxgi, "DXGI requires a monitor");
    auto type =
        obs_get_latest_input_type_id(w ? "window_capture" : "monitor_capture");
    auto next = own<obs_scene_release>(obs_scene_create_private("Canvas"));
    auto src = source(type, "Screen",
                      {{w ? "window" : "monitor_id", t.at("key")},
                       {"method", dxgi ? 1 : 2},
                       {"cursor", true},
                       {"capture_cursor", true},
                       {"force_sdr", true}});
    auto item = obs_scene_add(next.get(), src.get());
    check(item, "scene add");
    obs_video_info v{};
    check(obs_get_video_info(&v), "video info");
    vec2 bounds{};
    bounds.x = float(v.base_width);
    bounds.y = float(v.base_height);
    obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
    obs_sceneitem_set_bounds(item, &bounds);
    obs_set_output_source(0, obs_scene_get_source(next.get()));
    for (int i = 0; i < 60 && !obs_source_get_width(src.get()); i++)
      Sleep(50);
    if (!obs_source_get_width(src.get())) {
      obs_set_output_source(0, scene ? obs_scene_get_source(scene.get())
                                     : nullptr);
      if (!w && !dxgi)
        return select(t, true);
      throw std::runtime_error("capture unavailable");
    }
    scene = std::move(next);
    method = dxgi ? "DXGI" : "WGC";
  }
};
