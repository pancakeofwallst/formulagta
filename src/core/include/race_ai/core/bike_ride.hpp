#pragma once

#include "race_ai/core/road_objects.hpp"

#include <cstddef>
#include <cstdint>

namespace race_ai::core {

// Motorcycles. The game steers, balances and works the pedals, and this only says
// how fast it may ask its rider to go. Nothing else here was made for two wheels:
// steering gains, slide and crest handling, braking and grip are all measured on
// cars. A car that overdoes it spins and drives on; a rider falls off and is out.
//
// So a plan can only slow a rider down. What he does at his best is the game's own
// riding, learned from it (UsualPace), and not a figure for a bike's grip.

struct BikeRideConfig {
  // How far a rider is held to the speed at which he can still slow down for
  // something standing in his way, 0 to 1. The game does not tell its riders
  // about a bike that lost its rider, and RoadManners only knows who is driving.
  double wreck_caution = 1.0;
  // The braking counted on for that. Not measured on a ridden bike. The game's
  // data has its superbikes stop from 60 mph in 17.5 to 19.1 m, which is 19 to 21
  // m/s2 (rage.tools, 1.0.2.1); less than half of that is a guess at what a rider
  // can do without a stoppie or a fall.
  double brake_mps2 = 8.0;
  // Room between him and what he passes below which it is in his way. A guess.
  double side_room_m = 1.0;
};

// The game's motorcycles among the models in car_catalog.json, scooters
// included. By the game's own vehicle data, as rage.tools publishes it for
// version 1.0.2.1 (vehicle type "bike").
[[nodiscard]] bool IsMotorcycleModel(std::uint32_t model) noexcept;
// Two wheels; or, where the wheels cannot be read (0), a model known to have two.
[[nodiscard]] bool IsMotorcycle(std::uint32_t wheels,
                                std::uint32_t model) noexcept;

struct BikeView {
  double s = 0.0;
  double speed_mps = 0.0;
  // From the road's centreline, positive to the left, and how fast that grows.
  double offset_m = 0.0;
  double lateral_mps = 0.0;
  // What distances along the course wrap by (WrapLengthM).
  double wrap_m = 1.0e9;
  // Below one on a wet road. The cars' figure.
  double grip = 1.0;
};

// What the game may ask of one rider.
struct BikePlan {
  bool active = false;
  // Share of the speed riders usually do at a place: difficulty and Fun mode.
  double share = 1.0;
  // The most for what stands in his way, or a negative number for nothing.
  double cap_mps = -1.0;
  double caution = 0.0;
};

// The most a rider may do for what stands or creeps in his way, or a negative
// number. Where he goes next is the game's choice, so it only looks a short time
// ahead. Never so low that he is stopped by it.
[[nodiscard]] double BikeWreckCapMps(const BikeView& view,
                                     const RoadObject* objects,
                                     std::size_t count,
                                     const BikeRideConfig& config) noexcept;

// `skill` is the difficulty's and `fun_loss` the lap time he gives away for the
// player's sake (FunMode), added as for our own drivers.
[[nodiscard]] BikePlan PlanBike(double skill, double fun_loss,
                                const BikeView& view,
                                const RoadObject* objects, std::size_t count,
                                const BikeRideConfig& config) noexcept;

// The speed to ask for instead of `asked_mps`. Never more than that.
[[nodiscard]] double HeldForWreck(double asked_mps,
                                  const BikePlan& plan) noexcept;

}  // namespace race_ai::core
