#pragma once

#include "race_ai/core/race_director.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>

namespace race_ai::core {

enum class FeedKind : std::uint32_t {
  kRacer = 1,
  kTraffic = 2,
  kMarker = 3,
  kPlayer = 4,
  // The menu's settings: x is skill, detail the kFeed... bits below.
  kSettings = 5,
  // The weather: x is how hard it rains, y how wet the road is, z its puddles.
  kWeather = 6,
  // Any vehicle near the player that is not racing, parked ones included: once
  // when first seen and again when it has moved. The id is where the game keeps
  // it, world its number there, detail the model.
  kVehicle = 7,
};

// Marker types the game uses for a race's next checkpoint and for its finish.
inline constexpr std::uint32_t kCheckpointMarker = 0x23D3CF94u;
inline constexpr std::uint32_t kFinishMarker = 0xEF260B80u;

inline constexpr std::uint32_t kFeedControllerOn = 1u;
inline constexpr std::uint32_t kFeedCatchUpOff = 2u;
// Fun mode is on: drivers ahead of the player are slower than they could be.
inline constexpr std::uint32_t kFeedFunMode = 4u;

// One observation for recognising and learning courses, also the record format
// of track_recording.bin.
struct FeedEvent {
  std::uint64_t qpc = 0;
  std::uint64_t id = 0;     // Driver or vehicle.
  std::uint64_t world = 0;  // The vehicle's world object.
  std::uint32_t kind = 0;
  std::uint32_t detail = 0;  // Marker type, setting bits, or a racer's model.
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float heading_x = 0.0f;
  float heading_y = 0.0f;
  float heading_z = 0.0f;
  // A racer's PackPhysics, zero in recordings older than v0.84.
  std::uint64_t physics = 0;
};
static_assert(sizeof(FeedEvent) == 64);

// First record of a recording.
[[nodiscard]] std::array<std::uint8_t, sizeof(FeedEvent)> RecordingHeader(
    std::uint64_t ticks_per_sec);
// Clock rate of a recording, or nothing when it is not one.
[[nodiscard]] std::optional<std::uint64_t> ReadRecordingHeader(
    const std::array<std::uint8_t, sizeof(FeedEvent)>& header);

// Hands observations to the director, live or from a recording.
class RaceFeedReader {
 public:
  RaceFeedReader(RaceDirector* director, std::uint64_t ticks_per_sec)
      : director_(director), ticks_per_sec_(ticks_per_sec) {}

  void Apply(const FeedEvent& event);
  // A racer was seen within this many seconds.
  [[nodiscard]] bool RacingWithin(std::uint64_t now_ticks,
                                  std::uint64_t seconds) const {
    return last_racer_ != 0 && now_ticks < last_racer_ + ticks_per_sec_ * seconds;
  }

 private:
  RaceDirector* director_;
  std::uint64_t ticks_per_sec_;
  std::map<std::uint64_t, std::uint64_t> racer_worlds_;
  std::uint64_t last_racer_ = 0;
};

}  // namespace race_ai::core
