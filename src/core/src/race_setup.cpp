#include "race_ai/core/race_setup.hpp"

#include "race_ai/core/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>

namespace race_ai::core {
namespace {

struct RoadName {
  RoadChoice road;
  const char* name;
};
constexpr RoadName kRoadNames[] = {{RoadChoice::kGame, "game"},
                                   {RoadChoice::kDamp, "damp"},
                                   {RoadChoice::kWet, "wet"}};

// A whole number that is zero or within these bounds.
bool ReadCount(const JsonValue& entry, std::string_view key, int lowest,
               int highest, int* out) {
  const JsonValue* const value = entry.Find(key);
  if (value == nullptr) return true;  // Left to the game.
  if (!value->IsNumber()) return false;
  const double number = value->AsNumber();
  if (number != 0.0 && !(number >= lowest && number <= highest)) return false;
  if (number != std::floor(number)) return false;
  *out = static_cast<int>(number);
  return true;
}

}  // namespace

bool operator==(const RaceSetup& a, const RaceSetup& b) {
  return a.laps == b.laps && a.cars == b.cars && a.road == b.road;
}

RaceSetup Possible(const RaceSetup& setup) {
  RaceSetup possible;
  if (kLapsReady) possible.laps = setup.laps;
  if (kCarsReady) possible.cars = setup.cars;
  if (kRoadReady) possible.road = setup.road;
  return possible;
}

bool ChangesAnything(const RaceSetup& setup) {
  return Possible(setup) != RaceSetup{};
}

std::optional<float> RoadWetnessFor(RoadChoice road) {
  switch (road) {
    case RoadChoice::kDamp:
      return 0.5f;
    case RoadChoice::kWet:
      return 1.0f;
    default:
      return std::nullopt;
  }
}

std::vector<CourseValue> LapChanges(const CourseTable& laps,
                                    const RaceSetup& setup) {
  std::vector<CourseValue> changes;
  if (setup.laps < 2 || setup.laps > kMostSetupLaps) return changes;
  for (const CourseValue& row : laps.rows) {
    if (row.value >= 2 && row.value < setup.laps) {
      changes.push_back({row.course, setup.laps});
    }
  }
  return changes;
}

std::vector<CourseValue> CarChanges(const CourseTable& cars,
                                    const RaceSetup& setup) {
  std::vector<CourseValue> changes;
  if (setup.cars < kFewestSetupCars || setup.cars > kMostSetupCars) {
    return changes;
  }
  for (const CourseValue& row : cars.rows) {
    if (row.value > setup.cars) changes.push_back({row.course, setup.cars});
  }
  return changes;
}

std::string SerializeRaceSetup(const RaceSetup& setup) {
  const char* road = kRoadNames[0].name;
  for (const RoadName& known : kRoadNames) {
    if (known.road == setup.road) road = known.name;
  }
  char text[128]{};
  std::snprintf(text, sizeof(text),
                "{\"race_setup\":{\"laps\":%d,\"cars\":%d,\"road\":\"%s\"}}\n",
                setup.laps, setup.cars, road);
  return text;
}

std::optional<RaceSetup> ParseRaceSetup(std::string_view text) {
  const JsonParseResult parsed = ParseJson(text);
  if (!parsed.ok || !parsed.value.IsObject()) return std::nullopt;
  const JsonValue* const entry = parsed.value.Find("race_setup");
  if (entry == nullptr || !entry->IsObject()) return std::nullopt;
  RaceSetup setup;
  if (!ReadCount(*entry, "laps", 2, kMostSetupLaps, &setup.laps) ||
      !ReadCount(*entry, "cars", kFewestSetupCars, kMostSetupCars,
                 &setup.cars)) {
    return std::nullopt;
  }
  if (const JsonValue* const road = entry->Find("road"); road != nullptr) {
    if (!road->IsString()) return std::nullopt;
    const auto known = std::find_if(
        std::begin(kRoadNames), std::end(kRoadNames),
        [&](const RoadName& name) { return road->AsString() == name.name; });
    if (known == std::end(kRoadNames)) return std::nullopt;
    setup.road = known->road;
  }
  return setup;
}

RaceSetupDesk::LoadResult RaceSetupDesk::Load(
    const std::filesystem::path& file) {
  const std::lock_guard<std::mutex> hold(lock_);
  file_ = file;
  setup_ = RaceSetup{};
  phase_ = SetupPhase::kOff;
  std::ifstream in(file, std::ios::binary);
  if (!in) return LoadResult::kMissing;
  // Ours is far shorter; anything longer does not parse.
  char text[4096];
  in.read(text, sizeof(text));
  const auto parsed = ParseRaceSetup(
      std::string_view(text, static_cast<std::size_t>(in.gcount())));
  if (!parsed) return LoadResult::kInvalid;
  setup_ = *parsed;
  return LoadResult::kOk;
}

RaceSetup RaceSetupDesk::setup() const {
  const std::lock_guard<std::mutex> hold(lock_);
  return setup_;
}

bool RaceSetupDesk::Save(const RaceSetup& setup) {
  const std::lock_guard<std::mutex> hold(lock_);
  if (file_.empty()) return false;
  std::filesystem::path temporary = file_;
  temporary += L".tmp";
  std::error_code error;
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out << SerializeRaceSetup(setup);
    out.close();
    if (!out) {
      std::filesystem::remove(temporary, error);
      return false;
    }
  }
  std::filesystem::rename(temporary, file_, error);
  if (error) {
    std::filesystem::remove(temporary, error);
    return false;
  }
  setup_ = setup;
  if (!ChangesAnything(setup_)) phase_ = SetupPhase::kOff;
  return true;
}

