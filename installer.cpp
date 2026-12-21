// T-Rex Recorder setup. The complete application is appended to this
// executable as a zip archive: run it once and the app lands in
// %LOCALAPPDATA%\T-Rex Recorder, a desktop shortcut appears (never
// overwriting one you already have) and the recorder starts.
//
//   --no-launch      install without starting or prompting (unattended checks)
//   --no-shortcut    install without touching the desktop
//   TREX_SETUP_DIR       override the install folder
//   TREX_SETUP_DESKTOP   override the folder that receives the shortcut
//
// Trailer layout: [stub][zip payload]["TREXPKG1"][u64 payload size].
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

bool quiet = false, noShortcut = false;

int fail(std::string why) {
  if (quiet) { // no window to talk to: leave the reason where tests can read it
    char dir[32768];
    DWORD n = GetTempPathA(32768, dir);
    std::string path = std::string(dir, n) + "trex-setup-error.txt";
    if (FILE *f = fopen(path.c_str(), "w")) {
      fprintf(f, "%s\n", why.c_str());
      fclose(f);
    }
    return 2;
  }
  MessageBoxA(nullptr,
              ("T-Rex Recorder could not be installed.\n\n" + why +
               "\n\nDownload the file again if the download was interrupted.")
                  .c_str(),
              "T-Rex Recorder", MB_OK | MB_ICONERROR);
  return 1;
}

