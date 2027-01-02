#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

// Nitrous and KERS for the opponents: who may have it, when a driver would use it,
// and how the game's own numbers are read. Nothing here writes into the game, and
// so far nothing in the mod does either: what makes a car fire is not known yet
// (docs/NITROUS.md).
namespace race_ai::core {

// The menu's choice.
enum class OpponentNitrous : std::uint8_t {
  kOff = 0,
  // Opponents have what the player's own car has, and nothing if it has nothing.
  kLikeMine = 1,
};
// How live_controls.json spells it. A word this version does not know means off.
[[nodiscard]] const char* OpponentNitrousName(OpponentNitrous choice);
[[nodiscard]] OpponentNitrous OpponentNitrousFromName(std::string_view name);

// --- What the game keeps ---

// A car's part 0x12 holds these, from here on: level, capacity, and a byte that
// says it is firing.
inline constexpr std::uint32_t kNitrousComponent = 0x12;
inline constexpr std::size_t kNitrousOffset = 0xa4;
inline constexpr std::size_t kNitrousBytes = 12;

struct NitrousReading {
  double level = 0.0;
  double capacity = 0.0;
  bool active = false;
  [[nodiscard]] bool has() const { return capacity > 0.0; }
  // 0 to 1, and 0 without a tank.
  [[nodiscard]] double share() const {
    return capacity > 0.0 ? level / capacity : 0.0;
  }
};
// Nothing when the numbers cannot be what they are taken for.
[[nodiscard]] std::optional<NitrousReading> ReadNitrous(
    const std::uint8_t (&bytes)[kNitrousBytes]);

// Both upgrades go into the same slot of a car, so it has one or the other.
enum class NitrousKind : std::uint8_t { kNone, kNitrous, kKers, kUnknown };
inline constexpr std::uint32_t kBoostSlot = 0xCF237743u;    // joaat("BOOST")
inline constexpr std::uint32_t kNitrousItem = 0x587B20F4u;  // NITROUS_BOOST_BASIC
inline constexpr std::uint32_t kKersItem = 0x1B6F6504u;     // KERS_BOOST_BASIC
// What the item in that slot is; 0 is an empty slot.
[[nodiscard]] NitrousKind NitrousKindOf(std::uint32_t item);
[[nodiscard]] const char* NitrousKindName(NitrousKind kind);

// The game's function that finds a part of a car. Its code is public, one for
// every part, and only the addresses in it and the part's number differ.
inline constexpr std::size_t kPartAccessorBytes = 0x48;
struct PartTables {
  std::uint64_t columns_rva = 0;
  std::uint64_t table_rva = 0;
  std::uint64_t stores_rva = 0;
};
// Whether these bytes, found at `rva`, are that function for this part. Only for
// parts from 8 to 0x7f: the code for the others is shorter or longer.
[[nodiscard]] bool IsPartAccessor(const std::uint8_t (&bytes)[kPartAccessorBytes],
                                  std::uint64_t rva, std::uint32_t component,
                                  const PartTables& tables);

// --- Who may have it ---

struct NitrousCase {
  OpponentNitrous choice = OpponentNitrous::kOff;
  bool our_drivers = false;
  // Verstappen mode gives extra speed already, and measured for cars without.
  bool verstappen = false;
  bool slipstream_test = false;
  bool two_wheels = false;
  NitrousKind players = NitrousKind::kNone;
};
// What an opponent gets. Whenever something is not known, nothing.
[[nodiscard]] NitrousKind NitrousFor(const NitrousCase& situation);

// The slipstream's on/off test compares how hard cars pull. Nothing else may
// change that meanwhile, and the nitrous recording wants cars as they are.
[[nodiscard]] bool SlipstreamTestMayRun(bool asked, bool nitrous_recording,
                                        bool opponents_have_nitrous);

// --- When a driver uses it ---
// All numbers below are guesses until a recording says how hard nitrous pulls and
// how long it lasts.

struct NitrousRules {
  double extra_mps2 = 3.0;       // How much harder it pulls.
  double slowest_mps = 20.0;     // Below that the tyres have no grip to spare.
  double full_throttle = 0.95;
  double most_sideways = 0.30;   // Share of the grip a car may use for turning.
  double most_slide_rad = 0.035;
  double least_wet_grip = 0.98;  // So never on a wet road.
  double least_gap_sec = 1.2;    // To the car ahead in the same lane.
  double start_wait_sec = 12.0;
  double room_to_start_sec = 2.5;
  double room_to_go_on_sec = 0.7;
  double level_to_start = 0.5;
  double level_to_go_on = 0.02;
  double rest_sec = 2.0;
};

// What a driver sees. The defaults keep him from using it.
struct NitrousView {
  double now_sec = 0.0;
  double since_start_sec = 0.0;
  double speed_mps = 0.0;
  double throttle = 0.0;
  double brake = 1.0;
  bool corner = true;
  double sideways = 1.0;  // Share of the grip, 0 to 1.
  double slide_rad = 0.0;
  double wet_grip = 0.0;
  double gap_ahead_m = 0.0;
  // His plan slows him for somebody or something.
  bool held_up = true;
  // He waits for the player (fun mode).
  bool holding_back = true;
  // He is getting over a slide or a mistake.
  bool recovering = true;
  double room_sec = 0.0;  // NitrousRoomSec
  double level = 0.0;     // 0 to 1
};

// Why not, or that he does.
enum class NitrousSay : std::uint8_t {
  kFire, kNumbers, kWaits, kStart, kTrouble, kWet, kPedals, kSlow, kCorner,
  kTraffic, kRoom, kEmpty, kRest,
};
[[nodiscard]] const char* NitrousSayName(NitrousSay say);

class NitrousDriver {
 public:
  NitrousDriver() = default;
  explicit NitrousDriver(const NitrousRules& rules) : rules_(rules) {}
  // Call it again and again, as time goes by.
  NitrousSay Step(const NitrousView& view);
  [[nodiscard]] bool firing() const { return firing_; }

