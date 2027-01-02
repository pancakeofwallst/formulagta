#pragma once

#include "race_ai/core/rng.hpp"

#include <cstdint>

namespace race_ai::core {

enum class DrivingMistake : std::uint8_t {
  kNone = 0,
  kTooFastEntry,
  kTooSlowExitCompromise,
};

// With skill as pace, how much longer than the fastest driver's a lap takes, as
// a share: nothing at skill 1, each named level's own loss at its skill
// (kDifficultyLevels), this much at skill 0, and evenly in between.
inline constexpr double kMostLapLoss = 0.20;
[[nodiscard]] double LapLossForSkill(double skill);
// The skill at which a lap takes this much longer still, never below 0. Exactly
// the same skill for no loss. Nobody loses more than kMostLapLoss in all.
[[nodiscard]] double SkillWithLoss(double skill, double more_loss);
// Share of the easy speed plan that costs that much time. Simulated alone on five
// circuits with 20 pairs of car and course (2026-12-24): within about one percent
// of a lap of this on each circuit.
[[nodiscard]] double CautionForLapLoss(double loss);

// The settings screen's named levels. They differ in driving alone. Between them
// it says "Custom". Players' settings are saved as the skill, so to make a level
// slower or faster change its loss and never its skill. From the slowest to the
// fastest, and Hard loses nothing.
//
// Up to 1.1 the losses were 10, 5 and 2%. Two percent was too little to notice:
// calculated, it came to 1.8% on Street race, where a car runs flat out nine
// tenths of the way and has little to lose in corners. Medium now drives
// the plan that Easy had.
struct DifficultyLevel {
  const char* name;
  double skill;
  double lap_loss;
};
inline constexpr DifficultyLevel kDifficultyLevels[] = {
    {"Very Easy", 0.50, 0.13},
    {"Easy", 0.75, 0.09},
    {"Medium", 0.90, 0.05},
    {"Hard", 1.00, 0.00}};
inline constexpr int kDifficultyLevelCount = 4;
// Max Verstappen mode is a switch of its own, and it cheats: the drivers do all
// they can, whatever level is chosen, and their cars get extra speed
// (SpeedHelpPercent). It is for drivers who already do all they can.
[[nodiscard]] bool ExtraSpeedCounts(double skill, bool extra_speed);
// Which of them this is, or -1.
[[nodiscard]] int DifficultyLevelFor(double skill);
// The number of the next one up or down, or -1 at either end.
[[nodiscard]] int NextDifficulty(double skill, int direction);
// How much more pull and top speed, in percent, a car gets in Verstappen mode.
// `course` is what this course's file says for its model, below 0 for nothing;
// `standard` is for those. Never less than none or more than kMostSpeedHelp.
inline constexpr double kMostSpeedHelp = 15.0;
[[nodiscard]] double SpeedHelpPercent(double course, double standard,
                                      double scale);
// How much of it a car gets right now, 0 to 1: all of it running straight, none
// while its tyres are busy cornering or it slides, where it would only spin the
// car. `cornering` is the share of the tyres' grip in use sideways.
[[nodiscard]] double SpeedHelpShare(double cornering, double slide_rad);

struct DriverPolicyConfig {
  bool enabled = false;
  double skill = 0.5;
  // Verstappen mode: our drivers' cars are quicker than they should be.
  bool extra_speed = false;
  // Fun mode: drivers ahead of the player wait for him (FunMode).
  bool fun_mode = false;
  double aggression = 0.5;
  // Demand drops below this straight-line envelope speed are treated as pace
  // changes (rolling starts, traffic lifts), not racing corners. Observed
  // rolling-start requests peaked near 24 m/s, while race braking approaches
  // were 50-100 m/s, so 28 m/s cleanly separates the two.
  double corner_min_entry_speed_mps = 28.0;
  double anticipation_sec = 0.45;
  double mistake_rate_max = 0.35;
  double mistake_severity = 1.0;
  double mistake_fast_share = 0.65;
  double mistake_fast_gain = 0.25;
  double mistake_slow_loss = 0.35;
  double aggression_risk = 0.03;
};

// Whether anybody waits for the player: not while the game drives his opponents,
// and not in Verstappen mode, where nobody holds back.
[[nodiscard]] bool FunModeCounts(const DriverPolicyConfig& config);

struct DriverPolicyDecision {
  double engine_request_mps = 0.0;
  double commanded_mps = 0.0;
  double anticipation_mps = 0.0;
  double aggression_bias_mps = 0.0;
  double mistake_bias_mps = 0.0;
  bool corner_active = false;
  bool entered_corner = false;
  DrivingMistake mistake = DrivingMistake::kNone;
};

// Longitudinal skill policy for the validated requested-speed hook. At skill=1
// it advances only falling speed requests, preserving straight-line demand.
// Lower skill reduces that anticipation and can inject a per-corner entry or
// exit mistake. Aggression is deliberately separate and changes corner-entry
// risk, allowing its behavioural effect to be measured independently.
class DriverPolicy {
 public:
  DriverPolicy(const DriverPolicyConfig& config, std::uint32_t driver_index,
               std::uint32_t race_seed = 0);

  DriverPolicyDecision Evaluate(double engine_request_mps, double dt_sec);
  // Updates live tuning without discarding corner history or the per-driver
  // RNG stream. Raising skill to 1.0 immediately cancels an active mistake.
  void UpdateConfig(const DriverPolicyConfig& config);
  void Reset();

  [[nodiscard]] DrivingMistake active_mistake() const { return active_mistake_; }
  [[nodiscard]] std::uint64_t corners_seen() const { return corners_seen_; }
  [[nodiscard]] std::uint64_t mistakes_started() const { return mistakes_started_; }

 private:
  void BeginCorner(double request, double dt_sec);

  DriverPolicyConfig config_;
  SeededRng rng_;
  std::uint32_t driver_index_ = 0;
  bool initialized_ = false;
  bool corner_active_ = false;
  double previous_request_ = 0.0;
  double straight_envelope_ = 0.0;
  double falling_slope_ = 0.0;
  double corner_elapsed_ = 0.0;
  DrivingMistake active_mistake_ = DrivingMistake::kNone;
  double active_mistake_magnitude_ = 0.0;
  std::uint64_t corners_seen_ = 0;
  std::uint64_t mistakes_started_ = 0;
};

}  // namespace race_ai::core
