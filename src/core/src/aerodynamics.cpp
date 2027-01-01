#include "race_ai/core/aerodynamics.hpp"

#include <algorithm>
#include <cmath>

namespace race_ai::core {
namespace {

constexpr std::size_t kNoLeader = static_cast<std::size_t>(-1);

double Clamp01(double value) {
  return std::max(0.0, std::min(1.0, value));
}

bool Normalised(double x, double y) {
  return std::isfinite(x) && std::isfinite(y) && std::hypot(x, y) > 0.5;
}

// Smooth lateral edge. The wake gets slightly wider farther downstream.
double LateralShare(double offset_m, double half_width_m, double gap_m,
                    double growth) {
  const double width = half_width_m + std::max(0.0, gap_m) * growth;
  if (!(width > 0.0)) return 0.0;
  const double edge = Clamp01(1.0 - std::abs(offset_m) / width);
  return edge * edge;
}

}  // namespace

WakeEffect WakeFrom(const VehicleKinematics& follower,
                    const VehicleKinematics& leader,
                    const WakeConfig& config) {
  WakeEffect effect;
  effect.leader = kNoLeader;
  if (!Normalised(follower.forward_x, follower.forward_y) ||
      !Normalised(leader.forward_x, leader.forward_y) ||
      !std::isfinite(follower.x_m) || !std::isfinite(follower.y_m) ||
      !std::isfinite(leader.x_m) || !std::isfinite(leader.y_m) ||
      !std::isfinite(follower.speed_mps) ||
      !std::isfinite(leader.speed_mps) ||
      follower.speed_mps < config.minimum_speed_mps ||
      leader.speed_mps < config.minimum_speed_mps ||
      !(config.wake_length_m > 0.0) ||
      !(config.drag_half_width_m > 0.0) ||
      !(config.downforce_half_width_m > 0.0)) {
    return effect;
  }

  const double follower_length =
      std::hypot(follower.forward_x, follower.forward_y);
  const double leader_length = std::hypot(leader.forward_x, leader.forward_y);
  const double fx = follower.forward_x / follower_length;
  const double fy = follower.forward_y / follower_length;
  const double lx = leader.forward_x / leader_length;
  const double ly = leader.forward_y / leader_length;
  if (fx * lx + fy * ly < config.maximum_heading_difference) return effect;

  const double dx = leader.x_m - follower.x_m;
  const double dy = leader.y_m - follower.y_m;
  const double gap_m = dx * fx + dy * fy;
  if (gap_m < 0.0 || gap_m >= config.wake_length_m) return effect;
  const double lateral_m = std::abs(dx * fy - dy * fx);
  const double longitudinal = std::pow(
      Clamp01(1.0 - gap_m / config.wake_length_m), 1.5);
  const double drag_lateral = LateralShare(
      lateral_m, config.drag_half_width_m, gap_m, config.width_growth);
  const double downforce_lateral = LateralShare(
      lateral_m, config.downforce_half_width_m, gap_m, config.width_growth);

  effect.drag_reduction =
      Clamp01(config.max_drag_reduction) * longitudinal * drag_lateral;
  // Dirty air reaches a little farther and wider than useful slipstream. It is
  // still zero at the wake boundary and is not a braking or power effect.
  effect.downforce_loss = Clamp01(config.max_downforce_loss) *
                          std::pow(longitudinal, 0.7) * downforce_lateral;
  return effect;
}

std::vector<WakeEffect> EvaluateWakes(const std::vector<VehicleKinematics>& cars,
                                      const WakeConfig& config) {
  std::vector<WakeEffect> result(cars.size());
  for (std::size_t follower = 0; follower < cars.size(); ++follower) {
    for (std::size_t leader = 0; leader < cars.size(); ++leader) {
      if (leader == follower) continue;
      WakeEffect candidate = WakeFrom(cars[follower], cars[leader], config);
      // Keep the strongest value of each component even if different cars
      // cause them. Report the car giving the strongest slipstream, or the
      // strongest dirty air when there is no slipstream at all.
      if (candidate.drag_reduction > result[follower].drag_reduction) {
        result[follower].drag_reduction = candidate.drag_reduction;
        result[follower].leader = leader;
      }
      if (candidate.downforce_loss > result[follower].downforce_loss) {
        result[follower].downforce_loss = candidate.downforce_loss;
        if (result[follower].leader == kNoLeader ||
            result[follower].drag_reduction == 0.0) {
          result[follower].leader = leader;
        }
      }
    }
  }
  for (WakeEffect& effect : result) {
    if (effect.drag_reduction == 0.0 && effect.downforce_loss == 0.0) {
      effect.leader = kNoLeader;
    }
  }
  return result;
}

}  // namespace race_ai::core
