// How much slower each difficulty is, course by course, worked out from the real
// planning code: the shipped course files are baked as the plugin bakes them and
// TrackGuide drives a car round them.
//
// This is a calculation, not a race. The car is a point on the racing line. It
// answers throttle and brake as the plugin works them out, pulls as an assumed
// engine does and always has the grip its plan asks for. So it says what the plan
// costs, and nothing about slides, traffic or luck.
//
// Without arguments beyond the folder it runs the tests. Otherwise:
//   --table [skill...]  the tables, for the named levels or for these skills
//   --dump-hard         everything Hard plans and asks for, to compare two builds
// Build and run from the top of the repository:
//   cd src && for f in car_grip corners course_table curvature driver_policy \
//     fast_line fun_mode gellhorn_track json live_menu nitrous path race_camera \
//     race_session race_setup racing_line road_manners road_objects rng \
//     slipstream speed_profile track track_guide track_learning; do \
//     set -- "$@" core/src/$f.cpp; done
//   g++ -std=c++20 -O2 -pthread -Icore/include -Iprobe/src \
//     tests/medium_pace_tests.cpp probe/src/menu_view.cpp \
//     probe/src/race_setup_view.cpp "$@" -o /tmp/medium_pace
//   /tmp/medium_pace ../package/race_ai
// Needs the mod's folder (package/race_ai) as its first argument.
#include "race_ai/core/car_grip.hpp"
#include "race_ai/core/driver_policy.hpp"
#include "race_ai/core/gellhorn_track.hpp"
#include "race_ai/core/json.hpp"
#include "race_ai/core/live_menu.hpp"
#include "race_ai/core/path.hpp"
#include "race_ai/core/track_guide.hpp"
#include "race_ai/core/track_learning.hpp"

#include "menu_view.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace race_ai::core;

struct Car {
  const char* name;
  double grip;      // Multiple of the grip the course was planned with.
  double pull_mps2; // From rest, falling evenly to nothing at top_mps.
  double top_mps;
};
// Assumed, not measured. The first is the car the plans reckon with.
constexpr Car kCars[] = {{"weak", 0.80, 5.0, 65.0},
                         {"plan", 1.00, 6.0, 75.0},
                         {"strong", 1.20, 9.0, 85.0}};

enum class Around { kAlone, kCompany, kWet };

struct Course {
  std::string name;
  PlannedPath path;
};

