#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>

// The file a player can attach to a problem report. Races are recorded into
// race_ai/reports/recording while the player's switch is on; afterwards all of
// it goes into one zip beside that folder. After a crash its log goes the same
// way, whether or not a race was being recorded. Nothing here sends anything.
namespace race_ai::report {

// With the recordings no larger than this the zip stays under the 25 MB that
// GitHub takes as an attachment.
inline constexpr std::uint64_t kMostRecorded = 90u * 1000u * 1000u;

[[nodiscard]] std::filesystem::path RecordingFolder(
    const std::filesystem::path& data);

// Makes the folder to record into.
[[nodiscard]] bool Prepare(const std::filesystem::path& data);

struct Unfinished {
  bool any = false;    // There is something to pack.
  std::string crash;   // The log of the crash, if the mod was part of it.
  bool other = false;  // It was not, and the log went to the folder below.
};
// Crashes that do not show the mod, for when somebody asks about them: the mod
// makes no report of them and does not bring them up. 1-crash.log is the newest,
// and 1-probe.log is how the mod started that time.
inline constexpr wchar_t kOtherCrashes[] = L"other_crashes";
inline constexpr int kMostOtherCrashes = 5;
// The game crashed, or was closed while recording: puts that session's start-up
// log beside what is there of it, before this session's takes its place.
Unfinished KeepUnfinished(const std::filesystem::path& data);

struct Result {
  bool made = false;
  std::string name;
  std::uint64_t bytes = 0;
};
// Packs the recording and removes it. `stamp` becomes part of the name. When
// that fails the recording stays.
Result Pack(const std::filesystem::path& data, const std::string& version,
            const std::string& stamp);

// Packs on a thread of its own, so that the drivers never wait for it.
class Packer {
 public:
  ~Packer();
  bool Start(const std::filesystem::path& data, const std::string& version,
             const std::string& stamp);
  [[nodiscard]] bool busy() const noexcept {
    return busy_.load(std::memory_order_acquire);
  }
  // True once for each finished packing.
  bool Finished(Result* result);

 private:
  std::thread thread_;
  std::atomic<bool> busy_{false};
  Result result_;
};

}  // namespace race_ai::report
