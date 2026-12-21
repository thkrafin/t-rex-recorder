#include "core-capture/camera.hpp"
#include "self_test.hpp"
#include <sddl.h>
struct Pipe {
  HANDLE h = INVALID_HANDLE_VALUE;
  bool connected = false;
  string in;
  Pipe() {
    PSECURITY_DESCRIPTOR sd = nullptr;
    check(ConvertStringSecurityDescriptorToSecurityDescriptorW(
              L"D:P(A;;GA;;;OW)", SDDL_REVISION_1, &sd, nullptr),
          "ACL");
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
    h = CreateNamedPipeW(LR"(\\.\pipe\gpu-rec-ipc)",
                         PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                         PIPE_TYPE_BYTE | PIPE_NOWAIT |
                             PIPE_REJECT_REMOTE_CLIENTS,
                         1, 131072, 65536, 0, &sa);
    LocalFree(sd);
    check(h != INVALID_HANDLE_VALUE, "Pipe in use");
  }
  ~Pipe() { CloseHandle(h); }
  void reset() {
    DisconnectNamedPipe(h);
    connected = false;
    in.clear();
  }
  J read() {
    if (!connected) {
      connected = ConnectNamedPipe(h, nullptr) ||
                  GetLastError() == ERROR_PIPE_CONNECTED;
      if (!connected) {
        if (GetLastError() == ERROR_NO_DATA)
          reset();
        return {};
      }
    }
    char b[4096];
    DWORD n = 0;
    if (ReadFile(h, b, sizeof b, &n, nullptr))
      in.append(b, n);
    else if (GetLastError() != ERROR_NO_DATA) {
      reset();
      return {};
    }
    if (in.size() < 4)
      return {};
    uint32_t len;
    memcpy(&len, in.data(), 4);
    if (len > 65536) {
      reset();
      return {};
    }
    if (in.size() < 4 + len)
      return {};
    auto j = J::parse(in.substr(4, len), nullptr, false);
    in.erase(0, len + 4);
    return j;
  }
  void send(J j) {
    if (!connected)
      return;
    string data = j.dump(-1, ' ', false, J::error_handler_t::replace);
    uint32_t n = uint32_t(data.size());
    data.insert(0, (char *)&n, 4);
    DWORD written;
    if (!WriteFile(h, data.data(), DWORD(data.size()), &written, nullptr) ||
        written != data.size())
      reset();
  }
};
static std::atomic_bool quit = false;
BOOL WINAPI ctrl(DWORD) {
  quit = true;
  return TRUE;
}
int main(int argc, char **argv) try {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  wchar_t exe[32768];
  auto n = GetModuleFileNameW(nullptr, exe, 32768);
  check(n && n < 32768, "Executable location");
  auto root =
      fs::path(exe).parent_path().parent_path().parent_path().parent_path();
  string mode = argc > 1 ? argv[1] : "";
  fs::path testRoot;
  if (mode == "--self-test" || mode == "--self-test-controls") {
    testRoot = testControls();
    if (mode == "--self-test-controls")
      return 0;
  }
  Preferences prefs(testRoot.empty() ? root : testRoot);
  const auto &c = prefs.config;
  fs::current_path(root / "runtime/bin/64bit");
  Runtime rt;
  rt.setup(c);
  CameraFrameFilter::registerType();
  auto frameName = c.value("cameraFrame", "Plain");
  auto frameIt = std::find(cameraFrames.begin(), cameraFrames.end(), frameName);
  int frameIndex =
      frameIt == cameraFrames.end() ? 0 : int(frameIt - cameraFrames.begin());
  if (mode == "--caps") {
    std::cout << capabilities().dump() << "\n" << targets().dump(2) << "\n";
    auto devices =
        own<obs_properties_destroy>(obs_get_source_properties("dshow_input"));
    auto p = obs_properties_get(devices.get(), "video_device_id");
    if (p)
      for (size_t i = 0; i < obs_property_list_item_count(p); i++)
        std::cout << "Camera: " << obs_property_list_item_name(p, i) << "\n";
    return 0;
  }
  if (mode == "--self-test") {
    {
      CaptureGuide guide;
      guide.screen = {0, 0, 1920, 1080};
      guide.area = {100, 100, 600, 500};
      guide.edgeX = 1;
      guide.edgeY = -1;
      guide.move(MAKELPARAM(900, 40));
      check(guide.area.right == 900 && guide.area.top == 40 &&
            guide.area.left == 100 && guide.area.bottom == 500, "Resize corner");
      guide.move(MAKELPARAM(102, 499));
      check(guide.valid() && guide.area.right == 132 && guide.area.top == 468,
            "Resize must respect minimum size");
    }
    auto scene = own<obs_scene_release>(obs_scene_create_private("Test"));
    auto bg =
        source("color_source_v3", "Backdrop",
               {{"color", 4290785320LL}, {"width", 1920}, {"height", 1080}});
    check(obs_scene_add(scene.get(), bg.get()), "background");
    obs_set_output_source(0, obs_scene_get_source(scene.get()));
    Camera test;
    test.open(scene.get(), root, true);
    test.keepVisible();
    RECT bubble{};
    check(GetWindowRect(test.hwnd, &bubble) && bubble.top == 24 &&
              (GetWindowLongPtrW(test.hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST),
          "Camera preview should start at the top and stay above ordinary windows");
    Output output(testRoot, c, false, true);
    auto t = GetTickCount64();
    for (int i = 0; i < 150; i++) {
      MSG m;
      while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
        DispatchMessageW(&m);
      if (i == 40) {
        SendMessageW(test.hwnd, WM_LBUTTONDOWN, MK_LBUTTON,
                     MAKELPARAM(145, 145));
        SendMessageW(test.hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(225, 225));
        SendMessageW(test.hwnd, WM_LBUTTONUP, 0, MAKELPARAM(225, 225));
        check(test.side == 264, "Camera corner resize");
        SendMessageW(test.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), 0);
        check(test.side == 248, "Camera wheel resize");
      }
      if (i == 15 || i == 55 || i == 100)
        test.setStyle(i == 15 ? 1 : i == 55 ? 2 : 3);
      if (i == 65)
        SendMessageW(test.hwnd, WM_RBUTTONUP, 0, 0);
      if (i == 95)
        output.save();
      SetWindowPos(test.hwnd, nullptr, 40 + i * 4, 80, 0, 0,
                   SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
      auto due = t + (i + 1) * 40;
      auto now = GetTickCount64();
      if (now < due)
        Sleep(DWORD(due - now));
    }
    output.stop();
    auto destination = testRoot / fs::path(u8"Clips – lecture");
    output.setFolder(destination);
    output.configure(false, false, 60, 720);
    Recording session(output, c);
    output.start();
    Sleep(1600);
    session.mark("Lecture");
    output.pause(true);
    auto pausedAt = output.elapsed(), buffered = output.replaySeconds();
    Sleep(1050);
    check(output.paused() && !output.replayReady() &&
              output.elapsed() == pausedAt && output.replaySeconds() == buffered,
          "Video pause must freeze recording and shared replay");
    output.pause(false);
    Sleep(1600);
    check(output.replayReady() && output.elapsed() > pausedAt &&
              output.replaySeconds() > buffered,
          "Resume must restore both recording and replay");
    output.save();
    session.finish();
    checkResumedMedia(root, output.recorded, false, double(pausedAt));
    check(output.recorded.parent_path() == destination &&
              fs::exists(output.recorded) &&
              J::parse(std::ifstream(notesFor(output.recorded))).at(0).at("text") ==
                  "Lecture",
          "Custom recording folder export with notes");
    for (int wait = 0; wait < 60; wait++) {
      if (fs::directory_iterator(destination) != fs::directory_iterator{}) {
        bool found = false;
        for (const auto &e : fs::directory_iterator(destination))
          if (e.path().filename().native().starts_with(L"Replay-")) {
            check(!fs::exists(notesFor(e.path())), "Replay inherited notes");
            found = true;
          }
        if (found)
          break;
      }
      Sleep(100);
      check(wait < 59, "Custom replay folder export");
    }
    for (auto [height, rate] : {std::pair{720, 30}, std::pair{1080, 60}}) {
      output.configure(true, false, rate, height);
      output.start();
      Sleep(2200);
      output.pause(true);
      Sleep(300);
      output.pause(false);
      Sleep(400);
      output.stop();
    }
    testNotesAndRecovery(output, root, testRoot);
    output.configure(false, false, 30, 1080, true);
    check(!output.replay && output.saver, "Saver must release replay");
    output.start();
    Sleep(1600);
    output.pause(true);
    auto boundary = output.elapsed();
    Sleep(1050);
    output.pause(false);
    Sleep(1600);
    output.stop();
    checkResumedMedia(root, output.recorded, false, double(boundary));
    output.configure(false);
    check(output.replayReady(), "Class must restore replay after Saver");
    checkMicProfiles(c);
    return 0;
  }
  Pipe pipe;
  if (mode == "--ui") {
    STARTUPINFOW info{sizeof(info)};
    PROCESS_INFORMATION process{};
    check(CreateProcessW((root / "recorder-ui.exe").c_str(), nullptr, nullptr,
                         nullptr, FALSE, 0, nullptr, root.c_str(), &info,
                         &process),
          "Launch UI");
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
  }
  Capture cap;
  auto list = targets();
  auto selected = list.at(c.value("target", 0));
  cap.select(selected, c.value("dxgi", false));
  Audio audio(c);
  bool blur = c.value("blur", false);
  bool highlight = c.value("highlight", false);
  bool zoom = c.value("zoom", false);
  std::unique_ptr<Camera> camera;
  auto webcam = [&] {
    if (camera) {
      camera.reset();
      return;
    }
    auto fresh = std::make_unique<Camera>();
    fresh->style = frameIndex;
    fresh->blur = blur;
    fresh->open(cap.scene.get(), root);
    camera = std::move(fresh);
  };
  auto applySelection = [&](const J &target) {
    cap.select(target);
    selected = target;
    if (camera)
      camera->attach(cap.scene.get());
  };
  if (argc > 3 && string(argv[3]) == "--camera")
    webcam();
  bool immediate = mode == "--record" && !c.value("audioOnly", false);
  Output out(root, c, audio.split, immediate);
  Recording session(out, c);
  check(SetConsoleCtrlHandler(ctrl, TRUE), "console handler");
  if (mode == "--record") {
    session.duration = argc > 2 ? std::stoull(argv[2]) : 0;
    if (!immediate)
      out.start(true);
  }
  Hotkeys keys(c);
  ULONGLONG next = 0, nextLevels = 0, nextCapture = 0, nextDisk = 0;
  uint64_t remaining = 0, lastCount = 0;
  int ticks = 0;
  std::cout << "T-Rex Recorder / " << out.active << " / " << cap.method
            << std::endl;
  auto report = [&](const std::exception &e) {
    std::cerr << e.what() << "\n";
    pipe.send({{"error", e.what()}});
    next = 0;
  };
  auto handle = [&](const J &req) {
    next = 0;
    try {
      auto op = req.value("cmd", "");
      if (op == "toggle") {
        session.toggle(GetTickCount64());
      } else if (op == "pause") {
        check(out.recording(), "Start recording before pausing");
        out.pause(!out.paused());
      } else if (op == "bookmark") {
        session.mark(req.value("text", ""));
      } else if (op == "schedule") {
        session.timer.set(req.at("start").get<string>(),
                          req.at("stop").get<string>(), bool(out.rec),
                          std::time(nullptr));
      } else if (op == "hotkey") {
        auto name = req.at("action").get<string>();
        int vk = boundedNumber(req.at("key"), VK_BACK, 254);
        keys.assign(name, vk);
        prefs.save({{name, vk}});
      } else if (op == "option") {
        auto name = req.at("key").get<string>();
        const auto &value = req.at("value");
        if (name == "audioOnly") {
          check(!out.rec, "Finish recording before changing recording type");
          session.audioOnly = value.get<bool>();
          nextDisk = 0;
        } else if (name == "countdown") {
          session.countdown = boundedNumber(value, 0, 60);
        } else if (name == "duration") {
          session.duration = boundedNumber(value, 0, 86400);
        } else if (name == "highlight") {
          highlight = value.get<bool>();
        } else if (name == "zoom") {
          zoom = value.get<bool>();
        } else if (name == "blur") {
          bool enabled = value.get<bool>();
          if (camera)
            camera->setBlur(enabled);
          blur = enabled;
        } else {
          throw std::runtime_error("Unknown recording option");
        }
        prefs.save({{name, value}});
      } else if (op == "micProfile") {
        auto profile = req.at("value").get<string>();
        audio.setProfile(profile);
        prefs.save({{"micProfile", profile}});
      } else if (op == "device") {
        bool mic = req.at("mic").get<bool>();
        auto id = req.at("id").get<string>();
        audio.setDevice(mic, id);
        prefs.save({{mic ? "micDevice" : "systemDevice", id}});
      } else if (op == "save") {
        out.save();
      } else if (op == "mute") {
        bool muted = !obs_source_muted(audio.mic.get());
        obs_source_set_muted(audio.mic.get(), muted);
        prefs.save({{"mute", muted}});
      } else if (op == "system") {
        bool audible = obs_source_muted(audio.desktop.get());
        obs_source_set_muted(audio.desktop.get(), !audible);
        prefs.save({{"system", audible}});
      } else if (op == "camera") {
        webcam();
      } else if (op == "frame") {
        auto name = req.at("name").get<string>();
        auto found = std::find(cameraFrames.begin(), cameraFrames.end(), name);
        check(found != cameraFrames.end(), "Unknown camera frame");
        frameIndex = int(found - cameraFrames.begin());
        if (camera)
          camera->setStyle(frameIndex);
        prefs.save({{"cameraFrame", name}});
      } else if (op == "folder") {
        auto text = req.at("path").get<string>();
        check(!text.empty() && text.find('\0') == string::npos,
              "Invalid folder");
        out.setFolder(fs::path(reinterpret_cast<const char8_t *>(text.c_str())));
        nextDisk = 0;
      } else if (op == "fps" || op == "resolution" || op == "preset") {
        if (op == "fps") {
          int rate = req.at("value").get<int>();
          check(rate == 30 || rate == 60, "Choose 30 or 60 fps");
          if (rate != out.encodedFps)
            out.configure(out.sharp, false, rate, out.encodedHeight, out.saver);
        } else if (op == "resolution") {
          int height = req.at("height").get<int>();
          check(height == 720 || height == 1080, "Choose 720p or 1080p");
          if (height != out.encodedHeight)
            out.configure(out.sharp, false, out.encodedFps, height, out.saver);
        } else {
          bool demo = req.at("sharp").get<bool>();
          out.configure(demo, false, 0, 0, !demo && req.value("saver", false));
          obs_source_set_volume(audio.desktop.get(),
                                out.sharp ? 1.f : c.value("desktopGain", 0.72f));
        }
        nextDisk = 0;
        prefs.save({{"sharp", out.sharp}, {"saver", out.saver}, {"encodedFps", out.encodedFps},
                    {"encodedHeight", out.encodedHeight}});
      } else if (op == "overlay") {
        pipe.send({{"overlay", true}});
      } else if (op == "list") {
        list = targets();
        auto sources = audio.devices();
        sources["targets"] = list;
        pipe.send(std::move(sources));
      } else if (op == "select") {
        const auto &target = list.at(req.at("index").get<size_t>());
        if (req.value("region", false))
          cap.region(target);
        else
          applySelection(target);
      } else if (op == "quit") {
        quit = true;
      }
    } catch (const std::exception &e) {
      report(e);
    }
  };
  while (!quit && (mode != "--record" || out.rec)) {
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 30, QS_ALLINPUT);
    auto cmd = pipe.read();
    if (cmd.is_object())
      handle(cmd);
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_HOTKEY) {
        if (auto name = keys.command(msg.wParam))
          handle({{"cmd", name}});
      } else {
        DispatchMessageW(&msg);
      }
    }
    if (quit)
      break;
    try {
      if (auto region = cap.takeRegion(); region.is_object()) {
        applySelection(region);
        next = 0;
      }
    } catch (const std::exception &e) {
      report(e);
    }
    auto now = GetTickCount64();
    if (now >= nextCapture) {
      nextCapture = now + 30;
      cap.tick(highlight, zoom);
      if (camera)
        camera->keepVisible();
      audio.update();
    }
    if (pipe.connected && now >= nextLevels) {
      nextLevels = now + 120;
      pipe.send(audio.levels());
    }
    try {
      auto wall = session.timer.start.when || session.timer.stop.when
                      ? std::time(nullptr)
                      : std::time_t{};
      if (session.tick(now, wall))
        next = 0;
    } catch (const std::exception &e) {
      report(e);
    }
    auto counting = session.timer.counting(now);
    if (counting != lastCount) {
      lastCount = counting;
      next = 0;
    }
    if (now < next)
      continue;
    next = now + 1000;
    if (out.rec) {
      try {
        out.budget();
        check(out.recording(), "Output stopped");
      } catch (const std::exception &e) {
        report(e);
        try {
          session.finish();
        } catch (const std::exception &stopError) {
          report(stopError);
        }
      }
    }
    if (out.rec || now >= nextDisk) {
      remaining = out.remaining(session.audioOnly);
      nextDisk = now + 5000;
    }
    J s = {
        {"fps", obs_get_active_fps()},
        {"ms", obs_get_average_frame_time_ns() / 1e6},
        {"window", selected["window"]},
        {"region", selected.contains("region")},
        {"camera", bool(camera)},
        {"folder", Output::utf8(out.dir)},
        {"frame", cameraFrames[frameIndex]},
        {"sharp", out.sharp},
        {"saver", out.saver},
        {"classKbps", out.videoRate(false, false, out.encodedHeight)},
        {"demoKbps", out.videoRate(true, false, out.encodedHeight)},
        {"saverKbps", out.videoRate(false, true, out.encodedHeight)},
        {"audioKbps", Output::audioKbps * (out.audio[1] ? 2 : 1)},
        {"encodedFps", out.encodedFps},
        {"height", out.encodedHeight},
        {"system", !obs_source_muted(audio.desktop.get())},
        {"elapsed", out.elapsed()},
        {"drops", obs_get_lagged_frames()},
        {"encoder", out.active},
        {"recording", out.recording()},
        {"paused", out.paused()},
        {"mute", obs_source_muted(audio.mic.get())},
        {"audioOnly", session.audioOnly},
        {"processAudio", c.contains("audioWindow")},
        {"micDevice", c.value("micDevice", "default")},
        {"systemDevice", c.value("systemDevice", "default")},
        {"highlight", highlight},
        {"zoom", zoom},
        {"blur", blur},
        {"blurStatus", camera ? camera->blurStatus() : "off"},
        {"remaining", remaining},
        {"diskWarning", remaining < 600 ? "Less than 10 minutes of storage left" : ""},
        {"countdown", session.countdown},
        {"counting", counting},
        {"duration", session.duration},
        {"scheduleStart", session.timer.start.text},
        {"scheduleStop", session.timer.stop.text},
        {"marks", session.notes.size()},
        {"hotkeys", keys.keys},
        {"hotkeyError", keys.error},
        {"source", selected["name"]},
        {"seconds", out.replaySeconds()},
        {"replay", out.replayReady()}};
    s.update(audio.profileStatus());
    {
      std::lock_guard lock(out.mu);
      s["last"] = out.last;
      s["recovery"] = out.recovery;
      if (!out.error.empty()) {
        s["error"] = out.error;
        if (pipe.connected)
          out.error.clear();
      }
    }
    if (ticks++ % 5 == 0)
      std::cout << s.dump(-1, ' ', false, J::error_handler_t::replace)
                << std::endl;
    pipe.send(std::move(s));
  }
  session.finish();
  return 0;
} catch (std::exception &e) {
  std::cerr << "T-Rex: " << e.what() << "\n";
  return 1;
}
