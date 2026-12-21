#pragma once
#include "core-capture/capture.hpp"
#include <array>

inline void replaceJson(const fs::path &path, const J &value) {
  auto data = value.dump();
  auto tmp = path;
  tmp += L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64());
  HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  check(file != INVALID_HANDLE_VALUE, "Cannot create " + path.filename().string());
  DWORD written = 0;
  bool ok = data.size() <= MAXDWORD &&
            WriteFile(file, data.data(), DWORD(data.size()), &written, nullptr) &&
            written == data.size() && FlushFileBuffers(file);
  CloseHandle(file);
  if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DeleteFileW(tmp.c_str());
    throw std::runtime_error("Cannot save " + path.filename().string());
  }
}

struct Preferences {
  fs::path path;
  J overrides = J::object();
  J config = J::object();

  explicit Preferences(const fs::path &root)
      : path(root / "recorder-preferences.json") {
    if (std::ifstream defaults(root / "settings.json"); defaults)
      defaults >> config;
    if (std::ifstream local(path); local)
      local >> overrides;
    check(config.is_object() && overrides.is_object(), "Invalid preferences");
    config.update(overrides);
  }
  void save(const J &changes) {
    config.update(changes);
    overrides.update(changes);
    replaceJson(path, overrides);
  }
};

inline int boundedNumber(const J &value, int low, int high) {
  check(value.is_number_integer() && value >= low && value <= high,
        "Choose a number from " + std::to_string(low) + " to " +
            std::to_string(high));
  return value.get<int>();
}

struct Hotkeys {
  static constexpr std::array names{"toggle", "save", "muteKey", "overlay",
                                    "pause", "bookmark"};
  static constexpr int defaults[] = {VK_F9, VK_F10, VK_F8, 'Z', VK_F7, 'B'};
  std::array<int, names.size()> ids{};
  J keys = J::object();
  string error;

  explicit Hotkeys(const J &config) {
    for (size_t i = 0; i < names.size(); ++i) {
      int vk = config.value(names[i], defaults[i]);
      keys[names[i]] = vk;
      int id = int(i + 1);
      if (vk >= VK_BACK && vk <= 254 &&
          RegisterHotKey(nullptr, id, MOD_ALT | MOD_NOREPEAT, vk))
        ids[i] = id;
    }
    conflicts();
    if (!error.empty())
      std::cerr << error << '\n';
  }
  ~Hotkeys() {
    for (int id : ids)
      if (id)
        UnregisterHotKey(nullptr, id);
  }
  void conflicts() {
    error.clear();
    for (size_t i = 0; i < ids.size(); ++i)
      if (!ids[i]) {
        error += error.empty() ? "Shortcut unavailable: " : ", ";
        error += names[i];
      }
  }
  void assign(const string &action, int vk) {
    auto it = std::find(names.begin(), names.end(), action);
    check(it != names.end(), "Unknown shortcut");
    size_t i = it - names.begin();
    if (!ids[i] || keys[action] != vk) {
      // Reserve using the alternate ID first: a rejected edit keeps the old key.
      int id = int(i + 1);
      if (ids[i] == id)
        id += int(names.size());
      if (!RegisterHotKey(nullptr, id, MOD_ALT | MOD_NOREPEAT, vk)) {
        conflicts();
        if (!error.empty())
          error += ". ";
        error += "That Alt shortcut is already in use or reserved";
        throw std::runtime_error(error);
      }
      if (ids[i])
        UnregisterHotKey(nullptr, ids[i]);
      ids[i] = id;
      keys[action] = vk;
    }
    conflicts();
  }
  const char *command(WPARAM id) const {
    for (size_t i = 0; i < ids.size(); ++i)
      if (ids[i] && WPARAM(ids[i]) == id)
        return i == 2 ? "mute" : names[i];
    return nullptr;
  }
};
