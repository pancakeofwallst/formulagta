// The race setup: bytecode tables, the setup's file, when it counts, the borrowed
// road setting and its page in the settings window. All bytecode here is made up in
// the shape of the game's; no game file is used.
#include "race_ai/core/course_table.hpp"
#include "race_ai/core/race_setup.hpp"

#include "menu_view.hpp"
#include "race_setup_view.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <random>

using namespace race_ai::core;
namespace menu = race_ai::menu;

namespace {

int failures = 0;
int checks = 0;
void Check(bool ok, const char* what, int line) {
  ++checks;
  if (ok) return;
  ++failures;
  std::printf("FAILED line %d: %s\n", line, what);
}
#define CHECK(x) Check((x), #x, __LINE__)

using Code = std::vector<std::uint8_t>;

void PushShort(Code* code, int value) {
  if (value <= 9) {
    PutInstruction(code, static_cast<std::uint16_t>(opcode::kPushZero + value));
  } else if (value == 16) {
    PutInstruction8(code, opcode::kPushPower, 4);
  } else {
    PutInstruction8(code, opcode::kPushByte, static_cast<std::uint8_t>(value));
  }
}

// Nobody else's, so that several runs at once do not disturb each other.
std::filesystem::path Temporary(const char* name) {
  static const std::string run = std::to_string(std::random_device{}());
  return std::filesystem::temp_directory_path() /
         ("formula_gta_" + run + "_" + name);
}

// A binary search over the courses, as a compiler makes one of a switch.
Code Build(std::vector<CourseValue> rows, int otherwise, int spare = 0) {
  std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
    return a.course < b.course;
  });
  Code code;
  PutInstruction8(&code, opcode::kEnter, 1);
  PutInstruction(&code, opcode::kLoadArgument);
  PutInstruction8(&code, opcode::kStoreLocalKeep, 0);
  // The value that is kept is compared first, like the game does.
  std::vector<std::pair<std::size_t, int>> to_answer;
  const auto jump = [&](std::uint16_t op) {
    const std::size_t at = code.size();
    PutInstruction32(&code, op, 0);
    return at;
  };
  const auto aim = [&](std::size_t at, std::size_t target) {
    Code again;
    const auto raw = static_cast<std::uint32_t>(code[at] | code[at + 1] << 8);
    PutInstruction32(&again, static_cast<std::uint16_t>(raw * 0x3315u),
                     static_cast<std::int32_t>(target) -
                         static_cast<std::int32_t>(at) - 2);
    std::copy(again.begin(), again.end(),
              code.begin() + static_cast<std::ptrdiff_t>(at));
  };
  std::vector<std::size_t> to_rest;
  bool first = true;
  const auto load = [&] {
    if (!first) PutInstruction(&code, opcode::kLoadLocal);
    first = false;
  };
  const std::function<void(int, int)> search = [&](int low, int high) {
    if (high - low > 3) {
      const int middle = (low + high) / 2;
      load();
      PutInstruction32(&code, opcode::kPushInt,
                       rows[static_cast<std::size_t>(middle)].course);
      const std::size_t upper = jump(opcode::kJumpGreater);
      search(low, middle);
      aim(upper, code.size());
      search(middle + 1, high);
      return;
    }
    for (int i = low; i <= high; ++i) {
      load();
      PutInstruction32(&code, opcode::kPushInt,
                       rows[static_cast<std::size_t>(i)].course);
      to_answer.push_back({jump(opcode::kJumpEqual), i});
    }
    to_rest.push_back(jump(opcode::kJump));
  };
  search(0, static_cast<int>(rows.size()) - 1);
  for (const auto& [at, index] : to_answer) {
    aim(at, code.size());
    PushShort(&code, rows[static_cast<std::size_t>(index)].value);
    PutInstruction(&code, opcode::kReturnValue);
  }
  for (const std::size_t at : to_rest) aim(at, code.size());
  PushShort(&code, otherwise);
  PutInstruction(&code, opcode::kReturnValue);
  for (int i = 0; i < spare; ++i) PutInstruction(&code, opcode::kReturnValue);
  return code;
}

KnownFunction As(const Code& code) {
  return {0, code.size(), Fnv1aBytes(code.data(), code.size())};
}

