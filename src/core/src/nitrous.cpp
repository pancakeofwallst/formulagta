#include "race_ai/core/nitrous.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace race_ai::core {

const char* OpponentNitrousName(OpponentNitrous choice) {
  return choice == OpponentNitrous::kLikeMine ? "likeMine" : "off";
}

OpponentNitrous OpponentNitrousFromName(std::string_view name) {
  return name == "likeMine" ? OpponentNitrous::kLikeMine : OpponentNitrous::kOff;
}

std::optional<NitrousReading> ReadNitrous(
    const std::uint8_t (&bytes)[kNitrousBytes]) {
  // The public tools that set it use 100. Far more than that is no tank.
  constexpr float kMostCapacity = 10000.0f;
  float level = 0.0f;
  float capacity = 0.0f;
  std::memcpy(&level, bytes, sizeof(level));
  std::memcpy(&capacity, bytes + 4, sizeof(capacity));
  if (!std::isfinite(level) || !std::isfinite(capacity) || capacity < 0.0f ||
      capacity > kMostCapacity || level < 0.0f ||
      level > capacity * 1.0001f || bytes[8] > 1) {
    return std::nullopt;
  }
  return NitrousReading{level, capacity, bytes[8] != 0};
}

NitrousKind NitrousKindOf(std::uint32_t item) {
  if (item == 0) return NitrousKind::kNone;
  if (item == kNitrousItem) return NitrousKind::kNitrous;
  return item == kKersItem ? NitrousKind::kKers : NitrousKind::kUnknown;
}

const char* NitrousKindName(NitrousKind kind) {
  switch (kind) {
    case NitrousKind::kNone: return "none";
    case NitrousKind::kNitrous: return "nitrous";
    case NitrousKind::kKers: return "kers";
    case NitrousKind::kUnknown: break;
  }
  return "unknown";
}

bool IsPartAccessor(const std::uint8_t (&bytes)[kPartAccessorBytes],
                    std::uint64_t rva, std::uint32_t component,
                    const PartTables& tables) {
  if (component < 8 || component > 0x7f) return false;
  // mov eax,ecx; and eax,3E0000h; cmp eax,40000h; jne; and ecx,1FFFFh;
  // imul ecx,[columns]; mov rax,[table]; add ecx,part; movzx eax,word [rax+rcx*2];
  // cmp rax,FFFFh; je; mov rcx,[stores]; imul rax,[rcx+part*16+8];
  // add rax,[rcx+part*16]; ret
  std::uint8_t code[kPartAccessorBytes] = {
      0x89, 0xc8, 0x25, 0x00, 0x00, 0x3e, 0x00, 0x3d, 0x00, 0x00, 0x04, 0x00,
      0x75, 0x00, 0x81, 0xe1, 0xff, 0xff, 0x01, 0x00, 0x0f, 0xaf, 0x0d, 0x00,
      0x00, 0x00, 0x00, 0x48, 0x8b, 0x05, 0x00, 0x00, 0x00, 0x00, 0x83, 0xc1,
      0x00, 0x0f, 0xb7, 0x04, 0x48, 0x48, 0x3d, 0xff, 0xff, 0x00, 0x00, 0x74,
      0x00, 0x48, 0x8b, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x48, 0x0f, 0xaf, 0x81,
      0x00, 0x00, 0x00, 0x00, 0x48, 0x03, 0x81, 0x00, 0x00, 0x00, 0x00, 0xc3};
  const auto put = [&code](std::size_t at, std::uint32_t value) {
    std::memcpy(code + at, &value, sizeof(value));
  };
  // Counted from the end of the instruction, as the processor does.
  const auto away = [rva](std::uint64_t to, std::size_t end) {
    return static_cast<std::uint32_t>(to - (rva + end));
  };
  put(0x17, away(tables.columns_rva, 0x1b));
  put(0x1e, away(tables.table_rva, 0x22));
  put(0x34, away(tables.stores_rva, 0x38));
  code[0x24] = static_cast<std::uint8_t>(component);
  put(0x3c, component * 16u + 8u);
  put(0x43, component * 16u);
  // Both jumps go past the end, where it answers "none". How far is not public.
  code[0x0d] = bytes[0x0d];
  code[0x30] = bytes[0x30];
  return bytes[0x0d] >= kPartAccessorBytes - 0x0e &&
         bytes[0x30] >= kPartAccessorBytes - 0x31 && bytes[0x0d] < 0x80 &&
         bytes[0x30] < 0x80 && std::memcmp(bytes, code, sizeof(code)) == 0;
}

NitrousKind NitrousFor(const NitrousCase& situation) {
  if (situation.choice != OpponentNitrous::kLikeMine || !situation.our_drivers ||
      situation.verstappen || situation.slipstream_test || situation.two_wheels ||
      situation.players == NitrousKind::kUnknown) {
    return NitrousKind::kNone;
  }
  return situation.players;
}

bool SlipstreamTestMayRun(bool asked, bool nitrous_recording,
                          bool opponents_have_nitrous) {
  return asked && !nitrous_recording && !opponents_have_nitrous;
}

const char* NitrousSayName(NitrousSay say) {
  static constexpr const char* kNames[] = {
      "fire", "numbers", "waits", "start", "trouble", "wet", "pedals", "slow",
      "corner", "traffic", "room", "empty", "rest"};
  const auto at = static_cast<std::size_t>(say);
  return at < std::size(kNames) ? kNames[at] : "numbers";
}

