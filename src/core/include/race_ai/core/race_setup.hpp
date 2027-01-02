#pragma once

#include "race_ai/core/course_table.hpp"
#include "race_ai/core/race_session.hpp"

#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What the player wants to be different in the next race: its length, the number
// of cars and a wet road. It counts for one race and is never on when the game
// starts, so nobody meets a changed race they have forgotten about.
namespace race_ai::core {

enum class RoadChoice { kGame, kDamp, kWet };

// Zero and kGame leave it to the game.
struct RaceSetup {
  int laps = 0;
  int cars = 0;  // The player's included.
  RoadChoice road = RoadChoice::kGame;
};
[[nodiscard]] bool operator==(const RaceSetup& a, const RaceSetup& b);
[[nodiscard]] inline bool operator!=(const RaceSetup& a, const RaceSetup& b) {
  return !(a == b);
}

// More than 20 laps have never been tried.
inline constexpr int kLapChoices[] = {0, 5, 8, 10, 15, 20};
inline constexpr int kMostSetupLaps = 20;
// The mod leaves fields of fewer than three opponents to the game.
inline constexpr int kCarChoices[] = {0, 4, 6, 8, 12};
inline constexpr int kFewestSetupCars = 4;
inline constexpr int kMostSetupCars = 16;

// Which parts this version can really do. The others are kept in the file but
// neither shown nor applied.
//
// Length: the changed function works (course_table.hpp), but nothing here finds the
// running game's copy of it or writes there, and it is open what the game does with
// the result of such a race: rewards, unlocks, the story.
inline constexpr bool kLapsReady = false;
// Cars: as above, and no race was ever run with a changed number.
inline constexpr bool kCarsReady = false;
// Road: the game's own setting for it (kWetnessOverrideRva).
inline constexpr bool kRoadReady = true;
struct SetupParts {
  bool laps = kLapsReady;
  bool cars = kCarsReady;
  bool road = kRoadReady;
};
// Only what this version can do.
[[nodiscard]] RaceSetup Possible(const RaceSetup& setup,
                                 const SetupParts& parts = {});
[[nodiscard]] bool ChangesAnything(const RaceSetup& setup,
                                   const SetupParts& parts = {});

// How wet the game is to take the road for, 0 to 1, or nothing.
[[nodiscard]] std::optional<float> RoadWetnessFor(RoadChoice road);

// What the lap function has to say for this setup. Races only get longer: a short
// one would hand out whatever the game gives for a full one. Races from A to B have
// one lap and are left alone.
[[nodiscard]] std::vector<CourseValue> LapChanges(const CourseTable& laps,
                                                  const RaceSetup& setup);
// The same for the cars: only fewer, as the grid has no more places.
[[nodiscard]] std::vector<CourseValue> CarChanges(const CourseTable& cars,
                                                  const RaceSetup& setup);

// race_setup.json. Whether the setup is on is not in there.
[[nodiscard]] std::string SerializeRaceSetup(const RaceSetup& setup);
[[nodiscard]] std::optional<RaceSetup> ParseRaceSetup(std::string_view text);

// What of a race is needed to know it again when it is started over.
struct RaceStart {
  std::vector<RacerSample> grid;
  std::vector<Vec3> checkpoints;
  bool finish_seen = false;
};
[[nodiscard]] RaceStart StartOf(const RaceRecord& race);
// Whether `next` is the race `before` started over: that one never got as far as
// its finish, and the same kinds of cars stand in places of the same grid. Anything
// doubtful counts as another race.
[[nodiscard]] bool StartedOver(const RaceStart& before, const RaceRecord& next);
// Courses can share their start. True once this race announced a checkpoint that
// `before` did not have although it had got as far.
[[nodiscard]] bool LeftTheCourseOf(const RaceStart& before,
                                   const RaceRecord& race);

enum class SetupPhase {
  kOff,
  kWaiting,  // For the next race to begin.
  kRacing,   // This is that race.
};

// Keeps the setup and says when it counts. The settings screen and the mod's own
// thread both use it.
class RaceSetupDesk {
 public:
  // No race is known yet.
  static constexpr double kNoRace = -1.0;
  // No racing car has been seen for this long: the race is over. A pause looks just
  // the same, so it is long.
  static constexpr double kOverSec = 300.0;

  enum class LoadResult { kMissing, kInvalid, kOk };
  LoadResult Load(const std::filesystem::path& file);

  // For the settings screen. Save keeps the old setup when it fails, and a setup
  // that changes nothing is switched off.
  [[nodiscard]] RaceSetup setup() const;
  [[nodiscard]] bool Save(const RaceSetup& setup);
  void Switch(bool on);
  [[nodiscard]] SetupPhase phase() const;

  // Called regularly by the mod. `racing` says that racing cars were seen in the
  // last seconds, `race` is the latest one, or null before the first. A race that is
  // started over keeps its setup.
  void Poll(bool racing, const RaceRecord* race, double now);
  // What the road has to be right now. Nothing between races and while paused.
  [[nodiscard]] std::optional<float> RoadWanted() const;

 private:
  mutable std::mutex lock_;
  std::filesystem::path file_;
  RaceSetup setup_;
  SetupPhase phase_ = SetupPhase::kOff;
  bool racing_ = false;
  double latest_race_ = kNoRace;
  // Waiting: the race that was the latest when it was switched on. Racing: its own.
  double race_ = kNoRace;
  double last_racing_ = 0.0;
  // The race it counts for, and that race before it was started over.
  RaceStart start_;
  std::optional<RaceStart> started_over_;
};

// Changes one of the game's numbers for a while and puts back what was there. It
// says what to write; the caller does it, only if the number is still `from`.
class BorrowedValue {
 public:
  struct Write {
    float from = 0.0f;
    float to = 0.0f;
  };
  // `now` is what the game has there, `wanted` what it should be, if anything.
  // The game's own value is left alone while it is not below zero, that is, while
  // a script of the game uses this setting itself.
  [[nodiscard]] std::optional<Write> Next(float now, std::optional<float> wanted);
  // How that went.
  void Done(const Write& write, bool written);
  [[nodiscard]] bool held() const { return held_; }
  // The game took the setting over, so we stay out of it until it is no longer wanted.
  [[nodiscard]] bool lost() const { return lost_; }

 private:
  bool held_ = false;
  bool lost_ = false;
  float ours_ = 0.0f;
  float before_ = 0.0f;
};

}  // namespace race_ai::core