const std::vector<CourseValue> kGellhorn = {
    {1825701486, 3},  {-521738602, 3}, {-1994246378, 3}, {999300075, 2},
    {-1263071681, 5}, {-769079014, 3}, {-2070434311, 2}, {70203537, 1}};

void Bytecode() {
  const std::uint8_t a = 'a';
  CHECK(Fnv1aBytes(&a, 1) == 0xAF63DC4C8601EC8Cull);
  // Known from the game: `push 1 << 4; return` and a byte push of 10 as printed by
  // the script reader, so this also checks the coding itself.
  Code sixteen;
  PutInstruction8(&sixteen, opcode::kPushPower, 4);
  CHECK((sixteen == Code{0x27, 0x58, 0x11}));
  Code ten;
  PutInstruction8(&ten, opcode::kPushByte, 10);
  CHECK((ten[0] == 0xB9 && ten[1] == 0x3E && ten[2] == 0x77));
  Code ret;
  PutInstruction(&ret, opcode::kReturnValue);
  CHECK((ret == Code{0x8D, 0xE6}));

  const Code laps = Build(kGellhorn, 1);
  CourseTable table;
  std::string why;
  CHECK(ReadCourseTable(As(laps), laps, &table, &why));
  CHECK(table.rows.size() == kGellhorn.size() && table.otherwise == 1);
  for (const CourseValue& row : kGellhorn) {
    CHECK(table.Find(row.course) && table.Find(row.course)->value == row.value);
  }

  Code changed;
  CHECK(ChangeCourseTable(As(laps), laps, {{-769079014, 20}}, &changed, &why));
  CHECK(changed.size() == laps.size() && changed != laps);
  std::int32_t value = 0;
  for (const CourseValue& row : kGellhorn) {
    CHECK(RunCourseFunction(changed, row.course, &value));
    CHECK(value == (row.course == -769079014 ? 20 : row.value));
  }
  std::mt19937 random(7);
  for (int i = 0; i < 20000; ++i) {
    const auto course = static_cast<std::int32_t>(random());
    if (table.Find(course)) continue;
    std::int32_t before = 0;
    if (!RunCourseFunction(laps, course, &before) ||
        !RunCourseFunction(changed, course, &value) || before != value) {
      CHECK(false && "another course changed");
      break;
    }
  }
}

void BigTables() {
  // As many courses as the game has, in a function of the same size.
  std::mt19937 random(11);
  std::vector<CourseValue> rows;
  for (int i = 0; i < 52; ++i) {
    rows.push_back({static_cast<std::int32_t>(random()),
                    1 + static_cast<int>(random() % 16)});
  }
  Code code = Build(rows, 1);
  CHECK(code.size() <= kLapFunction.size);
  while (code.size() + 2 <= kLapFunction.size) {
    PutInstruction(&code, opcode::kReturnValue);
  }
  std::vector<CourseValue> changes;
  for (const CourseValue& row : rows) changes.push_back({row.course, 20});
  Code changed;
  std::string why;
  CHECK(code.size() <= kLapFunction.size && code.size() + 2 > kLapFunction.size);
  CHECK(ChangeCourseTable(As(code), code, changes, &changed, &why));
  CHECK(why.empty() && changed.size() == code.size());
  // At the very ends of the numbers.
  const Code ends = Build({{std::numeric_limits<std::int32_t>::min(), 4},
                           {std::numeric_limits<std::int32_t>::max(), 6},
                           {0, 2},
                           {1, 3}},
                          1, 40);
  CourseTable table;
  CHECK(ReadCourseTable(As(ends), ends, &table, &why) && table.rows.size() == 4);
}

