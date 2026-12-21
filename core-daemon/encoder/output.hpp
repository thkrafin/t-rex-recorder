#pragma once
#include "audio-engine/audio.hpp"
inline J capabilities() {
  J ids = J::array();
  const char *id;
  for (size_t i = 0; obs_enum_encoder_types(i, &id); ++i)
    ids.push_back(id);
  return ids;
}
struct Output {
  using Encoder = std::unique_ptr<obs_encoder_t, Drop<obs_encoder_release>>;
  using Sink = std::unique_ptr<obs_output_t, Drop<obs_output_release>>;
  fs::path dir, file;
  J cfg;
  string active, ext, last, error;
  std::mutex mu;
  Encoder video, audio[2];
  Sink replay, rec;
  ULONGLONG started = 0, recordStart = 0;
  bool sharp = false;
  J replayOptions;
  static void saved(void *data, calldata_t *) {
    auto &self = *static_cast<Output *>(data);
    calldata_t cd{};
    auto ph = obs_output_get_proc_handler(self.replay.get());
    if (proc_handler_call(ph, "get_last_replay", &cd)) {
      auto path = calldata_string(&cd, "path");
      if (path)
        self.publish(fs::path(reinterpret_cast<const char8_t *>(path)));
    }
    calldata_free(&cd);
  }
  void publish(fs::path path) noexcept {
    try {
      std::lock_guard lock(mu);
      auto dst = dir / path.filename();
      if (MoveFileExW(path.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH))
        last = dst.string();
      else
        error = "Publish failed: " + std::to_string(GetLastError());
    } catch (...) {
      std::cerr << "Export failed\n";
    }
  }
  J mux() {
    return {{"muxer_settings",
             ext == "mp4"
                 ? "movflags=frag_keyframe+empty_moov+default_base_moof"
                 : ""}};
  }
  Sink make(const char *id, J j) {
    auto s = settings(j);
    auto out =
        own<obs_output_release>(obs_output_create(id, id, s.get(), nullptr));
    obs_output_set_video_encoder(out.get(), video.get());
    for (int i = 0; i < 2; i++)
      if (audio[i])
        obs_output_set_audio_encoder(out.get(), audio[i].get(), i);
    return out;
  }
  Output(fs::path root, J c, bool split, bool immediate)
      : dir(root / "Clips"), cfg(c), ext(c.value("container", "mp4")) {
    check(ext == "mp4" || ext == "mkv", "container");
    fs::create_directories(dir / "pending");
    auto a = settings({{"bitrate", 160}});
    for (int i = 0; i < (split ? 2 : 1); i++) {
      audio[i] = own<obs_encoder_release>(obs_audio_encoder_create(
          "ffmpeg_aac", i ? "Mic" : "Main", a.get(), i, nullptr));
      obs_encoder_set_audio(audio[i].get(), obs_get_audio());
    }
    auto j = mux();
    j.update({{"directory", (dir / "pending").generic_string()},
              {"format", "Replay-%CCYY%MM%DD-%hh%mm%ss-" +
                             std::to_string(GetTickCount64())},
              {"extension", ext},
              {"max_time_sec", std::clamp(c.value("seconds", 60), 15, 600)},
              {"max_size_mb", std::clamp(c.value("memoryMB", 256), 32, 1536)}});
    replayOptions = j;
    configure(c.value("sharp", false), immediate);
  }
  void configure(bool demo, bool immediate = false) {
    check(!rec, "Stop recording before switching presets");
    if (replay) {
      signal_handler_disconnect(obs_output_get_signal_handler(replay.get()),
                                "saved", saved, this);
      stopSink(replay);
    }
    auto ids = capabilities();
    auto &c = cfg;
    auto prefs =
        c.value("encoders",
                std::vector<string>{"h264_texture_amf", "obs_nvenc_h264_tex",
                                    "obs_qsv11_v2", "obs_x264"});
    for (auto id : prefs) {
      if (std::find(ids.begin(), ids.end(), J(id)) == ids.end())
        continue;
      auto v = settings({{"rate_control", "CBR"},
                         {"bitrate", demo ? c.value("demoKbps", 18000)
                                          : c.value("kbps", 5000)},
                         {"keyint_sec", 1}});
      video.reset(
          obs_video_encoder_create(id.c_str(), "Video", v.get(), nullptr));
      if (!video)
        continue;
      obs_encoder_set_video(video.get(), obs_get_video());
      if (!demo && c.value("fps", 60) == 60 &&
          !obs_encoder_set_frame_rate_divisor(video.get(), 2))
        continue;
      replay = make("replay_buffer", replayOptions);
      if (immediate) {
        budget();
        try {
          start();
        } catch (...) {
          replay.reset();
          continue;
        }
      }
      if (obs_output_start(replay.get())) {
        sharp = demo;
        active = id;
        started = GetTickCount64();
        signal_handler_connect(obs_output_get_signal_handler(replay.get()),
                               "saved", saved, this);
        return;
      }
      stopSink(rec);
      replay.reset();
    }
    throw std::runtime_error("No usable encoder");
  }
  bool recording() { return rec && obs_output_active(rec.get()); }
  void budget() {
    uintmax_t total = 0;
    for (auto &e : fs::recursive_directory_iterator(dir))
      if (e.is_regular_file())
        total += e.file_size();
    check(total < cfg.value("diskGB", 40ULL) * 1000000000ULL &&
              fs::space(dir).available > 1024ULL * 1024 * 1024,
          "Disk budget reached");
  }
  void start() {
    check(!rec, "Already recording");
    check(video != nullptr, "Choose a working encoder");
    budget();
    file = dir / "pending" /
           ("Recording-" + std::to_string(time(nullptr)) + "-" +
            std::to_string(GetTickCount64()) + "." + ext);
    auto j = mux();
    j["path"] = file.generic_string();
    auto next = make("ffmpeg_muxer", j);
    check(obs_output_start(next.get()), "Recording start failed");
    rec = std::move(next);
    recordStart = GetTickCount64();
  }
  static void stopSink(Sink &s) {
    if (!s)
      return;
    if (obs_output_active(s.get()))
      obs_output_stop(s.get());
    for (int i = 0; i < 500 && obs_output_active(s.get()); i++)
      Sleep(10);
    if (obs_output_active(s.get()))
      obs_output_force_stop(s.get());
    s.reset();
  }
  void stop() {
    if (rec) {
      stopSink(rec);
      publish(file);
    }
  }
  void save() {
    budget();
    check(replay && obs_output_active(replay.get()), "Replay inactive");
    calldata_t cd{};
    bool ok = proc_handler_call(obs_output_get_proc_handler(replay.get()),
                                "save", &cd);
    calldata_free(&cd);
    check(ok, "Replay save failed");
  }
  ~Output() {
    stop();
    if (!replay)
      return;
    signal_handler_disconnect(obs_output_get_signal_handler(replay.get()),
                              "saved", saved, this);
    stopSink(replay);
  }
};
