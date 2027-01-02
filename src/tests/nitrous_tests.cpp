// Nitrous and KERS for opponents: the setting, its row, how the game's numbers are
// read, who may have it, and when a driver would use it. All data here is made up.
// No test here shows anything about the real game.
//
// From src:
//   clang++ -std=c++17 -Wall -Wextra -Icore/include -Iprobe/src
//     tests/nitrous_tests.cpp core/src/*.cpp
//     probe/src/menu_view.cpp probe/src/race_setup_view.cpp -o nitrous_tests && ./nitrous_tests
#include "menu_view.hpp"
#include "race_ai/core/live_menu.hpp"
#include "race_ai/core/nitrous.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace race_ai;
using namespace race_ai::core;

namespace {

int failures = 0;
int checks = 0;
#define CHECK(what)                                                 \
  do {                                                              \
    ++checks;                                                       \
    if (!(what)) {                                                  \
      ++failures;                                                   \
      std::printf("FAILED line %d: %s\n", __LINE__, #what);         \
    }                                                               \
  } while (false)

const double kNan = std::numeric_limits<double>::quiet_NaN();

void Setting() {
  LiveMenuConfig config;
  CHECK(config.opponent_nitrous == OpponentNitrous::kOff);
  for (const auto choice : {OpponentNitrous::kLikeMine, OpponentNitrous::kOff}) {
    config.opponent_nitrous = choice;
    const auto read = ParseLiveMenuStorage(SerializeLiveMenuStorage(config));
    CHECK(read.status == LiveMenuParseStatus::kOk);
    CHECK(read.config.opponent_nitrous == choice);
  }
  const std::string old =
      "{\"live_controls\":{\"enabled\":true,\"skill\":1,\"aggression\":0.5,"
      "\"nativeCatchUpDisabled\":true";
  const auto with = [&old](const char* more) {
    return ParseLiveMenuStorage(old + more + "}}");
  };
  CHECK(with("").status == LiveMenuParseStatus::kOk);
  CHECK(with("").config.opponent_nitrous == OpponentNitrous::kOff);
  CHECK(with(",\"opponentNitrous\":\"everybody\"").status ==
        LiveMenuParseStatus::kOk);
  CHECK(with(",\"opponentNitrous\":\"everybody\"").config.opponent_nitrous ==
        OpponentNitrous::kOff);
  CHECK(with(",\"opponentNitrous\":true").status == LiveMenuParseStatus::kInvalid);
}

std::optional<NitrousReading> Read(float level, float capacity, int active) {
  std::uint8_t bytes[kNitrousBytes] = {};
  std::memcpy(bytes, &level, 4);
  std::memcpy(bytes + 4, &capacity, 4);
  bytes[8] = static_cast<std::uint8_t>(active);
  bytes[9] = bytes[10] = bytes[11] = 0xcd;  // Padding says nothing.
  return ReadNitrous(bytes);
}

void Reading() {
  const float inf = std::numeric_limits<float>::infinity();
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const auto half = Read(50.0f, 100.0f, 1);
  CHECK(half && half->has() && half->active && half->share() == 0.5);
  const auto none = Read(0.0f, 0.0f, 0);
  CHECK(none && !none->has() && none->share() == 0.0);
  CHECK(Read(100.0f, 100.0f, 0) && Read(0.0f, 100.0f, 1));
  CHECK(!Read(101.0f, 100.0f, 0) && !Read(1.0f, 0.0f, 0));
  CHECK(!Read(-1.0f, 100.0f, 0) && !Read(0.0f, -1.0f, 0));
  CHECK(!Read(nan, 100.0f, 0) && !Read(0.0f, nan, 0) && !Read(0.0f, inf, 0));
  CHECK(!Read(0.0f, 1.0e9f, 0) && !Read(1.0f, 2.0f, 2));
}

void Upgrades() {
  // The public catalogues give numbers; that the words make the same numbers says
  // that they are what they are called.
  const auto hash = [](const std::string& text) {
    std::uint32_t value = 0;
    for (const char letter : text) {
      value += static_cast<std::uint8_t>(letter);
      value += value << 10;
      value ^= value >> 6;
    }
    value += value << 3;
    value ^= value >> 11;
    return value + (value << 15);
  };
  CHECK(hash("boost") == kBoostSlot);
  CHECK(hash("nitrous_boost_basic") == kNitrousItem);
  CHECK(hash("kers_boost_basic") == kKersItem);
  CHECK(NitrousKindOf(0) == NitrousKind::kNone);
  CHECK(NitrousKindOf(kNitrousItem) == NitrousKind::kNitrous);
  CHECK(NitrousKindOf(kKersItem) == NitrousKind::kKers);
  CHECK(NitrousKindOf(1) == NitrousKind::kUnknown);
}

void Accessor() {
  // The function at 0x050572A0 as VISE published it, put together by hand. The two
  // jumps' lengths are not in there; any that leave the function will do.
  const PartTables tables{0x0ABBDFE4u, 0x0ABBDFF0u, 0x0ABBE000u};
  constexpr std::uint64_t kRva = 0x050572A0u;
  std::uint8_t code[kPartAccessorBytes] = {
      0x89, 0xc8, 0x25, 0x00, 0x00, 0x3e, 0x00, 0x3d, 0x00, 0x00, 0x04, 0x00,
      0x75, 0x3a, 0x81, 0xe1, 0xff, 0xff, 0x01, 0x00,
      0x0f, 0xaf, 0x0d, 0x29, 0x6d, 0xb6, 0x05,        // 0ABBDFE4 - 050572BB
      0x48, 0x8b, 0x05, 0x2e, 0x6d, 0xb6, 0x05,        // 0ABBDFF0 - 050572C2
      0x83, 0xc1, 0x12, 0x0f, 0xb7, 0x04, 0x48, 0x48, 0x3d, 0xff, 0xff, 0x00,
      0x00, 0x74, 0x17, 0x48, 0x8b, 0x0d, 0x28, 0x6d, 0xb6, 0x05,  // - 050572D8
      0x48, 0x0f, 0xaf, 0x81, 0x28, 0x01, 0x00, 0x00, 0x48, 0x03, 0x81, 0x20,
      0x01, 0x00, 0x00, 0xc3};
  CHECK(IsPartAccessor(code, kRva, kNitrousComponent, tables));
  CHECK(!IsPartAccessor(code, kRva + 16, kNitrousComponent, tables));
  CHECK(!IsPartAccessor(code, kRva, 0x11, tables));
  CHECK(!IsPartAccessor(code, kRva, 6, tables));
  for (std::size_t at = 0; at < sizeof(code); ++at) {
    const std::uint8_t was = code[at];
    code[at] = static_cast<std::uint8_t>(was ^ 0x80);
    CHECK(!IsPartAccessor(code, kRva, kNitrousComponent, tables));
    code[at] = was;
  }
  code[0x0d] = 0x05;  // A jump into the middle is another function.
  CHECK(!IsPartAccessor(code, kRva, kNitrousComponent, tables));
}

void Who() {
  NitrousCase fine;
  fine.choice = OpponentNitrous::kLikeMine;
  fine.our_drivers = true;
  for (const auto kind : {NitrousKind::kNone, NitrousKind::kNitrous,
                          NitrousKind::kKers}) {
    fine.players = kind;
    CHECK(NitrousFor(fine) == kind);
  }
  const auto but = [&fine](const std::function<void(NitrousCase*)>& change) {
    NitrousCase other = fine;
    change(&other);
    return NitrousFor(other);
  };
  CHECK(NitrousFor(NitrousCase{}) == NitrousKind::kNone);
  CHECK(but([](auto* c) { c->choice = OpponentNitrous::kOff; }) == NitrousKind::kNone);
  CHECK(but([](auto* c) { c->our_drivers = false; }) == NitrousKind::kNone);
  CHECK(but([](auto* c) { c->verstappen = true; }) == NitrousKind::kNone);
  CHECK(but([](auto* c) { c->slipstream_test = true; }) == NitrousKind::kNone);
  CHECK(but([](auto* c) { c->two_wheels = true; }) == NitrousKind::kNone);
  CHECK(but([](auto* c) { c->players = NitrousKind::kUnknown; }) == NitrousKind::kNone);

  CHECK(SlipstreamTestMayRun(true, false, false));
  CHECK(!SlipstreamTestMayRun(false, false, false));
  CHECK(!SlipstreamTestMayRun(true, true, false));
  CHECK(!SlipstreamTestMayRun(true, false, true));
}

NitrousView Clear() {
  NitrousView view;
  view.now_sec = 100.0;
  view.since_start_sec = 60.0;
  view.speed_mps = 45.0;
  view.throttle = 1.0;
  view.brake = 0.0;
  view.corner = false;
  view.sideways = 0.05;
  view.wet_grip = 1.0;
  view.gap_ahead_m = kNoCarAheadM;
  view.held_up = false;
  view.holding_back = false;
  view.recovering = false;
  view.room_sec = 6.0;
  view.level = 1.0;
  return view;
}

void When() {
  CHECK(NitrousDriver().Step(NitrousView{}) != NitrousSay::kFire);
  CHECK(NitrousDriver().Step(Clear()) == NitrousSay::kFire);
  const auto but = [](const std::function<void(NitrousView*)>& change,
                      bool firing = false) {
    NitrousDriver driver;
    if (firing) driver.Step(Clear());
    NitrousView view = Clear();
    change(&view);
    const NitrousSay say = driver.Step(view);
    CHECK(driver.firing() == (say == NitrousSay::kFire));
    return say;
  };
  for (const bool firing : {false, true}) {
    CHECK(but([](auto* v) { v->holding_back = true; }, firing) == NitrousSay::kWaits);
    CHECK(but([](auto* v) { v->since_start_sec = 5.0; }, firing) == NitrousSay::kStart);
    CHECK(but([](auto* v) { v->recovering = true; }, firing) == NitrousSay::kTrouble);
    CHECK(but([](auto* v) { v->slide_rad = -0.1; }, firing) == NitrousSay::kTrouble);
    CHECK(but([](auto* v) { v->wet_grip = 0.9; }, firing) == NitrousSay::kWet);
    CHECK(but([](auto* v) { v->brake = 0.1; }, firing) == NitrousSay::kPedals);
    CHECK(but([](auto* v) { v->throttle = 0.8; }, firing) == NitrousSay::kPedals);
    CHECK(but([](auto* v) { v->speed_mps = 10.0; }, firing) == NitrousSay::kSlow);
    CHECK(but([](auto* v) { v->corner = true; }, firing) == NitrousSay::kCorner);
    CHECK(but([](auto* v) { v->sideways = 0.5; }, firing) == NitrousSay::kCorner);
    CHECK(but([](auto* v) { v->held_up = true; }, firing) == NitrousSay::kTraffic);
    CHECK(but([](auto* v) { v->gap_ahead_m = 30.0; }, firing) == NitrousSay::kTraffic);
    CHECK(but([](auto* v) { v->room_sec = 0.5; }, firing) == NitrousSay::kRoom);
    CHECK(but([](auto* v) { v->level = 0.0; }, firing) == NitrousSay::kEmpty);
  }
  // Starting asks for more than going on.
  CHECK(but([](auto* v) { v->room_sec = 1.5; }) == NitrousSay::kRoom);
  CHECK(but([](auto* v) { v->room_sec = 1.5; }, true) == NitrousSay::kFire);
  CHECK(but([](auto* v) { v->level = 0.3; }) == NitrousSay::kEmpty);
  CHECK(but([](auto* v) { v->level = 0.3; }, true) == NitrousSay::kFire);
  // Nonsense never fires, whichever number it is.
  double NitrousView::*const numbers[] = {
      &NitrousView::now_sec, &NitrousView::since_start_sec,
      &NitrousView::speed_mps, &NitrousView::throttle, &NitrousView::brake,
      &NitrousView::sideways, &NitrousView::slide_rad, &NitrousView::wet_grip,
      &NitrousView::gap_ahead_m, &NitrousView::room_sec, &NitrousView::level};
  for (const auto number : numbers) {
    for (const double bad : {kNan, std::numeric_limits<double>::infinity()}) {
      CHECK(but([&](auto* v) { v->*number = bad; }) == NitrousSay::kNumbers);
    }
  }
  // A rest after firing, and none left over from an earlier race.
  NitrousDriver driver;
  NitrousView view = Clear();
  driver.Step(view);
  view.corner = true;
  driver.Step(view);
  view.corner = false;
  view.now_sec += 1.0;
  CHECK(driver.Step(view) == NitrousSay::kRest);
  view.now_sec = 20.0;
  CHECK(driver.Step(view) == NitrousSay::kFire);
  view = Clear();
  driver = NitrousDriver();
  driver.Step(view);
  view.corner = true;
  driver.Step(view);
  view.corner = false;
  view.now_sec += 2.5;
  CHECK(driver.Step(view) == NitrousSay::kFire);
}

void Room() {
  const std::vector<double> flat(60, 90.0);
  const double whole = NitrousRoomSec(flat.data(), flat.size(), 10.0, 50.0, 0.0);
  CHECK(std::abs(whole - 590.0 / 50.0) < 1e-9);
  CHECK(NitrousRoomSec(flat.data(), flat.size(), 10.0, 50.0, 4.0) < whole);
  CHECK(NitrousRoomSec(flat.data(), flat.size(), 10.0, 95.0, 0.0) == 0.0);
  CHECK(NitrousRoomSec(nullptr, 5, 10.0, 50.0, 1.0) == 0.0);
  CHECK(NitrousRoomSec(flat.data(), 0, 10.0, 50.0, 1.0) == 0.0);
  CHECK(NitrousRoomSec(flat.data(), 60, 10.0, kNan, 1.0) == 0.0);
  CHECK(NitrousRoomSec(flat.data(), 60, 10.0, 50.0, kNan) == 0.0);
  // A corner for 20 m/s, 400 m away, braked for with 8 m/s2. A faster car has less
  // room, and one that stops firing at the end of it still gets round.
  std::vector<double> plan;
  for (int at = 0; at < 60; ++at) {
    const double left = 400.0 - 10.0 * at;
    plan.push_back(left > 0.0 ? std::min(90.0, std::sqrt(400.0 + 16.0 * left))
                              : 20.0);
  }
  double before = 1.0e9;
  for (const double speed : {30.0, 40.0, 50.0, 60.0, 70.0}) {
    const double room = NitrousRoomSec(plan.data(), plan.size(), 10.0, speed, 4.0);
    CHECK(room < before);
    before = room;
    const double end = speed + 4.0 * room;
    const double gone = speed * room + 2.0 * room * room;
    CHECK(end * end <= 400.0 + 16.0 * (400.0 - gone) + 1.0);
  }
}

void Gap() {
  const NitrousCar cars[] = {{0, 0, 1, 0}, {40, 1, 1, 0}, {20, 4, 1, 0},
                             {-10, 0, 1, 0}, {60, 0, -1, 0}};
  CHECK(GapAheadM(cars, 5, 0) == 40.0);
  CHECK(GapAheadM(cars, 5, 1) == 20.0);      // Somebody coming the other way.
  CHECK(GapAheadM(cars, 5, 3) == 10.0);
  CHECK(GapAheadM(cars, 1, 0) == kNoCarAheadM);
  CHECK(GapAheadM(nullptr, 5, 0) == 0.0 && GapAheadM(cars, 5, 5) == 0.0);
}

void Tank() {
  NitrousTankSpec spec;
  NitrousTank tank(spec);
  double seconds = 0.0;
  while (tank.Step(0.1, true, 1.0) > 0.0 && seconds < 60.0) seconds += 0.1;
  CHECK(std::abs(seconds - spec.burn_sec) < 0.25);
  seconds = 0.0;
  while (tank.Step(0.1, false, 1.0) < 1.0 && seconds < 90.0) seconds += 0.1;
  CHECK(std::abs(seconds - spec.refill_sec - spec.wait_sec) < 0.25);
  // The step's size makes no difference, the wait included.
  NitrousTank fine(spec);
  NitrousTank coarse(spec);
  fine.Step(3.0, true, 1.0);
  coarse.Step(3.0, true, 1.0);
  for (int at = 0; at < 1000; ++at) fine.Step(0.01, false, 1.0);
  coarse.Step(10.0, false, 1.0);
  CHECK(std::abs(fine.level() - coarse.level()) < 1e-6);
  tank.Step(kNan, true, 1.0);
  tank.Step(-5.0, true, 1.0);
  CHECK(tank.level() == 1.0);
  NitrousTank kers(NitrousTankFor(NitrousKind::kKers));
  kers.Step(2.0, true, 1.0);
  const double low = kers.level();
  CHECK(kers.Step(20.0, false, 1.0) == low);
  CHECK(kers.Step(20.0, false, 0.0) == 1.0);
}

void Memory() {
  NitrousMemory memory;
  CHECK(memory.CleanSince(0.0));
  memory.See(50.0, false);
  CHECK(memory.CleanSince(0.0));
  memory.See(50.0, true);
  memory.See(80.0, false);
  memory.See(kNan, true);
  CHECK(!memory.CleanSince(0.0) && !memory.CleanSince(50.0));
  CHECK(!memory.CleanSince(50.0 + NitrousMemory::kFadesSec));
  CHECK(memory.CleanSince(50.1 + NitrousMemory::kFadesSec));
}

// A straight and a corner, again and again, driven at random: whatever happens, a
// driver fires only when it is all right and never gets more than his tank holds.
void Races() {
  std::mt19937 random(7);
  std::uniform_real_distribution<double> chance(0.0, 1.0);
  const NitrousRules rules;
  const NitrousTankSpec spec;
  for (int race = 0; race < 200; ++race) {
    NitrousDriver driver;
    NitrousTank tank(spec);
    double fired = 0.0;
    int starts = 0;
    const double wet = chance(random) < 0.2 ? 0.85 : 1.0;
    for (double now = 0.0; now < 200.0; now += 0.1) {
      NitrousView view = Clear();
      view.now_sec = 1000.0 + now;
      view.since_start_sec = now;
      view.wet_grip = wet;
      const double lap = std::fmod(now, 20.0);
      view.corner = lap > 12.0;
      view.room_sec = std::max(0.0, 11.0 - lap);
      view.throttle = view.corner ? 0.4 : 1.0;
      view.held_up = chance(random) < 0.01;
      view.recovering = chance(random) < 0.005;
      const bool was = driver.firing();
      view.level = tank.Step(0.1, was, view.throttle);
      if (driver.Step(view) == NitrousSay::kFire) {
        fired += 0.1;
        starts += was ? 0 : 1;
        CHECK(!view.corner && !view.held_up && !view.recovering && wet == 1.0 &&
              now >= rules.start_wait_sec && view.level > 0.0);
      }
    }
    CHECK(fired <= spec.burn_sec * (1.0 + 200.0 / spec.refill_sec) + 0.5);
    CHECK(wet < 1.0 ? starts == 0 : starts > 0);
  }
}

class Paper final : public menu::Canvas {
 public:
  void Rect(float, float y, float, float h, std::uint32_t) override {
    low = std::max(low, y + h);
  }
  void Text(const char* text, float, float y, float size, std::uint32_t, int,
            bool) override {
    words.push_back(text);
    low = std::max(low, y + size);
  }
  [[nodiscard]] bool Has(const std::string& word) const {
    for (const std::string& one : words) {
      if (one == word) return true;
    }
    return false;
  }
  std::vector<std::string> words;
  float low = 0.0f;
};

void Menu() {
  using menu::Action;
  const LiveMenuConfig defaults;
  for (const bool open : {false, true}) {
    for (const bool camera : {false, true}) {
      menu::Screen screen;
      screen.tweaks_open = open;
      screen.camera_works = camera;
      const float without = menu::PanelHeight(screen);
      Paper paper;
      menu::Draw(screen, "test", &paper);
      CHECK(!paper.Has("Opponent nitrous"));
      CHECK(menu::RowHeight(screen, menu::kRowSlipstream) == 60.0f);
      for (int i = 0; i < 40; ++i) {
        (void)menu::Apply(&screen, Action::kDown, defaults);
        CHECK(screen.selected != menu::kRowNitrous);
      }
      menu::SetNitrousWorks(&screen, true);
      // The row costs nothing: the menu is sized for its tallest.
      CHECK(menu::PanelHeight(screen) <= without);
      CHECK(menu::PanelHeight(screen) <= menu::kPanelMaxH);
      Paper with;
      menu::Draw(screen, "test", &with);
      CHECK(with.Has("Opponent nitrous"));
      CHECK(with.low <= menu::PanelHeight(screen));
      bool reached = false;
      for (int i = 0; i < 40; ++i) {
        (void)menu::Apply(&screen, Action::kUp, defaults);
        reached = reached || screen.selected == menu::kRowNitrous;
      }
      CHECK(reached);
      // Every place on the panel belongs to the row that is drawn there.
      for (int row = 0; row < menu::kRowCount; ++row) {
        if (menu::RowHeight(screen, row) <= 0.0f) continue;
        CHECK(menu::RowAt(screen, 300.0f, menu::RowTop(screen, row) + 1.0f) == row);
      }
    }
  }
  menu::Screen screen;
  menu::SetNitrousWorks(&screen, true);
  screen.selected = menu::kRowNitrous;
  for (const Action action : {Action::kLeft, Action::kRight, Action::kEnter}) {
    screen.state = menu::Apply(&screen, action, defaults);
    CHECK(screen.state.opponent_nitrous == OpponentNitrous::kLikeMine);
    Paper paper;
    menu::Draw(screen, "test", &paper);
    CHECK(paper.Has("LIKE MINE"));
    screen.state = menu::Apply(&screen, action, defaults);
    CHECK(screen.state.opponent_nitrous == OpponentNitrous::kOff);
  }
  const float y = menu::RowTop(screen, menu::kRowNitrous) + 20.0f;
  screen.state = menu::Click(&screen, 700.0f, y, false, defaults);
  CHECK(screen.state.opponent_nitrous == OpponentNitrous::kLikeMine);
  CHECK(menu::Apply(&screen, Action::kReset, defaults).opponent_nitrous ==
        OpponentNitrous::kOff);
  // Grey where it has no say, and the choice stays.
  screen.state.extra_speed = true;
  CHECK(!menu::RowWorks(screen.state, menu::kRowNitrous));
  CHECK(menu::Apply(&screen, Action::kEnter, defaults).opponent_nitrous ==
        OpponentNitrous::kLikeMine);
  screen.state.extra_speed = false;
  screen.state.enabled = false;
  CHECK(!menu::RowWorks(screen.state, menu::kRowNitrous));
  menu::SetNitrousWorks(&screen, false);
  CHECK(screen.selected == menu::kRowSlipstream);
}

}  // namespace

int main() {
  Setting();
  Reading();
  Upgrades();
  Accessor();
  Who();
  When();
  Room();
  Gap();
  Tank();
  Memory();
  Races();
  Menu();
  std::printf("nitrous: %d checks, %d failed\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