void Refusals() {
  const Code laps = Build(kGellhorn, 1);
  const KnownFunction known = As(laps);
  Code out{1, 2, 3};
  std::string why;
  // Every single changed byte, and another length.
  bool all = true;
  for (std::size_t i = 0; i < laps.size(); ++i) {
    Code bad = laps;
    bad[i] ^= 1u;
    all = all && !ChangeCourseTable(known, bad, {{-769079014, 5}}, &out, &why);
  }
  CHECK(all);
  Code longer = laps;
  longer.push_back(0);
  CHECK(!ChangeCourseTable(known, longer, {{-769079014, 5}}, &out, &why));
  CHECK(!ChangeCourseTable(known, {}, {{-769079014, 5}}, &out, &why));
  CHECK(!ChangeCourseTable(kLapFunction, laps, {{-769079014, 5}}, &out, &why));
  CHECK(!ChangeCourseTable(kCarFunction, laps, {{-769079014, 5}}, &out, &why));
  CHECK(!ChangeCourseTable(KnownFunction{}, {}, {{1, 5}}, &out, &why));
  CHECK(!ChangeCourseTable(known, laps, {{12345, 5}}, &out, &why));
  CHECK(why == "no such course");
  CHECK(!ChangeCourseTable(known, laps, {}, &out, &why));
  CHECK((out == Code{1, 2, 3}));

  // Right hash, but not what we can read or not a plain table.
  const auto refused = [&](const Code& code) {
    CourseTable table;
    return !ReadCourseTable(As(code), code, &table, &why);
  };
  Code endless;
  PutInstruction8(&endless, opcode::kEnter, 1);
  PutInstruction32(&endless, opcode::kPushInt, 5);
  PutInstruction32(&endless, opcode::kJump, -2 - 6 + 0);
  CHECK(refused(endless));
  Code outside;
  PutInstruction8(&outside, opcode::kEnter, 1);
  PutInstruction32(&outside, opcode::kJump, 100000);
  CHECK(refused(outside));
  Code back;
  PutInstruction8(&back, opcode::kEnter, 1);
  PutInstruction32(&back, opcode::kJump, -1000);
  CHECK(refused(back));
  Code empty_stack;
  PutInstruction8(&empty_stack, opcode::kEnter, 1);
  PutInstruction(&empty_stack, opcode::kReturnValue);
  CHECK(refused(empty_stack));
  Code range;  // Everything above 100 answers 7: that is no table.
  PutInstruction8(&range, opcode::kEnter, 1);
  PutInstruction(&range, opcode::kLoadArgument);
  PutInstruction32(&range, opcode::kPushInt, 100);
  PutInstruction32(&range, opcode::kJumpGreater, 4 + 4);
  PushShort(&range, 1);
  PutInstruction(&range, opcode::kReturnValue);
  PushShort(&range, 7);
  PutInstruction(&range, opcode::kReturnValue);
  CHECK(refused(range) && why == "the function is no plain table");
  // Cut off anywhere, or random bytes: never a crash.
  for (std::size_t n = 0; n < laps.size(); ++n) {
    const Code cut(laps.begin(), laps.begin() + static_cast<std::ptrdiff_t>(n));
    (void)refused(cut);
  }
  std::mt19937 random(3);
  for (int i = 0; i < 20000; ++i) {
    Code noise = laps;
    for (int k = 0; k < 3; ++k) {
      noise[random() % noise.size()] = static_cast<std::uint8_t>(random());
    }
    CourseTable table;
    if (!ReadCourseTable(As(noise), noise, &table, &why)) continue;
    Code changed;
    if (!ChangeCourseTable(As(noise), noise, {{table.rows[0].course, 9}},
                           &changed, &why)) {
      continue;
    }
    std::int32_t value = 0;
    if (!RunCourseFunction(changed, table.rows[0].course, &value) || value != 9) {
      CHECK(false && "a change that does not hold");
    }
  }
}

void Rules() {
  CourseTable laps;
  laps.rows = kGellhorn;
  laps.otherwise = 1;
  RaceSetup setup;
  CHECK(LapChanges(laps, setup).empty());
  setup.laps = 5;
  // Not the five-lap course, nor the one from A to B.
  CHECK(LapChanges(laps, setup).size() == 6);
  for (const CourseValue& change : LapChanges(laps, setup)) {
    CHECK(change.value > laps.Find(change.course)->value);
  }
  for (const int bad : {1, -3, 21, 99}) {
    setup.laps = bad;
    CHECK(LapChanges(laps, setup).empty());
  }
  CourseTable cars;
  cars.rows = {{1, 16}, {2, 10}, {3, 4}};
  setup.cars = 8;
  CHECK(CarChanges(cars, setup).size() == 2);
  for (const int bad : {1, 2, 3, 17}) {
    setup.cars = bad;
    CHECK(CarChanges(cars, setup).empty());
  }
  CHECK(!ChangesAnything(RaceSetup{}));
  CHECK((ChangesAnything(RaceSetup{10, 0, RoadChoice::kGame}) == kLapsReady));
  CHECK((ChangesAnything(RaceSetup{0, 4, RoadChoice::kGame}) == kCarsReady));
}

