#pragma once

#include "race_ai/core/live_menu.hpp"
#include "race_ai/core/race_setup.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>

// The F12 settings screen: a small window of our own above the game's, so it
// needs no other mod and touches neither the game nor its graphics. It owns
// only the screen, its keys and saving; applying the settings remains in
// WorkerMain so there is one configuration authority. 1.1.1-rc.1 keeps F12
// from leaking to CNF 2.0's overlay, which made the menu feel unresponsive
// there; the update is confirmed working in the full game with Scarlett
// Doppler's cnf-loader for CNF 2.0.
class IngameMenuRuntime final {
 public:
  IngameMenuRuntime() = default;
  ~IngameMenuRuntime();
  IngameMenuRuntime(const IngameMenuRuntime&) = delete;
  IngameMenuRuntime& operator=(const IngameMenuRuntime&) = delete;

  void SetStoragePath(const std::wstring& path);
  void SetSnapshot(const race_ai::core::LiveMenuConfig& snapshot);
  void SetDefaults(const race_ai::core::LiveMenuConfig& defaults);
  // What the page "Race setup" works on. Before Start; it must outlive this.
  void SetRaceSetup(race_ai::core::RaceSetupDesk* desk) { race_setup_ = desk; }
  // Which course is being raced and who is driving it.
  void SetCourseStatus(const std::string& status);
  // The mod does nothing, because this is not the game it was made for.
  void SetOff(bool off) noexcept { off_.store(off, std::memory_order_release); }

  // The mod can change the view while racing, so there is a row for it.
  void SetCameraWorks(bool works) noexcept {
    camera_works_.store(works, std::memory_order_release);
  }

  // The same for nitrous in opponents' cars.
  void SetNitrousWorks(bool works) noexcept {
    nitrous_works_.store(works, std::memory_order_release);
  }

  // The player wants races recorded for a problem report. Off at every start.
  [[nodiscard]] bool report_wanted() const noexcept {
    return report_wanted_.load(std::memory_order_acquire);
  }
  // Recording ends by itself when the file is as big as a report may be.
  void EndReport() { report_wanted_.store(false, std::memory_order_release); }
  // How it stands with that, for the line at the bottom.
  void SetReportStatus(const std::string& status, bool failed);

  // The game crashed last time: asks, once its picture is there, whether the
  // player wants to report it. `log` is what was written down, `zip` the file
  // for the report, or empty.
  void AskAboutCrash(const std::string& log, const std::filesystem::path& zip);
  // With this file beside the settings nobody is asked.
  static constexpr wchar_t kDoNotAsk[] = L"no_crash_question.flag";

  // Starts and stops the screen's thread. Not from DllMain.
  bool Start(HMODULE module, std::string* error);
  void Stop();

  // Its thread is up and listens for the key.
  [[nodiscard]] bool ready() const noexcept {
    return ready_.load(std::memory_order_acquire);
  }
  // The keyboard hook is installed; without it the keys still work, but the
  // game hears them too.
  [[nodiscard]] bool hook_installed() const noexcept {
    return hook_installed_.load(std::memory_order_acquire);
  }
  // How often a key went past the hook, so that it was put in again.
  [[nodiscard]] std::uint32_t hook_lost() const noexcept {
    return hook_lost_.load(std::memory_order_acquire);
  }
  // It ended because something went wrong. There is no screen until a restart.
  [[nodiscard]] bool failed() const noexcept {
    return failed_.load(std::memory_order_acquire);
  }
  [[nodiscard]] bool started() const noexcept { return thread_.joinable(); }
  [[nodiscard]] bool open() const noexcept {
    return open_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::uint64_t saves() const noexcept {
    return saves_.load(std::memory_order_acquire);
  }

 private:
  struct Window;

  void ThreadMain();
  bool SaveState(const race_ai::core::LiveMenuConfig& state);
  race_ai::core::LiveMenuConfig Snapshot() const;
  race_ai::core::LiveMenuConfig Defaults() const;
  std::string CourseStatus() const;
  std::wstring StoragePath() const;

  mutable SRWLOCK state_lock_{};
  race_ai::core::LiveMenuConfig snapshot_{};
  race_ai::core::LiveMenuConfig defaults_{};
  std::string course_status_;
  std::wstring storage_path_;
  std::string report_status_;
  bool report_failed_ = false;
  std::string crash_log_;
  std::filesystem::path crash_zip_;

  race_ai::core::RaceSetupDesk* race_setup_ = nullptr;
  HMODULE module_ = nullptr;
  std::thread thread_;
  HANDLE stop_event_ = nullptr;
  std::atomic<bool> ready_{false};
  std::atomic<bool> hook_installed_{false};
  std::atomic<std::uint32_t> hook_lost_{0};
  std::atomic<bool> failed_{false};
  std::atomic<bool> open_{false};
  std::atomic<std::uint64_t> saves_{0};
  std::atomic<bool> report_wanted_{false};
  std::atomic<std::uint64_t> report_news_{0};
  std::atomic<bool> crash_waiting_{false};
  std::atomic<bool> off_{false};
  std::atomic<bool> camera_works_{false};
  std::atomic<bool> nitrous_works_{false};
};
