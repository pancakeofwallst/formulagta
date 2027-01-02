#include "race_ai/core/driver_policy.hpp"

#include <algorithm>
#include <cmath>

namespace race_ai::core {
namespace {

double Clamp(double value, double low, double high) {
  return std::max(low, std::min(high, value));
}

}  // namespace

double LapLossForSkill(double skill) {
  if (!std::isfinite(skill)) return 0.0;
  double low_skill = 0.0;
  double low_loss = kMostLapLoss;
  for (const DifficultyLevel& level : kDifficultyLevels) {
    if (skill < level.skill) {
      const double share =
          (level.skill - std::max(0.0, skill)) / (level.skill - low_skill);
      return level.lap_loss + share * (low_loss - level.lap_loss);
    }
    low_skill = level.skill;
    low_loss = level.lap_loss;
  }
  return 0.0;
}

double SkillWithLoss(double skill, double more_loss) {
  if (!(more_loss > 0.0)) return skill;
  const double loss = LapLossForSkill(skill) + more_loss;
  double low_skill = 0.0;
  double low_loss = kMostLapLoss;
  for (const DifficultyLevel& level : kDifficultyLevels) {
    if (loss > level.lap_loss) {
      const double share =
          (loss - level.lap_loss) / (low_loss - level.lap_loss);
      return std::max(0.0, level.skill - share * (level.skill - low_skill));
    }
    low_skill = level.skill;
    low_loss = level.lap_loss;
  }
  return 1.0;
}

double CautionForLapLoss(double loss) {
  constexpr double kLoss[] = {0.0, 0.0184, 0.046, 0.086, 0.135, 0.191};
  constexpr double kCaution[] = {0.0, 0.2, 0.4, 0.6, 0.8, 1.0};
  if (!(loss > 0.0)) return 0.0;
  for (int index = 1; index < 6; ++index) {
    if (loss <= kLoss[index]) {
      const double share =
          (loss - kLoss[index - 1]) / (kLoss[index] - kLoss[index - 1]);
      return kCaution[index - 1] +
             share * (kCaution[index] - kCaution[index - 1]);
    }
  }
  return 1.0;
}

bool ExtraSpeedCounts(double skill, bool extra_speed) {
  return extra_speed && skill > 0.995;
}

bool FunModeCounts(const DriverPolicyConfig& config) {
  return config.enabled && config.fun_mode && !config.extra_speed;
}

int DifficultyLevelFor(double skill) {
  for (int index = 0; index < kDifficultyLevelCount; ++index) {
    if (std::abs(kDifficultyLevels[index].skill - skill) < 0.005) return index;
  }
  return -1;
}

int NextDifficulty(double skill, int direction) {
  if (direction > 0) {
    for (int index = 0; index < kDifficultyLevelCount; ++index) {
      if (kDifficultyLevels[index].skill > skill + 0.005) return index;
    }
  } else if (direction < 0) {
    for (int index = kDifficultyLevelCount - 1; index >= 0; --index) {
      if (kDifficultyLevels[index].skill < skill - 0.005) return index;
    }
  }
  return -1;
}

double SpeedHelpPercent(double course, double standard, double scale) {
  const double percent = (course >= 0.0 ? course : standard) * scale;
  return std::isfinite(percent) ? Clamp(percent, 0.0, kMostSpeedHelp) : 0.0;
}

double SpeedHelpShare(double cornering, double slide_rad) {
  if (!std::isfinite(cornering) || !std::isfinite(slide_rad)) return 0.0;
  const double turning = Clamp((std::abs(cornering) - 0.25) / 0.35, 0.0, 1.0);
  const double sliding = Clamp((std::abs(slide_rad) - 0.05) / 0.07, 0.0, 1.0);
  return (1.0 - turning) * (1.0 - sliding);
}

DriverPolicy::DriverPolicy(const DriverPolicyConfig& config,
                           std::uint32_t driver_index,
                           std::uint32_t race_seed)
    : config_(config),
      rng_(SeededRng::ForDriver(static_cast<double>(race_seed),
                                static_cast<double>(driver_index))),
      driver_index_(driver_index) {}

void DriverPolicy::Reset() {
  initialized_ = false;
  corner_active_ = false;
  previous_request_ = 0.0;
  straight_envelope_ = 0.0;
  falling_slope_ = 0.0;
  corner_elapsed_ = 0.0;
  active_mistake_ = DrivingMistake::kNone;
  active_mistake_magnitude_ = 0.0;
}

void DriverPolicy::UpdateConfig(const DriverPolicyConfig& config) {
  config_ = config;
  if (!config_.enabled || config_.skill >= 1.0) {
    active_mistake_ = DrivingMistake::kNone;
    active_mistake_magnitude_ = 0.0;
  }
}

void DriverPolicy::BeginCorner(double request, double dt_sec) {
  corner_active_ = true;
  corner_elapsed_ = 0.0;
  ++corners_seen_;
  active_mistake_ = DrivingMistake::kNone;
  active_mistake_magnitude_ = 0.0;
  if (!config_.enabled || config_.skill >= 1.0) return;

  const double probability = config_.mistake_rate_max * (1.0 - config_.skill);
  if (!rng_.Bool(probability)) return;
  ++mistakes_started_;
  if (rng_.Bool(config_.mistake_fast_share)) {
    active_mistake_ = DrivingMistake::kTooFastEntry;
    active_mistake_magnitude_ = request * config_.mistake_fast_gain *
                                config_.mistake_severity;
  } else {
    active_mistake_ = DrivingMistake::kTooSlowExitCompromise;
    active_mistake_magnitude_ = request * config_.mistake_slow_loss *
                                config_.mistake_severity;
  }
  (void)dt_sec;
}

DriverPolicyDecision DriverPolicy::Evaluate(double engine_request_mps,
                                            double dt_sec) {
  DriverPolicyDecision decision;
  decision.engine_request_mps = engine_request_mps;
  decision.commanded_mps = engine_request_mps;
  if (!std::isfinite(engine_request_mps) || engine_request_mps < 0.0 ||
      !std::isfinite(dt_sec) || dt_sec <= 0.0 || dt_sec > 0.5) {
    initialized_ = false;
    return decision;
  }
  if (!initialized_) {
    initialized_ = true;
    previous_request_ = engine_request_mps;
    straight_envelope_ = engine_request_mps;
    return decision;
  }

  const double raw_falling_slope =
      (previous_request_ - engine_request_mps) / dt_sec;
  falling_slope_ += 0.25 * (raw_falling_slope - falling_slope_);
  const double positive_slope = std::max(0.0, falling_slope_);
  straight_envelope_ = std::max(
      engine_request_mps, straight_envelope_ - 2.0 * dt_sec);

  // Rolling-start formation speeds reach roughly 24 m/s and repeatedly lift
  // after accelerating. Those lifts are not corner braking. Require the
  // approach envelope to clear a real-racing speed threshold before entering
  // corner/mistake logic so low-skill starts do not inject brake checks.
  const bool above_corner_speed =
      straight_envelope_ > 15.0 &&
      straight_envelope_ >= config_.corner_min_entry_speed_mps;
  const bool demand_drop = above_corner_speed &&
      engine_request_mps < straight_envelope_ * 0.86;
  if (!corner_active_ &&
      (demand_drop || (above_corner_speed && positive_slope > 5.0)) &&
      straight_envelope_ - engine_request_mps > 3.0) {
    BeginCorner(engine_request_mps, dt_sec);
    decision.entered_corner = true;
  }
  if (corner_active_) {
    corner_elapsed_ += dt_sec;
    const bool recovered = corner_elapsed_ > 0.6 && positive_slope < 1.0 &&
                           engine_request_mps > straight_envelope_ * 0.94;
    if (recovered) {
      corner_active_ = false;
      active_mistake_ = DrivingMistake::kNone;
      active_mistake_magnitude_ = 0.0;
    }
  }
  decision.corner_active = corner_active_;
  previous_request_ = engine_request_mps;

  if (!config_.enabled) {
    decision.mistake = active_mistake_;
    return decision;
  }

  const double skill = Clamp(config_.skill, 0.0, 1.0);
  const double aggression = Clamp(config_.aggression, 0.0, 1.0);
  const double lead_scale = 1.0 - 0.30 * (aggression - 0.5) * 2.0;
  // Braking anticipation belongs to a detected racing corner, not to every
  // high-speed throttle lift or rolling-start formation oscillation. At lower
  // speed `corner_active_` stays false, so the engine request passes through
  // untouched and cannot be turned into a brake check by this policy.
  const double anticipation_sec = corner_active_
      ? config_.anticipation_sec * skill * std::max(0.2, lead_scale)
      : 0.0;
  const double anticipated = std::max(
      0.0, engine_request_mps - anticipation_sec * positive_slope);
  decision.anticipation_mps = engine_request_mps - anticipated;
  double commanded = std::min(engine_request_mps, anticipated);

  if (corner_active_) {
    // Aggression removes or adds a small entry-speed margin. It is kept
    // separate from skill so its behavioural contribution can be measured.
    const double risk = (aggression - 0.5) * 2.0 * config_.aggression_risk;
    decision.aggression_bias_mps = engine_request_mps * risk;
    commanded += decision.aggression_bias_mps;
    if (active_mistake_ == DrivingMistake::kTooFastEntry) {
      decision.mistake_bias_mps = active_mistake_magnitude_;
    } else if (active_mistake_ == DrivingMistake::kTooSlowExitCompromise) {
      decision.mistake_bias_mps = -active_mistake_magnitude_;
    }
    commanded += decision.mistake_bias_mps;
  }
  decision.mistake = active_mistake_;
  decision.commanded_mps = Clamp(commanded, 0.0, 256.0);
  return decision;
}

}  // namespace race_ai::core
