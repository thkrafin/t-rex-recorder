#pragma once
#include "core-capture/capture.hpp"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <objbase.h>
#include <mmdeviceapi.h>

struct Audio {
  decltype(source("", "", {})) desktop, mic;
  bool split;

private:
  const bool processOnly, agc;
  float gain = 1, base;
  std::atomic<float> micPeak{0}, systemPeak{0}, agcPeak{0};
  string profile = "Auto", effective = "Original", micName;
  bool gateOn = false;
  std::vector<decltype(source("", "", {}))> profileFilters;

  static string utf8(const wchar_t *text) {
    if (!text)
      return {};
    int size =
        WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1)
      return {};
    string out(size - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    return out;
  }

  static string lowerOf(string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    return text;
  }

  // A hands-free endpoint (AirPods, any Bluetooth or wired headset) delivers a
  // narrowband, already-processed signal that needs a different chain from the
  // laptop's array mic.
  static bool handsFree(const string &name) {
    auto text = lowerOf(name);
    for (const char *tag :
         {"airpod", "hands-free", "hands free", "hfp", "bluetooth", "headset"})
      if (text.find(tag) != string::npos)
        return true;
    return false;
  }

  // OBS can only report "Default" for the default endpoint, so ask MMDevice
  // which capture device it is really going to open.
  static string defaultMicName() {
    IMMDeviceEnumerator *enumerator = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void **>(&enumerator))) ||
        !enumerator)
      return {};
    string name;
    IMMDevice *device = nullptr;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eCapture, eConsole,
                                                      &device)) &&
        device) {
      IPropertyStore *store = nullptr;
      if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && store) {
        // PKEY_Device_FriendlyName, spelled out so we do not need propsys.lib.
        static const PROPERTYKEY friendly = {
            {0xa45c254e,
             0xdf1c,
             0x4efd,
             {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}},
            14};
        PROPVARIANT value;
        PropVariantInit(&value);
        if (SUCCEEDED(store->GetValue(friendly, &value)) &&
            value.vt == VT_LPWSTR)
          name = utf8(value.pwszVal);
        PropVariantClear(&value);
        store->Release();
      }
      device->Release();
    }
    enumerator->Release();
    return name;
  }

  static string micNameFor(const string &id) {
    if (id.empty() || id == "default")
      return defaultMicName();
    string found;
    visitDevices(true, [&](const char *key, const char *name) {
      if (id == key)
        found = name;
    });
    return found;
  }

  static void visitDevices(bool microphone, auto visit) {
    auto type = obs_get_latest_input_type_id(
        microphone ? "wasapi_input_capture" : "wasapi_output_capture");
    if (!type)
      return;
    auto props = own<obs_properties_destroy>(obs_get_source_properties(type));
    auto list = obs_properties_get(props.get(), "device_id");
    if (!list)
      return;
    for (size_t i = 0; i < obs_property_list_item_count(list); ++i)
      visit(obs_property_list_item_string(list, i),
            obs_property_list_item_name(list, i));
  }

  static void hold(std::atomic<float> &peak, float value) {
    float old = peak.load(std::memory_order_relaxed);
    while (old < value &&
           !peak.compare_exchange_weak(old, value, std::memory_order_relaxed)) {
    }
  }

  static void meter(void *context, obs_source_t *src, const audio_data *block,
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
    // UI polls and AGC updates run at different rates. Neither drains the
    // other's peaks, and we only scan each audio block once.
    if (src == self.mic.get()) {
      hold(self.micPeak, value);
      if (self.agc)
        hold(self.agcPeak, value);
    } else {
      hold(self.systemPeak, value);
    }
  }

  static float meterLevel(obs_source_t *src, std::atomic<float> &peak) {
    float value = peak.exchange(0, std::memory_order_relaxed);
    if (obs_source_muted(src))
      return 0;
    // OBS supplies pre-fader samples. Map -60 to 0 dBFS onto the full bar.
    value *= obs_source_get_volume(src);
    return value <= 0.001f ? 0.f : std::min(1.f, 1.f + std::log10(value) / 3.f);
  }

