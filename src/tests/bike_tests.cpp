// Motorcycles: what the mod may ask of the game's riders, and that no car notices.
// From the repository's root, on Linux:
//   clang++ -std=c++17 -O2 -Wall -Wextra -Isrc/core/include \
//     src/tests/bike_tests.cpp src/core/src/*.cpp -o bike_tests && ./bike_tests
#include "race_ai/core/bike_ride.hpp"
#include "race_ai/core/driver_policy.hpp"
#include "race_ai/core/gellhorn_track.hpp"
#include "race_ai/core/json.hpp"
#include "race_ai/core/track_guide.hpp"
#include "race_ai/core/usual_pace.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace race_ai::core;

namespace {

int g_failed = 0;
int g_checked = 0;

#define CHECK(condition)                                         \
  do {                                                           \
    ++g_checked;                                                 \
    if (!(condition)) {                                          \
      ++g_failed;                                                \
      std::printf("FAILED line %d: %s\n", __LINE__, #condition); \
    }                                                            \
  } while (false)

std::string ReadFile(const char* path) {
  std::ifstream file(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
}

RoadObject Standing(double s, double offset) {
  RoadObject object;
  object.s = s;
  object.offset_m = offset;
  object.half_length_m = 1.1;
  object.half_width_m = 0.5;
  return object;
}

void Recognition() {
  CHECK(IsMotorcycle(2, 0));
  CHECK(IsMotorcycle(2, 0xB7DA49A8u));
  // Wheels that cannot be read must not make a car of a superbike,
  CHECK(IsMotorcycle(0, 0xB7DA49A8u));
  CHECK(IsMotorcycle(0, 0xDE950BC5u));
  // nor a bike of a car or an unknown vehicle.
  CHECK(!IsMotorcycle(0, 0));
  CHECK(!IsMotorcycle(4, 0xB7DA49A8u));
  CHECK(!IsMotorcycle(0, 0xC5293143u));  // verus, a quad
  const JsonParseResult catalog =
      ParseJson(ReadFile("package/race_ai/car_catalog.json"));
  CHECK(catalog.ok);
  int bikes = 0;
  int cars = 0;
  for (const JsonValue& car : catalog.value.Find("cars")->AsArray()) {
    const std::uint32_t model = static_cast<std::uint32_t>(
        std::stoul(car.Find("model")->AsString(), nullptr, 16));
    (IsMotorcycleModel(model) ? bikes : cars)++;
  }
  CHECK(bikes == 19);
  CHECK(cars == 181);
  // The superbike course that ships with a line was planned for cars alone.
  const JsonParseResult course =
      ParseJson(ReadFile("package/race_ai/tracks/seed_8488a282ae7b4b0c.json"));
  CHECK(course.ok);
  const auto& planned_for = course.value.Find("models")->AsArray();
  CHECK(planned_for.size() == 13);
  for (const JsonValue& model : planned_for) {
    CHECK(!IsMotorcycleModel(static_cast<std::uint32_t>(model.AsNumber())));
  }
}

void Wrecks() {
  const BikeRideConfig config;
  BikeView view;
  view.s = 100.0;
  view.speed_mps = 40.0;
  const auto cap = [&](const RoadObject& object) {
    return BikeWreckCapMps(view, &object, 1, config);
  };
  CHECK(BikeWreckCapMps(view, nullptr, 0, config) < 0.0);
  // Near, in the way: he slows, the more the nearer.
  const double far = cap(Standing(160.0, 0.0));
  const double near = cap(Standing(130.0, 0.0));
  CHECK(far > near && near >= 6.0 && far < 40.0);
  // From there the braking counted on is enough to stop in time.
  CHECK(far * far <= 2.0 * config.brake_mps2 * (60.0 - 2.2));
  // Out there it does not bind yet, and nothing jumps on the way in.
  double last = 1.0e9;
  for (double away = 280.0; away > 3.0; away -= 0.25) {
    const double here = cap(Standing(100.0 + away, 0.0));
    if (here < 0.0) {
      CHECK(last == 1.0e9);
      continue;
    }
    CHECK(last < 1.0e9 || here > view.speed_mps);
    CHECK(last == 1.0e9 || (here <= last && last - here < 1.5));
    last = here;
  }
  // Right at it he still moves.
  CHECK(cap(Standing(101.0, 0.0)) == 6.0);
  // Out of his way, behind him, or too far to tell.
  CHECK(cap(Standing(130.0, 2.0)) < 0.0);
  CHECK(cap(Standing(130.0, -2.0)) < 0.0);
  CHECK(cap(Standing(95.0, 0.0)) < 0.0);
  CHECK(cap(Standing(360.0, 0.0)) < 0.0);
  // Moving over into its way counts, and out of it does too.
  view.lateral_mps = 3.0;
  CHECK(cap(Standing(150.0, 2.5)) > 0.0);
  CHECK(cap(Standing(150.0, 0.0)) > 0.0);
  view.lateral_mps = 4.5;
  CHECK(cap(Standing(150.0, 0.0)) < 0.0);
  view.lateral_mps = 0.0;
  // Across the start line.
  view.s = 990.0;
  view.wrap_m = 1000.0;
  CHECK(cap(Standing(30.0, 0.0)) > 0.0);
  view.s = 100.0;
  view.wrap_m = 1.0e9;
  // As quick as he is, or coming towards him: not his to brake for.
  RoadObject moving = Standing(130.0, 0.0);
  moving.along_mps = 40.0;
  CHECK(cap(moving) < 0.0);
  moving.along_mps = -20.0;
  CHECK(cap(moving) < 0.0);
  moving.along_mps = 15.0;
  CHECK(cap(moving) > cap(Standing(130.0, 0.0)));
  // Wet: earlier.
  view.grip = 0.8;
  CHECK(cap(Standing(150.0, 0.0)) < far);
  view.grip = 1.0;
  // Numbers that make no sense change nothing.
  const double nan = std::numeric_limits<double>::quiet_NaN();
  CHECK(cap(Standing(nan, 0.0)) < 0.0);
  CHECK(cap(Standing(130.0, nan)) < 0.0);
  view.offset_m = nan;
  CHECK(cap(Standing(130.0, 0.0)) < 0.0);
  view.offset_m = 0.0;
  // On the grid nobody is held.
  view.speed_mps = 0.0;
  CHECK(cap(Standing(108.0, 0.0)) < 0.0);
}

// Rides at the asked speed, braking no harder than `brake`, up to something that
// stands in his way. Returns how fast he still is when he gets to it. `hardest`
// gets the most he braked, `turns` how often he went from braking to pulling.
double ArrivesAt(double speed, double brake, double grip, double* hardest,
                 int* turns) {
  const BikeRideConfig config;
  const RoadObject object = Standing(1000.0, 0.3);
  BikeView view;
  view.s = 700.0;
  view.speed_mps = speed;
  view.grip = grip;
  const double dt = 0.05;
  bool braking = false;
  while (view.s < 1000.0 - 2.2) {
    const BikePlan plan = PlanBike(1.0, 0.0, view, &object, 1, config);
    const double asked = HeldForWreck(speed, plan);
    const double next = std::min(std::max(asked, view.speed_mps - brake * dt),
                                 view.speed_mps + 6.0 * dt);
    *hardest = std::max(*hardest, (view.speed_mps - next) / dt);
    *turns += braking && next > view.speed_mps + 1e-9 ? 1 : 0;
    braking = next < view.speed_mps - 1e-9;
    view.speed_mps = next;
    view.s += view.speed_mps * dt;
  }
  return view.speed_mps;
}

void Arrivals() {
  for (const double speed : {20.0, 30.0, 35.0, 40.0, 50.0, 60.0}) {
    double hardest = 0.0;
    int turns = 0;
    const double left = ArrivesAt(speed, 100.0, 1.0, &hardest, &turns);
    double ignored = 0.0;
    const double weak = ArrivesAt(speed, 8.0, 1.0, &ignored, &turns);
    std::printf("  from %.0f m/s: brakes up to %.1f m/s2, at it with %.1f m/s; "
                "%.1f m/s if he can only brake 8\n",
                speed, hardest, left, weak);
    CHECK(left <= 6.0 + 1e-9);
    CHECK(turns == 0);
    // Hardly more than counted on, and so in time for a rider who can do no more.
    CHECK(hardest < 9.0);
    CHECK(weak <= 6.5);
  }
}

void NeverFaster() {
  const BikeRideConfig config;
  std::vector<RoadObject> objects;
  for (int i = 0; i < 40; ++i) {
    objects.push_back(Standing(i * 13.0, (i % 7) - 3.0));
    objects.back().along_mps = (i % 5) * 7.0 - 5.0;
  }
  for (double skill = 0.0; skill <= 1.0; skill += 0.05) {
    for (double loss = 0.0; loss <= 0.2; loss += 0.02) {
      for (double speed = 0.0; speed < 80.0; speed += 7.0) {
        BikeView view;
        view.s = speed * 5.0;
        view.speed_mps = speed;
        const BikePlan plan = PlanBike(skill, loss, view, objects.data(),
                                       objects.size(), config);
        CHECK(plan.share <= 1.0 && plan.share >= 0.8 - 1e-9);
        for (const double asked : {0.0, 5.0, 30.0, 90.0}) {
          const double given = HeldForWreck(asked, plan);
          CHECK(given <= asked && given >= std::min(asked, 6.0));
        }
      }
    }
  }
  // Nothing in the way, full difficulty, nobody waits: exactly the game's own.
  const BikePlan free = PlanBike(1.0, 0.0, BikeView{}, nullptr, 0, config);
  CHECK(free.share == 1.0 && free.cap_mps < 0.0);
  CHECK(HeldForWreck(71.25, free) == 71.25);
  // And a car's plan, which is none.
  BikePlan none;
  none.cap_mps = 10.0;
  CHECK(HeldForWreck(71.25, none) == 71.25);
  // Switched off by its own setting.
  BikeRideConfig off;
  off.wreck_caution = 0.0;
  BikeView view;
  view.speed_mps = 40.0;
  const RoadObject object = Standing(20.0, 0.0);
  CHECK(HeldForWreck(50.0, PlanBike(1.0, 0.0, view, &object, 1, off)) == 50.0);
}

void DifficultyAndFun() {
  const BikeRideConfig config;
  const auto share = [&](double skill, double loss) {
    return PlanBike(skill, loss, BikeView{}, nullptr, 0, config).share;
  };
  for (const DifficultyLevel& level : kDifficultyLevels) {
    CHECK(std::abs(share(level.skill, 0.0) - (1.0 - level.lap_loss)) < 1e-9);
  }
  // The same as what the game's drivers are held to without this.
  CHECK(share(0.75, 0.0) == 1.0 - LapLossForSkill(0.75));
  CHECK(std::abs(share(1.0, 0.10) - 0.90) < 1e-9);
  // Medium's own 5% and what he gives away for the player's sake.
  CHECK(std::abs(share(0.90, 0.10) - 0.85) < 1e-9);
  CHECK(std::abs(share(0.90, 0.20) - 0.80) < 1e-9);  // No more than that.

  // On the road: twenty laps of a 1,000 m ring, slower in two bends, teach the
  // usual speed. A rider told to wait is then held below it everywhere.
  auto usual = std::make_unique<UsualPace>();
  const double radius = 1000.0 / (2.0 * 3.14159265358979323846);
  const auto own = [](double angle) { return 45.0 + 15.0 * std::cos(2 * angle); };
  double angle = 0.0;
  double now = 100.0;
  const auto see = [&](double pace) {
    return usual->See(1, 0xB7DA49A8u, 3000.0 + radius * std::cos(angle),
                      3000.0 + radius * std::sin(angle), now, pace);
  };
  const double dt = 0.06;
  while (angle < 20 * kTau) {
    CHECK(see(share(1.0, 0.0)) < 0.0);
    angle += own(angle) * dt / radius;
    now += dt;
  }
  double speed = own(angle);
  double least = 2.0;
  double most = 0.0;
  while (angle < 21 * kTau) {
    const double limit = see(share(1.0, 0.10));
    speed = limit > 0.0 ? std::min(limit, own(angle)) : own(angle);
    if (angle > 20.2 * kTau) {
      least = std::min(least, speed / own(angle));
      most = std::max(most, speed / own(angle));
    }
    angle += speed * dt / radius;
    now += dt;
  }
  std::printf("  waiting at 0.90: %.3f to %.3f of his own speed\n", least, most);
  CHECK(least > 0.80 && most <= 1.0);
  CHECK(least < 0.92);
}

void Settings() {
  const TrackGuideConfig plain;
  CHECK(!plain.drive_bikes);
  const JsonParseResult shipped =
      ParseJson(ReadFile("package/race_ai/track_guide.json"));
  CHECK(shipped.ok);
  const TrackGuideConfig config = TrackGuideConfigFromJson(shipped.value);
  CHECK(!config.drive_bikes);
  CHECK(config.bike.wreck_caution == plain.bike.wreck_caution);
  CHECK(config.bike.brake_mps2 == plain.bike.brake_mps2);
  CHECK(config.bike.side_room_m == plain.bike.side_room_m);
  const TrackGuideConfig odd = TrackGuideConfigFromJson(
      ParseJson("{\"driveBikes\": true, \"bikeWreckCaution\": 9, "
                "\"bikeBrakeMps2\": -3, \"bikeSideRoomM\": \"x\"}")
          .value);
  CHECK(odd.drive_bikes);
  CHECK(odd.bike.wreck_caution == 1.0);
  CHECK(odd.bike.brake_mps2 == 2.0);
  CHECK(odd.bike.side_room_m == plain.bike.side_room_m);
  // A file of an earlier version.
  CHECK(!TrackGuideConfigFromJson(ParseJson("{}").value).drive_bikes);
}

// A car round Gellhorn among others, with the shipped settings: every number of
// its driver, as one.
std::uint64_t CarLaps(bool bikes) {
  TrackGuideConfig config = TrackGuideConfigFromJson(
      ParseJson(ReadFile("package/race_ai/track_guide.json")).value);
  config.drive_bikes = bikes;
  if (bikes) config.bike = BikeRideConfig{0.3, 11.0, 2.5};
  const PlannedPath path = BakeGellhornPath();
  std::uint64_t hash = 1469598103934665603ull;
  const auto add = [&](double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    hash = (hash ^ bits) * 1099511628211ull;
  };
  for (const double skill : {1.0, 0.75}) {
    TrackGuide guide(&path, config, 3, 7);
    double s = 0.0;
    double speed = 20.0;
    for (int tick = 0; tick < 12000; ++tick) {
      const PlannedPathSample at = path.SampleAt(s);
      const double aside = 1.5 * std::sin(tick * 0.01);
      const auto tangent = path.TangentAt(s);
      const TrafficObservation traffic[2] = {
          {s + 18.0, 0.5, speed - 2.0, 0.0, 0.1, 0.0, false},
          {s - 9.0, -2.0, speed + 1.0, 0.0, 0.0, 0.0, true}};
      const RoadObject object = Standing(3000.0, 1.0);
      TrackGuideInput input;
      input.x = at.x + aside * at.n_x;
      input.y = at.y + aside * at.n_y;
      input.speed_mps = speed;
      input.dt_sec = 0.02;
      input.skill = skill;
      input.traffic = traffic;
      input.traffic_count = (tick / 600) % 2 == 0 ? 2 : 0;
      input.objects = &object;
      input.object_count = 1;
      input.steering_lookahead_m = SteeringLookaheadM(speed);
      input.heading_x = tangent.x;
      input.heading_y = tangent.y;
      input.road_wetness = tick > 8000 ? 1.0 : 0.0;
      const TrackGuideOutput output = guide.Evaluate(input);
      for (const double value :
           {output.s, output.target_speed_mps, output.lane_offset_m,
            output.steer_point.x, output.steer_point.y,
            output.planned_decel_mps2, output.needed_decel_mps2,
            output.traffic_decel_mps2, output.crest_calm, output.straight_calm,
            output.wet_grip, output.throttle_gain, output.object_shift_m}) {
        add(value);
      }
      speed += std::min(0.12, std::max(-0.28, output.target_speed_mps - speed));
      s += speed * 0.02;
    }
  }
  return hash;
}

void CarsDoNotNotice() {
  const std::uint64_t off = CarLaps(false);
  const std::uint64_t on = CarLaps(true);
  std::printf("  car drivers: %016llx\n", static_cast<unsigned long long>(off));
  CHECK(off == on);
}

}  // namespace

int main() {
  Recognition();
  Wrecks();
  Arrivals();
  NeverFaster();
  DifficultyAndFun();
  Settings();
  CarsDoNotNotice();
  std::printf("%d checks, %d failed\n", g_checked, g_failed);
  return g_failed == 0 ? 0 : 1;
}