void Storage() {
  for (const int laps : {0, 2, 20}) {
    for (const int cars : {0, 4, 16}) {
      for (const RoadChoice road :
           {RoadChoice::kGame, RoadChoice::kDamp, RoadChoice::kWet}) {
        const RaceSetup setup{laps, cars, road};
        const auto read = ParseRaceSetup(SerializeRaceSetup(setup));
        CHECK(read && *read == setup);
      }
    }
  }
  CHECK(ParseRaceSetup(R"({"race_setup":{}})") == RaceSetup{});
  for (const char* const bad :
       {"", "[]", "{}", R"({"race_setup":1})", R"({"race_setup":{"laps":1}})",
        R"({"race_setup":{"laps":21}})", R"({"race_setup":{"laps":5.5}})",
        R"({"race_setup":{"laps":-5}})", R"({"race_setup":{"laps":"5"}})",
        R"({"race_setup":{"laps":1e300}})", R"({"race_setup":{"cars":3}})",
        R"({"race_setup":{"road":"snow"}})", R"({"race_setup":{"road":1}})"}) {
    CHECK(!ParseRaceSetup(bad));
  }

  const auto folder = Temporary("race_setup_tests");
  std::filesystem::remove_all(folder);
  std::filesystem::create_directories(folder);
  const auto file = folder / "race_setup.json";
  using Result = RaceSetupDesk::LoadResult;
  const RaceSetup wet{0, 0, RoadChoice::kWet};
  {
    RaceSetupDesk desk;
    CHECK(!desk.Save(wet));  // Nowhere to put it.
    CHECK(desk.setup() == RaceSetup{});
    CHECK(desk.Load(file) == Result::kMissing);
    CHECK(desk.Save(wet));
    desk.Switch(true);
    CHECK(desk.phase() == SetupPhase::kWaiting);
  }
  RaceSetupDesk desk;
  CHECK(desk.Load(file) == Result::kOk && desk.setup() == wet);
  CHECK(desk.phase() == SetupPhase::kOff);  // Never on at a start.
  CHECK(std::distance(std::filesystem::directory_iterator(folder),
                      std::filesystem::directory_iterator()) == 1);
  std::ofstream(file) << "{\"race_setup\":";
  CHECK(desk.Load(file) == Result::kInvalid && desk.setup() == RaceSetup{});
  RaceSetupDesk nowhere;
  CHECK(nowhere.Load(folder / "missing" / "race_setup.json") == Result::kMissing);
  CHECK(!nowhere.Save(wet) && nowhere.setup() == RaceSetup{});
  std::filesystem::remove_all(folder);
}

// A race nobody saw anything of but when it began.
const RaceRecord* At(double start) {
  static RaceRecord race;
  race = RaceRecord{};
  race.start_t = start;
  return &race;
}

