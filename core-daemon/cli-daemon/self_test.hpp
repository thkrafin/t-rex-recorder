#pragma once
#include "recording.hpp"

inline fs::path testControls() {
  auto temp = fs::temp_directory_path() /
              ("T-Rex-test-" + std::to_string(GetCurrentProcessId()) + "-" +
               std::to_string(GetTickCount64()));
  check(fs::create_directory(temp), "Create isolated test directory");
  std::cout << "Test directory: " << Output::utf8(temp) << std::endl;
  Preferences prefs(temp);
  prefs.save({{"bookmark", int('D')}, {"duration", 120}});
  prefs.save({{"duration", 60}});
  Preferences saved(temp);
  check(saved.config.at("bookmark") == int('D') &&
            saved.config.at("duration") == 60,
        "Persisted shortcut survived unrelated setting change");

  using Action = RecordingTimer::Action;
  RecordingTimer timer;
  timer.toggle(3, 1200);
  check(timer.counting(1201) == 3 && timer.counting(3200) == 1 &&
            timer.due(4199, 999, false, 0, 0) == Action::None,
        "Countdown follows a monotonic deadline");
  timer.toggle(3, 4199);
  check(timer.due(8000, 1000, false, 0, 0) == Action::None,
        "Cancelled countdown fired");
  timer.toggle(3, 9000);
  check(timer.due(12400, 900, false, 0, 0) == Action::Start &&
            timer.due(12500, 901, true, 0, 0) == Action::None,
        "Late countdown tick must start exactly once");
  auto first = Appointment::parse("2032-02-29 11:30");
  auto last = Appointment::parse("2032-02-29 12:30");
  timer.set(first.text, last.text, false, first.when - 60);
  for (auto invalid : {"2031-02-29 11:30", "2032-02-29 12:30",
                       "2032-02-29 11:29", "2032-02-29 25:00", "11:30"}) {
    bool rejected = false;
    try {
      timer.set(invalid, last.text, false, first.when - 60);
    } catch (const std::runtime_error &) {
      rejected = true;
    }
    check(rejected, "Invalid schedule accepted");
  }
  check(timer.due(1, first.when - 1, false, 0, 0) == Action::None &&
            timer.due(2, first.when, false, 0, 0) == Action::Start &&
            timer.due(3, last.when, true, 0, 0) == Action::Stop,
        "Schedule must survive invalid edits and stop even while paused");
  timer.set(first.text, last.text, false, first.when - 60);
  check(timer.due(4, last.when + 1, false, 0, 0) == Action::Missed &&
            timer.due(5, last.when + 2, false, 0, 0) == Action::None,
        "Do not record after a missed schedule");
  timer.set(first.text, last.text, false, first.when - 60);
  timer.set("", "", false, first.when - 30);
  check(timer.due(6, first.when, false, 0, 0) == Action::None,
        "Schedule cancellation");
  return temp;
}

inline void checkResumedMedia(const fs::path &tools, const fs::path &file,
                              bool audioOnly, double pausedAt) {
  auto probe = file;
  probe += L".probe.json";
  check(clip_recovery::run(
            tools / "ffprobe.exe",
            L"-v error -show_packets -show_entries "
            L"packet=codec_type,pts_time -of json -o " +
                clip_recovery::quote(probe) + L" -i " + clip_recovery::quote(file),
            std::atomic_bool{false}),
        "Probe resumed recording");
  auto report = J::parse(std::ifstream(probe));
  bool resumed = false;
  for (const auto &packet : report.at("packets")) {
    bool video = packet.at("codec_type") == "video";
    check(!audioOnly || !video, "Audio-only file contained video");
    if (video != audioOnly && packet.contains("pts_time") &&
        std::stod(packet.at("pts_time").get<string>()) > pausedAt)
      resumed = true;
  }
  check(resumed, "No media packets after resuming");
}

