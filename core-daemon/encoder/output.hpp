#pragma once
#include "audio-engine/audio.hpp"
#include "recovery.hpp"
#include <util/platform.h>
#include <cstdio>
inline J capabilities() {
  J ids = J::array();
  const char *id;
  for (size_t i = 0; obs_enum_encoder_types(i, &id); ++i)
    ids.push_back(id);
  return ids;
}
struct Output {
  static string utf8(const fs::path &p) {
    auto s = p.generic_u8string();
    return string(reinterpret_cast<const char *>(s.data()), s.size());
  }
  using Encoder = std::unique_ptr<obs_encoder_t, Drop<obs_encoder_release>>;
  using Sink = std::unique_ptr<obs_output_t, Drop<obs_output_release>>;
  fs::path dir, file, recorded;
  J cfg;
  string active, ext, last, error, recovery;
  std::mutex mu;
  std::atomic_bool cancelRecovery{false};
  std::thread recoveryThread;
  std::atomic<uint64_t> frameStamp{0};
  std::atomic<int> recordStatus{OBS_OUTPUT_SUCCESS};
  Encoder video, audio[2];
  Sink replay, rec;
  ULONGLONG started = 0, recordStart = 0, pauseStart = 0;
  bool soundOnly = false;
  static constexpr int audioKbps = 160;
  bool sharp = false;
  bool saver = false;
  int videoRate(bool demo, bool economy, int height) const {
    if (economy)
      return height <= 720 ? 1600 : 2800;
    return demo ? cfg.value("demoKbps", 18000) : cfg.value("kbps", 5000);
  }
  int encodedFps = 0;
  int encodedHeight = 0;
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
  void publish(const fs::path &path, bool recordingFile = false) noexcept {
    try {
      std::lock_guard lock(mu);
      auto dst = path.parent_path().parent_path() / path.filename();
      if (MoveFileExW(path.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH)) {
        last = utf8(dst);
        if (recordingFile)
          recorded = std::move(dst);
      } else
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
  fs::path preference;
  void validateFolder(const fs::path &folder) {
    check(folder.is_absolute(), "Choose an absolute folder path");
    fs::create_directories(folder / "pending");
    for (const auto &where : {folder, folder / "pending"}) {
      auto probe =
          where / (L".trex-write-" + std::to_wstring(GetCurrentProcessId()) +
                   L"-" + std::to_wstring(GetTickCount64()));
      auto handle = CreateFileW(
          probe.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
          FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
      check(handle != INVALID_HANDLE_VALUE, "Cannot write to " + utf8(where));
      CloseHandle(handle);
    }
  }
  void setFolder(fs::path next) {
    check(!rec, "Stop recording before changing the save folder");
    next = next.lexically_normal();
    validateFolder(next);
    if (fs::equivalent(next, dir))
      return;
    auto tmp = preference;
    tmp += L".tmp";
    {
      std::ofstream pref(tmp, std::ios::binary | std::ios::trunc);
      pref << J{{"folder", utf8(next)}}.dump();
      pref.close();
      check(bool(pref), "Cannot save folder preference");
    }
    auto old = dir;
    auto switchTo = [&](const fs::path &folder) {
      dir = folder;
      checkedAt = 0;
      replayOptions["directory"] = utf8(dir / "pending");
      configure(sharp, false, encodedFps, encodedHeight, saver);
    };
    try {
      switchTo(next);
      check(MoveFileExW(tmp.c_str(), preference.c_str(),
                        MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING),
            "Cannot commit folder preference");
    } catch (...) {
      std::error_code ignored;
      fs::remove(tmp, ignored);
      switchTo(old);
      throw;
    }
  }
  Output(fs::path root, J c, bool split, bool immediate)
      : dir(root / "Clips"), cfg(c), ext(c.value("container", "mp4")) {
    preference = root / "recording-folder.json";
    std::ifstream savedFolder(preference);
    if (savedFolder)
      try {
        auto text = J::parse(savedFolder).at("folder").get<string>();
        auto path = fs::path(reinterpret_cast<const char8_t *>(text.c_str()));
        validateFolder(path);
        dir = path;
      } catch (const std::exception &) {
        error = "Saved folder unavailable; using " + utf8(dir);
      }
    check(ext == "mp4" || ext == "mkv", "container");
    fs::create_directories(dir / "pending");
    std::vector<fs::path> interrupted;
    try {
      interrupted = clip_recovery::pending(dir);
    } catch (const fs::filesystem_error &) {
      recovery = "Could not check pending recordings";
    }
    auto a = settings({{"bitrate", audioKbps}});
    for (int i = 0; i < (split ? 2 : 1); i++) {
      audio[i] = own<obs_encoder_release>(obs_audio_encoder_create(
          "ffmpeg_aac", i ? "Mic" : "Main", a.get(), i, nullptr));
      obs_encoder_set_audio(audio[i].get(), obs_get_audio());
    }
    auto j = mux();
    j.update({{"directory", utf8(dir / "pending")},
              {"format", "Replay-%CCYY%MM%DD-%hh%mm%ss-" +
                             std::to_string(GetTickCount64())},
              {"extension", ext},
              {"max_time_sec", std::clamp(c.value("seconds", 60), 15, 600)},
              {"max_size_mb", std::clamp(c.value("memoryMB", 256), 32, 1536)}});
    replayOptions = j;
    configure(c.value("sharp", false), immediate, c.value("encodedFps", 0),
              c.value("encodedHeight", 0), c.value("saver", false));
    if (!interrupted.empty()) {
      recovery = "Checking interrupted recordings…";
      recoveryThread = std::thread([this, root, files = std::move(interrupted)] {
        auto result = clip_recovery::recover(root, files, cancelRecovery);
        std::lock_guard lock(mu);
        recovery = std::move(result.summary);
        if (last.empty() && !result.last.empty())
          last = utf8(result.last);
      });
    }
  }
  static void stamp(obs_output_t *, encoder_packet *, encoder_packet_time *time,
                    void *data) {
    if (time)
      static_cast<Output *>(data)->frameStamp.store(time->cts);
  }
  void configure(bool demo, bool immediate = false, int requested = 0,
                 int height = 0, bool economy = false) {
    check(!rec, "Stop recording before switching presets");
    int base = cfg.value("fps", 60);
    int canvasHeight = cfg.value("height", 1080);
    if (!height)
      height = encodedHeight ? encodedHeight : canvasHeight;
    int rate = requested ? requested : (!demo && base == 60 ? 30 : base);
    check(rate > 0 && base >= rate && base % rate == 0,
          "Unsupported frame rate for this capture configuration");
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
                         {"bitrate", videoRate(demo, economy, height)},
                         {"keyint_sec", economy ? 2 : 1}});
      if (economy && id == "h264_texture_amf")
        obs_data_set_int(v.get(), "bf", 0);
      video.reset(
          obs_video_encoder_create(id.c_str(), "Video", v.get(), nullptr));
      if (!video)
        continue;
      obs_encoder_set_video(video.get(), obs_get_video());
      if (height != canvasHeight) {
        int width = int(std::lround(cfg.value("width", 1920) * double(height) /
                                    canvasHeight / 2)) *
                    2;
        obs_encoder_set_scaled_size(video.get(), width, height);
        obs_encoder_set_gpu_scale_type(video.get(), OBS_SCALE_BICUBIC);
      }
      if (rate != base &&
          !obs_encoder_set_frame_rate_divisor(video.get(), base / rate))
        continue;
      replay = make("replay_buffer", replayOptions);
      frameStamp = 0;
      if (rate != base && !economy)
        obs_output_add_packet_callback(replay.get(), stamp, this);
      // Validate hardware availability before committing to an idle encoder.
      // A direct recording already validates it in startSink.
      if (economy && !immediate) {
        if (!obs_output_start(replay.get())) {
          replay.reset();
          continue;
        }
        stopSink(replay);
      }
      if (immediate) {
        budget();
        try {
          start();
        } catch (...) {
          replay.reset();
          continue;
        }
      }
      if (economy || obs_output_start(replay.get())) {
        saver = economy;
        sharp = demo;
        encodedFps = rate;
        encodedHeight = height;
        active = id;
        started = GetTickCount64();
        if (economy)
          replay.reset();
        else
          signal_handler_connect(obs_output_get_signal_handler(replay.get()),
                               "saved", saved, this);
        return;
      }
      stopSink(rec);
      replay.reset();
    }
    throw std::runtime_error("No usable encoder");
  }
  bool recording() const { return rec && obs_output_active(rec.get()); }
  bool paused() const { return recording() && obs_output_paused(rec.get()); }
  uint64_t elapsed() const {
    if (!recording())
      return 0;
    return ((pauseStart ? pauseStart : GetTickCount64()) - recordStart) / 1000;
  }
  bool replayReady() const {
    return replay && obs_output_active(replay.get()) && !paused();
  }
  uint64_t replaySeconds() const {
    if (!replay || !obs_output_active(replay.get()))
      return 0;
    auto now = pauseStart ? pauseStart : GetTickCount64();
    return std::min<uint64_t>((now - started) / 1000,
                              replayOptions.at("max_time_sec").get<uint64_t>());
  }