void WhenItCounts() {
  const auto file = Temporary("race_setup.json");
  std::filesystem::remove(file);
  RaceSetupDesk desk;
  (void)desk.Load(file);
  const RaceSetup wet{0, 0, RoadChoice::kWet};
  desk.Switch(true);
  CHECK(desk.phase() == SetupPhase::kOff);  // Nothing to do.
  CHECK(desk.Save(wet));
  desk.Poll(true, At(50.0), 60.0);
  CHECK(!desk.RoadWanted());  // Set, but not on.

  // Switched on in the middle of a race: that one stays as it is.
  desk.Switch(true);
  desk.Poll(true, At(50.0), 61.0);
  CHECK(desk.phase() == SetupPhase::kWaiting && !desk.RoadWanted());
  desk.Poll(false, At(50.0), 200.0);
  // The cars of the next race are there before it is known as another one.
  desk.Poll(true, At(50.0), 300.0);
  CHECK(!desk.RoadWanted());
  desk.Poll(true, At(299.0), 301.0);
  CHECK(desk.phase() == SetupPhase::kRacing && desk.RoadWanted() == 1.0f);
  // Changed while it is on.
  CHECK(desk.Save({0, 0, RoadChoice::kDamp}) && desk.RoadWanted() == 0.5f);
  // A pause of four minutes gives the road back for as long.
  desk.Poll(false, At(299.0), 310.0);
  CHECK(desk.phase() == SetupPhase::kRacing && !desk.RoadWanted());
  desk.Poll(true, At(299.0), 541.0);
  CHECK(desk.RoadWanted() == 0.5f);
  // The next race is the game's again.
  desk.Poll(true, At(700.0), 701.0);
  CHECK(desk.phase() == SetupPhase::kOff && !desk.RoadWanted());
  desk.Poll(true, At(800.0), 801.0);
  CHECK(desk.phase() == SetupPhase::kOff);

  // It ends by itself when no other race follows.
  desk.Switch(true);
  desk.Poll(true, At(900.0), 901.0);
  CHECK(desk.phase() == SetupPhase::kRacing);
  desk.Poll(false, At(900.0), 1000.0);
  CHECK(desk.phase() == SetupPhase::kRacing);
  desk.Poll(false, At(900.0), 1202.0);
  CHECK(desk.phase() == SetupPhase::kOff);

  // Cleared in the race, by the switch and by the setup itself.
  desk.Switch(true);
  desk.Poll(true, At(1300.0), 1301.0);
  desk.Switch(false);
  CHECK(!desk.RoadWanted());
  desk.Switch(true);
  desk.Poll(true, At(1400.0), 1401.0);
  CHECK(desk.RoadWanted().has_value());
  CHECK(desk.Save(RaceSetup{}));
  CHECK(desk.phase() == SetupPhase::kOff && !desk.RoadWanted());
  desk.Poll(false, nullptr, 1500.0);
  std::filesystem::remove(file);
}

// Six cars in two rows, 8 m apart, looking along x.
RaceRecord Race(double start, std::vector<Vec3> checkpoints = {}) {
  RaceRecord race;
  race.start_t = start;
  for (int i = 0; i < 6; ++i) {
    RacerSample car;
    car.t = start;
    car.driver = static_cast<std::uint64_t>(i + 1);
    car.at = {100.0 - 8.0 * i, i % 2 == 0 ? 0.0 : 4.0, 5.0};
    car.heading_x = 1.0;
    car.model = static_cast<std::uint32_t>(10 + i % 3);
    race.grid.push_back(car);
  }
  double t = start + 1.0;
  for (const Vec3& at : checkpoints) {
    race.markers.push_back({t, RaceMarkerKind::kCheckpoint, at});
    t += 10.0;
  }
  return race;
}

