#pragma once
#include "core-capture/capture.hpp"
#include <atomic>

namespace clip_recovery {
struct Result {
  string summary;
  fs::path last;
};

inline bool managed(const fs::path &path) {
  const auto name = path.filename().native();
  return name.starts_with(L"Recording-") || name.starts_with(L"Replay-");
}

// Snapshot names before any output starts. A second daemon, a muxer still
// draining, or another writer must also pass the sharing check below.
inline std::vector<fs::path> pending(const fs::path &folder) {
  std::vector<fs::path> files;
  for (const auto &entry : fs::directory_iterator(folder / "pending")) {
    const auto &path = entry.path();
    const auto ext = path.extension();
    if (managed(path) && (ext == L".mp4" || ext == L".mkv" || ext == L".mka"))
      files.push_back(path);
  }
  return files;
}

// No shell or PATH lookup. Only quote absolute Windows file names, never
// untrusted FFmpeg options, and restrict demuxing to local recorder formats.
inline std::wstring quote(const fs::path &file) {
  return L"\"" + file.native() + L"\"";
}

inline bool run(const fs::path &exe, const std::wstring &args,
                const std::atomic_bool &cancel) {
  auto line = quote(exe) + L" " + args;
  STARTUPINFOW info{sizeof(info)};
  PROCESS_INFORMATION child{};
  if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr,
                      nullptr, &info, &child))
    return false;
  CloseHandle(child.hThread);
  std::unique_ptr<void, Drop<CloseHandle>> process(child.hProcess);
  auto deadline = GetTickCount64() + 30 * 60 * 1000;
  while (!cancel && GetTickCount64() < deadline) {
    DWORD status = WaitForSingleObject(process.get(), 100);
    if (status == WAIT_OBJECT_0) {
      DWORD code;
      return GetExitCodeProcess(process.get(), &code) && code == 0;
    }
    if (status != WAIT_TIMEOUT)
      break;
  }
  TerminateProcess(process.get(), ERROR_CANCELLED);
  WaitForSingleObject(process.get(), 1000);
  return false;
}

struct Staging {
  fs::path dir, media, probe;
  explicit Staging(const fs::path &parent)
      : dir(parent / (L".trex-recover-" + std::to_wstring(GetCurrentProcessId()) +
                      L"-" + std::to_wstring(GetTickCount64()))),
        media(dir / L"clip.mkv"), probe(dir / L"probe.json") {
    check(fs::create_directory(dir), "Cannot create recovery workspace");
  }
  ~Staging() {
    std::error_code ignored;
    fs::remove(probe, ignored);
    fs::remove(media, ignored);
    fs::remove(dir, ignored);
  }
};

inline Result recover(const fs::path &root, const std::vector<fs::path> &files,
                      const std::atomic_bool &cancel) {
  Result result;
  if (files.empty())
    return result;
  const auto ffmpeg = root / L"ffmpeg.exe", ffprobe = root / L"ffprobe.exe";
  std::error_code ec;
  if (!fs::is_regular_file(ffmpeg, ec) || !fs::is_regular_file(ffprobe, ec))
    return {"Recovery needs ffmpeg.exe and ffprobe.exe. Originals kept in pending.", {}};

  unsigned recovered = 0, busy = 0, failed = 0, notesLeft = 0;
  for (const auto &src : files) {
    if (cancel)
      break;
    try {
      HANDLE handle = CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                  nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
      if (handle == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_SHARING_VIOLATION)
          ++busy;
        else
          ++failed;
        continue;
      }
      std::unique_ptr<void, Drop<CloseHandle>> input(handle);
      BY_HANDLE_FILE_INFORMATION details{};
      if (!GetFileInformationByHandle(handle, &details) ||
          (details.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
          !(details.nFileSizeHigh || details.nFileSizeLow)) {
        ++failed;
        continue;
      }
      bool sound = src.extension() == L".mka";
      auto dst = src.parent_path().parent_path() / src.stem();
      dst += sound ? L".recovered.mka" : L".recovered.mkv";
      if (fs::exists(dst) ||
          fs::space(src.parent_path()).available <= fs::file_size(src) + (1ULL << 30)) {
        ++failed;
        continue;
      }
      Staging tmp(src.parent_path());
      std::wstring format = src.extension() == L".mp4" ? L"mov" : L"matroska";
      if (!run(ffmpeg,
               L"-nostdin -n -v error -protocol_whitelist file -fflags +discardcorrupt -f " +
                   format + L" -i " + quote(src) +
                   L" -map 0:v? -map 0:a? -c copy -f matroska " + quote(tmp.media), cancel) ||
          !run(ffprobe,
               L"-v error -protocol_whitelist file -f matroska -select_streams " +
                   std::wstring(sound ? L"a:0" : L"v:0") +
                   L" -read_intervals %+#128 -count_packets -show_entries "
                   L"stream=nb_read_packets:format=duration -of json -o " +
                   quote(tmp.probe) + L" -i " + quote(tmp.media), cancel)) {
        ++failed;
        continue;
      }
      std::ifstream report(tmp.probe);
      auto probe = J::parse(report);
      report.close();
      if (!(std::stod(probe.at("format").at("duration").get<string>()) > 0) ||
          std::stoul(probe.at("streams").at(0).at("nb_read_packets").get<string>()) == 0 ||
          !MoveFileExW(tmp.media.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH)) {
        ++failed;
        continue;
      }
      ++recovered;
      result.last = dst;
      auto notes = src, savedNotes = dst;
      notes += L".trex.json";
      savedNotes += L".trex.json";
      if (!MoveFileExW(notes.c_str(), savedNotes.c_str(), MOVEFILE_WRITE_THROUGH) &&
          GetLastError() != ERROR_FILE_NOT_FOUND)
        ++notesLeft;
      // Never delete a potentially more complete original. Retire it from the
      // next scan even if the user later renames the recovered library entry.
      input.reset();
      auto original = src;
      original += L".original";
      MoveFileExW(src.c_str(), original.c_str(), MOVEFILE_WRITE_THROUGH);
    } catch (const std::exception &e) {
      std::cerr << "Clip recovery: " << e.what() << '\n';
      ++failed;
    }
  }
  result.summary = "Recovered: " + std::to_string(recovered);
  if (busy)
    result.summary += ", in use: " + std::to_string(busy);
  if (failed)
    result.summary += ", not recovered: " + std::to_string(failed);
  if (notesLeft)
    result.summary += ", notes left in pending: " + std::to_string(notesLeft);
  result.summary += ". Originals kept in pending.";
  return result;
}

inline Result recover(const fs::path &root, const fs::path &folder) {
  return recover(root, pending(folder), std::atomic_bool{false});
}
} // namespace clip_recovery
