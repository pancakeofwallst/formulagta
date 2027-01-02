#include "race_ai/core/aerodynamics.hpp"

#include <algorithm>
#include <cmath>

namespace race_ai::core {
namespace {

double Clamp01(double value) {
  return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : 0.0;
}

// 1 in the middle, 0 from the edge on, without a corner anywhere.
double LateralShare(double offset_m, double half_width_m) {
  constexpr double kPi = 3.14159265358979323846;
  const double share = std::abs(offset_m) / half_width_m;
  return share < 1.0 ? 0.5 * (1.0 + std::cos(kPi * share)) : 0.0;
}

}  // namespace

WakeEffect WakeFrom(double gap_m, double offset_m, double leader_speed_mps,
                    const WakeConfig& config) {
  WakeEffect effect;
  if (!std::isfinite(gap_m) || !std::isfinite(offset_m) ||
      !std::isfinite(leader_speed_mps) || !(config.wake_length_m > 0.0) ||
      !(config.drag_half_width_m > 0.0) ||
      !(config.downforce_half_width_m > 0.0) || !(gap_m > 0.0) ||
      gap_m >= config.wake_length_m) {
    return effect;
  }
  const double from = std::max(0.1, config.minimum_speed_mps);
  const double moving = Clamp01((leader_speed_mps - from) / from);
  const double left = 1.0 - gap_m / config.wake_length_m;
  const double wider = gap_m * std::max(0.0, config.width_growth);
  effect.drag_reduction = Clamp01(config.max_drag_reduction) * moving *
                          std::pow(left, 1.5) *
                          LateralShare(offset_m, config.drag_half_width_m + wider);
  effect.downforce_loss =
      Clamp01(config.max_downforce_loss) * moving * std::pow(left, 1.05) *
      LateralShare(offset_m, config.downforce_half_width_m + wider);
  return effect;
}

std::vector<WakeEffect> EvaluateWakes(const std::vector<WakeCar>& cars,
                                      double lap_m, const WakeConfig& config) {
  std::vector<WakeEffect> result(cars.size());
  for (std::size_t own = 0; own < cars.size(); ++own) {
    WakeEffect& most = result[own];
    double strongest = 0.0;
    for (std::size_t other = 0; other < cars.size(); ++other) {
      if (other == own) continue;
      double gap = cars[other].s_m - cars[own].s_m;
      if (lap_m > 0.0) gap -= lap_m * std::floor(gap / lap_m);
      const WakeEffect one = WakeFrom(
          gap, cars[other].offset_m - cars[own].offset_m,
          cars[other].speed_mps, config);
      most.drag_reduction = std::max(most.drag_reduction, one.drag_reduction);
      most.downforce_loss = std::max(most.downforce_loss, one.downforce_loss);
      const double strength = one.drag_reduction + one.downforce_loss;
      if (strength > strongest) {
        strongest = strength;
        most.leader = other;
      }
    }
  }
  return result;
}

double TowMps2(double drag_per_m, double speed_mps, double drag_reduction) {
  const double tow =
      drag_per_m * speed_mps * speed_mps * Clamp01(drag_reduction);
  return std::isfinite(tow) ? std::max(0.0, tow) : 0.0;
}

double GripShare(double downforce_g, double downforce_loss) {
  if (!std::isfinite(downforce_g) || downforce_g <= 0.0) return 1.0;
  return 1.0 - Clamp01(downforce_loss) * downforce_g / (1.0 + downforce_g);
}

}  // namespace race_ai::core