void StartingOver() {
  const std::vector<Vec3> course = {{300, 0, 5}, {600, 200, 5}, {300, 400, 5}};
  const RaceRecord first = Race(100.0, course);
  CHECK(StartedOver(StartOf(first), Race(200.0)));
  // Other cars in the same places, as long as their kinds were there.
  RaceRecord next = Race(200.0);
  std::swap(next.grid[0].model, next.grid[1].model);
  next.grid[2].model = 0;
  next.grid[3].at.x += 1.0;
  CHECK(StartedOver(StartOf(first), next));
  next.grid[4].model = 99;
  CHECK(!StartedOver(StartOf(first), next));
  next = Race(200.0);
  next.grid[5].at.x += 4.0;  // Between two places.
  CHECK(!StartedOver(StartOf(first), next));
  next = Race(200.0);
  for (RacerSample& car : next.grid) car.heading_x = -1.0;  // The other way round.
  CHECK(!StartedOver(StartOf(first), next));
  next = Race(200.0);
  next.grid.resize(2);
  CHECK(!StartedOver(StartOf(first), next));
  CHECK(!StartedOver(RaceStart{}, Race(200.0)));
  RaceRecord finished = first;
  finished.markers.push_back({150.0, RaceMarkerKind::kFinish, {0, 0, 5}});
  CHECK(!StartedOver(StartOf(finished), Race(200.0)));

  // Another course from the same start.
  CHECK(!LeftTheCourseOf(StartOf(first), Race(200.0)));
  CHECK(!LeftTheCourseOf(StartOf(first), Race(200.0, course)));
  CHECK(LeftTheCourseOf(StartOf(first), Race(200.0, {{300, 0, 5}, {900, 0, 5}})));
  // Further than the race before got: nothing to compare with.
  CHECK(!LeftTheCourseOf(StartOf(Race(100.0, {{300, 0, 5}})),
                         Race(200.0, course)));
  RaceRecord left_over = Race(200.0);
  left_over.markers.push_back({195.0, RaceMarkerKind::kCheckpoint, {999, 9, 5}});
  CHECK(!LeftTheCourseOf(StartOf(first), left_over));

  const auto file = Temporary("race_setup_over.json");
  RaceSetupDesk desk;
  (void)desk.Load(file);
  CHECK(desk.Save({0, 0, RoadChoice::kWet}));
  const auto begin = [&](const RaceRecord& race) {
    desk.Switch(false);
    desk.Switch(true);
    desk.Poll(true, &race, race.start_t);
    CHECK(desk.RoadWanted().has_value());
  };
  begin(first);
  // Over and over again, with a menu in between.
  desk.Poll(false, &first, 120.0);
  RaceRecord second = Race(200.0);
  desk.Poll(true, &second, 200.0);
  CHECK(desk.phase() == SetupPhase::kRacing && desk.RoadWanted().has_value());
  second = Race(200.0, course);
  desk.Poll(true, &second, 230.0);
  RaceRecord third = Race(300.0, {{300, 0, 5}});
  desk.Poll(true, &third, 302.0);
  CHECK(desk.RoadWanted().has_value());
  // This time it is finished, and then run once more.
  third.markers.push_back({400.0, RaceMarkerKind::kFinish, {0, 0, 5}});
  desk.Poll(true, &third, 400.0);
  CHECK(desk.RoadWanted().has_value());
  const RaceRecord fourth = Race(450.0);
  desk.Poll(true, &fourth, 450.0);
  CHECK(desk.phase() == SetupPhase::kOff && !desk.RoadWanted());

  begin(first);
  RaceRecord other = Race(500.0);
  desk.Poll(true, &other, 500.0);
  CHECK(desk.RoadWanted().has_value());  // It looks the same so far.
  other = Race(500.0, {{300, 0, 5}, {900, 0, 5}});
  desk.Poll(true, &other, 512.0);
  CHECK(desk.phase() == SetupPhase::kOff && !desk.RoadWanted());

  // The same from what the game shows: a field that is put back to its start.
  begin(first);
  RaceSession session;
  const auto drive = [&](double from, double seconds) {
    for (double t = from; t < from + seconds; t += 0.1) {
      for (RacerSample car : Race(0.0).grid) {
        car.t = t;
        car.at.x += 20.0 * (t - from);
        session.AddRacer(car);
      }
      (void)session.Poll(t);
      desk.Poll(true, session.active() ? &session.record() : nullptr, t);
    }
  };
  desk.Switch(false);
  desk.Switch(true);
  drive(1000.0, 40.0);
  CHECK(session.active() && desk.RoadWanted().has_value());
  const double began = session.record().start_t;
  drive(1060.0, 20.0);
  CHECK(session.record().start_t > began);
  CHECK(desk.RoadWanted().has_value());
  session.AddMarker({1080.0, RaceMarkerKind::kFinish, {0, 0, 5}});
  desk.Poll(true, &session.record(), 1080.0);
  drive(1100.0, 20.0);
  CHECK(desk.phase() == SetupPhase::kOff);
  std::filesystem::remove(file);
}