  // Divided software encoders see only every Nth base frame. OBS releases
  // pause on an exact timestamp match two base frames ahead. Resume inside
  // that encoder's frame window, not on a frame the divisor will discard.
  void alignResume() const {
    if (soundOnly)
      return;
    auto divisor = obs_encoder_get_frame_rate_divisor(video.get());
    auto stamp = frameStamp.load();
    if (divisor <= 1 || !stamp)
      return;
    auto frame = obs_get_frame_interval_ns();
    auto period = frame * divisor;
    // OBS advances the encoder stamp at the base rate even while paused, so
    // phase is a function of wall time alone: if this loop ever misses its
    // window (e.g. the stamp stops advancing), sleeping a fixed wait would
    // cycle forever. Bound it to a short deadline and resume anyway rather
    // than hanging the daemon; pause/resume stay safe, just possibly
    // unaligned for a single boundary.
    auto deadline = os_gettime_ns() + std::min<uint64_t>(period * 2, 200000000ULL);
    for (;;) {
      auto now = os_gettime_ns();
      if (now >= deadline)
        return;
      auto phase = (now - stamp + 2 * frame) % period;
      if (phase >= frame / 4 && phase < 3 * frame / 4)
        return;
      auto wait = (period + frame / 2 - phase) % period;
      if (wait == 0)
        wait = period / 2;
      if (now + wait > deadline)
        os_sleepto_ns(deadline);
      else
        os_sleepto_ns(now + wait);
    }
  }
  void pause(bool value) {
    check(recording(), "Start recording before pausing");
    if (value == paused())
      return;
    if (value && !soundOnly && obs_encoder_get_frame_rate_divisor(video.get()) > 1)
      check(frameStamp.load() != 0, "Waiting for the first encoded frame");
    if (value) {
      check(obs_output_pause(rec.get(), true), "Cannot pause recording yet");
      pauseStart = GetTickCount64();
    } else {
      check(resume(), "Cannot resume recording");
    }
  }
  bool resume() {
    // Keep the two boundaries in distinct OBS audio blocks even for a
    // double-click or Stop immediately following Pause.
    auto held = GetTickCount64() - pauseStart;
    if (held < 70)
      Sleep(DWORD(70 - held));
    alignResume();
    if (!obs_output_pause(rec.get(), false))
      return false;
    auto duration = GetTickCount64() - pauseStart;
    recordStart += duration;
    if (!soundOnly)
      started += duration;
    pauseStart = 0;
    return true;
  }

