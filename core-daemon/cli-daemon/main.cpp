#include "core-capture/camera.hpp"
#include "encoder/output.hpp"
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
  J c = J::object();
  std::ifstream conf(root / "settings.json");
  if (conf)
    conf >> c;
  fs::current_path(root / "runtime/bin/64bit");
  Runtime rt;
  rt.setup(c);
  string mode = argc > 1 ? argv[1] : "";
  auto list = targets();
  if (mode == "--caps") {
    std::cout << capabilities().dump() << "\n" << list.dump(2) << "\n";
    auto devices =
        own<obs_properties_destroy>(obs_get_source_properties("dshow_input"));
    auto p = obs_properties_get(devices.get(), "video_device_id");
    if (p)
      for (size_t i = 0; i < obs_property_list_item_count(p); i++)
        std::cout << "Camera: " << obs_property_list_item_name(p, i) << "\n";
    return 0;
  }
  if (mode == "--self-test") {
    auto scene = own<obs_scene_release>(obs_scene_create_private("Test"));
    auto bg =
        source("color_source_v3", "Backdrop",
               {{"color", 4290785320LL}, {"width", 1920}, {"height", 1080}});
    check(obs_scene_add(scene.get(), bg.get()), "background");
    obs_set_output_source(0, obs_scene_get_source(scene.get()));
    Camera test;
    test.open(scene.get(), root, true);
    Output output(root, c, false, true);
    auto t = GetTickCount64();
    for (int i = 0; i < 150; i++) {
      MSG m;
      while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
        DispatchMessageW(&m);
      if (i == 40)
        test.resize(144);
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
    output.configure(true);
    output.start();
    Sleep(3200);
    output.stop();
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
  auto selected = list.at(c.value("target", 0));
  cap.select(selected, c.value("dxgi", false));
  Audio audio(c);
  std::unique_ptr<Camera> camera;
  auto webcam = [&] {
    if (camera) {
      camera.reset();
      return;
    }
    auto fresh = std::make_unique<Camera>();
    fresh->open(cap.scene.get(), root);
    camera = std::move(fresh);
  };
  if (argc > 3 && string(argv[3]) == "--camera")
    webcam();
  Output out(root, c, audio.split, mode == "--record");
  check(SetConsoleCtrlHandler(ctrl, TRUE), "console handler");
  auto end = argc > 2 && mode == "--record"
                 ? GetTickCount64() + 1000ULL * std::stoul(argv[2])
                 : 0;
  const char *commands[] = {"toggle", "save", "mute", "overlay"};
  int keys[] = {VK_F9, VK_F10, VK_F8, 'Z'};
  for (int i = 0; i < 4; i++)
    if (!RegisterHotKey(nullptr, i + 1, MOD_ALT | MOD_NOREPEAT,
                        c.value(i == 2 ? "muteKey" : commands[i], keys[i])))
      std::cerr << "Hotkey unavailable: " << commands[i] << "\n";
  ULONGLONG next = 0;
  int ticks = 0;
  std::cout << "T-Rex Recorder / " << out.active << " / " << cap.method
            << std::endl;
  while (!quit && (!end || GetTickCount64() < end)) {
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
    audio.update();
    auto cmd = pipe.read();
    MSG msg;
    auto handle = [&](J req) {
      try {
        auto op = req.value("cmd", "");
        if (op == "toggle") {
          if (out.rec)
            out.stop();
          else
            out.start();
        } else if (op == "save")
          out.save();
        else if (op == "mute")
          obs_source_set_muted(audio.mic.get(),
                               !obs_source_muted(audio.mic.get()));
        else if (op == "system")
          obs_source_set_muted(audio.desktop.get(),
                               !obs_source_muted(audio.desktop.get()));
        else if (op == "camera")
          webcam();
        else if (op == "preset") {
          out.configure(req.at("sharp").get<bool>());
          obs_source_set_volume(audio.desktop.get(),
                                out.sharp ? 1.f
                                          : c.value("desktopGain", 0.72f));
        } else if (op == "overlay")
          pipe.send({{"overlay", true}});
        else if (op == "list") {
          list = targets();
          pipe.send({{"targets", list}});
        } else if (op == "select") {
          auto t = list.at(req.at("index").get<size_t>());
          cap.select(t);
          selected = t;
          if (camera)
            camera->attach(cap.scene.get());
        } else if (op == "quit")
          quit = true;
        next = 0;
      } catch (std::exception &e) {
        std::cerr << e.what() << "\n";
        pipe.send({{"error", e.what()}});
      }
    };
    if (cmd.is_object())
      handle(cmd);
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_HOTKEY && msg.wParam >= 1 && msg.wParam <= 4)
        handle({{"cmd", commands[msg.wParam - 1]}});
      else
        DispatchMessageW(&msg);
    }
    auto now = GetTickCount64();
    if (now >= next) {
      next = now + 1000;
      if (out.rec)
        try {
          out.budget();
          check(out.recording(), "Output stopped");
        } catch (std::exception &e) {
          out.stop();
          pipe.send({{"error", e.what()}});
        }
      std::lock_guard lock(out.mu);
      J s = {
          {"fps", obs_get_active_fps()},
          {"ms", obs_get_average_frame_time_ns() / 1e6},
          {"window", selected["window"]},
          {"camera", bool(camera)},
          {"sharp", out.sharp},
          {"system", !obs_source_muted(audio.desktop.get())},
          {"elapsed", out.recording() ? (now - out.recordStart) / 1000 : 0ULL},
          {"drops", obs_get_lagged_frames()},
          {"encoder", out.active},
          {"recording", out.recording()},
          {"mute", obs_source_muted(audio.mic.get())},
          {"last", out.last},
          {"source", selected["name"]},
          {"seconds",
           std::min((now - out.started) / 1000, c.value("seconds", 60ULL))},
          {"replay", out.replay && obs_output_active(out.replay.get())}};
      if (!out.error.empty()) {
        s["error"] = out.error;
        out.error.clear();
      }
      pipe.send(s);
      if (ticks++ % 5 == 0)
        std::cout << s.dump() << std::endl;
    }
  }
  out.stop();
  return 0;
} catch (std::exception &e) {
  std::cerr << "T-Rex: " << e.what() << "\n";
  return 1;
}
