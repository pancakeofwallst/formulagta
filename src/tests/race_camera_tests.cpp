// The portable part of the race camera: the setting, when the view may be on,
// asking for it and giving it back, the geometry, and the row in the menu.
//
// From src:
//   clang++ -std=c++17 -Wall -Wextra -Icore/include -Iprobe/src
//     tests/race_camera_tests.cpp core/src/race_camera.cpp core/src/live_menu.cpp
//     core/src/json.cpp core/src/driver_policy.cpp core/src/rng.cpp
//     probe/src/menu_view.cpp -o race_camera_tests && ./race_camera_tests

#include "menu_view.hpp"
#include "race_ai/core/live_menu.hpp"
#include "race_ai/core/player_tracker.hpp"
#include "race_ai/core/race_camera.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace race_ai;
using core::RaceCamera;

namespace {

int failures = 0;
#define CHECK(what)                                                   \
  do {                                                                \
    if (!(what)) {                                                    \
      ++failures;                                                     \
      std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #what);   \
    }                                                                 \
  } while (false)

bool Near(double a, double b) { return std::abs(a - b) < 1.0e-9; }

// As the game's switch is described: it follows a request a moment later, and
// without one it stays where it is.
struct Game {
  std::int32_t shown = core::kViewThird;
  std::int32_t request = core::kViewNobody;
  std::uint32_t ms = 1000;
  std::uint32_t since = 0;
  std::int32_t last = core::kViewNobody;
  bool held_by_launcher = false;