void Borrowed() {
  float game = -0.01f;
  BorrowedValue road;
  const auto step = [&](std::optional<float> wanted) {
    const auto write = road.Next(game, wanted);
    if (!write) return false;
    const bool written = game == write->from;
    if (written) game = write->to;
    road.Done(*write, written);
    return written;
  };
  CHECK(!step(std::nullopt) && game == -0.01f);
  CHECK(step(1.0f) && game == 1.0f && road.held());
  CHECK(!step(1.0f));
  CHECK(step(0.5f) && game == 0.5f);
  CHECK(step(std::nullopt) && game == -0.01f && !road.held());
  CHECK(!step(std::nullopt));
  // Exactly what was there comes back, whatever "none" looks like.
  game = -1.0f;
  CHECK(step(0.5f) && step(std::nullopt) && game == -1.0f);
  // A script of the game has the road wet already.
  game = 0.3f;
  CHECK(!step(1.0f) && !step(std::nullopt) && game == 0.3f);
  // It takes the setting over in the middle: its number stays, for good.
  game = -0.01f;
  CHECK(step(1.0f));
  game = 0.0f;
  CHECK(!step(1.0f) && road.lost() && !road.held());
  game = -0.01f;
  CHECK(!step(1.0f) && game == -0.01f);
  CHECK(!step(std::nullopt) && !road.lost());
  CHECK(step(1.0f));
  game = 0.2f;
  CHECK(!step(std::nullopt) && game == 0.2f);
  // Somebody writes between the look and the write.
  game = -0.01f;
  const auto write = road.Next(game, 1.0f);
  CHECK(write.has_value());
  road.Done(*write, false);
  CHECK(!road.held());
  game = std::numeric_limits<float>::quiet_NaN();
  CHECK(!road.Next(game, 1.0f));
}

class Counting final : public menu::Canvas {
 public:
  void Rect(float x, float, float w, float, std::uint32_t) override {
    inside = inside && x >= 0.0f && x + w <= menu::kPanelW + 0.01f;
  }
  void Text(const char* text, float, float y, float, std::uint32_t, int,
            bool) override {
    const std::string line(text);
    inside = inside && y >= 0.0f && y < height && line.size() < 100;
    all += line + "\n";
  }
  float height = 0.0f;
  bool inside = true;
  std::string all;
};