public:
  static J devices() {
    J result = {{"mics", J::array()}, {"speakers", J::array()}};
    for (bool microphone : {true, false}) {
      auto &list = result[microphone ? "mics" : "speakers"];
      visitDevices(microphone, [&](const char *id, const char *name) {
        list.push_back({{"name", name}, {"id", id}});
      });
    }
    return result;
  }

  void setDevice(bool microphone, const string &id) {
    check(microphone || !processOnly,
          "Remove audioWindow to select a system audio device");
    bool found = false;
    visitDevices(microphone, [&](const char *key, const char *) {
      if (id == key)
        found = true;
    });
    check(found, "Audio device unavailable");
    // Updating the existing source retains its mute, filters and track routing.
    auto change = settings({{"device_id", id}});
    obs_source_update(microphone ? mic.get() : desktop.get(), change.get());
    if (microphone) {
      micPeak = 0;
      micName = micNameFor(id);
      setProfile(profile);
      if (agc) {
        agcPeak = 0;
        gain = 1;
        obs_source_set_volume(mic.get(), base);
      }
    } else {
      systemPeak = 0;
    }
  }

  void setProfile(const string &name) {
    check(name == "Auto" || name == "Built-in" || name == "AirPods" ||
              name == "Original",
          "Unknown mic profile");
    profile = name;
    effective = profile == "Auto" ? (handsFree(micName) ? "AirPods" : "Built-in")
                                  : profile;
    rebuildFilters();
  }

  // OBS applies audio filters in the order they are added, so this list is the
  // signal path: clean up the noise floor, shape the tone, even out the level,
  // then cap the peaks so AGC and the compressor can never clip the track.
  // The caller owns the returned filters and with them the chain's lifetime.
  static std::vector<decltype(source("", "", {}))>
  buildChain(obs_source_t *target, const string &effective, bool gate) {
    std::vector<decltype(source("", "", {}))> filters;
    auto add = [&](const char *id, const char *name, J config) {
      auto filter = source(id, name, std::move(config));
      obs_source_filter_add(target, filter.get());
      filters.push_back(std::move(filter));
    };

    if (effective == "Original") {
      if (gate)
        add("noise_gate_filter", "Gate", J::object());
      return filters;
    }

    const bool headset = effective == "AirPods";
    // Both mics are denoised by RNNoise: against steady room or fan noise it
    // measured 31 dB down, where Speex plateaus at 6 dB whatever the level.
    // Speex stays wired into the filter for anyone who prefers its gentler,
    // artifact-free style on band-limited Bluetooth speech.
    add("noise_suppress_filter_v2", "Noise suppression",
        {{"method", "rnnoise"}, {"suppress_level", -30}});
    if (gate)
      add("noise_gate_filter", "Gate", J::object());
    // A headset mic is hollow and dark, an array mic is dull and boxy.
    add("basic_eq_filter", "Tone",
        headset ? J{{"low", 2.0}, {"mid", 4.0}, {"high", 1.5}}
                : J{{"low", 1.0}, {"mid", 2.5}, {"high", 3.0}});
    add("compressor_filter", "Dynamics",
        headset ? J{{"ratio", 4.0},
                    {"threshold", -22.0},
                    {"attack_time", 4},
                    {"release_time", 120},
                    {"output_gain", 6.0}}
                : J{{"ratio", 3.0},
                    {"threshold", -18.0},
                    {"attack_time", 6},
                    {"release_time", 100},
                    {"output_gain", 4.0}});
    add("limiter_filter", "Ceiling", {{"threshold", -1.0}, {"release_time", 60}});
    return filters;
  }

  void rebuildFilters() {
    for (auto &filter : profileFilters)
      obs_source_filter_remove(mic.get(), filter.get());
    profileFilters.clear();
    profileFilters = buildChain(mic.get(), effective, gateOn);
  }

  J profileStatus() const {
    return {{"micProfile", profile},
            {"effectiveMicProfile", effective},
            {"micName", micName}};
  }

  J levels() {
    return {{"micLevel", meterLevel(mic.get(), micPeak)},
            {"systemLevel", meterLevel(desktop.get(), systemPeak)}};
  }

  void update() {
    if (!agc)
      return;
    float level = agcPeak.exchange(0, std::memory_order_relaxed);
    if (level < 0.01f)
      return;
    float desired = std::clamp(0.5f / level, 0.25f, 3.f);
    gain += (desired - gain) * (desired < gain ? 0.75f : 0.03f);
    obs_source_set_volume(mic.get(), base * gain);
  }

  ~Audio() {
    obs_source_remove_audio_capture_callback(mic.get(), meter, this);
    obs_source_remove_audio_capture_callback(desktop.get(), meter, this);
  }

  Audio(const J &c)
      : desktop(c.contains("audioWindow")
                    ? source("wasapi_process_output_capture", "Desktop",
                             {{"window", c.at("audioWindow")}})
                    : source("wasapi_output_capture", "Desktop",
                             {{"device_id", c.value("systemDevice", "default")}})),
        mic(source("wasapi_input_capture", "Microphone",
                   {{"device_id", c.value("micDevice", "default")}})),
        split(c.value("split", false)), processOnly(c.contains("audioWindow")),
        agc(c.value("agc", true)), base(c.value("micGain", 1.f)) {
    obs_source_set_audio_mixers(desktop.get(), 1);
    obs_source_set_audio_mixers(mic.get(), split ? 2 : 1);
    obs_source_set_volume(desktop.get(), c.value("sharp", false)
                                             ? 1.f
                                             : c.value("desktopGain", 0.72f));
    obs_source_set_muted(desktop.get(), !c.value("system", true));
    obs_source_set_volume(mic.get(), base);
    obs_source_set_muted(mic.get(), c.value("mute", false));
    micName = micNameFor(c.value("micDevice", "default"));
    gateOn = c.value("gate", false);
    try {
      setProfile(c.value("micProfile", "Auto"));
    } catch (const std::exception &) {
      profile = "Auto";
      effective = "Original";
      rebuildFilters();
    }
    obs_set_output_source(1, desktop.get());
    obs_set_output_source(2, mic.get());
    obs_source_add_audio_capture_callback(mic.get(), meter, this);
    obs_source_add_audio_capture_callback(desktop.get(), meter, this);
  }
};
