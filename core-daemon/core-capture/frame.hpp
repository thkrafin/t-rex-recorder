#pragma once
#include "camera_person.hpp"

inline constexpr std::array<const char *, 4> cameraFrames{
    "Plain", "Nord", "Gruvbox", "Tokyo Night"};

// All passes see the same square crop. Mirroring and positioning happen
// downstream, so a moving subject aligns in both the preview and the scene.
inline constexpr char frameEffect[] = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform float style;
uniform texture2d personMask;
uniform texture2d backdrop;
uniform float tracked;
sampler_state linearClamp { Filter = Linear; AddressU = Clamp; AddressV = Clamp; };
struct Vertex { float4 pos : POSITION; float2 uv : TEXCOORD0; };
Vertex VS(Vertex v) { v.pos = mul(float4(v.pos.xyz, 1.0), ViewProj); return v; }
float4 ReducePS(Vertex v) : TARGET {
    return image.Sample(linearClamp, v.uv);
}

float Keep(float2 uv) {
    if (tracked < 0.5) {
        float head = length((uv - float2(0.5,0.42)) / float2(0.275,0.40));
        float shoulders = length((uv - float2(0.5,1.08)) / float2(0.47,0.40));
        return 1.0 - smoothstep(0.84,1.20,min(head,shoulders));
    }
    return smoothstep(0.12,0.72,personMask.Sample(linearClamp, uv).r);
}

// Downsample only background colors. Carry their weights in alpha so the
// final blur can normalize at silhouettes instead of smearing hair into walls.
float4 BackgroundTap(float2 uv) {
    return float4(image.Sample(linearClamp,uv).rgb,1.0) * (1.0 - Keep(uv));
}
float4 BackgroundPS(Vertex v) : TARGET {
    float2 dx = float2(1.0 / 256.0,0.0);
    float2 dy = dx.yx;
    return 0.25 * (BackgroundTap(v.uv - dx - dy) + BackgroundTap(v.uv + dx - dy)
                 + BackgroundTap(v.uv - dx + dy) + BackgroundTap(v.uv + dx + dy));
}
float4 BlurRow(float2 uv) {
    float2 dx = float2(1.36 / 64.0,0.0);
    return backdrop.Sample(linearClamp,uv - dx)
         + backdrop.Sample(linearClamp,uv) * 2.0
         + backdrop.Sample(linearClamp,uv + dx);
}
float4 Frame(float2 uv, float4 face) {
    float2 p = 2.0 * uv - 1.0;
    float radius = style < 1.5 ? 1.0 : (style < 2.5 ? 0.14 : 0.34);
    float2 q = abs(p) - (1.0 - radius);
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
    float aa = max(0.003, abs(ddx(d)) + abs(ddy(d)));
    float coverage = 1.0 - smoothstep(-aa, 0.0, d);
    float3 rim = float3(0.54, 0.75, 0.83);
    if (style > 2.5) {
        rim = lerp(float3(0.48,0.64,0.97),float3(0.73,0.60,0.97),uv.y);
    } else if (style > 1.5) {
        // Champagne glass: a fine outer catchlight, translucent body and
        // inner bevel. The soft diagonal reflection follows the rounded rim.
        float t = saturate(-d / 0.055);
        float light = saturate(1.0 - 0.30 * uv.x - 0.58 * uv.y);
        float glint = 1.0 - smoothstep(0.0,0.24,abs(uv.x + uv.y * 0.72 - 0.81));
        float edge = 1.0 - smoothstep(0.04,0.32,t);
        float inner = smoothstep(0.52,0.82,t) * (1.0 - smoothstep(0.82,1.0,t));
        float3 gold = lerp(float3(0.64,0.39,0.13),float3(1.0,0.85,0.52),light);
        rim = lerp(gold,face.rgb,0.14);
        rim = lerp(rim,float3(1.0,0.96,0.80),
                   saturate(0.82 * edge + 0.42 * inner + 0.46 * glint));
        rim *= 1.0 - 0.30 * smoothstep(0.84,1.0,t);
    }
    float border = style < 0.5 ? 0.0 : smoothstep(-0.055-aa,-0.055,d);
    return coverage * lerp(face, float4(rim,1.0), border);
}
float4 PS(Vertex v) : TARGET {
    return Frame(v.uv, image.Sample(linearClamp, v.uv));
}
float4 PortraitPS(Vertex v) : TARGET {
    float4 face = image.Sample(linearClamp, v.uv);
    float2 dy = float2(0.0,1.36 / 64.0);
    float4 bg = BlurRow(v.uv - dy) + 2.0 * BlurRow(v.uv) + BlurRow(v.uv + dy);
    float strength = (1.0 - Keep(v.uv)) * smoothstep(0.0,0.20,bg.a);
    face.rgb = lerp(face.rgb, bg.rgb / max(bg.a,0.001), strength);
    return Frame(v.uv,face);
}
technique Draw { pass { vertex_shader = VS(v); pixel_shader = PS(v); } }
technique Reduce { pass { vertex_shader = VS(v); pixel_shader = ReducePS(v); } }
technique Background { pass { vertex_shader = VS(v); pixel_shader = BackgroundPS(v); } }
technique Portrait { pass { vertex_shader = VS(v); pixel_shader = PortraitPS(v); } }
)";

struct CameraFrameFilter {
  obs_source_t *source;
  gs_effect_t *effect;
  gs_eparam_t *style;
  std::atomic<int> selected;
  gs_eparam_t *maskParam, *trackedParam, *backdropParam;
  fs::path modelPath;
  std::unique_ptr<CameraPerson> person;
  std::atomic<bool> enabled{false};
  std::atomic<const char *> status{"loading"};

