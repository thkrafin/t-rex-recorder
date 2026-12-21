#pragma once
#include "core-capture/capture.hpp"
struct Audio {
  decltype(source("", "", {})) desktop, mic;
  bool split;
  bool agc = false;
  std::atomic<float> peak{0};
  float gain = 1, base = 1;
  static void meter(void *context, obs_source_t *, const audio_data *block,
                    bool muted) {
    if (muted)
      return;
    auto &self = *static_cast<Audio *>(context);
    float value = 0;
    for (int channel = 0; channel < 2; channel++)
      if (block->data[channel]) {
        auto samples = reinterpret_cast<const float *>(block->data[channel]);
        for (uint32_t i = 0; i < block->frames; i++)
          value = std::max(value, std::abs(samples[i]));
      }
    float old = self.peak.load();
    while (old < value && !self.peak.compare_exchange_weak(old, value)) {
    }
  }
  void update() {
    if (!agc)
      return;
    float level = peak.exchange(0);
    if (level < 0.01f)
      return;
    float desired = std::clamp(0.5f / level, 0.25f, 3.f);
    gain += (desired - gain) * (desired < gain ? 0.75f : 0.03f);
    obs_source_set_volume(mic.get(), base * gain);
  }
  ~Audio() {
    if (agc)
      obs_source_remove_audio_capture_callback(mic.get(), meter, this);
  }
  Audio(J c)
      : desktop(source(c.contains("audioWindow")
                           ? "wasapi_process_output_capture"
                           : "wasapi_output_capture",
                       "Desktop",
                       {{"device_id", "default"},
                        {"window", c.value("audioWindow", "")}})),
        mic(source("wasapi_input_capture", "Microphone",
                   {{"device_id", "default"}})),
        split(c.value("split", true)) {
    obs_source_set_audio_mixers(desktop.get(), 1);
    obs_source_set_audio_mixers(mic.get(), split ? 2 : 1);
    obs_source_set_volume(desktop.get(), c.value("desktopGain", 1.f));
    base = c.value("micGain", 1.f);
    obs_source_set_volume(mic.get(), base);
    obs_source_set_muted(mic.get(), c.value("mute", false));
    if (c.value("gate", false)) {
      auto gate = source("noise_gate_filter", "Gate", J::object());
      obs_source_filter_add(mic.get(), gate.get());
    }
    obs_set_output_source(1, desktop.get());
    obs_set_output_source(2, mic.get());
    agc = c.value("agc", false);
    if (agc)
      obs_source_add_audio_capture_callback(mic.get(), meter, this);
  }
};