  void Tick(std::uint32_t step = 16) {
    ms += step;
    if (request != last) {
      last = request;
      since = ms;
    }
    if (request != core::kViewNobody && ms - since >= 50) shown = request;
    if (held_by_launcher) shown = core::kViewFirst;
  }
  void Let(core::RaceViewKeeper* keeper, bool want) {
    if (const auto write = keeper->Step(want, shown, request, ms)) {
      if (request == write->from) request = write->to;
    }
  }
  void Run(core::RaceViewKeeper* keeper, bool want, int pictures) {
    for (int i = 0; i < pictures; ++i) {
      Let(keeper, want);
      Tick();
    }
  }
};

void Settings() {
  core::LiveMenuConfig config;
  CHECK(config.race_camera == RaceCamera::kGame);
  config.race_camera = RaceCamera::kCockpit;
  config.skill = 0.55;
  const std::string text = core::SerializeLiveMenuStorage(config);
  const auto read = core::ParseLiveMenuStorage(text);
  CHECK(read.status == core::LiveMenuParseStatus::kOk);
  CHECK(read.config.race_camera == RaceCamera::kCockpit);
  CHECK(Near(read.config.skill, 0.55));

  const std::string old =
      R"({"live_controls":{"enabled":true,"skill":0.5,"aggression":0.5,)"
      R"("nativeCatchUpDisabled":true)";
  const auto missing = core::ParseLiveMenuStorage(old + "}}");
  CHECK(missing.status == core::LiveMenuParseStatus::kOk);
  CHECK(missing.config.race_camera == RaceCamera::kGame);
  const auto newer =
      core::ParseLiveMenuStorage(old + R"(,"raceCamera":"bonnet"}})");
  CHECK(newer.status == core::LiveMenuParseStatus::kOk);
  CHECK(newer.config.race_camera == RaceCamera::kGame);
  CHECK(core::ParseLiveMenuStorage(old + R"(,"raceCamera":1}})").status ==
        core::LiveMenuParseStatus::kInvalid);

  // Whatever the numbers, the file can be read again.
  for (const double value :
       {std::numeric_limits<double>::max(), -1.0e300, -0.001,
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::quiet_NaN()}) {
    config.skill = value;
    config.aggression = value;
    CHECK(core::ParseLiveMenuStorage(core::SerializeLiveMenuStorage(config))
              .status == core::LiveMenuParseStatus::kOk);
  }
}

void Gate() {
  core::RaceCameraGate gate;
  core::RaceCameraGate::Input in;
  in.wanted = in.in_vehicle = in.race_seen = true;
  in.now_ms = in.race_ms = 5000;
  CHECK(!gate.Step(in));  // Settles first.
  in.now_ms = in.race_ms = 5249;
  CHECK(!gate.Step(in));
  in.now_ms = in.race_ms = 5250;
  CHECK(gate.Step(in));
  for (int i = 0; i < 1000; ++i) CHECK(gate.Step(in));  // A pause.
  // A gap in the answers about the vehicle.
  in.in_vehicle = false;
  in.now_ms = in.race_ms = 5300;
  CHECK(gate.Step(in));
  in.in_vehicle = true;
  in.now_ms = in.race_ms = 5400;
  CHECK(gate.Step(in));
  in.in_vehicle = false;
  in.now_ms = in.race_ms = 6000;
  CHECK(gate.Step(in));
  in.now_ms = in.race_ms = 6250;
  CHECK(!gate.Step(in));
  // Back in, then the race ends.
  in.in_vehicle = true;
  in.now_ms = in.race_ms = 7000;
  CHECK(!gate.Step(in));
  in.now_ms = in.race_ms = 7300;
  CHECK(gate.Step(in));
  in.now_ms = 10300;
  CHECK(gate.Step(in));
  in.now_ms = 10301;
  CHECK(gate.Step(in));
  in.now_ms = 10600;
  CHECK(!gate.Step(in));
  // The player's own word counts at once.
  in.race_ms = 10600;
  CHECK(!gate.Step(in));
  in.now_ms = in.race_ms = 10900;
  CHECK(gate.Step(in));
  in.wanted = false;
  CHECK(!gate.Step(in));
  // Never a race, a loaded game with an earlier clock, and a clock that wraps.
  in = {};
  in.wanted = in.in_vehicle = true;
  core::RaceCameraGate never;
  for (in.now_ms = 0; in.now_ms < 2000; in.now_ms += 16) CHECK(!never.Step(in));
  in.race_seen = true;
  in.race_ms = 900000;
  for (in.now_ms = 0; in.now_ms < 2000; in.now_ms += 16) CHECK(!never.Step(in));
  core::RaceCameraGate wraps;
  in.race_ms = 0xffffff00u;
  in.now_ms = 0xffffff00u;
  CHECK(!wraps.Step(in));
  in.now_ms = 0x40u;
  CHECK(wraps.Step(in));
}

void Keeper() {
  {
    Game game;
    core::RaceViewKeeper keeper;
    game.Run(&keeper, false, 50);
    CHECK(game.request == core::kViewNobody && !keeper.busy());
    game.Run(&keeper, true, 20);
    CHECK(game.shown == core::kViewFirst && keeper.asking());
    game.Run(&keeper, false, 1);
    CHECK(game.request == core::kViewThird);
    game.Run(&keeper, false, 20);
    CHECK(game.shown == core::kViewThird);
    CHECK(game.request == core::kViewNobody && !keeper.busy());
  }
  {  // First person was there before: it stays.
    Game game;
    game.shown = core::kViewFirst;
    core::RaceViewKeeper keeper;
    game.Run(&keeper, true, 20);
    game.Run(&keeper, false, 20);
    CHECK(game.shown == core::kViewFirst);
    CHECK(game.request == core::kViewNobody && !keeper.busy());
  }
  for (const std::int32_t theirs : {core::kViewThird, core::kViewFirst}) {
    Game game;  // Somebody was there first.
    game.request = theirs;
    core::RaceViewKeeper keeper;
    game.Run(&keeper, true, 20);
    CHECK(game.request == theirs && !keeper.asking());
    game.Run(&keeper, false, 20);
    CHECK(game.request == theirs && !keeper.busy());
  }
  {  // A script takes the view during the race and returns it: ours again.
    Game game;
    core::RaceViewKeeper keeper;
    game.Run(&keeper, true, 20);
    game.request = core::kViewThird;
    game.Run(&keeper, true, 200);
    CHECK(game.request == core::kViewThird && game.shown == core::kViewThird);
    CHECK(keeper.yielded() == 1);
    game.request = core::kViewNobody;
    game.Run(&keeper, true, 20);
    CHECK(game.shown == core::kViewFirst);
    game.Run(&keeper, false, 20);
    CHECK(game.shown == core::kViewThird && game.request == core::kViewNobody);
  }
  {  // It lets go so soon that the view never changed, and then the race ends.
    Game game;
    core::RaceViewKeeper keeper;
    game.Run(&keeper, true, 20);
    game.request = core::kViewThird;
    game.Let(&keeper, true);
    game.request = core::kViewNobody;
    CHECK(game.shown == core::kViewFirst && keeper.busy());
    game.Run(&keeper, false, 20);
    CHECK(game.shown == core::kViewThird && game.request == core::kViewNobody);
    CHECK(!keeper.busy());
  }
  {  // A launcher holds first person: we give up after a while, not for ever.
    Game game;
    core::RaceViewKeeper keeper;
    game.Run(&keeper, true, 20);
    game.held_by_launcher = true;
    game.Run(&keeper, false, 200);
    CHECK(game.request == core::kViewNobody && !keeper.busy());
  }
  {  // The clock stands still in a pause: what was asked for is not forgotten.
    Game game;
    core::RaceViewKeeper keeper;
    game.Run(&keeper, true, 20);
    for (int i = 0; i < 100000; ++i) game.Let(&keeper, false);
    CHECK(game.request == core::kViewThird && keeper.busy());
    game.Run(&keeper, false, 20);
    CHECK(game.shown == core::kViewThird && game.request == core::kViewNobody);
  }
  // At random: a script that holds the view and takes away only its own 0, as
  // the game's do. Whatever happened, at the end nothing of ours is left.
  std::mt19937 random(20270102);
  for (int round = 0; round < 20000; ++round) {
    Game game;
    core::RaceViewKeeper keeper;
    bool script = false;
    bool want = false;
    for (int i = 0; i < 120; ++i) {
      if (random() % 12 == 0) want = !want;
      if (random() % 15 == 0) {
        script = !script;
        if (script) {
          game.request = core::kViewThird;
        } else if (game.request == core::kViewThird) {
          game.request = core::kViewNobody;
        }
      }
      game.Let(&keeper, want);
      game.Tick();
    }
    if (script && game.request == core::kViewThird) {
      game.request = core::kViewNobody;
    }
    game.Run(&keeper, false, 300);
    if (game.request != core::kViewNobody || game.shown != core::kViewThird ||
        keeper.busy()) {
      ++failures;
      std::printf("FAILED round %d request %d shown %d\n", round, game.request,
                  game.shown);
      break;
    }
  }
}

void Geometry() {
  // Facing north (+y), the right is east (+x).
  const core::CarPose car{100.0, 200.0, 10.0, 0.0, 2.0};
  const core::CameraOffset seat{-0.4, 0.3, 0.9};
  const auto pose = core::CameraOnCar(car, seat);
  CHECK(pose && Near(pose->x, 99.6) && Near(pose->y, 200.3) &&
        Near(pose->z, 10.9) && Near(pose->forward_x, 0.0) &&
        Near(pose->forward_y, 1.0));
  const auto behind = core::CameraOnCar(car, seat, true);
  CHECK(behind && Near(behind->x, pose->x) && Near(behind->forward_y, -1.0));
  for (double angle = -3.0; angle < 3.1; angle += 0.37) {
    const core::CarPose turned{-5.0, 7.0, 1.0, std::cos(angle), std::sin(angle)};
    const auto there = core::CameraOnCar(turned, seat);
    const auto back = core::SeenFromCar(turned, there->x, there->y, there->z);
    CHECK(back && Near(back->right_m, seat.right_m) &&
          Near(back->forward_m, seat.forward_m) && Near(back->up_m, seat.up_m));
  }
  const double nan = std::numeric_limits<double>::quiet_NaN();
  CHECK(!core::CameraOnCar({0, 0, 0, 0, 0}, seat));
  CHECK(!core::SeenFromCar({0, 0, 0, nan, 1}, 0, 0, 0));

  core::CameraOffsets offsets;
  CHECK(!offsets.For(7));
  offsets.Set(7, seat);
  CHECK(offsets.For(7) && Near(offsets.For(7)->up_m, 0.9));

  core::CameraSmoother smoother(0.1);
  const auto at = [](double x, double angle) {
    return core::CameraPose{x, 0.0, 0.0, std::cos(angle), std::sin(angle)};
  };
  (void)smoother.Step(at(0.0, 3.1), 0.016);
  auto view = smoother.Step(at(1.0, -3.1), 0.1);  // The short way round.
  CHECK(Near(view.x, 1.0) && view.forward_x < -0.99);
  for (int i = 0; i < 100; ++i) view = smoother.Step(at(1.0, 0.0), 0.016);
  CHECK(view.forward_x > 0.999);
  view = smoother.Step(at(500.0, 2.0), 0.016);  // Put back on the road.
  CHECK(Near(view.forward_x, std::cos(2.0)));
  view = smoother.Step(at(500.0, 1.0), 0.0);  // No time has passed.
  CHECK(Near(view.forward_x, std::cos(2.0)));
}

void Player() {
  core::PlayerVehicleTracker tracker;
  CHECK(!tracker.InVehicle());
  tracker.OnPlayerNamed(5);
  tracker.OnVehicleInUse(5, 9);
  CHECK(tracker.InVehicle());
  tracker.OnVehicleInUse(6, 0);  // Another driver's.
  CHECK(tracker.InVehicle());
  tracker.OnVehicleInUse(5, 0);
  CHECK(!tracker.InVehicle());
}

class Paper final : public menu::Canvas {
 public:
  std::vector<std::string> words;
  float lowest = 0.0f;
  void Rect(float, float y, float, float h, std::uint32_t) override {
    lowest = std::max(lowest, y + h);
  }
  void Text(const char* text, float, float, float, std::uint32_t, int,
            bool) override {
    words.emplace_back(text);
  }
  [[nodiscard]] bool Has(const std::string& word) const {
    for (const std::string& one : words) {
      if (one == word) return true;
    }
    return false;
  }
};

void Menu() {
  using menu::Action;
  const core::LiveMenuConfig defaults;
  menu::Screen screen;
  for (const bool open : {false, true}) {
    screen.tweaks_open = open;
    screen.camera_works = false;
    CHECK(menu::RowHeight(screen, menu::kRowCamera) == 0.0f);
    Paper without;
    menu::Draw(screen, "test", &without);
    CHECK(!without.Has("Race camera"));
    for (int i = 0; i < 40; ++i) {
      (void)menu::Apply(&screen, Action::kDown, defaults);
      CHECK(screen.selected != menu::kRowCamera);
    }
    screen.camera_works = true;
    Paper with;
    menu::Draw(screen, "test", &with);
    CHECK(with.Has("Race camera") && with.Has("Game's own"));
    CHECK(menu::PanelHeight(screen) <= menu::kPanelMaxH);
    bool reached = false;
    for (int i = 0; i < 40; ++i) {
      (void)menu::Apply(&screen, Action::kUp, defaults);
      reached = reached || screen.selected == menu::kRowCamera;
    }
    CHECK(reached);
  }
  CHECK(menu::kRowCamera == menu::kRowAggression + 1 &&
        menu::kRowReset == menu::kRowCamera + 1);
  screen.selected = menu::kRowCamera;
  for (const Action action : {Action::kLeft, Action::kRight, Action::kEnter}) {
    screen.state = menu::Apply(&screen, action, defaults);
    CHECK(screen.state.race_camera == RaceCamera::kCockpit);
    screen.state = menu::Apply(&screen, action, defaults);
    CHECK(screen.state.race_camera == RaceCamera::kGame);
  }
  const float y = menu::RowTop(screen, menu::kRowCamera) + 20.0f;
  screen.state = menu::Click(&screen, 700.0f, y, false, defaults);
  CHECK(screen.state.race_camera == RaceCamera::kCockpit);
  screen.state = menu::Click(&screen, 700.0f, y, true, defaults);  // A drag.
  CHECK(screen.state.race_camera == RaceCamera::kCockpit);
  CHECK(menu::Apply(&screen, Action::kReset, defaults).race_camera ==
        RaceCamera::kGame);
  screen.state.enabled = false;  // Works without our drivers.
  CHECK(menu::RowWorks(screen.state, menu::kRowCamera));
  menu::SetCameraWorks(&screen, false);
  CHECK(screen.selected == menu::kRowReset);
}

}  // namespace

int main() {
  Settings();
  Gate();
  Keeper();
  Geometry();
  Player();
  Menu();
  std::printf(failures == 0 ? "race camera: all passed\n"
                            : "race camera: %d failed\n",
              failures);
  return failures == 0 ? 0 : 1;
}