inline void testNotesAndRecovery(Output &output, const fs::path &tools,
                                 const fs::path &testRoot) {
  Recording session(output, {{"audioOnly", true}, {"duration", 2}});
  session.toggle(GetTickCount64());
  session.tick(GetTickCount64(), std::time(nullptr));
  check(!output.replayReady(), "Audio-only recording must suspend replay");
  Sleep(1200);
  output.pause(true);
  auto pausedAt = output.elapsed();
  session.mark("Chapter 1");
  Sleep(1050);
  check(output.paused() && output.elapsed() == pausedAt &&
            !session.tick(GetTickCount64(), std::time(nullptr)),
        "A pause must not consume the duration limit");
  session.mark("");
  output.pause(false);
  Sleep(1200);
  check(session.tick(GetTickCount64(), std::time(nullptr)) && !output.rec &&
            output.recorded.extension() == L".mka" &&
            fs::file_size(output.recorded) > 0,
        "Audio-only recording must auto-stop after resuming");
  check(output.replayReady(), "Audio-only stop must restore replay");
  checkResumedMedia(tools, output.recorded, true, double(pausedAt));
  auto notes = notesFor(output.recorded);
  auto saved = J::parse(std::ifstream(notes));
  check(saved == J::array({{{"seconds", pausedAt}, {"text", "Chapter 1"}},
                           {{"seconds", pausedAt}, {"text", ""}}}),
        "Bookmark and note timestamps exclude a pause");

  auto recovery = testRoot / "Recovery";
  fs::create_directories(recovery / "pending");
  auto partial = recovery / "pending" / "Recording-test.mka";
  fs::copy_file(output.recorded, partial);
  fs::copy_file(notes, notesFor(partial));
  auto result = clip_recovery::recover(tools, recovery);
  auto original = partial;
  original += L".original";
  check(!result.last.empty() && fs::file_size(result.last) > 0 &&
            fs::file_size(original) == fs::file_size(output.recorded) &&
            clip_recovery::pending(recovery).empty() &&
            J::parse(std::ifstream(notesFor(result.last))) == saved,
        "Audio and notes recovery: " + result.summary);
}

