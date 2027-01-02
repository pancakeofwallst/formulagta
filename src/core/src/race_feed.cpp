#include "race_ai/core/race_feed.hpp"

#include <algorithm>
#include <cstring>

namespace race_ai::core {
namespace {

constexpr char kMagic[] = "RAITRK01";
// Below this skill drivers are meant to be slower than the car.
constexpr float kFullSkill = 0.995f;

}  // namespace

std::array<std::uint8_t, sizeof(FeedEvent)> RecordingHeader(
    std::uint64_t ticks_per_sec) {
  std::array<std::uint8_t, sizeof(FeedEvent)> header{};
  const std::uint32_t record_bytes = sizeof(FeedEvent);
  std::memcpy(header.data(), kMagic, 8);
  std::memcpy(header.data() + 8, &record_bytes, sizeof(record_bytes));
  std::memcpy(header.data() + 16, &ticks_per_sec, sizeof(ticks_per_sec));
  return header;
}

std::optional<std::uint64_t> ReadRecordingHeader(
    const std::array<std::uint8_t, sizeof(FeedEvent)>& header) {
  std::uint32_t record_bytes = 0;
  std::uint64_t ticks_per_sec = 0;
  std::memcpy(&record_bytes, header.data() + 8, sizeof(record_bytes));
  std::memcpy(&ticks_per_sec, header.data() + 16, sizeof(ticks_per_sec));
  if (std::memcmp(header.data(), kMagic, 8) != 0 ||
      record_bytes != sizeof(FeedEvent) || ticks_per_sec == 0) {
    return std::nullopt;
  }
  return ticks_per_sec;
}

void RaceFeedReader::Apply(const FeedEvent& event) {
  const double t =
      static_cast<double>(event.qpc) / static_cast<double>(ticks_per_sec_);
  const Vec3 at{event.x, event.y, event.z};
  switch (static_cast<FeedKind>(event.kind)) {
    case FeedKind::kRacer: {
      RacerSample sample;
      sample.t = t;
      sample.driver = event.id;
      sample.at = at;
      sample.heading_x = event.heading_x;
      sample.heading_y = event.heading_y;
      sample.model = event.detail;
      sample.physics = UnpackPhysics(event.physics).level();
      director_->AddRacer(sample);
      if (racer_worlds_.size() > 512) racer_worlds_.clear();
      racer_worlds_[event.world] = event.qpc;
      last_racer_ = std::max(last_racer_, event.qpc);
      break;
    }
    case FeedKind::kTraffic: {
      // A racer may also pass through the ordinary update.
      const auto racer = racer_worlds_.find(event.world);
      if (racer == racer_worlds_.end() ||
          event.qpc > racer->second + ticks_per_sec_ * 10u) {
        director_->AddTraffic(TrafficSample{event.world, at});
      }
      break;
    }
    case FeedKind::kMarker:
      if (event.detail == kCheckpointMarker || event.detail == kFinishMarker) {
        director_->AddMarker(RaceMarker{t,
                                        event.detail == kFinishMarker
                                            ? RaceMarkerKind::kFinish
                                            : RaceMarkerKind::kCheckpoint,
                                        at});
      }
      break;
    case FeedKind::kSettings:
      // Cars with extra speed (y) say nothing about how fast we are, and nor do
      // drivers who wait for the player: three such races would hand a learned
      // course back to the game.
      director_->SetConditions(
          (event.detail & kFeedControllerOn) != 0 && event.x >= kFullSkill &&
              !(event.y > 0.0f) && (event.detail & kFeedFunMode) == 0,
          (event.detail & kFeedCatchUpOff) != 0);
      break;
    case FeedKind::kWeather:
      director_->SetRoadWetness(event.y);
      break;
    case FeedKind::kPlayer:
    case FeedKind::kVehicle:
      break;
  }
}

}  // namespace race_ai::core