NitrousSay NitrousDriver::Ask(const NitrousView& view) const {
  for (const double number :
       {view.now_sec, view.since_start_sec, view.speed_mps, view.throttle,
        view.brake, view.sideways, view.slide_rad, view.wet_grip,
        view.gap_ahead_m, view.room_sec, view.level}) {
    if (!std::isfinite(number)) return NitrousSay::kNumbers;
  }
  if (view.holding_back) return NitrousSay::kWaits;
  if (view.since_start_sec < rules_.start_wait_sec) return NitrousSay::kStart;
  if (view.recovering || std::abs(view.slide_rad) > rules_.most_slide_rad) {
    return NitrousSay::kTrouble;
  }
  if (view.wet_grip < rules_.least_wet_grip) return NitrousSay::kWet;
  if (view.brake > 0.0 || view.throttle < rules_.full_throttle) {
    return NitrousSay::kPedals;
  }
  if (view.speed_mps < rules_.slowest_mps) return NitrousSay::kSlow;
  if (view.corner || view.sideways > rules_.most_sideways) {
    return NitrousSay::kCorner;
  }
  if (view.held_up ||
      view.gap_ahead_m < view.speed_mps * rules_.least_gap_sec) {
    return NitrousSay::kTraffic;
  }
  if (view.room_sec <
      (firing_ ? rules_.room_to_go_on_sec : rules_.room_to_start_sec)) {
    return NitrousSay::kRoom;
  }
  if (view.level < (firing_ ? rules_.level_to_go_on : rules_.level_to_start)) {
    return NitrousSay::kEmpty;
  }
  // Time that runs backwards is a new race.
  if (!firing_ && fired_ && view.now_sec >= ended_sec_ &&
      view.now_sec < ended_sec_ + rules_.rest_sec) {
    return NitrousSay::kRest;
  }
  return NitrousSay::kFire;
}

NitrousSay NitrousDriver::Step(const NitrousView& view) {
  const NitrousSay say = Ask(view);
  const bool fires = say == NitrousSay::kFire;
  if (firing_ && !fires) {
    fired_ = std::isfinite(view.now_sec);
    ended_sec_ = view.now_sec;
  }
  firing_ = fires;
  return say;
}

double NitrousRoomSec(const double* plan, std::size_t count, double step_m,
                      double speed_mps, double acceleration_mps2) {
  if (plan == nullptr || !(step_m > 0.0) || !(speed_mps > 1.0) ||
      !(acceleration_mps2 >= 0.0) || !std::isfinite(speed_mps) ||
      !std::isfinite(acceleration_mps2)) {
    return 0.0;
  }
  double seconds = 0.0;
  double before = 0.0;  // At the last place where the plan still was faster.
  double speed = speed_mps;
  for (std::size_t at = 0; at < count; ++at) {
    if (!(plan[at] > speed)) return before;
    if (at + 1 == count) break;
    before = seconds;
    const double next =
        std::sqrt(speed * speed + 2.0 * acceleration_mps2 * step_m);
    seconds += 2.0 * step_m / (speed + next);
    speed = next;
  }
  return seconds;
}

double GapAheadM(const NitrousCar* cars, std::size_t count, std::size_t own) {
  constexpr double kSameLaneM = 2.5;
  if (cars == nullptr || own >= count) return 0.0;
  double gap = kNoCarAheadM;
  const NitrousCar& car = cars[own];
  for (std::size_t other = 0; other < count; ++other) {
    if (other == own) continue;
    const double dx = cars[other].x - car.x;
    const double dy = cars[other].y - car.y;
    const double ahead = dx * car.heading_x + dy * car.heading_y;
    const double aside = dx * car.heading_y - dy * car.heading_x;
    // Whoever comes the other way is in the way just as well.
    if (ahead > 0.0 && std::abs(aside) < kSameLaneM) gap = std::min(gap, ahead);
  }
  return gap;
}

NitrousTankSpec NitrousTankFor(NitrousKind kind) {
  NitrousTankSpec spec;
  if (kind == NitrousKind::kKers) {
    spec.burn_sec = 2.5;
    spec.refill_sec = 10.0;
    spec.refills_off_throttle_only = true;
  }
  return spec;
}

double NitrousTank::Step(double dt_sec, bool firing, double throttle) {
  if (!(dt_sec > 0.0) || !std::isfinite(dt_sec)) return level_;
  if (firing) {
    idle_sec_ = 0.0;
    level_ -= dt_sec / std::max(0.1, spec_.burn_sec);
  } else {
    const double before = idle_sec_;
    idle_sec_ += dt_sec;
    const double refills =
        std::min(dt_sec, idle_sec_ - std::max(before, spec_.wait_sec));
    if (refills > 0.0 && (!spec_.refills_off_throttle_only || throttle < 0.05)) {
      level_ += refills / std::max(0.1, spec_.refill_sec);
    }
  }
  level_ = std::clamp(level_, 0.0, 1.0);
  return level_;
}

void NitrousMemory::See(double now_sec, bool firing) {
  if (!firing || !std::isfinite(now_sec)) return;
  last_sec_ = fired_ ? std::max(last_sec_, now_sec) : now_sec;
  fired_ = true;
}

bool NitrousMemory::CleanSince(double from_sec) const {
  return !fired_ || from_sec > last_sec_ + kFadesSec;
}

}  // namespace race_ai::core