  uintmax_t bytesLeft = 0;
  ULONGLONG checkedAt = 0;
  uintmax_t capacity() {
    uintmax_t total = 0;
    for (const auto &where : {dir, dir / "pending"})
      for (const auto &entry : fs::directory_iterator(where)) {
        if (!clip_recovery::managed(entry.path()))
          continue;
        std::error_code ec;
        if (!entry.is_regular_file(ec) && !ec)
          continue;
        auto bytes = entry.file_size(ec);
        if (ec == std::errc::no_such_file_or_directory)
          continue; // A replay or recovered file was just published.
        if (ec)
          throw fs::filesystem_error("Reading clip size", entry.path(), ec);
        // Windows directory enumeration can lag a still-open muxer's writes.
        if (rec && entry.path() == file)
          bytes = std::max<uintmax_t>(bytes, obs_output_get_total_bytes(rec.get()));
        total += bytes;
      }
    auto limit = cfg.value("diskGB", 40ULL) * 1000000000ULL;
    constexpr uintmax_t reserve = 1ULL << 30;
    auto free = fs::space(dir).available;
    bytesLeft = total < limit && free > reserve
                    ? std::min<uintmax_t>(limit - total, free - reserve)
                    : 0;
    checkedAt = GetTickCount64();
    return bytesLeft;
  }
  void budget() { check(capacity() > 0, "Disk budget reached"); }
  uint64_t remaining(bool audioOnly) {
    try {
      if (!checkedAt || GetTickCount64() - checkedAt >= 1000)
        capacity();
    } catch (const fs::filesystem_error &) {
      return 0;
    }
    auto videoKbps = audioOnly ? 0 : videoRate(sharp, saver, encodedHeight);
    auto kbps = std::max(0, videoKbps) + audioKbps * (audio[1] ? 2 : 1);
    // Include headroom for container overhead and small bitrate excursions.
    return bytesLeft / (uint64_t(kbps) * 125 * 105 / 100);
  }

