#pragma once
#include <cmath>
#include <graphics/vec4.h>

// Sample the selected pixels only, then apply the animated viewport and the
// teaching pointer in the same pass. The camera sits above this source.
inline constexpr char focusEffect[] = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform float4 viewRect;
uniform float4 sampleLimits;
uniform float4 pointerInfo;
uniform float4 pulseInfo;
uniform float2 viewport;
sampler_state linearClamp { Filter = Linear; AddressU = Clamp; AddressV = Clamp; };
struct Vertex { float4 pos : POSITION; float2 uv : TEXCOORD0; };
Vertex VS(Vertex v) { v.pos = mul(float4(v.pos.xyz, 1.0), ViewProj); return v; }
float4 PS(Vertex v) : TARGET {
    float2 uv = viewRect.xy + v.uv * viewRect.zw;
    float4 pixel = image.Sample(linearClamp, clamp(uv, sampleLimits.xy, sampleLimits.zw));
    float2 p = v.uv * viewport;
    float d = length(p - pointerInfo.xy);
    float halo = 1.0 - smoothstep(19.0, 21.0, d);
    float rim = 1.0 - smoothstep(0.5, 1.8, abs(d - 20.0));
    float pulse = 1.0 - smoothstep(0.5, 2.0, abs(length(p - pulseInfo.xy) - pulseInfo.z));
    pixel.rgb = lerp(pixel.rgb, float3(1.0, 0.84, 0.42), pointerInfo.z * (0.17 * halo + 0.72 * rim));
    pixel.rgb = lerp(pixel.rgb, float3(0.49, 1.0, 0.81), pulseInfo.w * pulse);
    return pixel;
}
technique Draw { pass { vertex_shader = VS(v); pixel_shader = PS(v); } }
)";

struct CaptureFocus {
  obs_source_t *source;
  gs_effect_t *effect;
  gs_eparam_t *viewRect, *sampleLimits, *pointerInfo, *pulseInfo, *viewport;
  HWND window = nullptr;
  DWORD pid = 0;
  // All dimensions are physical pixels, relative to the selected display.
  RECT area{};
  uint32_t displayWidth = 0, displayHeight = 0;
  struct Input {
    float x = 0, y = 0, clickX = 0, clickY = 0;
    bool highlight = false, zoom = false, visible = false;
    ULONGLONG click = 0;
  } input;
  std::mutex lock;
  ULONGLONG last = 0;
  float zoom = 0, panX = 0, panY = 0;

  static void registerType() {
    obs_source_info info{};
    info.id = "trex_capture_focus";
    info.type = OBS_SOURCE_TYPE_FILTER;
    info.output_flags = OBS_SOURCE_VIDEO;
    info.get_name = [](void *) { return "T-Rex capture area"; };
    info.create = [](obs_data_t *, obs_source_t *source) -> void * {
      obs_enter_graphics();
      auto fx = gs_effect_create(focusEffect, "trex-focus.effect", nullptr);
      CaptureFocus *self = nullptr;
      if (fx) {
        self = new (std::nothrow) CaptureFocus{
            source, fx, gs_effect_get_param_by_name(fx, "viewRect"),
            gs_effect_get_param_by_name(fx, "sampleLimits"),
            gs_effect_get_param_by_name(fx, "pointerInfo"),
            gs_effect_get_param_by_name(fx, "pulseInfo"),
            gs_effect_get_param_by_name(fx, "viewport")};
        if (!self)
          gs_effect_destroy(fx);
      }
      obs_leave_graphics();
      return self;
    };
    info.destroy = [](void *p) {
      auto self = static_cast<CaptureFocus *>(p);
      obs_enter_graphics();
      gs_effect_destroy(self->effect);
      obs_leave_graphics();
      delete self;
    };
    info.get_width = [](void *p) -> uint32_t {
      auto &f = *static_cast<CaptureFocus *>(p);
      return f.displayWidth ? f.area.right - f.area.left
                            : obs_source_get_base_width(obs_filter_get_target(f.source));
    };
    info.get_height = [](void *p) -> uint32_t {
      auto &f = *static_cast<CaptureFocus *>(p);
      return f.displayHeight ? f.area.bottom - f.area.top
                             : obs_source_get_base_height(obs_filter_get_target(f.source));
    };
    info.video_render = [](void *p, gs_effect_t *) {
      static_cast<CaptureFocus *>(p)->render();
    };
    obs_register_source(&info);
  }

