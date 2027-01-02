// The slipstream's selector, its on/off test and the wake model. From src:
//   g++ -std=c++17 -Wall -Wextra -Icore/include -Iprobe/src -o /tmp/slipstream_tests
//     tests/slipstream_tests.cpp probe/src/menu_view.cpp core/src/aerodynamics.cpp
//     core/src/slipstream.cpp core/src/live_menu.cpp core/src/json.cpp core/src/rng.cpp
//     core/src/driver_policy.cpp && /tmp/slipstream_tests
#include "race_ai/core/aerodynamics.hpp"
#include "race_ai/core/live_menu.hpp"
#include "race_ai/core/slipstream.hpp"

#include "menu_view.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>

using namespace race_ai;
using core::Slipstream;
using core::SlipstreamKeeper;
using core::SlipstreamWish;

namespace {

int failures = 0;
#define CHECK(expression)                                                \
  do {                                                                   \
    if (!(expression)) {                                                 \
      std::cerr << "line " << __LINE__ << ": " << #expression << '\n';   \
      ++failures;                                                        \
    }                                                                    \
  } while (false)

// The game's byte, and how often it was written.
struct Game {
  std::uint8_t byte = 0;
  int writes = 0;
  void Tick(SlipstreamKeeper* keeper, SlipstreamWish wish) {
    const auto step = keeper->Next(wish, byte);
    if (!step.write) return;
    byte = step.value;
    ++writes;
  }
};

void TestKeeper() {
  const auto leave = SlipstreamWish::kLeaveAlone;
  const auto on = SlipstreamWish::kHoldOn;
  const auto off = SlipstreamWish::kHoldOff;
  for (const int found : {0, 1, 7}) {
    // Off never writes, whatever is there and whoever changes it.
    SlipstreamKeeper keeper;
    Game game{static_cast<std::uint8_t>(found)};
    for (int i = 0; i < 5; ++i) game.Tick(&keeper, leave);
    game.byte ^= 1u;
    game.Tick(&keeper, leave);
    CHECK(game.writes == 0);
  }
  for (const int found : {0, 1, 7}) {
    // On and off again gives back exactly what was there.
    SlipstreamKeeper keeper;
    Game game{static_cast<std::uint8_t>(found)};
    for (int i = 0; i < 5; ++i) game.Tick(&keeper, on);
    CHECK(game.byte != 0);
    CHECK(game.writes == (found == 0 ? 1 : 0));
    game.Tick(&keeper, leave);
    CHECK(game.byte == found);
    // And so does any run of test blocks.
    for (const auto wish : {off, on, on, off, off, on, off}) {
      game.Tick(&keeper, wish);
      CHECK((game.byte != 0) == (wish == on));
    }
    game.Tick(&keeper, leave);
    CHECK(game.byte == found);
  }
  {
    // A script clears it while it is on: on again, and still 0 at the end.
    SlipstreamKeeper keeper;
    Game game{1};
    game.Tick(&keeper, on);
    CHECK(game.writes == 0);
    game.byte = 0;
    game.Tick(&keeper, on);
    CHECK(game.byte == 1);
    game.byte = 0;
    game.Tick(&keeper, on);
    CHECK(game.byte == 1);
    CHECK(keeper.overruled() == 1);
    game.Tick(&keeper, leave);
    CHECK(game.byte == 0);
  }
  {
    // A script clears it just before it is let go: nothing to give back.
    SlipstreamKeeper keeper;
    Game game;
    game.Tick(&keeper, on);
    game.byte = 0;
    game.Tick(&keeper, leave);
    CHECK(game.byte == 0);
    CHECK(game.writes == 1);
  }
  {
    // A script asks for what is there already, and keeps it.
    SlipstreamKeeper keeper;
    Game game;
    game.Tick(&keeper, on);
    keeper.ScriptAsked(true);
    game.Tick(&keeper, on);
    game.Tick(&keeper, leave);
    CHECK(game.byte == 1);
    // While we hold nothing its wishes are its own.
    keeper.ScriptAsked(false);
    game.Tick(&keeper, leave);
    CHECK(game.byte == 1);
  }
}

void TestBlocks() {
  int first_on = 0;
  for (std::uint32_t seed = 1; seed <= 400; ++seed) {
    core::SlipstreamBlocks blocks(seed);
    double was_to = 100.0;
    bool pair_first = false;
    std::uint32_t last = 99;
    for (double now = 100.0; now < 400.0; now += 0.1) {
      const auto block = blocks.At(now);
      CHECK(now >= block.from_sec && now < block.to_sec);
      if (block.number == last) continue;
      CHECK(block.number == (last == 99 ? 0 : last + 1));
      last = block.number;
      CHECK(std::abs(block.from_sec - was_to) < 1e-9);
      const double length = block.to_sec - block.from_sec;
      CHECK(length >= 20.0 && length <= 30.0);
      was_to = block.to_sec;
      if (block.number % 2 == 0) {
        pair_first = block.on;
        first_on += block.number == 0 && block.on ? 1 : 0;
      } else {
        CHECK(block.on != pair_first);
      }
    }
    // A new race and a long pause both begin with a new pair.
    const auto before = blocks.At(400.0).number;
    blocks.NewRace();
    const auto raced = blocks.At(410.0);
    CHECK(raced.number % 2 == 0 && raced.number > before);
    CHECK(raced.from_sec == 410.0);
    const auto paused = blocks.At(900.0);
    CHECK(paused.number % 2 == 0 && paused.number > raced.number);
    CHECK(paused.from_sec == 900.0);
  }
  CHECK(first_on > 150 && first_on < 250);
}

void TestMenu() {
  core::LiveMenuConfig config;
  CHECK(config.slipstream == Slipstream::kOff);
  for (const auto choice : {Slipstream::kOff, Slipstream::kGame}) {
    config.slipstream = choice;
    config.fun_mode = true;
    config.skill = 0.65;
    const auto read =
        core::ParseLiveMenuStorage(core::SerializeLiveMenuStorage(config));
    CHECK(read.status == core::LiveMenuParseStatus::kOk);
    CHECK(read.config.slipstream == choice);
    CHECK(read.config.fun_mode && read.config.skill == 0.65);
  }
  // Numbers no slider can give neither cut the text short nor spoil it.
  config.skill = 1e300;
  config.aggression = -1e300;
  config.slipstream = Slipstream::kGame;
  const auto wild =
      core::ParseLiveMenuStorage(core::SerializeLiveMenuStorage(config));
  CHECK(wild.status == core::LiveMenuParseStatus::kOk);
  CHECK(wild.config.skill == 1.0 && wild.config.aggression == 0.0);
  CHECK(wild.config.slipstream == Slipstream::kGame);
  const std::string head =
      "{\"live_controls\":{\"enabled\":true,\"skill\":1,\"aggression\":0.5,"
      "\"nativeCatchUpDisabled\":true";
  CHECK(core::ParseLiveMenuStorage(head + "}}").config.slipstream ==
        Slipstream::kOff);
  const auto later =
      core::ParseLiveMenuStorage(head + ",\"slipstream\":\"realistic\"}}");
  CHECK(later.status == core::LiveMenuParseStatus::kOk);
  CHECK(later.config.slipstream == Slipstream::kOff);
  CHECK(core::ParseLiveMenuStorage(head + ",\"slipstream\":true}}").status ==
        core::LiveMenuParseStatus::kInvalid);

  // The row: right after Fun mode, works whatever else is set, and goes round.
  CHECK(menu::kRowSlipstream == menu::kRowFun + 1);
  const core::LiveMenuConfig defaults;
  menu::Screen screen;
  screen.selected = menu::kRowSlipstream;
  for (int mask = 0; mask < 8; ++mask) {
    screen.state.enabled = (mask & 1) != 0;
    screen.state.extra_speed = (mask & 2) != 0;
    screen.state.fun_mode = (mask & 4) != 0;
    CHECK(menu::RowWorks(screen.state, menu::kRowSlipstream));
    for (const auto action :
         {menu::Action::kLeft, menu::Action::kRight, menu::Action::kEnter}) {
      screen.state.slipstream = Slipstream::kOff;
      screen.state = menu::Apply(&screen, action, defaults);
      CHECK(screen.state.slipstream == Slipstream::kGame);
      screen.state = menu::Apply(&screen, action, defaults);
      CHECK(screen.state.slipstream == Slipstream::kOff);
      CHECK(screen.state.fun_mode == ((mask & 4) != 0));
    }
  }
  const float y = menu::RowTop(screen, menu::kRowSlipstream) + 20.0f;
  CHECK(menu::Click(&screen, 300.0f, y, false, defaults).slipstream ==
        Slipstream::kGame);
  CHECK(menu::Click(&screen, 300.0f, y, true, defaults).slipstream ==
        Slipstream::kOff);
  screen.state.slipstream = Slipstream::kGame;
  CHECK(menu::Apply(&screen, menu::Action::kReset, defaults).slipstream ==
        Slipstream::kOff);
  screen.tweaks_open = true;
  CHECK(menu::PanelHeight(screen) <= menu::kPanelMaxH);

  struct Seen final : menu::Canvas {
    std::string all;
    void Rect(float, float, float, float, std::uint32_t) override {}
    void Text(const char* text, float, float, float, std::uint32_t, int,
              bool) override {
      CHECK(std::string(text).size() <= 90);
      all += std::string(text) + "|";
    }
  } seen;
  menu::Draw(screen, "test", &seen);
  CHECK(seen.all.find("|Slipstream|GAME'S OWN|") != std::string::npos);
}

void TestWake() {
  const auto at = [](double gap, double offset) {
    return core::WakeFrom(gap, offset, 50.0);
  };
  const double length = 4.5;
  // The measured curve, whose gaps are from bumper to bumper.
  const double measured[][2] = {{0.5, 0.31}, {1.0, 0.235}, {2.0, 0.155}, {3.0, 0.133}};
  for (const auto& point : measured) {
    const double model = at((point[0] + 1.0) * length, 0.0).drag_reduction;
    CHECK(std::abs(model - point[1]) < 0.08);
  }
  CHECK(at(10.0, 0.0).downforce_loss > 0.15 && at(10.0, 0.0).downforce_loss < 0.45);
  CHECK(at(20.0, 0.0).downforce_loss > 0.05 && at(20.0, 0.0).downforce_loss < 0.35);
  // It fades with gap and offset, on both sides, and is gone at the edges.
  double last = 1.0;
  for (double gap = 0.5; gap < 45.0; gap += 0.5) {
    const double now = at(gap, 0.0).drag_reduction;
    CHECK(now > 0.0 && now < last);
    last = now;
  }
  CHECK(at(45.0, 0.0).drag_reduction == 0.0 && at(0.0, 0.0).drag_reduction == 0.0);
  CHECK(at(-5.0, 0.0).downforce_loss == 0.0);
  CHECK(at(9.0, 1.0).drag_reduction == at(9.0, -1.0).drag_reduction);
  CHECK(at(9.0, 2.1).drag_reduction == 0.0);
  // Moving out gives the downforce back before the tow is gone.
  const auto centre = at(9.0, 0.0);
  const auto aside = at(9.0, 1.2);
  CHECK(aside.downforce_loss / centre.downforce_loss <
        aside.drag_reduction / centre.drag_reduction);
  CHECK(core::WakeFrom(9.0, 0.0, 5.0).drag_reduction == 0.0);
  CHECK(core::WakeFrom(9.0, 0.0, 12.0).drag_reduction < centre.drag_reduction);
  CHECK(core::WakeFrom(NAN, 0.0, 50.0).drag_reduction == 0.0);

  // A queue across the line of a closed course, and the same rules for all.
  const auto wakes = core::EvaluateWakes(
      {{990.0, 0.0, 50.0}, {3.0, 0.0, 50.0}, {12.0, 0.2, 50.0}, {500.0, 0.0, 0.0}},
      1000.0);
  CHECK(wakes[0].leader == 1 && wakes[1].leader == 2);
  CHECK(wakes[2].leader == core::WakeEffect::kNobody);
  CHECK(wakes[3].leader == core::WakeEffect::kNobody);
  CHECK(wakes[0].drag_reduction == at(13.0, 0.0).drag_reduction);
  CHECK(core::EvaluateWakes({{990.0, 0.0, 50.0}, {3.0, 0.0, 50.0}})[0].leader ==
        core::WakeEffect::kNobody);

  // Twice the speed is four times the tow.
  CHECK(std::abs(core::TowMps2(0.000595, 57.0, 0.20) - 0.387) < 0.001);
  CHECK(std::abs(core::TowMps2(0.0005, 60.0, 0.2) /
                     core::TowMps2(0.0005, 30.0, 0.2) -
                 4.0) < 1e-9);
  CHECK(core::GripShare(0.0, 0.3) == 1.0);
  CHECK(std::abs(core::GripShare(0.37, 0.27) - 0.927) < 0.001);
}

}  // namespace

int main() {
  TestKeeper();
  TestBlocks();
  TestMenu();
  TestWake();
  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "slipstream: all checks passed\n";
  return 0;
}
