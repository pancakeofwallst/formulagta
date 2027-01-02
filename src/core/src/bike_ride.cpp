#include "race_ai/core/bike_ride.hpp"

#include "race_ai/core/driver_policy.hpp"
#include "race_ai/core/math.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace race_ai::core {
namespace {

constexpr std::uint32_t kMotorcycles[] = {
    0xBF767611u,  // alvinov1
    0xDCD65192u,  // aphid
    0x0A834213u,  // carbonrs
    0xEF2012C2u,  // cliffhanger
    0xB7DA49A8u,  // double
    0x3C513F9Au,  // eboost
    0x2176A9D4u,  // enduro
    0x09DD0B2Fu,  // esskey
    0x87F9A2F4u,  // FCr
    0x7EB6609Du,  // lectro
    0xCEADEC47u,  // manchez
    0x28B7274Cu,  // nightblade2
    0xE368EF47u,  // nimbe
    0x0A3959A0u,  // pulsebike
    0xF58B4E42u,  // ragno
    0x55AC74DBu,  // sanchez
    0xDE950BC5u,  // sfb1000
    0xC8D22DECu,  // sovereign107
    0x403D7B74u,  // zombieb
};

// How far ahead in time something can be in his way. He needs about that long to
// slow from 60 m/s. A limit that starts where it does not bind yet comes in
// smoothly: one that came and went would have him brake and let go in turn.
constexpr double kLookSec = 4.0;
// As slow as RoadManners holds anybody.
constexpr double kLeastMps = 6.0;
// Slower than this he stands, as on the grid.
constexpr double kRollingMps = 1.0;
// From bumper to bumper, what RoadManners' 8 m leave between two cars of 4.6 m.
constexpr double kGapM = 3.4;
// A rider's own size. Real superbikes are about 2.1 m long and 0.8 m wide with
// their rider; not read from the game.
constexpr double kHalfLengthM = 1.1;
constexpr double kHalfWidthM = 0.4;
// A car's place is read 2 m ahead of its middle, and other vehicles are moved up
// by as much to match. Nobody knows where on a bike it is read.
constexpr double kReadingM = 2.0;
// He goes on sideways for about this long.
constexpr double kDriftSec = 0.5;
// Coming towards him faster than this: traffic, which is the game's business.
constexpr double kComingMps = 2.0;

}  // namespace

bool IsMotorcycleModel(std::uint32_t model) noexcept {
  return std::find(std::begin(kMotorcycles), std::end(kMotorcycles), model) !=
         std::end(kMotorcycles);
}

bool IsMotorcycle(std::uint32_t wheels, std::uint32_t model) noexcept {
  return wheels == 2u || (wheels == 0u && IsMotorcycleModel(model));
}

double BikeWreckCapMps(const BikeView& view, const RoadObject* objects,
                       std::size_t count,
                       const BikeRideConfig& config) noexcept {
  if (objects == nullptr || !std::isfinite(view.s) ||
      !std::isfinite(view.offset_m) || !(view.speed_mps > kRollingMps) ||
      !std::isfinite(view.speed_mps)) {
    return -1.0;
  }
  const double lateral =
      std::isfinite(view.lateral_mps) ? Clamp(view.lateral_mps, -6.0, 6.0) : 0.0;
  const double brake =
      std::max(1.0, config.brake_mps2 * Clamp(view.grip, 0.5, 1.0));
  double cap = -1.0;
  for (std::size_t index = 0; index < count; ++index) {
    const RoadObject& object = objects[index];
    if (!std::isfinite(object.s) || !std::isfinite(object.offset_m) ||
        !std::isfinite(object.along_mps) || object.along_mps < -kComingMps) {
      continue;
    }
    const double theirs = std::max(0.0, object.along_mps);
    const double closing = view.speed_mps - theirs;
    const double along = WrapSigned(object.s - view.s, view.wrap_m);
    if (closing <= 0.5 || along < 0.0) continue;
    const double gap = std::max(
        0.0, along - object.half_length_m - kHalfLengthM - kReadingM);
    const double meet_sec = gap / closing;
    if (meet_sec > 1.5 * kLookSec) continue;
    const double side = object.offset_m - view.offset_m -
                        lateral * std::min(meet_sec, kDriftSec);
    if (std::abs(side) >= object.half_width_m + kHalfWidthM +
                              std::max(0.0, config.side_room_m)) {
      continue;
    }
    const double allowed =
        std::max(kLeastMps,
                 theirs + std::max(std::sqrt(2.0 * brake *
                                             std::max(0.0, gap - kGapM)),
                                   gap / kLookSec));
    if (cap < 0.0 || allowed < cap) cap = allowed;
  }
  return cap;
}

BikePlan PlanBike(double skill, double fun_loss, const BikeView& view,
                  const RoadObject* objects, std::size_t count,
                  const BikeRideConfig& config) noexcept {
  BikePlan plan;
  plan.active = true;
  plan.share =
      Clamp(1.0 - LapLossForSkill(SkillWithLoss(skill, fun_loss)), 0.0, 1.0);
  plan.caution = Clamp(config.wreck_caution, 0.0, 1.0);
  if (plan.caution > 0.0) {
    plan.cap_mps = BikeWreckCapMps(view, objects, count, config);
  }
  return plan;
}

double HeldForWreck(double asked_mps, const BikePlan& plan) noexcept {
  if (!plan.active || !(plan.cap_mps >= 0.0) || !(asked_mps > plan.cap_mps)) {
    return asked_mps;
  }
  return asked_mps + plan.caution * (plan.cap_mps - asked_mps);
}

}  // namespace race_ai::core
