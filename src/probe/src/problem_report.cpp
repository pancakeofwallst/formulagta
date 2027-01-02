#include "problem_report.hpp"

#include "crash_log.hpp"
#include "crash_report.hpp"
#include "report_zip.hpp"

#include <windows.h>

#include <fstream>
#include <system_error>
#include <vector>

namespace race_ai::report {
namespace {

namespace fs = std::filesystem;

// What is recorded, and what the mod has anyway that helps to understand it.
constexpr const char* kRecorded[] = {"track_recording.bin",
                                     "mode_a_control.log", "track_guide.log"};
constexpr const char* kBeside[] = {"live_controls.json", "race_ai.json",
                                   "track_guide.json", "car_grip.json"};
constexpr char kStartLog[] = "probe.log";
// Many times what crash_log.cpp writes. A damaged file can be of any size.
constexpr std::size_t kLongestCrashLog = 256u * 1024u;
// With the long logs switched on it has no limit, and five of them are kept.
constexpr std::uintmax_t kLongestStartLog = 2u * 1024u * 1024u;

std::string AboutCrash(const std::string& version, const std::string& stamp,
                       bool recorded) {
  return "Formula GTA " + version + ", packed after the game crashed (" + stamp +
         " UTC)\r\n\r\n"
         "Formula GTA logs every crash of the game. Its code was running in "
         "this one, so it\r\nmay be the cause, but this file does not say "
         "that it is.\r\n\r\n"
         "In here:\r\n"
         "  crash.log             what crashed, and where in which program "
         "file;\r\n"
         "                        the processor's registers; your version of "
         "Windows;\r\n"
         "                        the file names of other mods\r\n"
         "  probe.log             how the mod started\r\n"
         "  the .json files       your settings for the mod, and the grip it "
         "measured per car\r\n" +
         (recorded
              ? "  the other files       the race that was being recorded\r\n"
              : "") +
         "\r\nNot in here: your name, accounts, save, folder names or the "
         "game's memory.\r\n\r\n"
         "Attach the whole zip to your report and please say what you were doing "
         "when it\r\ncrashed, and whether it happens again.\r\n";
}

// Puts a crash that is not the mod's with the others, and the oldest out.
bool KeepOther(const fs::path& data, const fs::path& crash_log,
               const fs::path& start_log) {
  const fs::path folder = data / kOtherCrashes;
  const auto place = [&folder](int number, const char* name) {
    return folder / (std::to_string(number) + "-" + name);
  };
  std::error_code error;
  fs::create_directories(folder, error);
  for (const char* name : {"crash.log", kStartLog}) {
    fs::remove(place(kMostOtherCrashes, name), error);
    for (int number = kMostOtherCrashes - 1; number > 0; --number) {
      if (!fs::exists(place(number, name), error)) continue;
      fs::rename(place(number, name), place(number + 1, name), error);
    }
  }
  const std::uintmax_t size =
      start_log.empty() ? 0 : fs::file_size(start_log, error);
  if (!error && size != 0 && size <= kLongestStartLog) {
    // A copy: a recording that the crash cut short needs it as well.
    fs::copy_file(start_log, place(1, kStartLog),
                  fs::copy_options::overwrite_existing, error);
  }
  fs::rename(crash_log, place(1, "crash.log"), error);
  return !error;
}

std::string About(const std::string& version, const std::string& stamp) {
  return "Formula GTA " + version + ", recorded for a problem report (" + stamp +
         " UTC)\r\n\r\n"
         "In here:\r\n"
         "  track_recording.bin   where each car was and how fast\r\n"
         "  mode_a_control.log    what the drivers did with wheel and pedals\r\n"
         "  track_guide.log       the path they were following\r\n"
         "  probe.log             how the mod started\r\n"
         "  the .json files       your settings for the mod, and the grip it "
         "measured per car\r\n\r\n"
         "Not in here: your name, accounts, save, folder names or anything else "
         "from your PC.\r\n\r\n"
         "Attach the whole zip to your report and please say:\r\n"
         "  - which race it was and which car you drove\r\n"
         "  - what went wrong, and about when (first corner, lap 2, ...)\r\n"
         "  - which car it happened to, if you know\r\n";
}

}  // namespace

fs::path RecordingFolder(const fs::path& data) {
  return data / L"reports" / L"recording";
}

bool Prepare(const fs::path& data) {
  std::error_code error;
  fs::create_directories(RecordingFolder(data), error);
  return fs::is_directory(RecordingFolder(data), error);
}

Unfinished KeepUnfinished(const fs::path& data) {
  Unfinished left;
  const fs::path folder = RecordingFolder(data);
  const fs::path log = data / crash::kFileName;
  std::error_code error;
  // It is there while the game runs, and empty unless the game crashed.
  const std::uintmax_t size = fs::file_size(log, error);
  const bool crashed = !error && size != 0 && Prepare(data);
  if (crashed) fs::rename(log, folder / crash::kFileName, error);
  if (!fs::is_directory(folder, error)) return left;
  // Also one that could not be packed at the last start.
  if (std::ifstream file(folder / crash::kFileName, std::ios::binary); file) {
    left.crash.resize(kLongestCrashLog);
    file.read(left.crash.data(),
              static_cast<std::streamsize>(left.crash.size()));
    left.crash.resize(static_cast<std::size_t>(file.gcount()));
    // Windows will not delete the file while this handle keeps it open.
    file.close();
    // A crash elsewhere in the process is neither the mod's report to make nor
    // something to attach to an unrelated recording. Old logs are read the
    // same way, so a report that rc.1 already offered cannot come back. But the
    // mod can have a part in one without being on the stack, so it is kept.
    if (crash::ReadLog(left.crash).ours) {
      left.any = true;
    } else {
      left.crash.clear();
      left.other = KeepOther(data, folder / crash::kFileName,
                             crashed ? data / kStartLog : fs::path());
      fs::remove(folder / crash::kFileName, error);
    }
  }
  for (const char* name : kRecorded) {
    left.any = fs::exists(folder / name, error) || left.any;
  }
  if (left.any && (crashed || !fs::exists(folder / kStartLog, error))) {
    fs::rename(data / kStartLog, folder / kStartLog, error);
  }
  if (!left.any) {
    // A crash that is not the mod's only passed through. 1.1.0-rc.2 to 1.1.2 left
    // these two behind. They go only when nothing is in them.
    fs::remove(folder, error);
    fs::remove(folder.parent_path(), error);
  }
  return left;
}

Result Pack(const fs::path& data, const std::string& version,
            const std::string& stamp) {
  Result result;
  const fs::path folder = RecordingFolder(data);
  std::error_code error;
  const fs::path crash_log = folder / crash::kFileName;
  bool crashed = fs::exists(crash_log, error);
  if (crashed) {
    std::string log(kLongestCrashLog, '\0');
    std::ifstream file(crash_log, std::ios::binary);
    file.read(log.data(), static_cast<std::streamsize>(log.size()));
    log.resize(static_cast<std::size_t>(file.gcount()));
    crashed = crash::ReadLog(log).ours;
  }
  bool recorded = false;
  for (const char* name : kRecorded) {
    recorded = fs::exists(folder / name, error) || recorded;
  }
  std::vector<ZipEntry> entries;
  entries.push_back({"ABOUT THIS FILE.txt",
                     {},
                     crashed ? AboutCrash(version, stamp, recorded)
                             : About(version, stamp)});
  if (crashed) entries.push_back({"race_ai/crash.log", crash_log, {}});
  for (const char* name : kRecorded) {
    entries.push_back({std::string("race_ai/") + name, folder / name, {}});
  }
  // Of an unfinished recording the log of its own session, else the present one.
  const fs::path own_log = folder / kStartLog;
  entries.push_back({std::string("race_ai/") + kStartLog,
                     fs::exists(own_log, error) ? own_log : data / kStartLog,
                     {}});
  for (const char* name : kBeside) {
    entries.push_back({std::string("race_ai/") + name, data / name, {}});
  }
  result.name = (crashed ? "formula-gta-crash-" : "formula-gta-report-") +
                stamp + ".zip";
  if (!WriteZip(data / L"reports" / result.name, entries, &result.bytes)) {
    return result;
  }
  result.made = true;
  for (const char* name : kRecorded) fs::remove(folder / name, error);
  fs::remove(crash_log, error);
  fs::remove(own_log, error);
  fs::remove(folder, error);  // only when nothing else is in it
  return result;
}

Packer::~Packer() {
  if (thread_.joinable()) thread_.join();
}

bool Packer::Start(const fs::path& data, const std::string& version,
                   const std::string& stamp) {
  if (busy() || thread_.joinable()) return false;
  busy_.store(true, std::memory_order_release);
  try {
    thread_ = std::thread([this, data, version, stamp] {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
      try {
        result_ = Pack(data, version, stamp);
      } catch (...) {
        result_ = Result{};
      }
      busy_.store(false, std::memory_order_release);
    });
  } catch (...) {
    busy_.store(false, std::memory_order_release);
    return false;
  }
  return true;
}

bool Packer::Finished(Result* result) {
  if (busy() || !thread_.joinable()) return false;
  thread_.join();
  *result = result_;
  return true;
}

}  // namespace race_ai::report