std::string ReadAll(const std::filesystem::path& file) {
  std::ifstream input(file, std::ios::binary);
  if (!input) throw std::runtime_error("cannot read " + file.string());
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

JsonValue ReadJson(const std::filesystem::path& file) {
  const JsonParseResult parsed = ParseJson(ReadAll(file));
  if (!parsed.ok) throw std::runtime_error(file.string() + ": " + parsed.error);
  return parsed.value;
}

// As InitializeProbe in plugin.cpp fills them in.
PathBakeOptions BakeOptions(const TrackGuideConfig& config) {
  PathBakeOptions options;
  options.pace_top_speed_mps = config.pace_top_speed_mps;
  options.pace_corner_speed_scale = config.pace_corner_speed_scale;
  options.pace_brake_decel_mps2 = config.pace_brake_decel_mps2;
  options.pace_trail_brake_floor = config.pace_trail_brake;
  options.pace_field_gain = config.pace_field_gain;
  options.pace_clear_gain = config.pace_clear_gain;
  options.easy_corner_share = config.easy_corner_share;
  options.easy_brake_share = config.easy_brake_share;
  options.crest_bend_share = config.crest_bend_share;
  options.straight_smooth_m = config.straight_smooth_m;
  options.speed_floor_grip_mps2 = config.floor_grip_mps2;
  options.use_fast_line = config.use_fast_line;
  options.use_corner_pace = config.use_corner_pace;
  options.corner_pace_company = config.corner_pace_company;
  return options;
}

std::vector<Course> LoadCourses(const std::filesystem::path& package,
                                const TrackGuideConfig& config) {
  CarGripBook book;
  if (!book.CatalogFromJson(ReadAll(package / "car_catalog.json"))) {
    throw std::runtime_error("no car catalog");
  }
  std::vector<std::filesystem::path> files;
  for (const auto& entry :
       std::filesystem::directory_iterator(package / "tracks")) {
    files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  std::vector<Course> courses;
  for (const auto& file : files) {
    const JsonValue value = ReadJson(file);
    const LearnedTrack track = LearnedTrackFromJson(value);
    PathBakeOptions options = BakeOptions(config);
    options.field_grip_g = book.MedianCatalogGrip(track.models);
    const JsonValue* name = value.Find("name");
    courses.push_back({name != nullptr && name->IsString() ? name->AsString()
                                                           : file.stem().string(),
                       BakeLearnedPath(track, options)});
  }
  courses.push_back({"(built-in Gellhorn)", BakeGellhornPath(BakeOptions(config))});
  return courses;
}

struct Drive {
  double seconds = 0.0;
  double hard_braking_sec = 0.0;
  double held_by_plan = 0.0;  // Share of the time his foot is not flat down.
  std::vector<double> targets;
};

Drive DriveRound(const PlannedPath& path, const TrackGuideConfig& config,
                 const Car& car, double skill, Around around) {
  constexpr double kDt = 1.0 / 60.0;
  TrackGuide guide(&path, config, 0, 1);
  const Centerline& road = path.centerline();
  const double length = road.length;
  // A circuit's first lap only gets him up to speed.
  const double finish = road.closed ? 2.0 * length : length - 60.0;
  const double brake_scale =
      config.brake_late_by_course ? path.brake_scale() : 1.0;
  Drive drive;
  double travelled = 0.0;
  double speed = 0.0;
  double throttle = 0.0;
  double brake = 0.0;
  for (double clock = 0.0; travelled < finish; clock += kDt) {
    if (clock > 2000.0) throw std::runtime_error("the car got stuck");
    const PlannedPathSample at = path.SampleAt(travelled);
    const Vec2 way = path.TangentAt(travelled);
    TrackGuideInput input;
    input.x = at.x;
    input.y = at.y;
    input.heading_x = way.x;
    input.heading_y = way.y;
    input.speed_mps = speed;
    input.dt_sec = clock > 0.0 ? kDt : 0.0;
    input.skill = skill;
    input.car_grip = car.grip;
    input.road_wetness = around == Around::kWet ? 1.0 : 0.0;
    input.steering_lookahead_m = SteeringLookaheadM(speed);
    TrafficObservation behind;
    if (around == Around::kCompany) {
      // Just far enough back to be in nobody's way and still company.
      behind.s = at.s - 7.5;
      behind.center_offset_m = at.n;
      behind.speed_mps = speed;
      input.traffic = &behind;
      input.traffic_count = 1;
    }
    const TrackGuideOutput output = guide.Evaluate(input);
    if (!output.active) throw std::runtime_error("the guide gave up");
    // The pedals, as in DriverSkillRuntime::ComputeLocked at full skill.
    const double error = output.target_speed_mps - speed;
    double throttle_wanted = 0.0;
    double brake_wanted = 0.0;
    if (error > 0.15) {
      throttle_wanted = std::clamp(0.14 + output.throttle_gain * error, 0.0, 1.0);
    } else if (error < -0.80) {
      brake_wanted = std::clamp(0.065 * (-error - 0.80), 0.0, 1.0);
    }
    if (output.planned_decel_mps2 > 5.0) {
      const double at_plan = std::clamp(1.0 - error, 0.0, 1.0);
      brake_wanted = std::clamp(
          brake_wanted + at_plan * (output.planned_decel_mps2 - 5.0) / 11.0, 0.0,
          1.0);
      throttle_wanted *= 1.0 - at_plan;
    }
    const double from = config.brake_late_from_mps2 * brake_scale;
    const double full = config.brake_late_full_mps2 * brake_scale;
    if (output.needed_decel_mps2 > from) {
      const double share = std::clamp(
          (output.needed_decel_mps2 - from) / std::max(0.1, full - from), 0.0,
          1.0);
      const double load =
          std::abs(path.CurvatureAt(travelled)) * speed * speed /
          (22.0 * output.wet_grip * std::max(1.0, car.grip));
      const double room = std::max(config.brake_pedal_turning,
                                   std::sqrt(std::max(0.0, 1.0 - load * load)));
      brake_wanted = std::max(
          brake_wanted,
          std::clamp(share * std::min(room, (output.needed_decel_mps2 - 5.0) /
                                                11.0),
                     0.0, 1.0));
      throttle_wanted *= 1.0 - share;
    }
    brake_wanted = std::min(brake_wanted, config.brake_pedal_most);
    throttle += (1.0 - std::exp(-kDt / 0.10)) * (throttle_wanted - throttle);
    brake += (1.0 - std::exp(-kDt / 0.09)) * (brake_wanted - brake);
    // Off the throttle a car loses about 5 m/s2 at racing speed, and 11 more at
    // full brake (raced, see plugin.cpp).
    const double coast =
        brake > 0.02 || throttle < 0.02 ? 5.0 * std::min(1.0, speed / 30.0) : 0.0;
    const double pull =
        throttle * car.pull_mps2 * std::max(0.0, 1.0 - speed / car.top_mps) -
        (1.0 - throttle) * coast - 11.0 * brake;
    const double next = std::max(0.5, speed + pull * kDt);
    const double step = 0.5 * (speed + next) * kDt;
    const bool counts = !road.closed || travelled >= length;
    if (counts) {
      const double took = kDt * std::min(1.0, (finish - travelled) / step);
      drive.seconds += took;
      if (throttle < 0.95) drive.held_by_plan += took;
      if (-pull > 9.0) drive.hard_braking_sec += took;
      drive.targets.push_back(output.target_speed_mps);
    }
    speed = next;
    travelled += step;
  }
  drive.held_by_plan /= drive.seconds;
  return drive;
}

TrackGuideConfig ShippedConfig(const std::filesystem::path& package) {
  TrackGuideConfig config =
      TrackGuideConfigFromJson(ReadJson(package / "track_guide.json"), {});
  return config;
}

const char* NameOf(Around around) {
  return around == Around::kAlone     ? "alone"
         : around == Around::kCompany ? "company"
                                      : "wet";
}

// Calls work(i) for every i below count, on all processors.
template <typename Work>
void ForAll(std::size_t count, const Work& work) {
  std::atomic<std::size_t> next{0};
  std::vector<std::future<void>> hands;
  for (unsigned i = 0; i < std::max(1u, std::thread::hardware_concurrency());
       ++i) {
    hands.push_back(std::async(std::launch::async, [&] {
      for (std::size_t at; (at = next++) < count;) work(at);
    }));
  }
  for (auto& hand : hands) hand.get();
}

struct Setting {
  Around around;
  const Car* car;
};
const std::vector<Setting> kSettings = {
    {Around::kAlone, &kCars[0]},   {Around::kAlone, &kCars[1]},
    {Around::kAlone, &kCars[2]},   {Around::kCompany, &kCars[1]},
    {Around::kWet, &kCars[1]}};

// drives[setting][course][level], with Hard as level 0.
using Drives = std::vector<std::vector<std::vector<Drive>>>;
Drives DriveAll(const std::vector<Course>& courses, const TrackGuideConfig& config,
                const std::vector<double>& skills) {
  Drives drives(kSettings.size(),
                std::vector<std::vector<Drive>>(
                    courses.size(), std::vector<Drive>(skills.size())));
  const std::size_t per_setting = courses.size() * skills.size();
  ForAll(kSettings.size() * per_setting, [&](std::size_t at) {
    const Setting& setting = kSettings[at / per_setting];
    const std::size_t course = at % per_setting / skills.size();
    const std::size_t level = at % skills.size();
    drives[at / per_setting][course][level] =
        DriveRound(courses[course].path, config, *setting.car, skills[level],
                   setting.around);
  });
  return drives;
}

double Longer(const std::vector<Drive>& levels, std::size_t level) {
  return levels[level].seconds / levels[0].seconds - 1.0;
}

// Every course, car and level, as a share on top of Hard.
void PrintTable(const std::vector<Course>& courses, const Drives& drives,
                const std::vector<double>& skills) {
  for (std::size_t set = 0; set < kSettings.size(); ++set) {
    std::printf("\n%s, %s car\n%-24s %7s %6s", NameOf(kSettings[set].around),
                kSettings[set].car->name, "course", "hard s", "held");
    for (std::size_t i = 1; i < skills.size(); ++i) {
      std::printf("  %5.3f", skills[i]);
    }
    std::printf("\n");
    std::vector<double> sums(skills.size());
    for (std::size_t course = 0; course < courses.size(); ++course) {
      const std::vector<Drive>& levels = drives[set][course];
      std::printf("%-24s %7.2f %5.0f%%", courses[course].name.c_str(),
                  levels[0].seconds, levels[0].held_by_plan * 100.0);
      for (std::size_t i = 1; i < skills.size(); ++i) {
        sums[i] += Longer(levels, i);
        std::printf(" %5.2f%%", Longer(levels, i) * 100.0);
      }
      std::printf("\n");
    }
    std::printf("%-24s %7s %6s", "mean", "", "");
    for (std::size_t i = 1; i < skills.size(); ++i) {
      std::printf(" %5.2f%%", sums[i] * 100.0 / courses.size());
    }
    std::printf("\n");
  }
}

// Every speed asked for at Hard and where the line runs, exactly, to compare two
// versions of the code.
void DumpHard(const std::vector<Course>& courses, const TrackGuideConfig& config) {
  for (const Course& course : courses) {
    for (const CenterlineSample& at : course.path.centerline().samples) {
      std::printf("%a %a %a %a\n", course.path.VCapAt(at.s),
                  course.path.PaceVCapAt(at.s), course.path.ClearVCapAt(at.s),
                  course.path.OffsetAt(at.s));
    }
  }
  const Drives drives = DriveAll(courses, config, {1.0});
  for (std::size_t set = 0; set < kSettings.size(); ++set) {
    for (std::size_t course = 0; course < courses.size(); ++course) {
      const Drive& drive = drives[set][course][0];
      std::printf("%s %s %s %a\n", courses[course].name.c_str(),
                  NameOf(kSettings[set].around), kSettings[set].car->name,
                  drive.seconds);
      for (const double target : drive.targets) std::printf("%a\n", target);
    }
  }
}

int failures = 0;
void Check(bool ok, const std::string& what) {
  if (ok) return;
  ++failures;
  std::printf("FAILED: %s\n", what.c_str());
}
bool Near(double a, double b, double within = 1e-12) {
  return std::abs(a - b) <= within;
}

// As the menu does: the saved text, read again.
double SavedAndLoaded(double skill) {
  LiveMenuConfig config;
  config.skill = skill;
  const LiveMenuParseResult read =
      ParseLiveMenuStorage(SerializeLiveMenuStorage(config));
  Check(read.status == LiveMenuParseStatus::kOk, "settings can be read back");
  return read.config.skill;
}

void TestLevels() {
  // What players of older versions have on disk.
  const LiveMenuParseResult old = ParseLiveMenuStorage(
      "{\"live_controls\":{\"enabled\":true,\"skill\":0.90,"
      "\"verstappen\":false,\"aggression\":0.50,"
      "\"nativeCatchUpDisabled\":true}}");
  Check(old.status == LiveMenuParseStatus::kOk &&
            DifficultyLevelFor(old.config.skill) == 2,
        "a saved Medium is still Medium");
  Check(Near(LapLossForSkill(old.config.skill), 0.05),
        "a saved Medium gets the new pace");
  const double skills[] = {0.50, 0.75, 0.90, 1.00};
  const double losses[] = {0.13, 0.09, 0.05, 0.0};
  for (int i = 0; i < kDifficultyLevelCount; ++i) {
    Check(kDifficultyLevels[i].skill == skills[i], "the saved numbers stay");
    Check(Near(LapLossForSkill(skills[i]), losses[i]), "each level has its loss");
    Check(DifficultyLevelFor(SavedAndLoaded(skills[i])) == i,
          "each level survives saving");
  }
  Check(LapLossForSkill(1.0) == 0.0 && LapLossForSkill(1.5) == 0.0 &&
            CautionForLapLoss(LapLossForSkill(1.0)) == 0.0,
        "Hard gives nothing away");
  Check(Near(LapLossForSkill(0.0), kMostLapLoss) &&
            Near(LapLossForSkill(-1.0), kMostLapLoss) &&
            LapLossForSkill(std::nan("")) == 0.0,
        "the ends");
  for (int i = 1; i <= 1000; ++i) {
    const double drop =
        LapLossForSkill((i - 1) / 1000.0) - LapLossForSkill(i / 1000.0);
    Check(drop > 0.0 && drop < 0.00051, "no step and no flat place on the slider");
  }
}

// Fun mode takes its loss on top of the level's.
void TestMoreLoss() {
  for (int i = 0; i <= 100; ++i) {
    const double skill = i / 100.0;
    Check(SkillWithLoss(skill, 0.0) == skill, "no loss is exactly no change");
    for (const double more : {1e-9, 0.01, 0.05, 0.10, 0.20, 1.0}) {
      const double slower = SkillWithLoss(skill, more);
      Check(slower >= 0.0 && slower <= skill, "never faster, never below 0");
      Check(Near(LapLossForSkill(slower),
                 std::min(kMostLapLoss, LapLossForSkill(skill) + more), 1e-9),
            "a driver loses what Fun mode asks for, up to the most");
    }
  }
}

class TextOnly final : public race_ai::menu::Canvas {
 public:
  void Rect(float, float, float, float, std::uint32_t) override {}
  void Text(const char* text, float, float, float, std::uint32_t, int,
            bool) override {
    all += text;
    all += '\n';
  }
  std::string all;
};

void TestMenu() {
  const auto shows = [](double skill, const std::string& text) {
    race_ai::menu::Screen screen;
    screen.state.skill = skill;
    screen.selected = race_ai::menu::kRowDifficulty;
    TextOnly canvas;
    race_ai::menu::Draw(screen, "test", &canvas);
    Check(canvas.all.find(text) != std::string::npos, "the menu says: " + text);
  };
  shows(1.00, "Opponents drive as fast as they can.");
  shows(0.95, "Laps 2.5% longer");
  shows(0.90, "about 5% longer for a lap: 4.5 s on a 90 s lap");
  shows(0.90, "Laps 5% longer");
  shows(0.75, "Laps 9% longer");
  shows(0.50, "Laps 13% longer");
  shows(0.00, "Laps 20% longer");
}

void TestCourses(const std::vector<Course>& courses, const Drives& drives) {
  for (std::size_t set = 0; set < kSettings.size(); ++set) {
    for (std::size_t course = 0; course < courses.size(); ++course) {
      const std::vector<Drive>& levels = drives[set][course];
      const std::string where = courses[course].name + ", " +
                                NameOf(kSettings[set].around) + ", " +
                                kSettings[set].car->name + " car: ";
      // Calculated. In a race part of it is lost again.
      Check(Longer(levels, 1) > 0.03, where + "Medium is 3% slower than Hard");
      for (std::size_t level = 2; level < levels.size(); ++level) {
        Check(Longer(levels, level) > Longer(levels, level - 1) + 0.014,
              where + "the next level down is slower again");
      }
    }
    // The hardest braking is the same for all, as far as the pedal goes. A slower
    // driver does it for less of the way.
    std::vector<double> braking(drives[set][0].size());
    for (const std::vector<Drive>& levels : drives[set]) {
      for (std::size_t level = 0; level < levels.size(); ++level) {
        braking[level] += levels[level].hard_braking_sec;
      }
    }
    for (std::size_t level = 1; level < braking.size(); ++level) {
      Check(braking[level] < braking[level - 1],
            std::string(NameOf(kSettings[set].around)) + ", " +
                kSettings[set].car->name + " car: slower is gentler");
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::filesystem::path package = argc > 1 ? argv[1] : "package/race_ai";
  const TrackGuideConfig config = ShippedConfig(package);
  const std::vector<Course> courses = LoadCourses(package, config);
  if (argc > 2 && std::strcmp(argv[2], "--dump-hard") == 0) {
    DumpHard(courses, config);
    return 0;
  }
  std::vector<double> skills = {1.0, 0.90, 0.75, 0.50};
  if (argc > 2 && std::strcmp(argv[2], "--table") == 0) {
    if (argc > 3) skills.resize(1);
    for (int i = 3; i < argc; ++i) skills.push_back(std::atof(argv[i]));
    PrintTable(courses, DriveAll(courses, config, skills), skills);
    return 0;
  }
  TestLevels();
  TestMoreLoss();
  TestMenu();
  TestCourses(courses, DriveAll(courses, config, skills));
  std::printf(failures == 0 ? "all passed, %d failures\n" : "%d failures\n",
              failures);
  return failures == 0 ? 0 : 1;
}
