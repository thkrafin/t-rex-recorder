#pragma once
#include "encoder/output.hpp"
#include "preferences.hpp"
#include <ctime>

struct Appointment {
  string text;
  std::time_t when = 0;

  static Appointment parse(const string &value) {
    if (value.empty())
      return {};
    constexpr auto format = "Enter a local date and time as YYYY-MM-DD HH:MM";
    check(value.size() == 16 && value[4] == '-' && value[7] == '-' &&
              value[10] == ' ' && value[13] == ':', format);
    auto number = [&](int pos, int digits) {
      int n = 0;
      while (digits--) {
        char c = value[pos++];
        check(c >= '0' && c <= '9', format);
        n = n * 10 + c - '0';
      }
      return n;
    };
    std::tm local{};
    local.tm_year = number(0, 4) - 1900;
    local.tm_mon = number(5, 2) - 1;
    local.tm_mday = number(8, 2);
    local.tm_hour = number(11, 2);
    local.tm_min = number(14, 2);
    local.tm_isdst = -1;
    auto at = std::mktime(&local);
    // mktime normalizes invalid days and daylight-saving gaps. Reject both.
    char actual[17];
    check(at > 0 && localtime_s(&local, &at) == 0 &&
              std::strftime(actual, sizeof actual, "%Y-%m-%d %H:%M", &local) &&
              value == actual, "Invalid local date or time");
    return {value, at};
  }
};

struct RecordingTimer {
  Appointment start, stop;
  ULONGLONG deadline = 0;
  enum class Action { None, Start, Stop, Missed };

  void set(const string &from, const string &until, bool recording,
           std::time_t wall) {
    auto first = Appointment::parse(from), last = Appointment::parse(until);
    check(!first.when || (!recording && !deadline),
          "Finish the recording or countdown before scheduling a start");
    check(!first.when || first.when > wall, "Choose a future start time");
    check(!last.when || last.when > std::max(wall, first.when),
          "Choose a future stop time after the start");
    start = std::move(first);
    stop = std::move(last);
  }
  uint64_t counting(ULONGLONG now) const {
    return deadline > now ? (deadline - now + 999) / 1000 : 0;
  }
  void toggle(int countdown, ULONGLONG now) {
    if (deadline) {
      *this = {};
      return;
    }
    start = {};
    deadline = now + countdown * 1000ULL;
  }
  Action due(ULONGLONG now, std::time_t wall, bool recording,
             uint64_t elapsed, uint64_t duration) {
    // Never begin a missed appointment after waking past its end.
    if ((stop.when && wall >= stop.when) ||
        (recording && duration && elapsed >= duration)) {
      *this = {};
      return recording ? Action::Stop : Action::Missed;
    }
    if ((deadline && now >= deadline) || (start.when && wall >= start.when)) {
      start = {};
      deadline = 0;
      return Action::Start;
    }
    return Action::None;
  }
};

inline fs::path notesFor(fs::path file) {
  file += L".trex.json";
  return file;
}

struct Recording {
  Output &out;
  RecordingTimer timer;
  J notes = J::array();
  bool audioOnly;
  int countdown;
  uint64_t duration;

  Recording(Output &output, const J &config)
      : out(output), audioOnly(config.value("audioOnly", false)),
        countdown(std::clamp(config.value("countdown", 0), 0, 60)),
        duration(std::clamp(config.value("duration", 0), 0, 86400)) {}

  void mark(const string &text) {
    check(out.recording(), "Start recording before adding a bookmark");
    notes.push_back({{"seconds", out.elapsed()}, {"text", text}});
    try {
      replaceJson(notesFor(out.file), notes);
    } catch (...) {
      notes.erase(notes.end() - 1);
      throw;
    }
  }
  void finish() {
    timer = {};
    if (!out.rec)
      return;
    auto pending = notes.empty() ? fs::path{} : notesFor(out.file);
    out.stop();
    notes.clear();
    // A replay may have completed concurrently. Never attach notes to out.last.
    if (!pending.empty() && !out.recorded.empty())
      check(MoveFileExW(pending.c_str(), notesFor(out.recorded).c_str(),
                        MOVEFILE_WRITE_THROUGH),
            "Recording saved, but notes remain in " + Output::utf8(pending));
  }
  void toggle(ULONGLONG now) {
    if (out.rec)
      finish();
    else
      timer.toggle(countdown, now);
  }
  bool tick(ULONGLONG now, std::time_t wall) {
    using Action = RecordingTimer::Action;
    auto action = timer.due(now, wall, bool(out.rec),
                            duration && out.rec ? out.elapsed() : 0, duration);
    switch (action) {
    case Action::Start:
      try {
        out.start(audioOnly);
      } catch (...) {
        timer = {};
        throw;
      }
      break;
    case Action::Stop:
      finish();
      break;
    case Action::Missed:
      throw std::runtime_error("Scheduled stop passed without a recording");
    case Action::None:
      return false;
    }
    return true;
  }
};
