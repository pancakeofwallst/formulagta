#pragma once

#include <cstddef>
#include <vector>

namespace race_ai::core {

// What following another car does to a car's drag and downforce, as a model. It
// changes nothing in the game: no way is known yet to take drag or grip from the
// player's car, and a wake only the opponents feel would be unfair. See
// docs/SLIPSTREAM.md, which also says where the figures come from.

// Shares of the car's normal drag and downforce.
struct WakeConfig {
  // Trailing vehicles lose 31% of their drag half a length behind, 24% at one
  // length, 16% at two and 13% at three (wind tunnel, minivan shapes: Zabat and
  // others, 1995, figure 9). This curve stays within 0.08 of those.
  double max_drag_reduction = 0.30;
  // At 10 m from nose to nose this curve loses 27%, at 20 m 19%. Formula One cars:
  // 45% and 35% in 2019, 15% and 5% in 2022. No figures were found for road cars.
  double max_downforce_loss = 0.35;
  double wake_length_m = 45.0;
  // Where the effect ends to the side, right behind the other car. It is half as
  // strong half way there. Downforce comes back sooner than drag does when a car
  // moves out of the wake (Newbon and others, 2017).
  double drag_half_width_m = 1.8;
  double downforce_half_width_m = 1.2;
  double width_growth = 0.025;
  // A slower car ahead leaves no wake worth the name; in full from twice this.
  double minimum_speed_mps = 8.0;
};

// Where a car is on the road, and not in the world: the air a car has stirred up
// stays where the car was, so in a bend the wake lies along the road.
struct WakeCar {
  double s_m = 0.0;       // Along the road, to the middle of the car.
  double offset_m = 0.0;  // Across it.
  double speed_mps = 0.0;
};

// What the follower loses. Wakes of several cars do not add up.
struct WakeEffect {
  static constexpr std::size_t kNobody = static_cast<std::size_t>(-1);
  double drag_reduction = 0.0;
  double downforce_loss = 0.0;
  // Who causes most of it.
  std::size_t leader = kNobody;
};

// `gap_m` is from middle to middle along the road and positive when the other car
// is ahead.
[[nodiscard]] WakeEffect WakeFrom(double gap_m, double offset_m,
                                  double leader_speed_mps,
                                  const WakeConfig& config = {});

// The same rules for everybody: it is not told who the player is. `lap_m` is the
// length of a closed course, 0 for an open one.
[[nodiscard]] std::vector<WakeEffect> EvaluateWakes(
    const std::vector<WakeCar>& cars, double lap_m = 0.0,
    const WakeConfig& config = {});

// How much harder the car accelerates, in m/s2, when drag slows it by
// drag_per_m * speed^2.
[[nodiscard]] double TowMps2(double drag_per_m, double speed_mps,
                             double drag_reduction);
// The share of its grip that is left when downforce presses the car down with
// `downforce_g` times its weight. Without downforce there is nothing to lose.
[[nodiscard]] double GripShare(double downforce_g, double downforce_loss);

}  // namespace race_ai::core
