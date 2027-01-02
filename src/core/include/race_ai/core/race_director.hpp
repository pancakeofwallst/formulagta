#pragma once

#include "race_ai/core/path.hpp"
#include "race_ai/core/race_session.hpp"
#include "race_ai/core/track_learning.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace race_ai::core {

// The course our drivers should be on, and how to start them.
struct CourseChoice {
  const PlannedPath* path = nullptr;
  // False leaves every car to the game.
  bool drive = false;
  // Let the game launch each car, and take over once it is rolling and this
  // long has passed. For standing starts and starts nobody knows.
  bool game_launch = false;
  double launch_sec = 0.0;
  // Otherwise hold the field together at this speed for this long, as a rolling
  // start does. Handing over in the middle of one makes the field brake hard.
  double formation_sec = 9.5;
  double formation_mps = 22.3;
  // The race was under way already: times count from now for every car.
  bool under_way = false;
  // Car models the game drove when the course was learned: its planned speeds
  // stand for their grip. Empty for the built-in course.
  std::vector<std::uint32_t> models;
  // Another line round the same course for half of our drivers, or null.
  const PlannedPath* trial = nullptr;
  // The course's practice plans, taken lap by lap in turn, or empty.
  std::vector<const PlannedPath*> plans;
};

struct RaceDirectorOptions {
  // Where learned courses are kept, one JSON file each.
  std::filesystem::path directory;
  PathBakeOptions bake;
  // The median catalog grip (g) of these car models, or 0 when unknown.
  std::function<double(const std::vector<std::uint32_t>&)> field_grip;
  bool learn = true;
  bool drive_learned = true;
  // Half the field is the game's, so the field's pace says nothing about ours.
  bool mixed_grid = false;
  // Hand out the trial line of a course file that has one.
  bool trial_lines = false;
  // Hand out the practice plans of a course file that has them.
  bool practice_plans = false;
};

// Decides, race by race, which known course is being raced. A race on an
// unknown course is left to the game, watched, and learned for the next time.
class RaceDirector {
 public:
  using Log = std::function<void(const std::string&)>;
  using Choose = std::function<void(const CourseChoice&)>;

  // `builtin` may be null and must outlive the director. Paths handed to
  // `choose` stay valid for the director's lifetime.
  RaceDirector(RaceDirectorOptions options, const PlannedPath* builtin, Log log,
               Choose choose, std::vector<Vec3> builtin_checkpoints = {});

  // Loads every saved course. Unreadable files are reported and skipped.
  int Load();
  void SetModes(bool learn, bool drive_learned);
  // What the player has set. Pace is only compared between a race our drivers
  // drove at full skill and one the base AI drove, both without catch-up.
  void SetConditions(bool full_skill, bool catch_up_off);
  // How wet the road is, 0 to 1. A wet race is slower for the weather's sake:
  // no course is learned from it, and it does not count against our drivers.
  void SetRoadWetness(double wetness);

  // Our drivers see ordinary traffic and steer round it, so it no longer hands a
  // seeded course to the game.
  void SetSeesTraffic(bool sees) { sees_traffic_ = sees; }

  void AddRacer(const RacerSample& sample) { session_.AddRacer(sample); }
  void AddTraffic(const TrafficSample& sample);
  void AddMarker(const RaceMarker& marker);
  void Poll(double now);

  [[nodiscard]] bool race_active() const { return session_.active(); }
  // What was seen of the latest race so far, or null before the first. When it
  // began tells one race from the next.
  [[nodiscard]] const RaceRecord* latest_race() const {
    return session_.active() ? &session_.record() : nullptr;
  }
  [[nodiscard]] std::size_t courses() const { return courses_.size(); }
  // One line for people: which course this is and who is driving it.
  [[nodiscard]] const std::string& status() const { return status_; }

 private:
  [[nodiscard]] PlannedPath Bake(const LearnedTrack& track) const;
  // The same without a word in the log.
  [[nodiscard]] PlannedPath BakePlan(const LearnedTrack& track) const;
  struct Course {
    LearnedTrack track;
    std::filesystem::path file;
    std::unique_ptr<PlannedPath> path;
    std::unique_ptr<PlannedPath> trial;
    std::vector<std::unique_ptr<PlannedPath>> plans;
  };

  // `at_start` is false when a race already under way is judged again, which
  // may be while the field is still held to its rolling start.
  void ChooseCourse(bool at_start, double now);
  // A course we already know, learned a second time.
  [[nodiscard]] bool AlreadyKnown(const LearnedTrack& track,
                                  const PlannedPath& path,
                                  const RaceRecord& race) const;
  void FinishRace(const RaceRecord& race);
  void Learn(const RaceRecord& race);
  void CheckPace(const RaceRecord& race);
  bool Save(const Course& course);
  [[nodiscard]] bool MarkersFit(const PlannedPath& path,
                                const std::vector<Vec3>& checkpoints,
                                const CheckpointRule& rule = {}) const;
  [[nodiscard]] bool CurrentCourseFits() const;
  // The race announced something the course's list does not have next, but it lies
  // on the course ahead, as the real next checkpoint would. The list may be short
  // or off: a course learned while the player stood still has one checkpoint.
  [[nodiscard]] bool GoesOnAlong(const PlannedPath& path,
                                 const RaceMarker& marker) const;
  // Some other known course has every checkpoint of this race so far.
  [[nodiscard]] bool AnotherCourseFits() const;
  [[nodiscard]] const std::vector<Vec3>& CurrentCheckpoints() const;
  // How strictly announcements are held against a course's own checkpoints.
  [[nodiscard]] static CheckpointRule RuleFor(const Course& course);
  [[nodiscard]] CheckpointRule CurrentRule() const;
  [[nodiscard]] int CheckpointsSince(double t) const;

  RaceDirectorOptions options_;
  const PlannedPath* builtin_;
  std::vector<Vec3> builtin_checkpoints_;
  Log log_;
  Choose choose_;
  RaceSession session_;
  std::vector<std::unique_ptr<Course>> courses_;
  std::string status_;
  // This race: the course it is on, if known, and whether we drove it.
  bool on_builtin_ = false;
  Course* course_ = nullptr;
  bool driven_ = false;
  bool learned_ = false;
  // This race is being treated as a standing start.
  bool standing_ = false;
  // Our drivers held the first seconds of this race's start, the game the rest.
  bool mixed_start_ = false;
  // Left to the game on purpose, to see where it goes.
  bool watching_ = false;
  // Conditions now, and whether they held for the whole race.
  bool full_skill_ = true;
  bool catch_up_off_ = true;
  bool race_full_skill_ = true;
  bool race_catch_up_off_ = true;
  bool sees_traffic_ = false;
  // The road is wet now, and was at some point in this race.
  bool road_wet_ = false;
  bool race_wet_ = false;
  // The course that last turned out to be another one with the same start. The
  // next race there is only watched, so that the other one can be learned.
  const PlannedPath* doubtful_ = nullptr;
};

}  // namespace race_ai::core
