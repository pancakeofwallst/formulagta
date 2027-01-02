#pragma once

#include "race_ai/core/math.hpp"
#include "race_ai/core/path.hpp"
#include "race_ai/core/track_learning.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace race_ai::core {

// One position of a car under the game's race AI.
struct RacerSample {
  double t = 0.0;
  std::uint64_t driver = 0;
  Vec3 at;
  double heading_x = 0.0;
  double heading_y = 0.0;
  // The game's id for the car model, zero if unknown.
  std::uint32_t model = 0;
  PhysicsLevel physics = PhysicsLevel::kUnknown;
};

enum class RaceMarkerKind { kCheckpoint, kFinish };

// A marker the game put on the map for the player's next target.
struct RaceMarker {
  double t = 0.0;
  RaceMarkerKind kind = RaceMarkerKind::kCheckpoint;
  Vec3 at;
};

// One position of a vehicle that is not racing.
struct TrafficSample {
  std::uint64_t vehicle = 0;
  Vec3 at;
};

// Everything seen of one race.
struct RaceRecord {
  double start_t = 0.0;
  double last_t = 0.0;
  // Where each driver stood when the race was noticed.
  std::vector<RacerSample> grid;
  std::vector<LearnSample> samples;
  std::vector<RaceMarker> markers;
  std::vector<TrafficSample> traffic;

  [[nodiscard]] std::vector<Vec3> Checkpoints() const;
  [[nodiscard]] std::optional<Vec3> Finish() const;
  // Different car models on the grid, as far as known.
  [[nodiscard]] std::vector<std::uint32_t> Models() const;
  // The checkpoint announced before the cars moved, as happens in the countdown
  // to a standing start. A rolling start announces its first one seconds later.
  // Left over from a race abandoned just before, it can also mean nothing.
  [[nodiscard]] std::optional<RaceMarker> EarlyCheckpoint() const;
};

// The same checkpoint never moved by more than 0.1 m between races. Different
// courses have put theirs 5 m apart.
inline constexpr double kSameCheckpointM = 3.0;
// The game's racetrack data puts a checkpoint up to 9 m from where races announce
// it (18 races on six circuits, 2026-12-20 and 21), and one on Airport Run 10.04 m
// (#11). With 10 m allowed, that one handed every race there to the game. Much more
// would mix up courses: the second ones of Short Loop and Long Loop CCW are 13 m
// apart.
inline constexpr double kSeededCheckpointM = 12.0;

// How strictly a race's announcements are held against a course's checkpoints.
struct CheckpointRule {
  double same_m = kSameCheckpointM;
  // The race may leave the course's first checkpoint out.
  bool first_optional = false;
  // The list has every checkpoint of the course. One learned from a race ends
  // where the player stopped: that of Full Loop has the first of them only (#11).
  bool complete = false;
};
// For a course seeded from the game's racetrack data. In races from A to B the
// game leaves out the data's first checkpoint: Shoreline and Freeway Run both
// announced the second one first (2026-12-25).
[[nodiscard]] constexpr CheckpointRule SeededCheckpoints(bool closed) {
  return CheckpointRule{kSeededCheckpointM, !closed, true};
}

// Whether the checkpoints a race has announced so far are `known`, a course's own
// in the order the game announces them. Every race there puts them in the very
// same places, so two courses that share road still differ. On a circuit whose
// list may have been cut short, others may follow the last one known, as long as
// they are on `path` before it comes round to the first.
[[nodiscard]] bool CheckpointsFit(const std::vector<Vec3>& known,
                                  const PlannedPath& path,
                                  const RaceRecord& race,
                                  const CheckpointRule& rule = {});
// Whether a race on that course began from a standing start, as far as its
// announcements have shown. Judged anew when a rolling start's own first
// checkpoint arrives.
[[nodiscard]] bool StandingStart(const std::vector<Vec3>& known,
                                 const RaceRecord& race,
                                 const CheckpointRule& rule = {});

// Splits a stream of driver positions into races. A race begins when several
// drivers appear, or jump to a new place, close together in time. Cars the game
// puts back on the road after a pile-up jump too, but only a little way. A race
// ends when they stop being updated. Pausing the game also stops the updates, so a race
// that carries on from where it was is still the same one.
class RaceSession {
 public:
  static constexpr int kMinimumDrivers = 4;
  // Some street races have three opponents. So few only count when they are all
  // there is, and nobody else has turned up for a moment.
  static constexpr int kSmallField = 3;
  static constexpr std::size_t kMaximumSamples = 600000;

  struct Update {
    // A race just began. `record()` is the new one.
    bool started = false;
    // The race before it, or the current one once it has gone quiet.
    std::optional<RaceRecord> finished;
  };

  void AddRacer(const RacerSample& sample);
  void AddMarker(const RaceMarker& marker);
  void AddTraffic(const TrafficSample& sample);
  // Call regularly with the same clock the samples use.
  [[nodiscard]] Update Poll(double now);

  [[nodiscard]] bool active() const { return active_; }
  [[nodiscard]] const RaceRecord& record() const { return record_; }

 private:
  struct Driver {
    double last_t = -1.0e9;
    Vec3 last_at;
    double speed = 0.0;
    bool fresh = false;
    // It jumped no further than the game moves a stuck car.
    bool put_back = false;
    double fresh_t = 0.0;
    // How long Poll has been looking at it; hold-ups do not count.
    double fresh_sec = 0.0;
    RacerSample first;
  };

  std::map<std::uint64_t, Driver> drivers_;
  std::optional<double> last_poll_t_;
  std::vector<RaceMarker> recent_markers_;
  RaceRecord record_;
  bool active_ = false;
  // How much of the current race has already been handed out.
  std::size_t reported_samples_ = 0;
  double latest_t_ = -1.0e9;
};

// How well a starting field fits a known course: nothing when it does not.
// Otherwise the mean distance from the course centre, for choosing between
// several. Direction counts, so a course run backwards is a different one.
[[nodiscard]] std::optional<double> GridFitM(const PlannedPath& path,
                                             const std::vector<RacerSample>& grid);

// The same for a field that lines up in a side street and joins the course near
// its start (Beach Blast): every car has to point at a stretch close ahead that
// goes its way. Much looser, so only for when no course fits as it stands.
[[nodiscard]] std::optional<double> GridLeadsOntoM(
    const PlannedPath& path, const std::vector<RacerSample>& grid);

// The marker lies on the course.
[[nodiscard]] bool MarkerOnPath(const PlannedPath& path, const Vec3& marker);

// Vehicles other than racers seen on the course itself.
[[nodiscard]] int CountTrafficOnPath(const PlannedPath& path,
                                     const std::vector<TrafficSample>& traffic);

// Fits a course to one finished race and judges whether it can be driven.
[[nodiscard]] LearnResult LearnFromRace(const RaceRecord& race,
                                        const LearnOptions& options = {});

// Typical speed of the field over the minute that begins 15 s after it was first
// seen, or zero when too few cars were seen that long. A fixed window lets an
// abandoned race be compared with a complete one on the same course.
[[nodiscard]] double FieldPaceMps(const std::vector<LearnSample>& samples);

}  // namespace race_ai::core