  // Graphics-thread state. Stage a reduced RGBA frame and map it on a later
  // tick, after the GPU has finished. Never read back the full camera image.
  gs_texrender_t *reduced = nullptr, *background = nullptr;
  gs_stagesurf_t *stage = nullptr;
  gs_texture_t *mask = nullptr;
  uint64_t lastFrame = 0, startedAt = 0, stagedAt = 0, submittedAt = 0, maskAt = 0;
  bool staged = false, ready = false;

  void setBlur(bool value) {
    if (value && !person)
      person = std::make_unique<CameraPerson>(modelPath);
    enabled = value;
  }

  void bindMask() const {
    gs_effect_set_float(trackedParam, maskAt ? 1.f : 0.f);
    gs_effect_set_texture(maskParam, maskAt ? mask : nullptr);
  }

  bool pass(gs_texrender_t *target, uint32_t size, const char *technique) {
    gs_texrender_reset(target);
    if (!gs_texrender_begin(target, size, size))
      return false;
    gs_ortho(0, float(size), 0, float(size), -100, 100);
    bool ok = obs_source_process_filter_begin(source, GS_RGBA,
                                               OBS_NO_DIRECT_RENDERING);
    if (ok) {
      gs_blend_state_push();
      gs_enable_blending(false);
      if (target == background)
        bindMask();
      obs_source_process_filter_tech_end(source, effect, size, size, technique);
      gs_blend_state_pop();
    }
    gs_texrender_end(target);
    return ok;
  }

  void updateMask(uint64_t now) {
    using State = CameraPerson::State;
    auto phase = person->phase();
    if (phase == State::Loading)
      return;
    if (phase == State::Unsupported) {
      maskAt = 0;
      status = "center";
      return;
    }
    constexpr auto side = CameraPerson::side;
    if (!reduced) {
      reduced = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
      stage = gs_stagesurface_create(side, side, GS_RGBA);
      mask = gs_texture_create(side, side, GS_R32F, 1, nullptr, GS_DYNAMIC);
    }
    if (!stage || !mask) {
      status = "center";
      return;
    }
    if (phase == State::Result) {
      person->receive(mask);
      maskAt = submittedAt;
    }
    // Discard stale work after a pause or toggle rather than projecting the
    // last known silhouette onto a different frame indefinitely.
    if (maskAt && now - maskAt > 300000000)
      maskAt = 0;
    if (staged && phase != State::Pending) {
      if (now - stagedAt < 100000000 && person->submit(stage))
        submittedAt = stagedAt;
      staged = false;
    }
    // Bound readback to the usual webcam rate, independently of output fps.
    if (now - stagedAt >= 33000000 && pass(reduced, side, "Reduce")) {
      gs_stage_texture(stage, gs_texrender_get_texture(reduced));
      stagedAt = now;
      staged = true;
    }
    status = maskAt ? "person" : (now - startedAt > 300000000 ? "center" : "loading");
  }

  void render() {
    if (enabled) {
      auto now = obs_get_video_frame_time();
      if (lastFrame != now) {
        if (!lastFrame)
          startedAt = now;
        lastFrame = now;
        if (!background)
          background = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
        updateMask(now);
        ready = pass(background, 64, "Background");
        if (!ready)
          status = "off";
      }
    } else if (lastFrame) {
      ready = staged = false;
      lastFrame = maskAt = submittedAt = stagedAt = 0;
      status = "loading";
    }
    if (!obs_source_process_filter_begin(source, GS_RGBA,
                                         OBS_ALLOW_DIRECT_RENDERING))
      return;
    gs_effect_set_float(style, float(selected.load()));
    if (ready) {
      bindMask();
      gs_effect_set_texture(backdropParam, gs_texrender_get_texture(background));
    }
    obs_source_process_filter_tech_end(source, effect, 0, 0,
                                       ready ? "Portrait" : "Draw");
  }

  static void registerType() {
    obs_source_info info{};
    info.id = "trex_camera_frame";
    info.type = OBS_SOURCE_TYPE_FILTER;
    info.output_flags = OBS_SOURCE_VIDEO;
    info.get_name = [](void *) { return "T-Rex camera frame"; };
    info.create = [](obs_data_t *data, obs_source_t *source) -> void * {
      obs_enter_graphics();
      auto effect = gs_effect_create(frameEffect, "trex-frame.effect", nullptr);
      auto style =
          effect ? gs_effect_get_param_by_name(effect, "style") : nullptr;
      auto self = style ? new (std::nothrow) CameraFrameFilter{
                              source, effect, style,
                              int(obs_data_get_int(data, "style")),
                              gs_effect_get_param_by_name(effect, "personMask"),
                              gs_effect_get_param_by_name(effect, "tracked"),
                              gs_effect_get_param_by_name(effect, "backdrop")}
                        : nullptr;
      if (!self && effect)
        gs_effect_destroy(effect);
      obs_leave_graphics();
      return self;
    };
    info.destroy = [](void *p) {
      auto self = static_cast<CameraFrameFilter *>(p);
      obs_enter_graphics();
      gs_texrender_destroy(self->reduced);
      gs_texrender_destroy(self->background);
      gs_stagesurface_destroy(self->stage);
      gs_texture_destroy(self->mask);
      gs_effect_destroy(self->effect);
      obs_leave_graphics();
      delete self;
    };
    info.update = [](void *p, obs_data_t *data) {
      static_cast<CameraFrameFilter *>(p)->selected =
          int(obs_data_get_int(data, "style"));
    };
    info.video_render = [](void *p, gs_effect_t *) {
      static_cast<CameraFrameFilter *>(p)->render();
    };
    obs_register_source(&info);
  }
};
