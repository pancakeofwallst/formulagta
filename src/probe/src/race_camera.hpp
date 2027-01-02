#pragma once

#include "race_ai/core/player_tracker.hpp"
#include "race_ai/core/race_camera.hpp"
#include "race_ai/core/road_objects.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace race_ai::probe {

// Shows races in the game's own first-person view when the player wants that.
//
// It asks the game for the view, through one number in the game's memory, and
// the game does the rest: where the eyes are, the driver's head, near things,
// shaking and looking behind. Nothing of the game's code is changed. With the
// choice on "game" and no discovery log, the game's camera is not even looked at.
class RaceCameraRuntime final {
 public:
  RaceCameraRuntime() = default;
  RaceCameraRuntime(const RaceCameraRuntime&) = delete;
  RaceCameraRuntime& operator=(const RaceCameraRuntime&) = delete;

  // --- From the worker thread ---
  // Compares the game's code with what is known of it. Without a match nothing
  // here ever does anything.
  bool Bind(std::uint64_t game_base, std::string* error);
  [[nodiscard]] bool works() const noexcept {
    return bound_.load(std::memory_order_acquire) &&
           !failed_.load(std::memory_order_acquire);
  }
  void Want(core::RaceCamera camera) noexcept {
    wanted_.store(camera == core::RaceCamera::kCockpit,
                  std::memory_order_release);
  }
  // A race is going on right now.
  void SeeRace() noexcept;
  // From here on the view is given back, as the game's scripts run.
  void SwitchOff() noexcept;
  // Waits for that. False when the game did not get to it, in a pause say.
  bool WaitUntilBack(std::uint32_t most_ms) noexcept;
  // One line when something changed since the last time.
  bool News(std::string* line);

  // --- From the thread that runs the game's scripts ---
  void OnNative(const void* call_context, const void* handler,
                std::uint32_t script,
                const core::PlayerVehicleTracker& player) noexcept;

  // --- The discovery log ---
  void Trace(bool on) noexcept {
    tracing_.store(on, std::memory_order_release);
  }
  [[nodiscard]] bool tracing() const noexcept {
    return tracing_.load(std::memory_order_relaxed);
  }
  // The player's car, as just read: where is the picture's camera on it?
  void SeePlayersCar(const core::VehicleReading& car) noexcept;
  // Takes one line out of the log. False when it is empty.
  bool NextTraceLine(std::string* line);

 private:
  struct Record {
    enum class Kind : std::uint32_t { kView, kNative, kEye } kind = Kind::kView;
    std::uint32_t game_ms = 0;
    std::uint32_t script = 0;
    std::uint32_t native = 0;  // Its place in the list of those watched.
    std::uint32_t cells = 0;
    std::uint32_t model = 0;
    std::uint64_t args[8] = {};
    std::uint64_t result = 0;
    std::uint8_t view[0x100] = {};
    core::CameraOffset eye;
    float numbers[8] = {};
  };
  static constexpr std::size_t kRecords = 256;
  static constexpr std::size_t kMostNatives = 32;
  struct Heard {
    std::uint64_t args_hash = 0;
    std::uint64_t at_ms = 0;
  };

  void Step(const core::PlayerVehicleTracker& player) noexcept;
  // The game's view object, or zero while it has none.
  std::uint64_t FindView() noexcept;
  void Fail(const char* reason) noexcept;
  void NoteNative(const void* call_context, const void* handler,
                  std::uint32_t script) noexcept;
  void NoteView(std::uint64_t view) noexcept;
  void Push(const Record& record) noexcept;

  std::atomic<std::uint64_t> base_{0};
  std::atomic<bool> bound_{false};
  std::atomic<bool> failed_{false};
  std::atomic<const char*> reason_{""};
  std::atomic<bool> wanted_{false};
  std::atomic<bool> busy_{false};
  std::atomic<bool> tracing_{false};
  // A race's last sign of life in game time, with a bit that says there was one.
  std::atomic<std::uint64_t> race_{0};

  // Whoever holds this may use what follows.
  std::atomic_flag stepping_ = ATOMIC_FLAG_INIT;
  std::atomic<std::uint64_t> next_ms_{0};
  std::uint64_t view_ = 0;
  core::RaceCameraGate gate_;
  core::RaceViewKeeper keeper_;
  std::uint64_t next_view_ms_ = 0;
  std::array<Heard, kMostNatives> heard_{};

  // For News: on, asking, shown + 1 and request + 1 in four bits each, yielded.
  std::atomic<std::uint64_t> status_{0};
  std::uint64_t told_ = 0;
  bool told_failure_ = false;
  int lines_left_ = 400;

  std::atomic<std::uint64_t> next_eye_ms_{0};
  std::atomic_flag records_lock_ = ATOMIC_FLAG_INIT;
  std::array<Record, kRecords> records_{};
  std::size_t first_ = 0;
  std::size_t count_ = 0;
  std::uint32_t lost_ = 0;
};

}  // namespace race_ai::probe