void RaceSetupDesk::Switch(bool on) {
  const std::lock_guard<std::mutex> hold(lock_);
  if (!on || !ChangesAnything(setup_)) {
    phase_ = SetupPhase::kOff;
  } else if (phase_ == SetupPhase::kOff) {
    phase_ = SetupPhase::kWaiting;
    race_ = latest_race_;
  }
}

SetupPhase RaceSetupDesk::phase() const {
  const std::lock_guard<std::mutex> hold(lock_);
  return phase_;
}

void RaceSetupDesk::Poll(bool racing, double race, double now) {
  const std::lock_guard<std::mutex> hold(lock_);
  racing_ = racing;
  latest_race_ = race;
  if (phase_ == SetupPhase::kWaiting && racing && race != kNoRace &&
      race != race_) {
    phase_ = SetupPhase::kRacing;
    race_ = race;
    last_racing_ = now;
  } else if (phase_ == SetupPhase::kRacing) {
    if (racing) last_racing_ = now;
    if (race != race_ || now - last_racing_ > kOverSec) {
      phase_ = SetupPhase::kOff;
    }
  }
}

std::optional<float> RaceSetupDesk::RoadWanted() const {
  const std::lock_guard<std::mutex> hold(lock_);
  if (phase_ != SetupPhase::kRacing || !racing_) return std::nullopt;
  return RoadWetnessFor(Possible(setup_).road);
}

std::optional<BorrowedValue::Write> BorrowedValue::Next(
    float now, std::optional<float> wanted) {
  if (held_ && now != ours_) {
    // Somebody else wrote there since. What was before no longer matters.
    held_ = false;
    lost_ = true;
  }
  if (!wanted) {
    lost_ = false;
    if (!held_) return std::nullopt;
    return Write{ours_, before_};
  }
  if (lost_ || !std::isfinite(now)) return std::nullopt;
  if (held_) {
    if (*wanted == ours_) return std::nullopt;
    return Write{ours_, *wanted};
  }
  if (now >= 0.0f) return std::nullopt;
  return Write{now, *wanted};
}

void BorrowedValue::Done(const Write& write, bool written) {
  if (!written) return;  // Looked at afresh the next time.
  if (!held_) {
    held_ = true;
    before_ = write.from;
    ours_ = write.to;
  } else if (write.to == before_) {
    held_ = false;
  } else {
    ours_ = write.to;
  }
}

}  // namespace race_ai::core