  void resumeReplay() {
    if (!replay)
      return;
    frameStamp = 0;
    if (obs_output_start(replay.get()))
      started = GetTickCount64();
    else {
      std::lock_guard lock(mu);
      error = "Could not restart instant replay";
    }
  }
  static void stopped(void *data, calldata_t *args) {
    static_cast<Output *>(data)->recordStatus = int(calldata_int(args, "code"));
  }
  void startSink(const Sink &sink) {
    recordStatus = OBS_OUTPUT_SUCCESS;
    signal_handler_connect(obs_output_get_signal_handler(sink.get()), "stop",
                           stopped, this);
    check(obs_output_start(sink.get()), "Recording start failed");
  }
  Sink startAudio() {
    // ffmpeg_muxer requires video. The raw FFmpeg output selects the
    // Matroska Audio muxer from .mka and the audio MIME type, without a
    // video encoder. Preserve the normal mixed or split OBS track layout.
    auto opts = settings({{"url", utf8(file)},
                          {"format_mime_type", "audio/x-matroska"},
                          {"audio_encoder", "aac"},
                          {"audio_bitrate", audioKbps},
                          {"muxer_settings", "cluster_time_limit=1000 flush_packets=1"}});
    auto next = own<obs_output_release>(
        obs_output_create("ffmpeg_output", "Audio recording", opts.get(), nullptr));
    obs_output_set_mixers(next.get(), audio[1] ? 3 : 1);
    startSink(next);
    // Unlike ffmpeg_muxer, ffmpeg_output opens its file on a worker thread.
    for (int i = 0; i < 500 && recordStatus == OBS_OUTPUT_SUCCESS &&
                    !obs_output_active(next.get()); ++i)
      Sleep(10);
    check(recordStatus == OBS_OUTPUT_SUCCESS && obs_output_active(next.get()),
          "Audio output could not open the file");
    return next;
  }
  void start(bool audioOnly = false) {
    check(!rec, "Already recording");
    check(audioOnly || video != nullptr, "Choose a working encoder");
    budget();
    recorded.clear();
    SYSTEMTIME t;
    GetLocalTime(&t);
    char name[80];
    std::snprintf(name, sizeof(name),
                  "Recording-%04d-%02d-%02d %02d.%02d.%02d.%03d.%s",
                  t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
                  t.wMilliseconds, audioOnly ? "mka" : ext.c_str());
    file = dir / "pending" / name;
    check(!fs::exists(file) && !fs::exists(dir / name), "Recording name in use");
    if (audioOnly) {
      // Do not keep a second, video-bearing replay of an audio-only session.
      drain(replay);
      try {
        rec = startAudio();
      } catch (...) {
        resumeReplay();
        throw;
      }
    } else {
      auto j = mux();
      j["path"] = utf8(file);
      auto next = make("ffmpeg_muxer", j);
      if (!replay || !obs_output_active(replay.get())) {
        frameStamp = 0;
        obs_output_add_packet_callback(next.get(), stamp, this);
      }
      startSink(next);
      rec = std::move(next);
    }
    soundOnly = audioOnly;
    pauseStart = 0;
    recordStart = GetTickCount64();
  }
  static void drain(Sink &s) {
    if (!s)
      return;
    if (obs_output_active(s.get()))
      obs_output_stop(s.get());
    for (int i = 0; i < 500 && obs_output_active(s.get()); i++)
      Sleep(10);
    if (obs_output_active(s.get()))
      obs_output_force_stop(s.get());
  }
  static void stopSink(Sink &s) {
    drain(s);
    s.reset();
  }
  void finish(bool restartReplay) {
    if (!rec)
      return;
    bool good = recording() && (!paused() || resume());
    drain(rec);
    good = good && !obs_output_active(rec.get()) &&
           recordStatus == OBS_OUTPUT_SUCCESS &&
           obs_output_get_total_bytes(rec.get()) > 0;
    rec.reset();
    pauseStart = 0;
    if (good) {
      publish(file, true);
    } else {
      std::lock_guard lock(mu);
      error = "Recording did not finish. Check the pending folder.";
    }
    if (soundOnly && restartReplay)
      resumeReplay();
    soundOnly = false;
    checkedAt = 0;
  }
  void stop() { finish(true); }
  void save() {
    check(replayReady(), "Instant replay is suspended");
    budget();
    calldata_t cd{};
    bool ok = proc_handler_call(obs_output_get_proc_handler(replay.get()),
                                "save", &cd);
    calldata_free(&cd);
    check(ok, "Replay save failed");
  }
  ~Output() {
    cancelRecovery = true;
    if (recoveryThread.joinable())
      recoveryThread.join();
    finish(false);
    if (!replay)
      return;
    signal_handler_disconnect(obs_output_get_signal_handler(replay.get()),
                              "saved", saved, this);
    stopSink(replay);
  }
};