  void render() {
    auto target = obs_filter_get_target(source);
    if (!target)
      return;
    auto w = obs_source_get_base_width(target);
    auto h = obs_source_get_base_height(target);
    // A hotplug, rotation, or closed window must never reveal some other
    // content through a stale crop or OBS's window rematching logic.
    DWORD current = 0;
    if (!w || !h || (displayWidth && (w != displayWidth || h != displayHeight)) ||
        (window && (!GetWindowThreadProcessId(window, &current) || current != pid)))
      return;
    Input state;
    {
      std::lock_guard guard(lock);
      state = input;
    }
    auto now = GetTickCount64();
    auto age = state.click ? now - state.click : 3000ULL;
    bool hold = state.zoom && age < 1450;
    if (hold || zoom > 0) {
      // Integrate at the video frame rate, not at the IPC polling cadence.
      float dt = std::min(0.08f, float(now - last) / 1000);
      float blend = 1.f - std::exp(-(hold ? 12.f : 7.f) * dt);
      float goal = hold ? 0.36f : 0.f;
      zoom += (goal - zoom) * blend;
      auto offset = [goal](float click) {
        return std::clamp(click - (1.f - goal) * 0.5f, 0.f, goal);
      };
      panX += (offset(state.clickX) - panX) * blend;
      panY += (offset(state.clickY) - panY) * blend;
      if (!hold && zoom < 0.0002f)
        panX = panY = zoom = 0.f;
    }
    last = now;
    bool halo = state.visible && state.highlight;
    bool pulse = state.highlight && age < 440;
    if (!displayWidth && !zoom && !halo && !pulse) {
      obs_source_skip_video_filter(source);
      return;
    }
    if (!obs_source_process_filter_begin(source, GS_RGBA, OBS_NO_DIRECT_RENDERING))
      return;
    uint32_t width = displayWidth ? area.right - area.left : w;
    uint32_t height = displayHeight ? area.bottom - area.top : h;
    float scale = 1.f - zoom;
    vec4 view{};
    vec4_set(&view, (area.left + panX * width) / w, (area.top + panY * height) / h,
             scale * width / w, scale * height / h);
    // Clamp the linear sampler to pixel centers, even when a small region
    // is upscaled. Adjacent pixels outside the user selection stay private.
    vec4 limits{};
    vec4_set(&limits, (area.left + 0.5f) / w, (area.top + 0.5f) / h,
             (area.left + width - 0.5f) / w, (area.top + height - 0.5f) / h);
    vec2 size{};
    size.y = 1080.f;
    size.x = size.y * width / height;
    vec4 pointer{}, ripple{};
    vec4_set(&pointer, (state.x - panX) * size.x / scale,
             (state.y - panY) * size.y / scale, halo ? 1.f : 0.f, 0.f);
    float t = std::min(1.f, age / 440.f);
    vec4_set(&ripple, (state.clickX - panX) * size.x / scale,
             (state.clickY - panY) * size.y / scale, 12.f + 32.f * t,
             pulse ? 1.f - t : 0.f);
    gs_effect_set_vec4(viewRect, &view);
    gs_effect_set_vec4(sampleLimits, &limits);
    gs_effect_set_vec4(pointerInfo, &pointer);
    gs_effect_set_vec4(pulseInfo, &ripple);
    gs_effect_set_vec2(viewport, &size);
    obs_source_process_filter_end(source, effect, width, height);
  }
};