 private:
  [[nodiscard]] NitrousSay Ask(const NitrousView& view) const;

  NitrousRules rules_;
  bool firing_ = false;
  bool fired_ = false;
  double ended_sec_ = 0.0;
};

// For how long a car can fire from here until it is as fast as its plan allows, and
// has to brake. `plan` is the plan's speed every `step_m` from where the car is.
// Ends where the plan does.
[[nodiscard]] double NitrousRoomSec(const double* plan, std::size_t count,
                                    double step_m, double speed_mps,
                                    double acceleration_mps2);

// How far it is to the next car ahead in the same lane, from middle to middle.
struct NitrousCar {
  double x = 0.0;
  double y = 0.0;
  double heading_x = 1.0;
  double heading_y = 0.0;
};
inline constexpr double kNoCarAheadM = 1.0e6;
[[nodiscard]] double GapAheadM(const NitrousCar* cars, std::size_t count,
                               std::size_t own);

// A tank like the game's, for tests and for working out when a driver would fire
// while his car has none. The times are guesses; about 30 s to refill is what
// players' guides say. KERS is said to refill off the throttle.
struct NitrousTankSpec {
  double burn_sec = 5.0;
  double refill_sec = 30.0;
  double wait_sec = 1.0;  // After firing, before it refills.
  bool refills_off_throttle_only = false;
};
[[nodiscard]] NitrousTankSpec NitrousTankFor(NitrousKind kind);

class NitrousTank {
 public:
  NitrousTank() = default;
  explicit NitrousTank(const NitrousTankSpec& spec) : spec_(spec) {}
  // Returns the level afterwards, 0 to 1.
  double Step(double dt_sec, bool firing, double throttle);
  [[nodiscard]] double level() const { return level_; }

 private:
  NitrousTankSpec spec_;
  double level_ = 1.0;
  double idle_sec_ = 0.0;
};

// Which times of a car may teach the mod its usual pace and grip. Extra speed from
// firing stays for a while, so a lap that began soon after is not clean either.
class NitrousMemory {
 public:
  static constexpr double kFadesSec = 10.0;
  void See(double now_sec, bool firing);
  // Whether what the car did since then was its own.
  [[nodiscard]] bool CleanSince(double from_sec) const;

 private:
  bool fired_ = false;
  double last_sec_ = 0.0;
};

}  // namespace race_ai::core