// The speech profiles are the only part of the recorder that shapes what the
// viewer hears, so they get both a structural check (which filters, in which
// order) and a behavioural one (does the chain actually remove noise).
inline void checkMicProfiles(const J &config) {
  for (const char *id : {"noise_suppress_filter_v2", "noise_gate_filter",
                         "basic_eq_filter", "compressor_filter",
                         "limiter_filter"}) {
    auto props = obs_get_source_properties(id);
    check(props != nullptr, string("Staged OBS build is missing filter ") + id);
    if (props)
      obs_properties_destroy(props);
  }

  Audio audio(config);
  auto chain = [&] {
    std::vector<string> ids;
    obs_source_enum_filters(
        audio.mic.get(),
        [](obs_source_t *, obs_source_t *filter, void *param) {
          static_cast<std::vector<string> *>(param)->push_back(
              obs_source_get_id(filter));
        },
        &ids);
    return ids;
  };
  auto method = [&] {
    auto filter = own<obs_source_release>(
        obs_source_get_filter_by_name(audio.mic.get(), "Noise suppression"));
    if (!filter)
      return string();
    auto settings_ = own<obs_data_release>(obs_source_get_settings(filter.get()));
    return string(obs_data_get_string(settings_.get(), "method"));
  };

  // Signals are applied in this order, so the vector reads as the signal path.
  const std::vector<string> shaped = {"noise_suppress_filter_v2",
                                      "basic_eq_filter", "compressor_filter",
                                      "limiter_filter"};
  audio.setProfile("Original");
  check(chain().empty(), "Original profile must leave the mic untouched");
  audio.setProfile("Built-in");
  check(chain() == shaped && method() == "rnnoise",
        "Built-in profile: rnnoise, tone, dynamics, ceiling");
  audio.setProfile("AirPods");
  check(chain() == shaped && method() == "rnnoise",
        "AirPods profile: rnnoise, tone, dynamics, ceiling");
  audio.setProfile("Auto");
  check(chain() == shaped, "Auto profile must shape the mic on any device");
  bool rejected = false;
  try {
    audio.setProfile("Podcast");
  } catch (const std::runtime_error &) {
    rejected = true;
  }
  check(rejected, "Unknown mic profile must be rejected");

  struct Level {
    double energy = 0, samples = 0;
  } level;
  // A submix line has no capture thread, so the only audio it ever sees is
  // what this test pushes through it.
  auto holder = source("audio_line", "Mic probe", J::object());
  obs_source_add_audio_capture_callback(
      holder.get(),
      [](void *param, obs_source_t *, const audio_data *block, bool) {
        auto &out = *static_cast<Level *>(param);
        for (int channel = 0; channel < 2; channel++) {
          if (!block->data[channel])
            continue;
          auto samples = reinterpret_cast<const float *>(block->data[channel]);
          for (uint32_t i = 0; i < block->frames; i++)
            out.energy += double(samples[i]) * samples[i];
          out.samples += block->frames;
        }
      },
      &level);

  // Two deterministic noise beds, both normalised to an RMS of 0.144: broadband
  // hiss, which is the hardest case for any denoiser, and a low-passed bed that
  // behaves like room hum or a laptop fan.
  auto bed = [](bool colored) {
    std::vector<float> data(48000);
    unsigned seed = 12345;
    float low = 0;
    double energy = 0;
    for (auto &sample : data) {
      seed = seed * 1664525u + 1013904223u;
      const float white = float((seed >> 8) & 0xffff) / 32768.f - 1.f;
      low += (colored ? 0.1f : 1.f) * (white - low);
      sample = low;
      energy += double(sample) * sample;
    }
    const float scale = float(0.144 / std::sqrt(energy / data.size()));
    for (auto &sample : data)
      sample *= scale;
    return data;
  };
  const auto hiss = bed(false), room = bed(true);

  uint64_t stamp = os_gettime_ns();
  auto noise = [&](const std::vector<float> &data, int milliseconds) {
    constexpr uint32_t rate = 48000, block = rate / 100;
    std::vector<float> left(block), right(block);
    size_t cursor = 0;
    for (int i = 0; i < milliseconds / 10; i++) {
      for (uint32_t s = 0; s < block; s++)
        left[s] = right[s] = data[cursor++ % data.size()];
      obs_source_audio block_audio{};
      block_audio.format = AUDIO_FORMAT_FLOAT_PLANAR;
      block_audio.speakers = SPEAKERS_STEREO;
      block_audio.samples_per_sec = rate;
      block_audio.frames = block;
      block_audio.data[0] = reinterpret_cast<const uint8_t *>(left.data());
      block_audio.data[1] = reinterpret_cast<const uint8_t *>(right.data());
      block_audio.timestamp = stamp;
      stamp += uint64_t(block) * 1000000000ULL / rate;
      obs_source_output_audio(holder.get(), &block_audio);
    }
  };

  std::vector<decltype(source("", "", {}))> probeChain;
  auto apply = [&](const string &effective) {
    for (auto &filter : probeChain)
      obs_source_filter_remove(holder.get(), filter.get());
    probeChain = Audio::buildChain(holder.get(), effective, false);
  };
  auto measure = [&](const char *profile, const std::vector<float> &data) {
    apply(profile); // Original, Built-in and AirPods are effective names
    level = {};
    noise(data, 300); // let the denoiser settle
    level = {};
    noise(data, 500);
    return std::sqrt(level.energy / std::max(level.samples, 1.0));
  };
  auto suppressOnly = [&](const char *method, int level_db,
                          const std::vector<float> &data) {
    for (auto &filter : probeChain)
      obs_source_filter_remove(holder.get(), filter.get());
    probeChain.clear();
    auto only = source("noise_suppress_filter_v2", "Noise suppression",
                       {{"method", method}, {"suppress_level", level_db}});
    obs_source_filter_add(holder.get(), only.get());
    probeChain.push_back(std::move(only));
    level = {};
    noise(data, 300);
    level = {};
    noise(data, 500);
    return std::sqrt(level.energy / std::max(level.samples, 1.0));
  };

  std::string report = "Mic profile probe (input RMS 0.144):";
  double hissOriginal = 0, hissBuiltIn = 0, hissHeadset = 0;
  double roomOriginal = 0, roomBuiltIn = 0, roomHeadset = 0;
  for (const auto &[name, data] :
       {std::pair{"hiss", &hiss}, std::pair{"room", &room}}) {
    const double original = measure("Original", *data);
    const double builtIn = measure("Built-in", *data);
    const double airpods = measure("AirPods", *data);
    if (data == &hiss) {
      hissOriginal = original;
      hissBuiltIn = builtIn;
      hissHeadset = airpods;
    } else {
      roomOriginal = original;
      roomBuiltIn = builtIn;
      roomHeadset = airpods;
    }
    report += " " + string(name) + " original=" + std::to_string(original) +
              " built-in=" + std::to_string(builtIn) +
              " airpods=" + std::to_string(airpods) + " | denoiser rnnoise=" +
              std::to_string(suppressOnly("rnnoise", -30, *data)) +
              " speex=" + std::to_string(suppressOnly("speex", -45, *data));
  }
  std::cout << report << std::endl;

  // The harness has to reproduce the pushed level before any of this means
  // anything, and broadband hiss is the one bed no denoiser can fully beat.
  check(hissOriginal > 0.13 && hissOriginal < 0.16,
        "Probe must measure the noise it pushed");
  check(roomBuiltIn < roomOriginal * 0.3,
        "Built-in profile must remove steady room noise");
  check(roomHeadset < roomOriginal * 0.5,
        "AirPods profile must remove steady room noise");
  check(hissBuiltIn < hissOriginal * 1.6 && hissHeadset < hissOriginal * 1.6,
        "Neither profile may pump up broadband hiss");

  obs_set_output_source(1, nullptr);
  obs_set_output_source(2, nullptr);
}