bool exists(const std::wstring &path) {
  return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring env(const wchar_t *name) {
  wchar_t value[32768];
  DWORD n = GetEnvironmentVariableW(name, value, 32768);
  return n && n < 32768 ? std::wstring(value, n) : std::wstring();
}

// Runs a command with no console window and returns its exit code.
int run(const std::wstring &exe, const std::wstring &args) {
  std::wstring line = L"\"" + exe + L"\" " + args;
  std::vector<wchar_t> buffer(line.begin(), line.end());
  buffer.push_back(0);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), buffer.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    return -1;
  CloseHandle(pi.hThread);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  return int(code);
}

} // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
  const std::wstring commandLine = GetCommandLineW();
  quiet = commandLine.find(L"--no-launch") != std::wstring::npos;
  noShortcut = commandLine.find(L"--no-shortcut") != std::wstring::npos;

  wchar_t self[32768];
  if (!GetModuleFileNameW(nullptr, self, 32768))
    return fail("Locating this installer failed.");

  // ---- read the payload that was appended to this file -----------------
  HANDLE file = CreateFileW(self, GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE)
    return fail("Opening this installer failed.");
  LARGE_INTEGER total{};
  GetFileSizeEx(file, &total);
  char trailer[16];
  LARGE_INTEGER at{};
  at.QuadPart = total.QuadPart - 16;
  DWORD got = 0;
  if (total.QuadPart <= 16 || !SetFilePointerEx(file, at, nullptr, FILE_BEGIN) ||
      !ReadFile(file, trailer, 16, &got, nullptr) || got != 16) {
    CloseHandle(file);
    return fail("The download is incomplete.");
  }
  if (memcmp(trailer, "TREXPKG1", 8) != 0) {
    CloseHandle(file);
    return fail("This file does not end like a T-Rex Recorder installer.");
  }
  uint64_t payload = 0;
  memcpy(&payload, trailer + 8, 8);
  const LONGLONG start = total.QuadPart - 16 - (LONGLONG)payload;
  if (!payload || start < 0) {
    CloseHandle(file);
    return fail("The embedded archive has an impossible size.");
  }

  // ---- install folder ---------------------------------------------------
  std::wstring install = env(L"TREX_SETUP_DIR");
  if (install.empty()) {
    std::wstring base = env(L"LOCALAPPDATA");
    if (base.empty()) {
      CloseHandle(file);
      return fail("LOCALAPPDATA is not set.");
    }
    install = base + L"\\T-Rex Recorder";
  }
  CreateDirectoryW(install.c_str(), nullptr);

  // ---- unpack: stream the payload to a temp zip, hand it to Windows tar --
  wchar_t temp[32768];
  DWORD tempLen = GetTempPathW(32768, temp);
  wchar_t zipName[64];
  swprintf(zipName, 64, L"trex-setup-%lu.zip", GetCurrentProcessId());
  std::wstring zip = std::wstring(temp, tempLen) + zipName;

  at.QuadPart = start;
  if (!SetFilePointerEx(file, at, nullptr, FILE_BEGIN)) {
    CloseHandle(file);
    return fail("Seeking in this installer failed.");
  }
  HANDLE out = CreateFileW(zip.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, 0, nullptr);
  if (out == INVALID_HANDLE_VALUE) {
    CloseHandle(file);
    return fail("Writing to the temporary folder failed (disk full?).");
  }
  std::vector<char> buffer(1 << 20);
  LONGLONG remaining = (LONGLONG)payload;
  bool copied = true;
  while (remaining > 0) {
    DWORD want = (DWORD)std::min<LONGLONG>(remaining, (LONGLONG)buffer.size());
    DWORD chunk = 0, written = 0;
    if (!ReadFile(file, buffer.data(), want, &chunk, nullptr) || !chunk ||
        !WriteFile(out, buffer.data(), chunk, &written, nullptr) ||
        written != chunk) {
      copied = false;
      break;
    }
    remaining -= chunk;
  }
  CloseHandle(out);
  CloseHandle(file);
  if (!copied || remaining) {
    DeleteFileW(zip.c_str());
    return fail("Copying the archive failed (disk full?).");
  }

  wchar_t systemDir[32768];
  GetSystemDirectoryW(systemDir, 32768);
  std::wstring tar = std::wstring(systemDir) + L"\\tar.exe";
  if (!exists(tar)) {
    DeleteFileW(zip.c_str());
    return fail("Windows' tar helper is missing (Windows 10 1803 or newer).");
  }
  int code = run(tar, L"-xf \"" + zip + L"\" -C \"" + install + L"\"");
  DeleteFileW(zip.c_str());

  std::wstring entry = install + L"\\T-Rex Recorder.cmd";
  if (code != 0 || !exists(entry) || !exists(install + L"\\recorder-ui.exe")) {
    if (code == 0)
      return fail("The unpacked application is incomplete.");
    return fail("Unpacking the archive failed (is T-Rex Recorder still "
                "running? Quit it and try again).");
  }

  auto ps = std::wstring(systemDir) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
  if (run(ps, L"-NoProfile -ExecutionPolicy Bypass -File \"" + install +
              L"\\stage-runtime.ps1\"") != 0)
    return fail("Install OBS Studio 33.0.3 x64 in its default location, quit T-Rex Recorder and retry.");

  // Use the installed binary for All apps and preserve existing desktop links.
  if (!noShortcut) {
    std::wstring desktop = env(L"TREX_SETUP_DESKTOP");
    wchar_t known[32768];
    if (desktop.empty() &&
        SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr,
                                   SHGFP_TYPE_CURRENT, known)))
      desktop = known;
    SetEnvironmentVariableW(L"TREX_INSTALL", install.c_str());
    SetEnvironmentVariableW(L"TREX_DESKTOP", desktop.c_str());
    if (run(ps, LR"ps(-NoProfile -Command "$ErrorActionPreference='Stop';
      $root=$env:TREX_INSTALL; $shell=New-Object -ComObject WScript.Shell;
      function Link($dir) {
        $s=$shell.CreateShortcut((Join-Path $dir 'T-Rex Recorder.lnk'));
        $s.TargetPath=Join-Path $root 'recorder-ui.exe';
        $s.WorkingDirectory=$root;
        $s.IconLocation=(Join-Path $root 'assets\logo.ico')+',0'; $s.Save()
      }
      if (!$env:TREX_SETUP_DESKTOP) { Link ([Environment]::GetFolderPath('Programs')) }
      if ($env:TREX_DESKTOP -and !(Test-Path -LiteralPath (Join-Path $env:TREX_DESKTOP 'T-Rex Recorder.lnk'))) { Link $env:TREX_DESKTOP }")ps") != 0)
      return fail("Windows could not create the recorder shortcuts.");
  }

  // ---- go ---------------------------------------------------------------
  if (!quiet)
    ShellExecuteW(nullptr, L"open", entry.c_str(), nullptr, install.c_str(),
                  SW_SHOWNORMAL);
  return 0;
}
