#pragma once

#include "race_ai/core/nitrous.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace race_ai::probe {

// What makes a car fire is not known, so the mod cannot give opponents nitrous and
// the menu has no row for it. Once a recording has shown it, this becomes a check
// of the game, as RaceCameraRuntime::works() is.
inline constexpr bool kNitrousTriggerKnown = false;

// One car at one moment.
struct NitrousSample {
  double at_sec = 0.0;  // When place and tank were read.
  bool player = false;
  bool ours = false;    // Our driver has the pedals, and not the game's.
  std::uint64_t vehicle = 0;
  std::uint32_t model = 0;
  double x = 0.0;
  double y = 0.0;
  double heading_x = 0.0;
  double heading_y = 0.0;
  double speed_at_sec = 0.0;
  double speed_mps = -1.0;  // Below 0: not known, as with the pedals.
  double throttle = -1.0;
  double brake = -1.0;
  // When our driver would fire if he could, or why not.
  const char* would = "";
};

// Writes down everything there is to see about nitrous in a race, to settle what
// the public notes about it leave open. It only reads. Switched on by an empty file
// nitrous_trace.flag; without that it does nothing at all.
class NitrousTrace final {
 public:
  // Where the game keeps this part of a car, and how big such parts are. 0: none.
  using FindPart = std::uint64_t (*)(std::uint64_t vehicle, std::uint32_t part,
                                     std::uint64_t* bytes) noexcept;

  ~NitrousTrace() { End(); }
  NitrousTrace() = default;
  NitrousTrace(const NitrousTrace&) = delete;
  NitrousTrace& operator=(const NitrousTrace&) = delete;

  // --- From the worker thread ---
  // Returns whether the game's own way to the part is the one that is known.
  bool Bind(std::uint64_t game_base, FindPart find);
  void Watch(bool on) noexcept { watching_.store(on, std::memory_order_release); }
  [[nodiscard]] bool watching() const noexcept {
    return watching_.load(std::memory_order_relaxed);
  }
  // A file for every race.
  bool Begin(const std::wstring& path, const char* version, double tsc_hz);
  [[nodiscard]] bool recording() const noexcept { return file_ != nullptr; }
  void Settings(double now_sec, const char* text);
  void Car(const NitrousSample& car);
  // What scripts did meanwhile. Also leaves the file so that no more than a
  // moment is lost when the game crashes.
  void Poll();
  void End() noexcept;
  // The racers the game drove within the last second.
  std::size_t Racers(std::uint64_t* out, std::size_t capacity) const noexcept;

  // --- From the game's own threads ---
  void SeeRacer(std::uint64_t vehicle) noexcept;
  void OnNative(const void* call_context, const void* handler,
                std::uint32_t script) noexcept;

 private:
  static constexpr std::size_t kCells = 8;
  static constexpr std::size_t kCalls = 128;
  static constexpr std::size_t kNatives = 6;
  static constexpr std::size_t kRacers = 64;
  // A race of five minutes needs some 40 MB.
  static constexpr std::uint64_t kMostBytes = 120u * 1024u * 1024u;
  struct Call {
    std::uint64_t tsc = 0;
    std::uint32_t script = 0;
    std::uint32_t native = 0;
    std::uint32_t cells = 0;
    std::uint64_t args[kCells] = {};
    std::uint64_t result = 0;  // The low byte is the answer to a yes or no.
  };
  struct Racer {
    std::atomic<std::uint64_t> vehicle{0};
    std::atomic<std::uint64_t> tick{0};
  };
  struct Looked {
    std::uint64_t vehicle = 0;
    double at_sec = 0.0;
  };

  bool Room();
  void Hex(const std::uint8_t* bytes, std::size_t count);
  void Controls(const NitrousSample& car);
  void Upgrade(const NitrousSample& car);
  void Tasks(const NitrousSample& car);

  std::atomic<std::uint64_t> base_{0};
  FindPart find_ = nullptr;
  bool known_ = false;
  std::atomic<bool> watching_{false};
  std::array<Racer, kRacers> racers_{};

  std::atomic_flag calls_lock_ = ATOMIC_FLAG_INIT;
  std::array<Call, kCalls> calls_{};
  std::size_t calls_count_ = 0;
  std::uint32_t calls_lost_ = 0;
  std::array<std::uint64_t, kNatives> heard_hash_{};
  std::array<std::uint64_t, kNatives> heard_ms_{};

  std::FILE* file_ = nullptr;
  std::uint64_t written_ = 0;
  double tsc_hz_ = 0.0;
  std::array<Looked, kRacers> looked_{};
};

// When our drivers would fire with a tank of their own, worked out beside the race
// and never acted on. Worker thread only.
class NitrousShadow final {
 public:
  void NewRace() { cars_ = {}; }
  // `view` without the times and the level, which are kept here.
  const char* Would(std::uint64_t vehicle, core::NitrousView view,
                    double now_sec);

 private:
  struct Car {
    std::uint64_t vehicle = 0;
    double last_sec = 0.0;
    double moving_since_sec = -1.0;
    core::NitrousDriver driver;
    core::NitrousTank tank;
  };
  std::array<Car, 64> cars_{};
};

}  // namespace race_ai::probe
