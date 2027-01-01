#pragma once

#include <cstddef>
#include <vector>

namespace race_ai::core {

// First-pass road-car wake estimates. These are fractions of the car's normal
// drag and downforce, not forces or an engine-power multiplier.
struct WakeConfig {
  double max_drag_reduction = 0.30;
  double max_downforce_loss = 0.35;
  double wake_length_m = 45.0;
  double drag_half_width_m = 1.8;
  double downforce_half_width_m = 2.1;
  double width_growth = 0.025;
  double minimum_speed_mps = 15.0;
  double maximum_heading_difference = 0.9063;  // cos(25 degrees)
};

struct VehicleKinematics {
  double x_m = 0.0;
  double y_m = 0.0;
  // Unit direction of travel along the car's longitudinal axis.
  double forward_x = 1.0;
  double forward_y = 0.0;
  double speed_mps = 0.0;
};

// How much the follower should lose from the normal car. EvaluateWakes also
// reports which car made the strongest wake. Wakes are not stacked.
struct WakeEffect {
  double drag_reduction = 0.0;
  double downforce_loss = 0.0;
  std::size_t leader = static_cast<std::size_t>(-1);
};

// A wake only exists behind a moving car. It is strongest directly behind it,
// fades with gap and sideways offset, and does not apply to cars crossing it.
[[nodiscard]] WakeEffect WakeFrom(const VehicleKinematics& follower,
                                  const VehicleKinematics& leader,
                                  const WakeConfig& config = {});

// Evaluates every car with the same rules. This API does not identify the
// player; parity is a property of the caller's vehicle list.
[[nodiscard]] std::vector<WakeEffect> EvaluateWakes(
    const std::vector<VehicleKinematics>& cars,
    const WakeConfig& config = {});

}  // namespace race_ai::core
