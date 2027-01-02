#include "race_ai/core/race_director.hpp"

#include "race_ai/core/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <utility>

namespace race_ai::core {
namespace {

constexpr std::uintmax_t kMaximumFileBytes = 8u * 1024u * 1024u;
// A learned course we drive slower than this share of the base AI's pace is
// handed back to the game.
constexpr double kMinimumPaceShare = 0.92;
constexpr int kSlowRacesToGiveUp = 3;
// The game gets a standing field off the line. Our drivers take over this long
// after the start, well before the first corner.
constexpr double kStandingLaunchSec = 4.0;
// A course given up this soon was only driven through its held start, which says
// nothing about the rest of the race.
constexpr double kStartPhaseSec = 8.0;
// A held start ends about this long before the learned time, which is rounded up.
constexpr double kFormationSpareSec = 1.0;
// What the game's rolling starts looked like wherever they were timed.
constexpr double kUsualFormationSec = 9.5;
constexpr double kUsualFormationMps = 22.3;
// Cars report about seven times a second. A race silent for this long is over.
constexpr double kRaceOverSec = 1.5;
// Two fields can be compared when this share of one's cars was in the other.
constexpr double kSameCarsShare = 0.5;

std::string Number(double value, int decimals = 1) {
  char text[48];
  std::snprintf(text, sizeof(text), "%.*f", decimals, value);
  return text;
}

// The name of a file for the log. Windows allows names that are no valid text,
// and turning one of those into UTF-8 throws.
std::string NameOf(const std::filesystem::path& file) {
  try {
    return file.filename().u8string();
  } catch (const std::exception&) {
    return "(unreadable)";
  }
}

}  // namespace

RaceDirector::RaceDirector(RaceDirectorOptions options,
                           const PlannedPath* builtin, Log log, Choose choose,
                           std::vector<Vec3> builtin_checkpoints)
    : options_(std::move(options)),
      builtin_(builtin),
      builtin_checkpoints_(std::move(builtin_checkpoints)),
      log_(std::move(log)),
      choose_(std::move(choose)),
      status_("No race seen yet") {}

int RaceDirector::Load() {
  std::error_code error;
  std::vector<std::filesystem::path> files;
  for (std::filesystem::directory_iterator entry(options_.directory, error), end;
       !error && entry != end; entry.increment(error)) {
    if (entry->path().extension() == ".json") files.push_back(entry->path());
  }
  std::sort(files.begin(), files.end());
  for (const std::filesystem::path& file : files) {
    try {
      if (std::filesystem::file_size(file, error) > kMaximumFileBytes) {
        throw std::runtime_error("file too large");
      }
      std::ifstream input(file, std::ios::binary);
      const std::string text((std::istreambuf_iterator<char>(input)),
                             std::istreambuf_iterator<char>());
      const JsonParseResult parsed = ParseJson(text);
      if (!parsed.ok) throw std::runtime_error(parsed.error);
      auto course = std::make_unique<Course>();
      course->track = LearnedTrackFromJson(parsed.value);
      course->file = file;
      course->path = std::make_unique<PlannedPath>(
          Bake(course->track));
      log_("course_loaded id=" + course->track.centerline.id +
           " length_m=" + Number(course->track.centerline.length) +
           " closed=" + (course->track.centerline.closed ? "true" : "false") +
           " drive=" + (course->track.drive ? "true" : "false") +
           (course->track.seeded ? " seeded=true" : ""));
      if (options_.trial_lines && options_.bake.use_fast_line &&
          course->track.trial.has_value()) {
        course->trial =
            std::make_unique<PlannedPath>(Bake(TrialTrack(course->track)));
        log_("course_trial id=" + course->track.centerline.id +
             " name=" + course->track.trial->name);
      }
      if (options_.practice_plans && options_.bake.use_fast_line &&
          options_.bake.use_corner_pace && !course->track.plans.empty()) {
        for (std::size_t plan = 0; plan < course->track.plans.size(); ++plan) {
          course->plans.push_back(std::make_unique<PlannedPath>(
              BakePlan(PlanTrack(course->track, plan))));
        }
        log_("course_plans id=" + course->track.centerline.id +
             " count=" + std::to_string(course->plans.size()));
      }
      courses_.push_back(std::move(course));
    } catch (const std::exception& problem) {
      log_("course_rejected file=" + NameOf(file) +
           " reason=" + problem.what());
    }
  }
  return static_cast<int>(courses_.size());
}

PlannedPath RaceDirector::BakePlan(const LearnedTrack& track) const {
  PathBakeOptions options = options_.bake;
  options.field_grip_g =
      options_.field_grip ? options_.field_grip(track.models) : 0.0;
  return BakeLearnedPath(track, options);
}

PlannedPath RaceDirector::Bake(const LearnedTrack& track) const {
  PathBakeOptions options = options_.bake;
  options.field_grip_g =
      options_.field_grip ? options_.field_grip(track.models) : 0.0;
  if (options.pace_field_gain > 0.0) {
    log_("course_field id=" + track.centerline.id +
         " grip=" + Number(options.field_grip_g) +
         " pace_factor=" + Number(PaceFieldFactor(options)));
  }
  if (options.use_fast_line && !track.fast_line.empty()) {
    log_("course_line id=" + track.centerline.id + " fastest=true" +
         " corner_pace=" +
         (options.use_corner_pace && !track.corner_pace.empty() ? "true"
                                                                : "false"));
  }
  return BakeLearnedPath(track, options);
}

void RaceDirector::SetModes(bool learn, bool drive_learned) {
  options_.learn = learn;
  options_.drive_learned = drive_learned;
}

void RaceDirector::SetConditions(bool full_skill, bool catch_up_off) {
  full_skill_ = full_skill;
  catch_up_off_ = catch_up_off;
  race_full_skill_ = race_full_skill_ && full_skill;
  race_catch_up_off_ = race_catch_up_off_ && catch_up_off;
}

void RaceDirector::SetRoadWetness(double wetness) {
  constexpr double kWet = 0.1;
  road_wet_ = wetness > kWet;
  race_wet_ = race_wet_ || road_wet_;
}

bool RaceDirector::MarkersFit(const PlannedPath& path,
                              const std::vector<Vec3>& checkpoints,
                              const CheckpointRule& rule) const {
  const RaceRecord& race = session_.record();
  if (!CheckpointsFit(checkpoints, path.centerline().closed, race, rule)) {
    return false;
  }
  for (const RaceMarker& marker : race.markers) {
    if (marker.t >= race.start_t && !MarkerOnPath(path, marker.at)) return false;
  }
  return true;
}

bool RaceDirector::CurrentCourseFits() const {
  if (on_builtin_) return MarkersFit(*builtin_, builtin_checkpoints_);
  return course_ == nullptr ||
         MarkersFit(*course_->path, course_->track.checkpoints, CurrentRule());
}

bool RaceDirector::GoesOnAlong(const PlannedPath& path,
                               const RaceMarker& marker) const {
  const RaceRecord& race = session_.record();
  // The first checkpoint is what tells courses from the same start apart.
  if (marker.t <= race.start_t + kStartPhaseSec) return false;
  if (marker.kind == RaceMarkerKind::kFinish) return MarkerOnPath(path, marker.at);
  const RaceMarker* last = nullptr;
  for (const RaceMarker& other : race.markers) {
    if (other.kind == RaceMarkerKind::kCheckpoint && other.t <= marker.t &&
        std::hypot(other.at.x - marker.at.x, other.at.y - marker.at.y) >
            kSameCheckpointM) {
      last = &other;
    }
  }
  return last != nullptr && MarkerAhead(path, last->at, marker.at);
}

bool RaceDirector::AnotherCourseFits() const {
  const std::vector<RacerSample>& grid = session_.record().grid;
  // Without checkpoints of its own, a course would fit anything.
  if (!on_builtin_ && builtin_ != nullptr && !builtin_checkpoints_.empty() &&
      GridFitM(*builtin_, grid).has_value() &&
      MarkersFit(*builtin_, builtin_checkpoints_)) {
    return true;
  }
  return std::any_of(
      courses_.begin(), courses_.end(), [&](const auto& course) {
        return course.get() != course_ && !course->track.checkpoints.empty() &&
               GridFitM(*course->path, grid).has_value() &&
               MarkersFit(*course->path, course->track.checkpoints, RuleFor(*course));
      });
}

CheckpointRule RaceDirector::RuleFor(const Course& course) {
  return course.track.seeded
             ? SeededCheckpoints(course.path->centerline().closed)
             : CheckpointRule{};
}

CheckpointRule RaceDirector::CurrentRule() const {
  return !on_builtin_ && course_ != nullptr ? RuleFor(*course_)
                                            : CheckpointRule{};
}

void RaceDirector::AddTraffic(const TrafficSample& sample) {
  session_.AddTraffic(sample);
  // Nobody has seen a seeded course raced, so nobody knows whether ordinary
  // traffic uses it. Unless our drivers can see that traffic, the first car of it
  // on the course hands this race, and the course, to the game.
  if (sees_traffic_ || !session_.active() || on_builtin_ ||
      course_ == nullptr || !driven_ || !course_->track.seeded || !course_->track.drive ||
      CountTrafficOnPath(*course_->path, {sample}) == 0) {
    return;
  }
  LearnedTrack& track = course_->track;
  track.drive = false;
  track.ambient_vehicles = std::max(1, track.ambient_vehicles);
  track.note = "ordinary traffic drives on this course";
  log_("course_traffic id=" + track.centerline.id + " at=" +
       Number(sample.at.x) + "," + Number(sample.at.y) +
       " saved=" + (Save(*course_) ? "true" : "false"));
  ChooseCourse(false, session_.record().last_t);
}

const std::vector<Vec3>& RaceDirector::CurrentCheckpoints() const {
  return on_builtin_ || course_ == nullptr ? builtin_checkpoints_
                                           : course_->track.checkpoints;
}

int RaceDirector::CheckpointsSince(double t) const {
  int count = 0;
  for (const RaceMarker& marker : session_.record().markers) {
    count += marker.kind == RaceMarkerKind::kCheckpoint && marker.t >= t;
  }
  return count;
}

void RaceDirector::ChooseCourse(bool at_start, double now) {
  on_builtin_ = false;
  course_ = nullptr;
  const RaceRecord& race = session_.record();
  const std::vector<RacerSample>& grid = race.grid;
  int fitting = 0;
  if (builtin_ != nullptr && GridFitM(*builtin_, grid).has_value() &&
      MarkersFit(*builtin_, builtin_checkpoints_)) {
    on_builtin_ = true;
    ++fitting;
  }
  double best = 0.0;
  const auto look = [&](const auto& fit_of) {
    for (const auto& course : courses_) {
      const bool seeded = course->track.seeded;
      const std::optional<double> fit = fit_of(*course->path, grid);
      if (!fit.has_value() ||
          !MarkersFit(*course->path, course->track.checkpoints,
                      RuleFor(*course))) {
        continue;
      }
      ++fitting;
      // A course learned from a race beats one seeded without seeing one.
      const bool better =
          course_ == nullptr ||
          (seeded == course_->track.seeded ? *fit < best : !seeded);
      if (!on_builtin_ && better) {
        course_ = course.get();
        best = *fit;
      }
    }
  };
  look(GridFitM);
  // Nobody stands on a course we know. Perhaps they are about to join one.
  const bool joining = fitting == 0;
  if (joining) look(GridLeadsOntoM);
  const PlannedPath* chosen = on_builtin_          ? builtin_
                              : course_ != nullptr ? course_->path.get()
                                                   : nullptr;
  if (at_start && chosen != nullptr && chosen == doubtful_ && fitting == 1 &&
      options_.learn) {
    // Last time this start led somewhere else. Watch one race to find out.
    log_("course_in_doubt id=" + chosen->centerline().id);
    doubtful_ = nullptr;
    on_builtin_ = false;
    course_ = nullptr;
    chosen = nullptr;
    watching_ = true;
  }
  if (chosen == nullptr) {
    status_ = driven_ ? "Another course from a known start: the game is driving"
              : options_.learn
                  ? "New course: recording it, the game is driving"
                  : "Unknown course: the game is driving";
    log_("course_unknown cars=" + std::to_string(grid.size()) +
         " learn=" + (options_.learn ? "true" : "false"));
    CourseChoice none;
    none.path = builtin_;
    choose_(none);
    return;
  }
  // A start is noticed within half a second, unless something held us up.
  const double since = std::max(0.0, now - race.start_t);
  const double elapsed = at_start && since < 1.0 ? 0.0 : since;
  const bool rolling = !StandingStart(CurrentCheckpoints(), race, CurrentRule());
  standing_ = !rolling;
  CourseChoice choice;
  choice.path = chosen;
  choice.drive =
      on_builtin_ || (course_->track.drive && options_.drive_learned);
  choice.under_way = !at_start;
  choice.game_launch = !rolling;
  if (!on_builtin_) {
    choice.models = course_->track.models;
    choice.trial = course_->trial.get();
    for (const std::unique_ptr<PlannedPath>& plan : course_->plans) {
      choice.plans.push_back(plan.get());
    }
  }
  if (rolling) {
    choice.formation_sec = kUsualFormationSec;
    choice.formation_mps = kUsualFormationMps;
    if (!on_builtin_ && course_->track.formation_sec > kFormationSpareSec) {
      choice.formation_sec = course_->track.formation_sec - kFormationSpareSec;
      choice.formation_mps = course_->track.formation_mps;
    }
    choice.formation_sec = std::max(0.0, choice.formation_sec - elapsed);
  } else {
    choice.launch_sec = std::max(0.0, kStandingLaunchSec - elapsed);
  }
  driven_ = driven_ || choice.drive;
  const std::string start =
      std::string(" start=") + (rolling ? "rolling" : "standing") +
      (rolling ? " formation_sec=" + Number(choice.formation_sec) +
                     " formation_mps=" + Number(choice.formation_mps)
               : " launch_sec=" + Number(choice.launch_sec));
  if (on_builtin_) {
    status_ = "Driving: " + builtin_->centerline().name;
    log_("course_chosen id=" + builtin_->centerline().id + " drive=true" +
         start);
  } else {
    const LearnedTrack& track = course_->track;
    status_ = (choice.drive ? "Driving: " : "The game is driving: ") +
              track.centerline.name;
    log_("course_chosen id=" + track.centerline.id +
         " drive=" + (choice.drive ? "true" : "false") +
         " grid_fit_m=" + Number(best, 2) + (joining ? " joining=true" : "") +
         (track.seeded ? " seeded=true" : "") + start +
         (track.note.empty() ? "" : " note=" + track.note));
  }
  choose_(choice);
}

void RaceDirector::AddMarker(const RaceMarker& marker) {
  session_.AddMarker(marker);
  const RaceRecord& race = session_.record();
  // After the last car has stopped, it belongs to the race to come.
  if (!session_.active() || marker.t < race.start_t ||
      marker.t > race.last_t + kRaceOverSec) {
    return;
  }
  const PlannedPath* path = on_builtin_          ? builtin_
                            : course_ != nullptr ? course_->path.get()
                                                 : nullptr;
  if (path == nullptr) {
    // The race's first checkpoint can still name a course that something left
    // over from the race before ruled out.
    if (!watching_ && !driven_ && race.EarlyCheckpoint().has_value() &&
        marker.t <= race.start_t + kStartPhaseSec &&
        CheckpointsSince(race.start_t) == 1) {
      ChooseCourse(false, marker.t);
    }
    return;
  }
  if (CurrentCourseFits()) {
    // What looked like a countdown's checkpoint was left over from the race
    // before. The field is still being held: join in.
    if (standing_ && race.EarlyCheckpoint().has_value() &&
        marker.t <= race.start_t + kStartPhaseSec &&
        !StandingStart(CurrentCheckpoints(), race, CurrentRule())) {
      ChooseCourse(false, marker.t);
    }
    return;
  }
  // One checkpoint our list does not have is no reason to leave the cars to the
  // game while the race keeps to this course's road and no other course explains it
  // better. Should it turn off later, its next checkpoint will show that.
  if (!AnotherCourseFits() && GoesOnAlong(*path, marker)) {
    const auto here = [&](const RaceMarker& other) {
      return other.kind == marker.kind &&
             std::hypot(other.at.x - marker.at.x, other.at.y - marker.at.y) <=
                 kSameCheckpointM;
    };
    // Once per place, not once per lap.
    if (marker.kind == RaceMarkerKind::kCheckpoint &&
        std::count_if(race.markers.begin(), race.markers.end(), here) == 1) {
      log_("course_kept checkpoint=" + Number(marker.at.x) + "," +
           Number(marker.at.y) + " id=" + path->centerline().id +
           " reason=not on the list but ahead on the course");
    }
    return;
  }
  // Same start, different course.
  log_("course_mismatch checkpoint=" + Number(marker.at.x) + "," +
       Number(marker.at.y) + " id=" + path->centerline().id);
  if (marker.t <= race.start_t + kStartPhaseSec) {
    mixed_start_ = driven_;
    driven_ = false;
  } else if (driven_) {
    doubtful_ = path;
  }
  ChooseCourse(false, marker.t);
}

void RaceDirector::Poll(double now) {
  const RaceSession::Update update = session_.Poll(now);
  if (update.finished.has_value()) FinishRace(*update.finished);
  if (!update.started) return;
  driven_ = false;
  learned_ = false;
  watching_ = false;
  mixed_start_ = false;
  race_full_skill_ = full_skill_;
  race_catch_up_off_ = catch_up_off_;
  race_wet_ = road_wet_;
  ChooseCourse(true, now);
}

void RaceDirector::FinishRace(const RaceRecord& race) {
  log_("race_seen seconds=" + Number(race.last_t - race.start_t) +
       " cars=" + std::to_string(race.grid.size()) +
       " markers=" + std::to_string(race.markers.size()));
  if (on_builtin_) return;
  if (course_ != nullptr) {
    if (driven_ && race_wet_) {
      log_("course_pace_skipped reason=wet road");
    } else if (driven_) {
      CheckPace(race);
    }
    return;
  }
  // A race we drove part of says nothing about how the base AI drives.
  if (options_.learn && !learned_ && !driven_) Learn(race);
}

void RaceDirector::Learn(const RaceRecord& race) {
  if (race_wet_) {
    status_ = "Course not learned: the road was wet. Race it again in the dry";
    log_("course_not_learned reason=wet road");
    return;
  }
  LearnResult result;
  try {
    result = LearnFromRace(race);
  } catch (const std::exception& problem) {
    result.ok = false;
    result.reason = problem.what();
  }
  if (!result.ok) {
    status_ = "Course not learned: " + result.reason;
    log_("course_not_learned reason=" + result.reason);
    return;
  }
  try {
    auto course = std::make_unique<Course>();
    course->track = std::move(result.track);
    if (mixed_start_) {
      course->track.formation_sec = kUsualFormationSec + kFormationSpareSec;
      course->track.formation_mps = kUsualFormationMps;
    }
    // Catch-up bends the pace, so there is nothing to compare ours with.
    if (!race_catch_up_off_) course->track.base_pace_mps = 0.0;
    course->path = std::make_unique<PlannedPath>(
        Bake(course->track));
    if (!GridFitM(*course->path, race.grid).has_value()) {
      status_ = "Course not learned: its own grid does not fit";
      log_("course_not_learned reason=its own grid does not fit");
      return;
    }
    if (AlreadyKnown(course->track, *course->path, race)) {
      status_ = "This course is already known";
      log_("course_already_known");
      learned_ = true;
      return;
    }
    std::string& id = course->track.centerline.id;
    const std::string stem = id;
    std::error_code error;
    for (int copy = 2;
         std::filesystem::exists(options_.directory / (id + ".json"), error) &&
         copy < 100;
         ++copy) {
      id = stem + "_" + std::to_string(copy);
    }
    course->file = options_.directory / (id + ".json");
    const bool saved = Save(*course);
    const LearnedTrack& track = course->track;
    log_("course_learned id=" + id + " saved=" + (saved ? "true" : "false") +
         " closed=" + (track.centerline.closed ? "true" : "false") +
         " length_m=" + Number(track.centerline.length) + " drivers=" +
         std::to_string(track.drivers) + " laps=" + Number(track.laps) +
         " checkpoints=" + std::to_string(track.checkpoints.size()) +
         " grip=" + Number(track.grip_scale, 2) + " launch_sec=" +
         Number(track.formation_sec) + " launch_mps=" +
         Number(track.formation_mps) + " traffic=" +
         std::to_string(track.ambient_vehicles) + " base_pace_mps=" +
         Number(track.base_pace_mps, 2) + " full_physics=" +
         (result.full_physics_share < 0.0
              ? std::string("unknown")
              : Number(result.full_physics_share, 2)) +
         " drive=" + (track.drive ? "true" : "false"));
    status_ = track.drive ? "Course learned: race it again to see our drivers"
                          : "Course learned but left to the game: " + track.note;
    learned_ = true;
    courses_.push_back(std::move(course));
  } catch (const std::exception& problem) {
    status_ = std::string("Course not learned: ") + problem.what();
    log_(std::string("course_not_learned reason=") + problem.what());
  }
}

bool RaceDirector::AlreadyKnown(const LearnedTrack& track,
                                const PlannedPath& path,
                                const RaceRecord& race) const {
  const auto same = [&](const PlannedPath& other) {
    if (other.centerline().closed != track.centerline.closed ||
        std::abs(other.centerline().length - track.centerline.length) >
            0.015 * track.centerline.length ||
        !GridFitM(other, race.grid).has_value()) {
      return false;
    }
    // Every fiftieth metre of one lies on the other.
    for (double s = 0.0; s < track.centerline.length; s += 50.0) {
      const PlannedPathSample at = path.SampleAt(s);
      if (!MarkerOnPath(other, Vec3{at.x, at.y, at.z})) return false;
    }
    return true;
  };
  if (builtin_ != nullptr && same(*builtin_)) return true;
  return std::any_of(courses_.begin(), courses_.end(),
                     [&](const auto& course) { return same(*course->path); });
}

void RaceDirector::CheckPace(const RaceRecord& race) {
  LearnedTrack& track = course_->track;
  if (!race_full_skill_ || !race_catch_up_off_) return;
  if (options_.mixed_grid) {
    log_("course_pace id=" + track.centerline.id + " not_compared=mixed_grid");
    return;
  }
  const std::vector<std::uint32_t> models = race.Models();
  if (!models.empty() && !track.models.empty()) {
    const auto shared = std::count_if(
        models.begin(), models.end(), [&](std::uint32_t model) {
          return std::find(track.models.begin(), track.models.end(), model) !=
                 track.models.end();
        });
    if (static_cast<double>(shared) <
        kSameCarsShare * static_cast<double>(models.size())) {
      log_("course_pace id=" + track.centerline.id +
           " not_compared=different_cars");
      return;
    }
  }
  const double pace = FieldPaceMps(race.samples);
  if (!(pace > 0.0) || !(track.base_pace_mps > 0.0)) return;
  const double share = pace / track.base_pace_mps;
  log_("course_pace id=" + track.centerline.id + " ours_mps=" +
       Number(pace, 2) + " base_mps=" + Number(track.base_pace_mps, 2) +
       " share=" + Number(share, 3));
  if (!track.drive) return;
  if (share >= kMinimumPaceShare) {
    if (track.slow_races > 0) {
      track.slow_races = 0;
      Save(*course_);
    }
    return;
  }
  // The pace compared is the first minute's, which one pile-up can ruin. A
  // course is only given up after several bad races in a row.
  ++track.slow_races;
  if (track.slow_races < kSlowRacesToGiveUp) {
    log_("course_slow id=" + track.centerline.id +
         " races=" + std::to_string(track.slow_races) + " of=" +
         std::to_string(kSlowRacesToGiveUp) +
         " saved=" + (Save(*course_) ? "true" : "false"));
    return;
  }
  track.drive = false;
  track.note = "our drivers were slower than the game's here";
  status_ = "Course handed back to the game: " + track.note;
  log_("course_suspended id=" + track.centerline.id +
       " saved=" + (Save(*course_) ? "true" : "false") +
       " reason=" + track.note);
}

bool RaceDirector::Save(const Course& course) {
  std::error_code error;
  std::filesystem::create_directories(options_.directory, error);
  std::filesystem::path partial = course.file;
  partial += ".tmp";
  {
    std::ofstream output(partial, std::ios::binary | std::ios::trunc);
    output << LearnedTrackToJson(course.track);
    if (!output.flush()) return false;
  }
  std::filesystem::rename(partial, course.file, error);
  return !error;
}

}  // namespace race_ai::core
