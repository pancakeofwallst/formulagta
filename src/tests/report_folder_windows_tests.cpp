// What is left in race_ai/reports after the start that follows a crash. Writes
// into report_folder_test beside the program, and removes it again.
//
// On Linux, from src:
//   x86_64-w64-mingw32-g++ -std=c++17 -static -Iprobe/src
//     tests/report_folder_windows_tests.cpp probe/src/problem_report.cpp
//     probe/src/crash_report.cpp probe/src/report_zip.cpp
//     -lole32 -o report_folder_tests.exe
//   wine report_folder_tests.exe
#include "problem_report.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
namespace report = race_ai::report;

namespace {

int failures = 0;
#define CHECK(what)                                         \
  do {                                                      \
    if (!(what)) {                                          \
      ++failures;                                           \
      std::printf("FAILED line %d: %s\n", __LINE__, #what); \
    }                                                       \
  } while (false)

void Write(const fs::path& file, const std::string& text) {
  std::ofstream(file, std::ios::binary) << text;
}

// A folder of the mod as it is when the game starts.
fs::path Fresh() {
  const fs::path data = fs::current_path() / "report_folder_test";
  fs::remove_all(data);
  fs::create_directories(data);
  Write(data / "probe.log", "how it started");
  return data;
}

std::string CrashLog(bool ours) {
  return std::string("Formula GTA crash log\r\nmod in the stack: ") +
         (ours ? "yes" : "no") + "\r\n";
}

}  // namespace

int main() {
  // Somebody else's crash: its log is kept, and no empty folder.
  fs::path data = Fresh();
  Write(data / "crash.log", CrashLog(false));
  report::Unfinished left = report::KeepUnfinished(data);
  CHECK(!left.any && left.other);
  CHECK(fs::exists(data / "other_crashes" / "1-crash.log"));
  CHECK(!fs::exists(data / "reports"));
  // Recording works after that, as it makes the folder anew.
  CHECK(report::Prepare(data));

  // The empty folders that an older version left go as well.
  data = Fresh();
  fs::create_directories(report::RecordingFolder(data));
  left = report::KeepUnfinished(data);
  CHECK(!left.any && !left.other && !fs::exists(data / "reports"));

  // Reports made earlier stay.
  data = Fresh();
  fs::create_directories(report::RecordingFolder(data));
  Write(data / "reports" / "formula-gta-report-1.zip", "zip");
  Write(data / "crash.log", CrashLog(false));
  left = report::KeepUnfinished(data);
  CHECK(!left.any && left.other);
  CHECK(fs::exists(data / "reports" / "formula-gta-report-1.zip"));
  CHECK(!fs::exists(report::RecordingFolder(data)));

  // So does whatever else somebody put into the folder.
  data = Fresh();
  fs::create_directories(report::RecordingFolder(data));
  Write(report::RecordingFolder(data) / "notes.txt", "mine");
  left = report::KeepUnfinished(data);
  CHECK(!left.any);
  CHECK(fs::exists(report::RecordingFolder(data) / "notes.txt"));

  // An unfinished recording and a crash of the mod are still there to pack.
  data = Fresh();
  fs::create_directories(report::RecordingFolder(data));
  Write(report::RecordingFolder(data) / "track_recording.bin", "cars");
  Write(data / "crash.log", CrashLog(false));
  left = report::KeepUnfinished(data);
  CHECK(left.any && left.other);
  CHECK(fs::exists(report::RecordingFolder(data) / "track_recording.bin"));
  data = Fresh();
  Write(data / "crash.log", CrashLog(true));
  left = report::KeepUnfinished(data);
  CHECK(left.any && !left.crash.empty());
  CHECK(fs::exists(report::RecordingFolder(data) / "crash.log"));

  fs::remove_all(data);
  std::printf(failures == 0 ? "ALL GOOD\n" : "%d FAILED\n", failures);
  return failures == 0 ? 0 : 1;
}