void Parts(const SetupParts& parts) {
  menu::SetupPage page;
  page.parts = parts;
  menu::OpenSetup(&page);
  CHECK(page.open && page.selected == (parts.laps   ? menu::kSetupLaps
                                       : parts.cars ? menu::kSetupCars
                                                    : menu::kSetupRoad));
  CHECK(menu::SetupPanelHeight(page) <= menu::kPanelMaxH);
  const int shown = 3 + (parts.laps ? 1 : 0) + (parts.cars ? 1 : 0);

  // Every row that is there can be reached and hit, and no other.
  int rows = 0;
  for (int row = 0; row < menu::kSetupRowCount; ++row) {
    const bool here = menu::SetupRowShown(page, row);
    rows += here ? 1 : 0;
    const int hit =
        menu::SetupRowAt(page, 100.0f, menu::SetupRowTop(page, row) + 5.0f);
    CHECK((hit == row) == here);
  }
  CHECK(rows == shown);
  const int first = page.selected;
  for (int i = 0; i < shown; ++i) {
    (void)menu::SetupPress(&page, menu::Action::kDown);
    CHECK(menu::SetupRowShown(page, page.selected));
  }
  CHECK(page.selected == first);
  (void)menu::SetupPress(&page, menu::Action::kUp);
  CHECK(page.selected == menu::kSetupBack);

  CHECK(!menu::SetupRowWorks(page, menu::kSetupUse));
  page.selected = menu::kSetupUse;
  CHECK(!menu::SetupPress(&page, menu::Action::kEnter).on);
  // In the file, but not in this version: nothing to switch on.
  page.setup = {10, 0, RoadChoice::kGame};
  CHECK(menu::SetupRowWorks(page, menu::kSetupUse) == parts.laps);
  page.setup = {0, 8, RoadChoice::kGame};
  CHECK(menu::SetupRowWorks(page, menu::kSetupUse) == parts.cars);
  page.setup = RaceSetup{};
  page.selected = menu::kSetupLaps;
  CHECK(menu::SetupPress(&page, menu::Action::kRight).setup.laps ==
        (parts.laps ? 5 : 0));
  page.selected = menu::kSetupCars;
  CHECK(menu::SetupPress(&page, menu::Action::kRight).setup.cars ==
        (parts.cars ? 4 : 0));
  page.selected = menu::kSetupRoad;
  CHECK(menu::SetupPress(&page, menu::Action::kLeft).setup == RaceSetup{});
  page.setup = menu::SetupPress(&page, menu::Action::kRight).setup;
  CHECK(page.setup.road == RoadChoice::kDamp);
  page.setup = menu::SetupPress(&page, menu::Action::kRight).setup;
  CHECK(menu::SetupPress(&page, menu::Action::kRight).setup.road ==
        RoadChoice::kWet);
  CHECK(menu::SetupPress(&page, menu::Action::kEnter).setup == RaceSetup{});
  page.selected = menu::kSetupUse;
  CHECK(menu::SetupPress(&page, menu::Action::kEnter).on);
  page.phase = SetupPhase::kWaiting;
  CHECK(!menu::SetupPress(&page, menu::Action::kEnter).on);
  const auto reset = menu::SetupPress(&page, menu::Action::kReset);
  CHECK(reset.setup == RaceSetup{} && !reset.on && !reset.close);
  // Moving about switches nothing.
  for (int i = 0; i < shown; ++i) {
    const auto wish = menu::SetupPress(&page, menu::Action::kDown);
    CHECK(wish.on && wish.setup == page.setup && !wish.close);
  }
  page.selected = menu::kSetupBack;
  CHECK(menu::SetupPress(&page, menu::Action::kEnter).close);
  CHECK(!menu::SetupPress(&page, menu::Action::kRight).close);
  CHECK(menu::SetupRowAt(page, 100.0f, 0.0f) == -1);
  CHECK(menu::SetupRowAt(page, 100.0f, menu::SetupPanelHeight(page)) == -1);
  CHECK(!menu::SetupClick(&page, 100.0f, 20.0f).close);

  for (const SetupPhase phase :
       {SetupPhase::kOff, SetupPhase::kWaiting, SetupPhase::kRacing}) {
    page.phase = phase;
    for (page.selected = 0; page.selected < menu::kSetupRowCount;
         ++page.selected) {
      Counting canvas;
      canvas.height = menu::SetupPanelHeight(page);
      menu::DrawSetup(page, phase == SetupPhase::kOff, "test", &canvas);
      CHECK(canvas.inside);
      CHECK((canvas.all.find("Length\n") != std::string::npos) == parts.laps);
      CHECK((canvas.all.find("Cars in the race\n") != std::string::npos) ==
            parts.cars);
    }
  }
}

void Page() {
  const SetupParts ours;
  CHECK(!ours.laps && !ours.cars && ours.road);
  // The row on the main page: last before the report, and it changes no setting.
  CHECK(menu::kRowSetup + 1 == menu::kRowReport);
  menu::Screen screen;
  const LiveMenuConfig defaults;
  screen.selected = menu::kRowReport;
  (void)menu::Apply(&screen, menu::Action::kUp, defaults);
  CHECK(screen.selected == menu::kRowSetup);
  (void)menu::Apply(&screen, menu::Action::kLeft, defaults);
  CHECK(!screen.setup.open);
  const auto same = menu::Apply(&screen, menu::Action::kEnter, defaults);
  CHECK(screen.setup.open && !screen.recording);
  CHECK(SerializeLiveMenuStorage(same) ==
        SerializeLiveMenuStorage(screen.state));
  screen.setup.open = false;
  (void)menu::Click(&screen, 100.0f,
                    menu::RowTop(screen, menu::kRowSetup) + 5.0f, false,
                    defaults);
  CHECK(screen.setup.open);
  screen.tweaks_open = true;
  CHECK(menu::PanelHeight(screen) <= menu::kPanelMaxH);

  for (const bool laps : {false, true}) {
    for (const bool cars : {false, true}) Parts({laps, cars, true});
  }
  screen.setup.open = false;
  Counting canvas;
  canvas.height = menu::PanelHeight(screen);
  menu::Draw(screen, "test", &canvas);
  CHECK(canvas.inside && canvas.all.find("Race setup\n") != std::string::npos);
}

}  // namespace

int main() {
  Bytecode();
  BigTables();
  Refusals();
  Rules();
  Storage();
  WhenItCounts();
  StartingOver();
  Borrowed();
  Page();
  std::printf("%d checks, %d failed\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
