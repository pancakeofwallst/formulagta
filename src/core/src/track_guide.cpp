#include "race_ai/core/track_guide.hpp"

#include "race_ai/core/math.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace race_ai::core {
namespace {

// Below this a car ahead has crashed, stopped or parked. Racing cars stay well
// above it even in the final hairpin.
constexpr double kObstacleSpeedMps = 5.0;
// Braking a driver plans for when closing on a much slower car, and the time
// it wants for moving out of that car's lane. In normal racing the closing
// speed is too low for either to reach past the ordinary lookahead.
constexpr double kClosingDecelMps2 = 8.0;
constexpr double kClosingPassSec = 2.5;
// Braking for the car ahead: closing rates below this are noise, and its brake
// lights matter from the following gap out to this much further back.
constexpr double kTrafficBrakeDeadbandMps = 1.5;
constexpr double kTrafficBrakeFadeM = 10.0;
// Braking beyond the plan this small is not a warning.
constexpr double kBrakeLightsSpareMps2 = 1.0;
constexpr double kStoppedGapM = 12.0;
// The gap a bold driver keeps, from middle to middle. The limit on closing
// speed, which counts from kStoppedGapM, holds him off earlier than this.
constexpr double kFollowCloseM = 2.0;
// While still behind a stopped car, creep no faster than this so there is time
// to steer clear of it. Centre-to-centre distance at which it is cleared.
constexpr double kCreepSpeedMps = 3.0;
constexpr double kObstacleClearM = 2.3;
// Patience: held below walking pace this long, a driver edges forward at the
// creep limit whatever is in the way. Without it, cars stopped side by side
// behind an obstacle each wait for the other for ever.
constexpr double kHeldUpSpeedMps = 3.0;
constexpr double kHeldUpPatienceSec = 2.0;
constexpr double kHeldUpReleaseMps = 8.0;
constexpr double kHeldUpCreepMps = 4.0;
// A lane asked for this long ago is one the car should be in by now.
constexpr double kLaneSettledSec = 0.6;
// Round vehicles that drive he steers as he does along a lane, from this speed.
constexpr double kByLineFromMps = 15.0;
constexpr double kPathYieldM = 1.0;
constexpr double kLagSmoothSec = 0.3;
constexpr double kMostLagM = 2.0;
// How far ahead a driver checks the plan to time his braking, the time before
// the brakes bite, and how far above the plan still counts as meeting it.
// A car this close behind also ends the clear road; one further back does not.
constexpr double kClearBehindNearM = 8.0;
constexpr double kClearBehindFarM = 20.0;
constexpr double kClearRisePerSec = 0.5;
constexpr double kClearFallPerSec = 1.5;
constexpr double kBrakePlanFirstM = 10.0;
constexpr double kBrakePlanLastM = 160.0;
constexpr double kBrakePlanStepM = 5.0;
constexpr double kBrakePlanDelaySec = 0.15;
constexpr double kBrakePlanSpareMps = 0.75;
// Another car this close ahead or behind can disturb a corner.
constexpr double kGripAloneM = 10.0;

struct TrafficPlan {
  double desired_center_offset_m = 0.0;
  double speed_cap_mps = std::numeric_limits<double>::infinity();
  bool following = false;
  bool overtaking = false;
  double brake_decel_mps2 = 0.0;
};

// Looking this far past the end of a point-to-point course says nothing, so the
// guide lets go of the car there. It is the longest steering lookahead.
constexpr double kOpenCourseEndM = 40.0;
// Measured from a raced car in free flight: 9.7 m/s2.
constexpr double kGravityMps2 = 9.81;

double TrackDelta(double from_s, double to_s, double track_length) {
  return WrapSigned(to_s - from_s, track_length);
}

// A toll booth, a gap between posts: hardly more than one car wide.
constexpr double kNarrowLanesM = 3.0;
constexpr double kNarrowAheadSec = 3.0;
constexpr double kNarrowStepM = 4.0;
// How fast a car gets back in front of the gap, once it has answered the wheel.
constexpr double kNarrowReturnMps = 2.5;
constexpr double kNarrowAnswerSec = 0.3;
// No pass begins this close to one.
constexpr double kNarrowPassSec = 1.5;

bool NarrowAt(const LaneBounds& lanes) {
  return lanes.maximum_offset_m - lanes.minimum_offset_m < kNarrowLanesM;
}

bool NarrowWithin(const PlannedPath& path, double s, double distance_m,
                  double margin_m) {
  for (double ahead = 0.0; ahead <= distance_m; ahead += kNarrowStepM) {
    if (NarrowAt(path.LaneBoundsAt(s + ahead, margin_m))) return true;
  }
  return false;
}

constexpr double kCourseStepM = 1.0;

double TurnBetween(double from, double to) {
  return std::remainder(to - from, 2.0 * 3.14159265358979323846);
}

// Steering along a path between standing vehicles, where the ordinary aim well
// ahead of the car would cut across what stands beside it. As sharp a turn as
// the path has where the car will be when it answers, and back to it from
// where the car is off it, as the point such a turn leads to.
void AimAlong(const ThreadPath& thread, const PlannedPath& path, double s,
              const TrackGuideInput& input, double course_angle, double off_m,
              double skill,
              PlannedPathPoint* aim) {
  const double facing = std::hypot(input.heading_x, input.heading_y);
  if (!(facing > 0.5)) return;
  // Simulated: anything from 0.25 to 0.45 s and 0.3 to 0.4 s does as well.
  constexpr double kAnswerSec = 0.35;
  constexpr double kReachSec = 0.35;
  constexpr double kSpanM = 3.0;
  const auto at = [&](double station) {
    const PlannedPathSample sample = path.SampleAt(station);
    const double aside = ThreadOffsetAt(thread, path, station) - sample.n;
    return Vec2{sample.x + aside * sample.n_x, sample.y + aside * sample.n_y};
  };
  const auto bearing = [](const Vec2& from, const Vec2& to) {
    return std::atan2(to.y - from.y, to.x - from.x);
  };
  const double along = bearing(at(s - 0.5 * kSpanM), at(s + 0.5 * kSpanM));
  const double ahead = s + kAnswerSec * input.speed_mps;
  const Vec2 middle = at(ahead);
  const double bend = TurnBetween(bearing(at(ahead - kSpanM), middle),
                           bearing(middle, at(ahead + kSpanM))) /
                      kSpanM;
  const double heading = std::atan2(input.heading_y, input.heading_x);
  const double reach = std::max(4.0, kReachSec * input.speed_mps);
  const double wanted =
      bend - Clamp(off_m, -1.5, 1.5) / (reach * reach) +
      1.6 * Clamp(TurnBetween(heading + course_angle, along), -0.6, 0.6) /
          reach;
  // The controller asks for more steering than such a turn takes, and gives
  // some back once the car turns faster than asked.
  const double back = YawFeedbackGain(skill);
  const double share =
      (AssumedYawGain(input.speed_mps) / RacedYawGain(input.speed_mps) + back) /
      (1.0 + back);
  constexpr double kPointM = 8.0;
  const double lead =
      heading + std::asin(Clamp(0.5 * kPointM * share * wanted, -0.95, 0.95));
  aim->x = input.x + kPointM * std::cos(lead);
  aim->y = input.y + kPointM * std::sin(lead);
}

// The first such gap a driver planning round something comes to.
void FindNarrow(const PlannedPath& path, ObjectView* view) {
  constexpr double kLookSec = 8.0;
  const double speed = std::max(5.0, view->speed_mps);
  bool found = false;
  for (double ahead = 0.0; ahead <= kLookSec * speed; ahead += kNarrowStepM) {
    const LaneBounds lanes =
        path.LaneBoundsAt(view->s + ahead, view->edge_margin_m);
    if (!NarrowAt(lanes)) {
      if (found) break;
      continue;
    }
    if (!found) {
      found = true;
      view->narrow_from_sec = ahead / speed;
      view->narrow_low_m = lanes.minimum_offset_m;
      view->narrow_high_m = lanes.maximum_offset_m;
    }
    view->narrow_low_m = std::max(view->narrow_low_m, lanes.minimum_offset_m);
    view->narrow_high_m = std::min(view->narrow_high_m, lanes.maximum_offset_m);
    view->narrow_to_sec = (ahead + kNarrowStepM) / speed;
  }
  if (found && view->narrow_low_m > view->narrow_high_m) {
    view->narrow_low_m = view->narrow_high_m =
        0.5 * (view->narrow_low_m + view->narrow_high_m);
  }
}

// The lanes from which a car still fits through every narrow place ahead.
// Where the road only gets narrower, it is back in by then at return_mps.
LaneBounds RoomThroughNarrows(const PlannedPath& path, double s,
                              double speed_mps, double margin_m,
                              double return_mps) {
  constexpr double kAnywhereM = 1.0e3;
  LaneBounds room{-kAnywhereM, kAnywhereM};
  const double speed = std::max(5.0, speed_mps);
  // Its tail is still in there when its middle is out.
  for (double ahead = -kNarrowStepM; ahead <= kNarrowAheadSec * speed;
       ahead += kNarrowStepM) {
    const LaneBounds lanes = path.LaneBoundsAt(s + ahead, margin_m);
    const bool narrow = NarrowAt(lanes);
    if (!narrow && !(return_mps > 0.0)) continue;
    const double spare =
        (narrow ? kNarrowReturnMps : return_mps) *
        std::max(0.0, ahead / speed - kNarrowAnswerSec);
    room.minimum_offset_m =
        std::max(room.minimum_offset_m, lanes.minimum_offset_m - spare);
    room.maximum_offset_m =
        std::min(room.maximum_offset_m, lanes.maximum_offset_m + spare);
  }
  if (room.minimum_offset_m > room.maximum_offset_m) {
    room.minimum_offset_m = room.maximum_offset_m =
        0.5 * (room.minimum_offset_m + room.maximum_offset_m);
  }
  return room;
}

// How far ahead, in seconds, a driver looks for vehicles standing or driving in
// the lane he would pass a racer in, and how many metres more on one side are worth leaving the side he prefers.
constexpr double kPassLookSec = 3.0;
constexpr double kPassOpenBetterM = 15.0;
constexpr double kPassOwnHalfWidthM = 1.0;
constexpr double kPassOwnHalfLengthM = 2.4;
constexpr double kPassRoomM = 0.35;
// A pass is over this far past the other, and still on from this far behind him
// when out of his way by this much.
constexpr double kPassDoneM = 7.0;
// Vehicles slower than this stand; a moving one this near, behind or ahead,
// ends the freedom a passing driver has among them.
constexpr double kPassStandingMps = 0.6;
constexpr double kPassMovingBehindM = 15.0;
constexpr double kPassMovingAheadSec = 4.0;
// Within this of the speed the car ahead allows him, he is held up by it.
constexpr double kHeldAtMps = 1.0;
constexpr double kPassStillM = 14.0;
constexpr double kPassBesideM = 1.8;

// The vehicles on the road, for choosing where to pass. No path: not looked at.
struct RoadAhead {
  const PlannedPath* path = nullptr;
  const RoadObject* objects = nullptr;
  std::size_t count = 0;

  // How far he can drive in this lane, an offset from the racing line, before he
  // meets one of them.
  double OpenM(double own_s, double speed, double lane) const {
    const double look = kPassLookSec * speed;
    double open = look;
    for (std::size_t index = 0; index < count; ++index) {
      const RoadObject& object = objects[index];
      if (!std::isfinite(object.s) || !std::isfinite(object.offset_m)) continue;
      const double closing = speed - object.along_mps;
      if (closing < 1.0) continue;
      const double gap = TrackDelta(own_s, object.s, WrapLengthM(*path));
      if (gap + object.half_length_m + kPassOwnHalfLengthM < 0.0) continue;
      // Where he gets to it, when it moves as well.
      const double meet =
          std::max(0.0, gap - object.half_length_m - kPassOwnHalfLengthM) *
          speed / closing;
      if (meet >= open) continue;
      const double aside =
          std::abs(object.offset_m - path->OffsetAt(object.s) - lane);
      if (aside < object.half_width_m + kPassOwnHalfWidthM + kPassRoomM) {
        open = meet;
      }
    }
    return open;
  }
};

TrafficPlan PlanTraffic(double own_s, double own_speed_mps,
                        double own_lateral_m,
                        double current_center_m, double center_min_m,
                        double center_max_m, double track_length,
                        const TrafficObservation* traffic,
                        std::size_t traffic_count, const TrackGuideConfig& config,
                        double aggression, std::uint32_t lane_variation,
                        bool allow_new_overtake,
                        bool committed_overtake,
                        double committed_center_m, bool following_latched,
                        const RoadAhead& road, double held_up_pace_mps) {
  TrafficPlan plan;
  plan.desired_center_offset_m =
      committed_overtake
          ? Clamp(committed_center_m, center_min_m, center_max_m)
          : current_center_m;
  plan.overtaking = committed_overtake;
  if (traffic == nullptr || traffic_count == 0) return plan;

  const double speed = std::max(0.0, own_speed_mps);
  const double clearance = std::max(1.0, config.traffic_lateral_clearance_m);
  const double lookahead = std::max(12.0, config.traffic_lookahead_m);
  const double aggression_scale =
      Clamp(1.0 - 0.30 * (Clamp(aggression, 0.0, 1.0) - 0.5) * 2.0, 0.65,
            1.35);

  // How far ahead a car matters: the ordinary lookahead, or further when it is
  // so much slower that braking or going round has to start earlier.
  const auto reach = [&](double other_speed) {
    const double closing = std::max(0.0, speed - other_speed);
    return std::max({lookahead, closing * kClosingPassSec,
                     kStoppedGapM +
                         closing * closing / (2.0 * kClosingDecelMps2)});
  };

  double blocker_gap = std::numeric_limits<double>::infinity();
  double blocker_speed = 0.0;
  for (std::size_t index = 0; index < traffic_count; ++index) {
    const TrafficObservation& other = traffic[index];
    if (!std::isfinite(other.s) || !std::isfinite(other.center_offset_m) ||
        !std::isfinite(other.speed_mps) || other.speed_mps < 0.0) {
      continue;
    }
    const double delta = TrackDelta(own_s, other.s, track_length);
    const double lateral = std::abs(other.center_offset_m - current_center_m);
    if (delta > 0.8 && delta < reach(other.speed_mps) && lateral < clearance &&
        delta < blocker_gap) {
      blocker_gap = delta;
      blocker_speed = other.speed_mps;
    }
  }

  const double attempt_gap = std::max(
      5.0 + speed * 0.90, (speed - blocker_speed) * kClosingPassSec);
  // A stopped car is an obstacle, not someone to queue behind: go round it even
  // in a corner, and even after already stopping for it.
  const bool obstacle =
      std::isfinite(blocker_gap) && blocker_speed < kObstacleSpeedMps;
  if ((allow_new_overtake || obstacle) && !committed_overtake &&
      std::isfinite(blocker_gap) &&
      blocker_gap < attempt_gap &&
      (speed > blocker_speed + 0.8 || obstacle ||
       held_up_pace_mps > blocker_speed)) {
    const double step = std::max(1.2, config.traffic_lane_shift_m);
    const double preferred = (lane_variation & 2u) != 0u ? 1.0 : -1.0;
    const double directions[2] = {preferred, -preferred};
    double best_candidate = current_center_m;
    double best_gap = blocker_gap;
    bool found_candidate = false;
    double best_road = 0.0;
    const bool sees = road.path != nullptr;
    // A lane change takes roughly a second. Exclude traffic over a matching
    // longitudinal window and leave enough clear road to complete the move.
    const double side_window = 6.5 + speed * 0.18;
    const double clear_horizon = std::max(lookahead, blocker_gap + 15.0);
    const double minimum_clear_gap =
        std::max(config.traffic_min_gap_m + 2.0, speed * 0.40) *
        aggression_scale;
    for (double direction : directions) {
      for (double multiplier : {1.0, 2.0}) {
        const double raw = current_center_m + direction * step * multiplier;
        const double candidate = Clamp(raw, center_min_m, center_max_m);
        if (std::abs(candidate - current_center_m) < 0.7) continue;
        bool side_safe = true;
        double nearest = clear_horizon;
        for (std::size_t index = 0; index < traffic_count; ++index) {
          const TrafficObservation& other = traffic[index];
          if (!std::isfinite(other.s) ||
              !std::isfinite(other.center_offset_m) ||
              !std::isfinite(other.speed_mps)) {
            continue;
          }
          if (std::abs(other.center_offset_m - candidate) >= clearance) {
            continue;
          }
          const double delta = TrackDelta(own_s, other.s, track_length);
          if (delta > -side_window && delta < side_window) {
            side_safe = false;
            break;
          }
          if (delta > 0.0 && delta < nearest) {
            nearest = delta;
          }
        }
        if (!side_safe || nearest < minimum_clear_gap) continue;
        if (sees) {
          // Of the free lanes the one with the most open road, the nearer and
          // the preferred ones first.
          const double open = road.OpenM(own_s, speed, candidate);
          if (open >= config.pass_open_sec * speed && nearest > blocker_gap + 4.0 &&
              (!found_candidate || open > best_road + kPassOpenBetterM)) {
            found_candidate = true;
            best_road = open;
            best_gap = nearest;
            best_candidate = candidate;
          }
          continue;
        }
        if (!found_candidate || nearest > best_gap + 2.0) {
          found_candidate = true;
          best_gap = nearest;
          best_candidate = candidate;
        }
        // A nearby candidate that still contains the blocker is not enough;
        // try the wider lane step before giving up on this direction.
        if (found_candidate && best_gap > blocker_gap + 4.0) break;
      }
      if (!sees && found_candidate && best_gap > blocker_gap + 4.0) break;
    }
    if (found_candidate && best_gap > blocker_gap + 4.0) {
      plan.desired_center_offset_m = best_candidate;
      plan.overtaking = true;
    }
  }

  const double base_gap = std::max(2.0, config.traffic_min_gap_m);
  // Hanging back costs the speed a pass needs. A calm driver still does.
  const double close_up = Clamp(config.follow_close, 0.0, 1.0) *
                          Clamp(aggression * 2.0, 0.0, 1.0);
  for (std::size_t index = 0; index < traffic_count; ++index) {
    const TrafficObservation& other = traffic[index];
    if (!std::isfinite(other.s) || !std::isfinite(other.center_offset_m) ||
        !std::isfinite(other.speed_mps) || other.speed_mps < 0.0) {
      continue;
    }
    const double delta = TrackDelta(own_s, other.s, track_length);
    if (delta <= 0.5 || delta > reach(other.speed_mps)) continue;
    // Choosing a clear lane is not enough for a stopped car: the driver has to
    // have actually moved over before driving past.
    if (other.speed_mps < kObstacleSpeedMps &&
        std::abs(other.center_offset_m - own_lateral_m) < kObstacleClearM) {
      plan.speed_cap_mps = std::min(
          plan.speed_cap_mps,
          kCreepSpeedMps + std::sqrt(2.0 * kClosingDecelMps2 *
                                     std::max(0.0, delta - kStoppedGapM)));
    }
    const double aside =
        std::abs(other.center_offset_m - plan.desired_center_offset_m);
    if (aside >= clearance ||
        (config.traffic_brake_clearance_m > 0.0 &&
         other.speed_mps >= kObstacleSpeedMps &&
         aside >= config.traffic_brake_clearance_m &&
         std::abs(other.center_offset_m - own_lateral_m) >=
             config.traffic_brake_clearance_m)) {
      continue;
    }
    // Never close faster than can still be braked away before reaching it.
    const double closable =
        other.speed_mps +
        std::sqrt(2.0 * kClosingDecelMps2 *
                  std::max(0.0, delta - kStoppedGapM));
    if (speed > closable) {
      plan.speed_cap_mps = std::min(plan.speed_cap_mps, closable);
      plan.following = true;
    }
    const double required_gap =
        Lerp(base_gap + speed * std::max(0.0, config.traffic_headway_sec),
             kFollowCloseM, close_up) *
        aggression_scale;
    const double release_margin =
        6.0 + (following_latched
                   ? std::max(0.0, config.following_release_hysteresis_m)
                   : 0.0);
    // Brake for the car ahead as well as for the plan. A driver whose speed the
    // traffic sets loses the plan's braking feed-forward, and slowing only in
    // proportion to the speed error let the rear rows of a two-wide pack run
    // into the cars ahead under braking (v0.67 race 2, first corner).
    {
      // Measured speeds are noisy, so small closing rates are left to the
      // speed cap.
      const double close_rate =
          std::max(0.0, speed - other.speed_mps - kTrafficBrakeDeadbandMps);
      const double close_room =
          std::max(1.0, delta - Lerp(base_gap, kFollowCloseM, close_up));
      double need = close_rate * close_rate / (2.0 * close_room);
      const double near =
          Clamp(1.0 - (delta - (required_gap + release_margin)) /
                          kTrafficBrakeFadeM,
                0.0, 1.0);
      need = std::max(need, near * std::max(0.0, other.decel_mps2));
      plan.brake_decel_mps2 = std::max(plan.brake_decel_mps2, need);
    }
    if (delta >= required_gap + release_margin) continue;
    const double spare_gap = delta - required_gap;
    const double catch_up = std::max(0.0, config.following_catch_up_gain);
    const double allowed =
        other.speed_mps +
        (spare_gap > 0.0 ? std::min(spare_gap, 8.0) * catch_up
                         : std::max(spare_gap * 0.5, -4.0));
    plan.speed_cap_mps =
        std::min(plan.speed_cap_mps, std::max(0.0, allowed));
    plan.following = true;
  }
  return plan;
}

// A car this much slower than the plan at its spot, and below this speed, has
// stopped, spun or hit something.
constexpr double kWreckSpeedShare = 0.5;
constexpr double kWreckSpeedMps = 18.0;
// Such a car can move across the road. Its present sideways motion is carried
// on for up to this long.
constexpr double kWreckDriftSec = 1.5;
// Passing speed over the wreck's own when only just clear of it, and the gap at
// which that speed has to be reached.
constexpr double kWreckPassMps = 10.0;
constexpr double kWreckGapM = 10.0;
constexpr double kWreckBrakeMps2 = 9.0;
// Time in which a car can still be anywhere between where it is and its lane.
constexpr double kWreckOwnMoveSec = 1.2;

// Slows for a wreck ahead by how much room our way past leaves it. A driver who
// judged a stopped car 3 m to the side safe did not slow for it, and hit it when
// it slid or when his own car ran wide (v0.79: 14 of 19 pile-ins).
void SlowForWreck(double own_s, double own_speed_mps, double own_lateral_m,
                  double lane_lateral_m, double track_length,
                  const TrafficObservation& other, double plan_speed_there,
                  double caution, double clear_m, TrafficPlan* plan) {
  if (!std::isfinite(other.s) || !std::isfinite(other.center_offset_m) ||
      !std::isfinite(other.speed_mps) || other.speed_mps < 0.0 ||
      other.speed_mps > kWreckSpeedMps ||
      other.speed_mps > kWreckSpeedShare * plan_speed_there) {
    return;
  }
  const double closing = own_speed_mps - other.speed_mps;
  const double delta = TrackDelta(own_s, other.s, track_length);
  if (delta <= 0.5 || closing <= 1.0) return;
  const double arrival_sec = delta / closing;
  const double drift = std::isfinite(other.lateral_mps)
                           ? Clamp(other.lateral_mps, -6.0, 6.0) *
                                 std::min(arrival_sec, kWreckDriftSec)
                           : 0.0;
  const double low = other.center_offset_m + std::min(0.0, drift);
  const double high = other.center_offset_m + std::max(0.0, drift);
  const auto room_from = [&](double lateral) {
    return lateral < low ? low - lateral : std::max(0.0, lateral - high);
  };
  double room = room_from(lane_lateral_m);
  if (arrival_sec < kWreckOwnMoveSec) {
    room = std::min(room, room_from(own_lateral_m));
  }
  const double clear =
      Clamp((room - kObstacleClearM) / std::max(0.5, clear_m - kObstacleClearM),
            0.0, 1.0);
  if (clear >= 1.0) return;
  const double careful =
      other.speed_mps + kWreckPassMps +
      clear * std::max(0.0, plan_speed_there - other.speed_mps - kWreckPassMps);
  const double pass_speed =
      plan_speed_there + caution * (careful - plan_speed_there);
  const double distance = std::max(0.0, delta - kWreckGapM);
  plan->speed_cap_mps =
      std::min(plan->speed_cap_mps,
               std::sqrt(pass_speed * pass_speed +
                         2.0 * kWreckBrakeMps2 * distance));
  if (own_speed_mps > pass_speed) {
    const double need = (own_speed_mps * own_speed_mps -
                         pass_speed * pass_speed) /
                        (2.0 * std::max(2.0, distance));
    if (need > 0.7 * kWreckBrakeMps2) {
      plan->brake_decel_mps2 = std::max(plan->brake_decel_mps2, need);
    }
  }
}

// Closing slower than this is measuring noise.
constexpr double kMergeClosingFreeMps = 1.5;
// So is slowing less than this, or it is an ordinary lift. Counting from 5 made
// our drivers lift for nothing.
constexpr double kMergeSlowingFreeMps2 = 8.0;
constexpr double kMergeSlowingMaxMps2 = 12.0;
constexpr double kMergeReachM = 45.0;
constexpr double kMergeLevelM = 1.5;
// Behind by less than this and not in its lane yet, the cars are side by side:
// a matter of steering, not of braking.
constexpr double kMergeBesideM = 4.5;
constexpr double kMergeStepSec = 0.15;
constexpr double kMergeMinSpeedMps = 8.0;
// A car carries on sideways for about this long (13 races, v0.80 to v0.82).
constexpr double kSidewaysFadeSec = 0.3;
// Time in which our own car takes up its lane.
constexpr double kOwnLaneSec = 0.8;
constexpr double kMergeBrakeMaxMps2 = 12.0;

// Braking for a car ahead whose way will meet ours. Measured on the road, not
// against the racing line: into a corner the line crosses the road while the
// game's cars and the player stay where they are. Fed with the races of v0.80
// to v0.82, the driver now asks for real braking in time before 95% of our big
// rear-end hits; waiting until the car was in our lane did before 63%.
double BrakeForMerging(const PlannedPath& path, double own_s, double own_speed,
                       double own_offset_m, double lane_offset_m,
                       const TrafficObservation* traffic,
                       std::size_t traffic_count, double aggression,
                       const TrackGuideConfig& config) {
  if (traffic == nullptr || own_speed < kMergeMinSpeedMps) return 0.0;
  const double length = WrapLengthM(path);
  const double ahead_sec =
      config.merge_ahead_sec * (1.5 - Clamp(aggression, 0.0, 1.0));
  const double room = std::max(1.0, config.merge_room_m);
  const double own_from_line = own_offset_m - path.OffsetAt(own_s);
  double braking = 0.0;
  for (std::size_t index = 0; index < traffic_count; ++index) {
    const TrafficObservation& other = traffic[index];
    if (!std::isfinite(other.s) || !std::isfinite(other.center_offset_m) ||
        !std::isfinite(other.speed_mps) || other.speed_mps < 0.0) {
      continue;
    }
    const double gap = TrackDelta(own_s, other.s, length);
    if (gap <= kMergeLevelM || gap > kMergeReachM) continue;
    const double slowing =
        std::isfinite(other.slowing_mps2)
            ? Clamp(other.slowing_mps2 - kMergeSlowingFreeMps2, 0.0,
                    kMergeSlowingMaxMps2)
            : 0.0;
    const double closing = own_speed - other.speed_mps +
                           slowing * std::max(0.0, config.merge_slowing_sec);
    const double other_line = path.OffsetAt(other.s);
    double sideways = std::isfinite(other.lateral_mps)
                          ? Clamp(other.lateral_mps, -10.0, 10.0)
                          : 0.0;
    if (other.follows_line) {
      // Only what it moves relative to the line.
      constexpr double kSlopeM = 6.0;
      sideways -= (path.OffsetAt(other.s + kSlopeM) - other_line) / kSlopeM *
                  other.speed_mps;
    }
    double meet_sec = -1.0;
    for (double t = 0.0; t <= ahead_sec + 1e-6; t += kMergeStepSec) {
      const double mine =
          path.OffsetAt(own_s + own_speed * t) + lane_offset_m +
          (own_from_line - lane_offset_m) * std::exp(-t / kOwnLaneSec);
      const double moved =
          sideways * kSidewaysFadeSec * (1.0 - std::exp(-t / kSidewaysFadeSec));
      const double theirs =
          other.center_offset_m + moved +
          (other.follows_line
               ? path.OffsetAt(other.s + other.speed_mps * t) - other_line
               : 0.0);
      if (std::abs(theirs - mine) < config.merge_width_m) {
        meet_sec = t;
        break;
      }
    }
    if (meet_sec < 0.0) continue;
    if (meet_sec > 0.0 && gap < kMergeBesideM) continue;
    const double gap_then = gap - closing * meet_sec;
    if (gap_then < 0.5 - room) continue;  // Past it before the ways meet.
    const double rate = std::max(0.0, closing - kMergeClosingFreeMps);
    double need = 0.0;
    if (meet_sec > 0.0 && gap_then < room) {
      // Fall back far enough by the time they meet.
      const double time = std::max(meet_sec, 0.35);
      need = std::min(kMergeBrakeMaxMps2,
                      2.0 * (room - gap_then) / (time * time));
    } else {
      need = rate * rate / (2.0 * std::max(0.8, gap - room));
    }
    braking = std::max(braking, need);
  }
  return braking;
}

// Longitudinal half-window in which a neighbour counts as alongside. It is
// slightly longer than a car and grows with closing speed.
constexpr double kAlongsideWindowM = 6.0;
constexpr double kAlongsideClosingSec = 0.4;
constexpr double kAlongsideWindowMaxM = 12.0;
// Wider window in which a driver may hold its lateral gap but not close it, so
// a car rejoining the line does not cut across a neighbour's nose.
constexpr double kMergeWindowM = 6.5;
constexpr double kMergeHeadwaySec = 0.18;
constexpr double kCompanyHysteresisM = 10.0;
// Cars closer than this longitudinally cannot be nose to tail.
constexpr double kCarLengthM = 4.2;
constexpr double kNoseToTailLateralM = 1.2;
// How far past the steering aim the road is checked for room, as a share.
constexpr double kRoomAheadShare = 1.6;

// How many cars side by side drive level with him on one side (-1 or 1). Two
// nose to tail take the room of one.
int CarsBetween(double own_s, double own_lateral_m, double side,
                double track_length, const TrafficObservation* traffic,
                std::size_t traffic_count) {
  constexpr double kApartM = 1.5;
  constexpr std::size_t kMost = 4;
  std::array<double, kMost> found{};
  std::size_t count = 0;
  for (std::size_t index = 0; traffic != nullptr && index < traffic_count;
       ++index) {
    const TrafficObservation& other = traffic[index];
    if (!std::isfinite(other.s) || !std::isfinite(other.center_offset_m) ||
        std::abs(TrackDelta(own_s, other.s, track_length)) > kCarLengthM) {
      continue;
    }
    const double away = side * (other.center_offset_m - own_lateral_m);
    if (away < kNoseToTailLateralM) continue;
    bool known = false;
    for (std::size_t slot = 0; slot < count; ++slot) {
      known = known || std::abs(found[slot] - away) < kApartM;
    }
    if (!known && count < kMost) found[count++] = away;
  }
  return static_cast<int>(count);
}

// Sharing one home line is only safe if a driver never moves sideways into a
// car that is alongside. Limits the desired lateral position so it keeps
// `clearance` from every alongside neighbour, on the side the driver is
// already on, and does not close the gap to one it would cut in front of. With
// `leave_room` it also leaves the cars between it and the edge of the road, at
// `road_low_m` and `road_high_m`, their width. All laterals share one frame.
double KeepClearOfAlongside(double own_s, double own_speed_mps,
                            double own_lateral_m, double desired_lateral_m,
                            double minimum_m, double maximum_m,
                            double clearance_m, double track_length,
                            const TrafficObservation* traffic,
                            std::size_t traffic_count, bool prefer_positive,
                            bool alongside_only = false,
                            double leave_room = 0.0, double road_low_m = 0.0,
                            double road_high_m = 0.0) {
  if (traffic == nullptr) return desired_lateral_m;
  double lower = -std::numeric_limits<double>::infinity();
  double upper = std::numeric_limits<double>::infinity();
  for (std::size_t index = 0; index < traffic_count; ++index) {
    const TrafficObservation& other = traffic[index];
    if (!std::isfinite(other.s) || !std::isfinite(other.center_offset_m) ||
        !std::isfinite(other.speed_mps)) {
      continue;
    }
    const double delta = TrackDelta(own_s, other.s, track_length);
    const double closing = delta >= 0.0 ? own_speed_mps - other.speed_mps
                                        : other.speed_mps - own_speed_mps;
    const double alongside_window =
        std::min(kAlongsideWindowMaxM,
                 kAlongsideWindowM +
                     std::max(0.0, closing) * kAlongsideClosingSec);
    const double merge_window =
        alongside_only
            ? alongside_window
            : std::max(alongside_window,
                       kMergeWindowM +
                           std::max(0.0, closing) * kAlongsideClosingSec +
                           own_speed_mps * kMergeHeadwaySec);
    if (std::abs(delta) > merge_window) continue;
    const double side = own_lateral_m - other.center_offset_m;
    if (std::abs(delta) > kCarLengthM &&
        std::abs(side) < kNoseToTailLateralM) {
      continue;  // In line ahead or behind: the following logic handles it.
    }
    if (delta > kCarLengthM && other.speed_mps < kObstacleSpeedMps) {
      continue;  // Stopped ahead: the planner may go round on either side.
    }
    const bool positive =
        std::abs(side) > 0.2 ? side > 0.0 : prefer_positive;
    const double separation = std::abs(delta) > alongside_window
                                  ? std::min(clearance_m, std::abs(side))
                                  : clearance_m;
    if (positive) {
      lower = std::max(lower, other.center_offset_m + separation);
    } else {
      upper = std::min(upper, other.center_offset_m - separation);
    }
  }
  if (leave_room > 0.0) {
    const double share = Clamp(leave_room, 0.0, 1.0);
    const int below = CarsBetween(own_s, own_lateral_m, -1.0, track_length,
                                  traffic, traffic_count);
    const int above = CarsBetween(own_s, own_lateral_m, 1.0, track_length,
                                  traffic, traffic_count);
    if (below > 0) {
      const double need = road_low_m + below * clearance_m;
      if (need > lower) lower += share * (need - lower);
    }
    if (above > 0) {
      const double need = road_high_m - above * clearance_m;
      if (need < upper) upper += share * (need - upper);
    }
  }
  double result = desired_lateral_m;
  if (lower > upper) {
    result = (lower + upper) * 0.5;  // Boxed in on both sides: hold the gap.
  } else {
    result = Clamp(result, lower, upper);
  }
  return Clamp(result, minimum_m, maximum_m);
}

// How far to move the steering aim sideways so that the way there, a steady arc
// from where the car points, keeps `margin_m` to the edge on the inside of it.
// Cars between him and that edge need `low_cars_m` or `high_cars_m` of the road,
// on the side of falling or rising offsets.
double InsideEdgeShift(const PlannedPath& path, double own_s,
                       const TrackGuideInput& input, const Vec2& aim,
                       double look_m, double margin_m, double low_cars_m,
                       double high_cars_m, double turning_now) {
  constexpr double kFirstShare = 0.4;
  constexpr double kShareStep = 0.1;
  constexpr double kShiftMaxM = 3.0;
  // The line itself may pass nearer to the edge than that.
  constexpr double kLineSpareM = 0.4;
  const double norm = std::hypot(input.heading_x, input.heading_y);
  if (!(norm > 0.5) || !(look_m > 5.0)) return 0.0;
  const double along_x = input.heading_x / norm;
  const double along_y = input.heading_y / norm;
  const double dx = aim.x - input.x;
  const double dy = aim.y - input.y;
  const double ahead = dx * along_x + dy * along_y;
  const double side = dy * along_x - dx * along_y;
  if (!(ahead > 0.5 * look_m)) return 0.0;
  // What he steers for, or what the car does at the moment if that takes it
  // further in: cars turn more than they are asked to.
  const double asked = 2.0 * side / (dx * dx + dy * dy);
  const double inside = asked >= 0.0 ? 1.0 : -1.0;
  const double curvature =
      inside * std::max(inside * asked, inside * turning_now);
  const double cars = inside > 0.0 ? high_cars_m : low_cars_m;
  double need = 0.0;
  for (double share = kFirstShare; share < 1.0 + 1e-6; share += kShareStep) {
    const double way = share * look_m;
    const double aside = 0.5 * curvature * way * way;
    const PathProjection there = path.Project(
        Vec2{input.x + along_x * way - along_y * aside,
             input.y + along_y * way + along_x * aside},
        own_s + way, 16);
    const LaneBounds road = path.LaneBoundsAt(there.s, 0.0);
    const double edge =
        inside > 0.0 ? road.maximum_offset_m : -road.minimum_offset_m;
    const double room = edge - inside * there.e;
    const double wanted = std::min(margin_m, edge - kLineSpareM) + cars;
    if (room < wanted) need = std::max(need, (wanted - room) / (share * share));
  }
  return -inside * std::min(need, kShiftMaxM);
}

// The same for a road that gets narrower further on: he starts to move over
// early and evenly, so that he has the room by the time he gets there. Returns
// how far the aim, at `aim_offset_m` across the road, has to move.
double NarrowingShift(const PlannedPath& path, double own_s,
                      double own_offset_m, double speed_mps,
                      double aim_offset_m, double look_m, double margin_m,
                      double low_cars_m, double high_cars_m) {
  constexpr double kAheadSec = 3.0;
  constexpr double kStepM = 6.0;
  constexpr double kShiftMaxM = 3.0;
  constexpr double kLineSpareM = 0.4;
  double lowest = -1000.0;
  double highest = 1000.0;
  for (double ahead = look_m; ahead <= kAheadSec * speed_mps;
       ahead += kStepM) {
    const double line = path.OffsetAt(own_s + ahead);
    const LaneBounds road = path.LaneBoundsAt(own_s + ahead, 0.0);
    const double low =
        line + road.minimum_offset_m +
        std::min(margin_m, -road.minimum_offset_m - kLineSpareM) + low_cars_m;
    const double high =
        line + road.maximum_offset_m -
        std::min(margin_m, road.maximum_offset_m - kLineSpareM) - high_cars_m;
    const double part = look_m / ahead;
    if (low > own_offset_m) {
      lowest = std::max(lowest, own_offset_m + part * (low - own_offset_m));
    }
    if (high < own_offset_m) {
      highest = std::min(highest, own_offset_m + part * (high - own_offset_m));
    }
  }
  if (lowest > highest) lowest = highest = 0.5 * (lowest + highest);
  return Clamp(Clamp(aim_offset_m, lowest, highest) - aim_offset_m, -kShiftMaxM,
               kShiftMaxM);
}

}  // namespace

double SteeringLookaheadM(double speed_mps) {
  return Clamp(8.0 + 0.60 * speed_mps, 10.0, 36.0);
}

double AssumedYawGain(double speed_mps) {
  return Clamp(0.073 * speed_mps, 0.75, 2.60);
}

double RacedYawGain(double speed_mps) {
  constexpr std::array<double, 8> kSpeed{0.0,  10.0, 15.0, 20.0,
                                         25.0, 30.0, 40.0, 60.0};
  constexpr std::array<double, 8> kGain{1.2, 2.0, 2.5, 2.9, 4.0, 5.8, 6.6, 6.0};
  std::size_t next = 1;
  while (next + 1 < kSpeed.size() && speed_mps > kSpeed[next]) ++next;
  const double share = Clamp((speed_mps - kSpeed[next - 1]) /
                                 (kSpeed[next] - kSpeed[next - 1]),
                             0.0, 1.0);
  return Lerp(kGain[next - 1], kGain[next], share);
}

double SimpleYawGain(double speed_mps) {
  // 21,000 readings in raced logs of The Tunnel, 2026-12-26 and 27. A car goes
  // where its wheels point there: steering and yaw rate correlate at 0.91 to
  // 0.98 from 20 m/s, whatever the sideways load.
  constexpr std::array<double, 9> kSpeed{0.0,  12.0, 17.0, 22.0, 32.0,
                                         37.0, 42.0, 50.0, 70.0};
  constexpr std::array<double, 9> kGain{1.2, 3.3, 4.1, 5.6, 7.7,
                                        8.7, 9.3, 10.0, 10.7};
  std::size_t next = 1;
  while (next + 1 < kSpeed.size() && speed_mps > kSpeed[next]) ++next;
  const double share = Clamp((speed_mps - kSpeed[next - 1]) /
                                 (kSpeed[next] - kSpeed[next - 1]),
                             0.0, 1.0);
  return Lerp(kGain[next - 1], kGain[next], share);
}

double YawFeedbackGain(double skill) { return Lerp(0.10, 0.38, skill); }

double SteeringShare(double skill) { return Lerp(0.76, 1.0, skill); }

double CornerAimM(const PlannedPath& path, double s, double lookahead_m,
                  double speed_mps, double skill, double* tightest,
                  double simple) {
  if (tightest != nullptr) *tightest = 0.0;
  if (!(lookahead_m > 0.0) || !(speed_mps > 5.0)) return 0.0;
  // How far the line bends away from straight ahead by the aim point.
  constexpr int kSteps = 6;
  const double step = lookahead_m / kSteps;
  double bend = 0.0;
  std::array<double, kSteps> curvature{};
  for (int index = 0; index < kSteps; ++index) {
    const double ahead = (index + 0.5) * step;
    curvature[index] = path.CurvatureAt(s + ahead);
    bend += (lookahead_m - ahead) * curvature[index] * step;
  }
  if (tightest != nullptr) {
    for (int index = 1; index + 1 < kSteps; ++index) {
      const double here = std::abs(curvature[index - 1] + curvature[index] +
                                   curvature[index + 1]) /
                          3.0;
      *tightest = std::max(*tightest, here);
    }
  }
  const double yaw =
      speed_mps * 2.0 * std::abs(bend) / (lookahead_m * lookahead_m);
  if (yaw < 1.0e-4) return 0.0;
  // Steady cornering in raced logs (8235 samples): 7.5 rad/s per unit of
  // steering up to 17 m/s2 of sideways load, fading to half of that at 25.
  const double load = yaw * speed_mps;
  const double response =
      Lerp(7.5 * (1.0 - 0.5 * Clamp((load - 17.0) / 8.0, 0.0, 1.0)),
           SimpleYawGain(speed_mps), Clamp(simple, 0.0, 1.0));
  // The controller feeds back yaw errors beyond a deadband of 0.06 rad/s.
  const double feedback = YawFeedbackGain(skill);
  const double needed =
      (AssumedYawGain(speed_mps) / (response * SteeringShare(skill)) +
       feedback * std::max(0.0, 1.0 - 0.06 / yaw)) /
      (1.0 + feedback);
  // On the simplest physics a car turns about a point 3.7 m behind the one its
  // place is measured at (9,700 readings, correlation 0.998, the same at every
  // speed). In a bend its nose points out of the direction of travel by that
  // much, and an aim point ahead looks further inside than it is.
  constexpr double kSimplePivotM = 3.7;
  const double nose = Clamp(simple, 0.0, 1.0) * lookahead_m * kSimplePivotM *
                      curvature[0];
  return -bend * Clamp(1.0 - needed, 0.0, 1.0) - nose;
}

double RoadSupportAt(const PlannedPath& path, double s, double speed_mps) {
  if (!(speed_mps > 15.0)) return 1.0;
  // Longer than any jump at racing speed.
  constexpr double kBehindM = 100.0;
  constexpr double kStepM = 2.0;
  const double dt = kStepM / speed_mps;
  bool flying = false;
  double height = 0.0;
  double climb = 0.0;
  double support = 1.0;
  for (double behind = kBehindM; behind >= 0.0; behind -= kStepM) {
    const double at = s - behind;
    support = 1.0 + speed_mps * speed_mps * path.VerticalCurvatureAt(at) /
                        kGravityMps2;
    if (flying) {
      height += climb * dt - 0.5 * kGravityMps2 * dt * dt;
      climb -= kGravityMps2 * dt;
      flying = height > path.RoadHeightAt(at);
    }
    if (!flying && support <= 0.0) {
      flying = true;
      height = path.RoadHeightAt(at);
      climb = speed_mps * path.RoadGradeAt(at);
    }
    if (flying) support = 0.0;
  }
  return support;
}

double CrestCalmAt(const PlannedPath& path, double s, double speed_mps) {
  // Far enough ahead for the car to settle before it goes light.
  constexpr double kAheadSec = 0.35;
  constexpr int kSteps = 3;
  double least = 1.0;
  for (int step = 0; step <= kSteps; ++step) {
    least = std::min(least, RoadSupportAt(path,
                                          s + speed_mps * kAheadSec * step /
                                                  kSteps,
                                          speed_mps));
  }
  constexpr double kCalmFrom = 0.50;
  constexpr double kCalmFully = 0.15;
  return Clamp((kCalmFrom - least) / (kCalmFrom - kCalmFully), 0.0, 1.0);
}

int CrestBendOutside(const PlannedPath& path, double s, double speed_mps,
                     double support, double ahead_sec) {
  // Raced v0.69: a crest at 3,250 m in a bend of about 150 m on clockwise
  // Intermediate. Hairpin entries also have crests, but braking there is
  // handled as a corner.
  constexpr double kFastestBendKappa = 1.0 / 400.0;
  constexpr double kTightestBendKappa = 1.0 / 80.0;
  constexpr double kStepM = 4.0;
  if (!(speed_mps > 15.0) || !(ahead_sec > 0.0)) return 0;
  const double reach = std::max(30.0, speed_mps * ahead_sec);
  for (double ahead = 0.0; ahead <= reach; ahead += kStepM) {
    const double at = s + ahead;
    const double carried = 1.0 + speed_mps * speed_mps *
                                     path.VerticalCurvatureAt(at) /
                                     kGravityMps2;
    const double kappa = path.CurvatureAt(at);
    if (carried < support && std::abs(kappa) > kFastestBendKappa &&
        std::abs(kappa) < kTightestBendKappa) {
      return kappa > 0.0 ? -1 : 1;
    }
  }
  return 0;
}

double GripSteerLimit(double speed_mps, double yaw_into_turn_radps,
                      double spare, double max_steer, double from_mps,
                      double full_mps) {
  // Yaw rate per unit of steering that raced cars reach at speed. Their grip
  // peaks at 0.10-0.15 of steering in fast bends and falls by a quarter by 0.5.
  constexpr double kYawPerSteer = 7.5;
  if (!(spare > 0.0)) return max_steer;
  const double limit = std::min(
      max_steer, std::max(0.0, yaw_into_turn_radps) / kYawPerSteer + spare);
  const double share =
      Clamp((speed_mps - from_mps) / std::max(1.0, full_mps - from_mps), 0.0,
            1.0);
  return max_steer + share * (limit - max_steer);
}

double AlignedRequestMps(double speed_mps, double throttle, double brake) {
  // Raced logs: what the game's driver does with a request this far above or
  // below the car's speed. The ends are far enough out to stay there while the
  // car gains or loses speed between two updates.
  struct Point {
    double pedal;
    double over_mps;
  };
  constexpr Point kThrottle[] = {{0.0, -1.0}, {0.25, -0.25}, {0.4, 0.25},
                                 {0.6, 0.75}, {0.8, 1.35},   {0.9, 2.5},
                                 {0.95, 5.0}, {1.0, 15.0}};
  constexpr Point kBrake[] = {{0.0, -1.0}, {0.15, -1.75}, {0.3, -2.5},
                              {0.6, -3.5}, {0.85, -5.0},  {1.0, -12.0}};
  const auto over = [](const Point* points, std::size_t count, double pedal) {
    pedal = Clamp(pedal, 0.0, 1.0);
    for (std::size_t i = 1; i < count; ++i) {
      if (pedal > points[i].pedal) continue;
      const double share = (pedal - points[i - 1].pedal) /
                           (points[i].pedal - points[i - 1].pedal);
      return points[i - 1].over_mps +
             share * (points[i].over_mps - points[i - 1].over_mps);
    }
    return points[count - 1].over_mps;
  };
  const double net = Clamp(throttle, 0.0, 1.0) - Clamp(brake, 0.0, 1.0);
  const double difference = net >= 0.0 ? over(kThrottle, std::size(kThrottle), net)
                                       : over(kBrake, std::size(kBrake), -net);
  return std::max(0.0, speed_mps + difference);
}

double StraightCalmAt(const PlannedPath& path, double s, double speed_mps) {
  constexpr double kFromMps = 30.0;
  constexpr double kFullMps = 40.0;
  // Later than a driver would look: in simulation the car then turned in as
  // it always had. Giving the steering back sooner made it swing at turn-in.
  constexpr double kAheadSec = 0.5;
  // Sideways load of the line ahead at this speed.
  constexpr double kStraightMps2 = 3.0;
  constexpr double kBendMps2 = 6.0;
  constexpr double kStepM = 6.0;
  const double fast =
      Clamp((speed_mps - kFromMps) / (kFullMps - kFromMps), 0.0, 1.0);
  if (!(fast > 0.0)) return 0.0;
  double most = 0.0;
  const double reach = speed_mps * kAheadSec;
  for (double ahead = 0.0; ahead <= reach; ahead += kStepM) {
    most = std::max(most, std::abs(path.CurvatureAt(s + ahead)));
  }
  const double load = most * speed_mps * speed_mps;
  return fast *
         Clamp((kBendMps2 - load) / (kBendMps2 - kStraightMps2), 0.0, 1.0);
}

double WetGripShare(double wetness, double loss) {
  if (!std::isfinite(wetness)) return 1.0;
  return 1.0 - Clamp(wetness, 0.0, 1.0) * Clamp(loss, 0.0, 0.5);
}

double WetThrottleShare(double used, double lane_error_m, double speed_mps,
                        double cut, double lane_share, double wide_lift) {
  constexpr double kUsedFrom = 0.75;
  constexpr double kLaneFromM = 2.0;
  constexpr double kLaneFullM = 4.0;
  constexpr double kWideFullM = 7.0;
  constexpr double kSlowMps = 12.0;
  constexpr double kFastMps = 18.0;
  const auto part = [](double value, double from, double full) {
    return Clamp((value - from) / (full - from), 0.0, 1.0);
  };
  const double off = std::isfinite(lane_error_m) ? std::abs(lane_error_m) : 0.0;
  const double share = Clamp(lane_share, 0.0, 1.0);
  const double kept = share + (1.0 - share) * part(off, kLaneFromM, kLaneFullM);
  const double corner = std::isfinite(used) ? part(used, kUsedFrom, 1.0) : 0.0;
  const double wide = part(off, kLaneFullM, kWideFullM) *
                      part(speed_mps, kSlowMps, kFastMps);
  return (1.0 - Clamp(cut, 0.0, 1.0) * kept * corner) *
         (1.0 - Clamp(wide_lift, 0.0, 1.0) * wide);
}

double WetPlanSpeed(double speed_mps, double curvature, double wet_grip) {
  // Sideways load from which the tyres' grip decides the speed.
  constexpr double kCorneringMps2 = 10.0;
  if (!(wet_grip < 1.0)) return speed_mps;
  const double cornering =
      Clamp(std::abs(curvature) * speed_mps * speed_mps / kCorneringMps2, 0.0,
            1.0);
  return speed_mps *
         (1.0 - (1.0 - std::sqrt(std::max(0.0, wet_grip))) * cornering);
}

double CalmSteer(double steer, double calm, double spare, double road_curvature,
                 double speed_mps, double yaw_rate_radps, double kept,
                 double damping) {
  if (!(calm > 0.0)) return steer;
  // Yaw rate per unit of steering that raced cars reach at speed.
  constexpr double kYawPerSteer = 7.5;
  // Light tyres answer late. At full strength the corrections overshoot, and a
  // small swing has grown by the time the car takes off. Holding the wheels
  // still instead lets it grow on its own.
  const double road_yaw = speed_mps * road_curvature;
  const double road = road_yaw / kYawPerSteer;
  const double quiet =
      Clamp(road + kept * (steer - road) +
                damping * (road_yaw - yaw_rate_radps) / kYawPerSteer,
            road - spare, road + spare);
  return steer + std::min(calm, 1.0) * (quiet - steer);
}

bool IsContinuousAfterGap(double moved_m, double last_speed_mps) {
  // Recorded pauses of 2--57 s moved cars 2--18 m between log samples, while
  // restarts moved them 600+ m.
  return std::isfinite(moved_m) && std::isfinite(last_speed_mps) &&
         moved_m <= 6.0 + 0.30 * std::max(0.0, last_speed_mps);
}

double WrapLengthM(const PlannedPath& path) {
  // Far longer than any course, so that differences along it never wrap.
  constexpr double kNeverWrapsM = 1.0e9;
  return path.centerline().closed ? path.centerline().length : kNeverWrapsM;
}

bool IsRaceRestart(double moved_m, double last_speed_mps, double s,
                   double track_length_m, bool closed) {
  // Every one of 30 recorded restarts put cars between 60 m before the start
  // line and 30 m after it. The one mid-race respawn moved a car 24 m.
  constexpr double kGridBeforeLineM = 140.0;
  constexpr double kGridAfterLineM = 60.0;
  // A point-to-point course is measured from the rearmost car on its grid.
  constexpr double kOpenGridM = 160.0;
  if (IsContinuousAfterGap(moved_m, last_speed_mps)) return false;
  if (!closed) return std::isfinite(s) && s <= kOpenGridM;
  return std::isfinite(s) && (s <= kGridAfterLineM ||
                              s >= track_length_m - kGridBeforeLineM);
}

TrackGuide::TrackGuide(const PlannedPath* path, const TrackGuideConfig& config,
                       std::uint32_t driver_index, std::uint32_t race_seed)
    : path_(path),
      config_(config),
      rng_(SeededRng::ForDriver(static_cast<double>(race_seed),
                                static_cast<double>(driver_index))),
      lane_variation_(HashSeed(static_cast<double>(race_seed),
                               static_cast<double>(driver_index))) {
  traffic_scratch_.reserve(32);
}

void TrackGuide::Reset() {
  initialized_ = false;
  in_corner_ = false;
  lane_initialized_ = false;
  last_s_ = 0.0;
  lane_offset_m_ = 0.0;
  clear_share_ = 0.0;
  initial_center_offset_m_ = 0.0;
  home_center_offset_m_ = 0.0;
  lane_progress_m_ = 0.0;
  start_guard_over_ = false;
  lane_hold_progress_m_ = 0.0;
  last_written_center_offset_m_ = 0.0;
  output_speed_mps_ = 0.0;
  overtake_target_center_m_ = 0.0;
  overtake_start_progress_m_ = 0.0;
  has_last_written_lane_ = false;
  output_speed_initialized_ = false;
  overtake_committed_ = false;
  following_latched_ = false;
  in_company_ = false;
  held_up_sec_ = 0.0;
  object_lane_chosen_ = false;
  object_lane_m_ = 0.0;
  object_wait_sec_ = 0.0;
  object_shift_m_ = 0.0;
  object_steady_sec_ = 0.0;
  object_lag_m_ = 0.0;
  object_thread_ = ThreadPath{};
  course_known_ = false;
  course_angle_ = 0.0;
  heading_known_ = false;
  turn_rate_ = 0.0;
  race_pace_active_ = false;
  pace_trim_mps_ = 0.0;
  grip_watch_.Reset();
  corner_elapsed_sec_ = 0.0;
  active_mistake_ = DrivingMistake::kNone;
}

void TrackGuide::UpdateConfig(const TrackGuideConfig& config) {
  config_ = config;
}

bool TrackGuide::UsePlan(const PlannedPath* path) {
  if (path == nullptr || path_ == nullptr ||
      path->centerline().samples.size() != path_->centerline().samples.size() ||
      path->centerline().length != path_->centerline().length) {
    return false;
  }
  path_ = path;
  return true;
}

void TrackGuide::EnterCorner(double skill) {
  in_corner_ = true;
  corner_elapsed_sec_ = 0.0;
  active_mistake_ = DrivingMistake::kNone;
  ++corners_seen_;
  const double clamped_skill = Clamp(skill, 0.0, 1.0);
  if (clamped_skill >= 1.0) {
    return;
  }
  const double probability =
      Clamp(config_.mistake_rate_max, 0.0, 1.0) * (1.0 - clamped_skill);
  if (!rng_.Bool(probability)) {
    return;
  }
  ++mistakes_started_;
  active_mistake_ =
      rng_.Bool(Clamp(config_.mistake_fast_share, 0.0, 1.0))
          ? DrivingMistake::kTooFastEntry
          : DrivingMistake::kTooSlowExitCompromise;
}

TrackGuideOutput TrackGuide::Evaluate(const TrackGuideInput& input) {
  TrackGuideOutput output;
  if (path_ == nullptr || !std::isfinite(input.x) || !std::isfinite(input.y) ||
      !std::isfinite(input.speed_mps) || input.speed_mps < 0.0 ||
      !std::isfinite(input.dt_sec) || input.dt_sec < 0.0 ||
      input.dt_sec > 0.5) {
    return output;
  }

  bool globally_reprojected = false;
  PathProjection projection =
      initialized_ ? path_->Project(Vec2{input.x, input.y}, last_s_, 32)
                   : path_->ProjectAnywhere(
                         Vec2{input.x, input.y},
                         Vec2{input.heading_x, input.heading_y});
  if (initialized_ &&
      (!std::isfinite(projection.distance_m) ||
       projection.distance_m > config_.maximum_path_distance_m)) {
    const PathProjection global =
        path_->ProjectAnywhere(Vec2{input.x, input.y},
                               Vec2{input.heading_x, input.heading_y});
    if (!std::isfinite(global.distance_m) ||
        global.distance_m > config_.maximum_path_distance_m) {
      return output;
    }
    // A respawn or large correction moved the vehicle far from its previous
    // progress hint. Restart corner tracking from the globally projected point.
    projection = global;
    globally_reprojected = true;
    in_corner_ = false;
    corner_elapsed_sec_ = 0.0;
    active_mistake_ = DrivingMistake::kNone;
  }
  if (!std::isfinite(projection.s) || !std::isfinite(projection.e) ||
      !std::isfinite(projection.distance_m) ||
      projection.distance_m > config_.maximum_path_distance_m) {
    return output;
  }

  if (!path_->centerline().closed &&
      projection.s >= path_->centerline().length - kOpenCourseEndM) {
    return output;
  }

  const bool single_file = config_.narrow_ahead && path_->single_file_gaps();
  const bool initialize_lane_output = !lane_initialized_;
  if (!lane_initialized_) {
    const double base_at_position = path_->SampleAt(projection.s).n;
    initial_center_offset_m_ = projection.e + base_at_position;
    const bool alternate = (lane_variation_ & 1u) != 0u;
    if (initial_center_offset_m_ < -1.5) {
      home_center_offset_m_ = alternate ? -3.4 : -1.2;
    } else if (initial_center_offset_m_ > 0.8) {
      home_center_offset_m_ = alternate ? 3.4 : 1.2;
    } else {
      home_center_offset_m_ = alternate ? 1.2 : -1.2;
    }
    lane_progress_m_ = 0.0;
    lane_hold_progress_m_ = 0.0;
    lane_initialized_ = true;
  } else if (!globally_reprojected) {
    const double progress_delta =
        WrapSigned(projection.s - last_s_, WrapLengthM(*path_));
    if (progress_delta > 0.0 && progress_delta < 30.0) {
      lane_progress_m_ += progress_delta;
    }
  }
  // In formation the cars stay in their columns. Moving them all to the racing
  // line there squeezed the pack into one lane (v0.79, Basic loop).
  const bool hold_column = config_.hold_grid_columns && input.in_formation;
  if (hold_column) lane_hold_progress_m_ = lane_progress_m_;
  initialized_ = true;
  last_s_ = projection.s;
  if (!race_pace_active_ &&
      lane_progress_m_ >= config_.race_command_start_distance_m &&
      input.speed_mps >= config_.race_command_min_speed_mps) {
    race_pace_active_ = true;
  }
  const double level = Clamp(input.skill, 0.0, 1.0);
  const double skill = config_.skill_is_pace ? 1.0 : level;
  const double aggression = Clamp(input.aggression, 0.0, 1.0);
  const double aggression_risk =
      config_.skill_is_pace ? 0.0 : config_.aggression_risk;
  if (skill >= 1.0 && active_mistake_ != DrivingMistake::kNone) {
    active_mistake_ = DrivingMistake::kNone;
  }

  const double corner_probe_s =
      projection.s + config_.corner_probe_base_m +
      std::max(0.0, input.speed_mps) * config_.corner_probe_time_sec;
  const double probe_kappa = std::abs(path_->CurvatureAt(corner_probe_s));
  const bool curvature_active = probe_kappa >= config_.corner_enter_kappa;
  if (!in_corner_ && curvature_active) {
    EnterCorner(skill);
    output.entered_corner = true;
  } else if (in_corner_) {
    corner_elapsed_sec_ += input.dt_sec;
    if (probe_kappa < config_.corner_exit_kappa ||
        corner_elapsed_sec_ > 12.0) {
      in_corner_ = false;
      corner_elapsed_sec_ = 0.0;
      active_mistake_ = DrivingMistake::kNone;
    }
  }

  const double preview_scale =
      config_.preview_skill_floor +
      (1.0 - config_.preview_skill_floor) * skill;
  const double preview_s =
      projection.s + std::max(0.0, input.speed_mps) *
                          config_.speed_preview_sec * preview_scale;
  const double plan_share = Clamp(config_.grip_speed_plan, 0.0, 1.0);
  const double pace_share = Clamp(config_.pace_speed_plan, 0.0, 1.0) * skill;
  const double caution_share =
      Clamp(config_.corner_caution, 0.0, 1.0) *
      (config_.skill_is_pace ? CautionForLapLoss(LapLossForSkill(level))
                             : 1.0 - level);
  if (config_.pace_clear_gain > 0.0) {
    double clear = 1.0;
    const double length = WrapLengthM(*path_);
    const double span =
        std::max(1.0, config_.clear_far_m - config_.clear_near_m);
    for (std::size_t index = 0;
         input.traffic != nullptr && index < input.traffic_count; ++index) {
      if (!std::isfinite(input.traffic[index].s)) continue;
      const double gap = WrapSigned(input.traffic[index].s - projection.s, length);
      clear = std::min(
          clear, gap >= 0.0
                     ? (gap - config_.clear_near_m) / span
                     : (-gap - kClearBehindNearM) /
                           (kClearBehindFarM - kClearBehindNearM));
    }
    const double change = Clamp(clear, 0.0, 1.0) - clear_share_;
    clear_share_ += Clamp(change, -kClearFallPerSec * input.dt_sec,
                          kClearRisePerSec * input.dt_sec);
  } else {
    clear_share_ = 0.0;
  }
  output.wet_grip = WetGripShare(
      input.road_wetness,
      path_->centerline().closed && config_.wet_grip_loss_circuit > 0.0
          ? config_.wet_grip_loss_circuit
          : config_.wet_grip_loss);
  const double wetness =
      std::isfinite(input.road_wetness) ? Clamp(input.road_wetness, 0.0, 1.0)
                                        : 0.0;
  const auto wet_place_share = [&](double s) {
    return 1.0 - wetness * (1.0 - path_->WetPlaceShareAt(s));
  };
  const auto plan_speed = [&](double s) {
    double speed = path_->VCapAt(s);
    if (plan_share > 0.0) speed += plan_share * (path_->GripVCapAt(s) - speed);
    if (pace_share > 0.0) {
      double pace = path_->PaceVCapAt(s);
      if (clear_share_ > 0.0) {
        pace += clear_share_ * (path_->ClearVCapAt(s) - pace);
      }
      speed += pace_share * (pace - speed);
    }
    if (caution_share > 0.0) {
      speed += caution_share * std::min(0.0, path_->CautiousVCapAt(s) - speed);
    }
    if (output.wet_grip < 1.0) {
      speed = WetPlanSpeed(speed, path_->CurvatureAt(s), output.wet_grip) *
              wet_place_share(s);
    }
    return speed;
  };
  const double profile_speed = plan_speed(preview_s);
  constexpr double kPlanSlopeM = 8.0;
  const double profile_speed_after = plan_speed(preview_s + kPlanSlopeM);
  const double planned_decel =
      std::max(0.0, (profile_speed * profile_speed -
                     profile_speed_after * profile_speed_after) /
                        (2.0 * kPlanSlopeM));

  const double target_a_s = projection.s + config_.lookahead_a_m;
  const double target_b_s = projection.s + config_.lookahead_b_m;
  const PlannedPathSample sample_a = path_->SampleAt(target_a_s);
  const PlannedPathSample sample_b = path_->SampleAt(target_b_s);
  const LaneBounds lane_bounds =
      path_->LaneBoundsAt(target_a_s, LaneEdgeMargin(config_, *path_));
  // Lateral planning frame. With racing_line_home, positions are measured from
  // the racing line so that a constant value follows it through every corner.
  // Otherwise they are centerline offsets, as in v0.26.
  const bool on_line = config_.racing_line_home;
  const auto frame_origin = [&](double s) {
    return on_line ? path_->OffsetAt(s) : 0.0;
  };
  const double frame_a = on_line ? sample_a.n : 0.0;
  const double center_min =
      lane_bounds.minimum_offset_m + sample_a.n - frame_a;
  const double center_max =
      lane_bounds.maximum_offset_m + sample_a.n - frame_a;
  const double blend_progress =
      lane_progress_m_ -
      (lane_hold_progress_m_ > 0.0
           ? lane_hold_progress_m_
           : std::max(0.0, config_.lane_blend_start_distance_m));
  const double blend = Smoothstep(
      Clamp(config_.lane_blend_distance_m > 1e-6
                ? blend_progress / config_.lane_blend_distance_m
                : 1.0,
            0.0, 1.0));
  double home_center =
      on_line ? 0.0 : Clamp(home_center_offset_m_, center_min, center_max);
  if (on_line && config_.company_lane_split_m > 0.0) {
    // Alone, drive the line. In company, run one of two parallel lanes beside
    // it, so a pack can race side by side instead of queueing on one line. The
    // pair shifts together where the corridor has no room on one side.
    const double radius =
        config_.company_radius_m + (in_company_ ? kCompanyHysteresisM : 0.0);
    in_company_ = false;
    for (std::size_t index = 0;
         input.traffic != nullptr && index < input.traffic_count; ++index) {
      const double other_s = input.traffic[index].s;
      if (std::isfinite(other_s) &&
          std::abs(TrackDelta(projection.s, other_s,
                              WrapLengthM(*path_))) < radius) {
        in_company_ = true;
        break;
      }
    }
    if (in_company_) {
      const double half = config_.company_lane_split_m * 0.5;
      const double pair_center =
          center_max - center_min > 2.0 * half
              ? Clamp(0.0, center_min + half, center_max - half)
              : (center_min + center_max) * 0.5;
      home_center = Clamp(
          pair_center + (home_center_offset_m_ >= 0.0 ? half : -half),
          center_min, center_max);
    }
  }
  double desired_center =
      Lerp(initial_center_offset_m_ - frame_a, home_center, blend);
  bool native_lateral_used = false;
  std::optional<double> native_center_offset;
  // The native targets mostly echo where the car already is, so on a shared
  // racing line they would push it further off line instead of avoiding anyone.
  if (!on_line && input.has_native_targets &&
      std::isfinite(input.native_a_x) &&
      std::isfinite(input.native_a_y) && std::isfinite(input.native_b_x) &&
      std::isfinite(input.native_b_y)) {
    const PathProjection native_a = path_->Project(
        Vec2{input.native_a_x, input.native_a_y}, target_a_s, 32);
    const PathProjection native_b = path_->Project(
        Vec2{input.native_b_x, input.native_b_y}, target_b_s, 32);
    const double max_distance = config_.maximum_native_target_distance_m;
    const bool a_valid = std::isfinite(native_a.distance_m) &&
                         native_a.distance_m <= max_distance &&
                         std::isfinite(native_a.e);
    const bool b_valid = std::isfinite(native_b.distance_m) &&
                         native_b.distance_m <= max_distance &&
                         std::isfinite(native_b.e);
    if (a_valid && b_valid) {
      const double weight = Clamp(config_.native_primary_weight, 0.0, 1.0);
      const double a_center =
          native_a.e + path_->SampleAt(native_a.s).n;
      const double b_center =
          native_b.e + path_->SampleAt(native_b.s).n;
      native_center_offset = a_center * weight + b_center * (1.0 - weight);
      native_lateral_used = true;
    } else if (a_valid) {
      native_center_offset =
          native_a.e + path_->SampleAt(native_a.s).n;
      native_lateral_used = true;
    } else if (b_valid) {
      native_center_offset =
          native_b.e + path_->SampleAt(native_b.s).n;
      native_lateral_used = true;
    }
  }
  if (native_center_offset.has_value() && has_last_written_lane_ &&
      std::abs(*native_center_offset - last_written_center_offset_m_) < 0.2) {
    // Some callers invoke the speed setter more than once per native update.
    // Ignoring an unchanged copy prevents feeding our previous write back into
    // the avoidance term and walking the lane toward the corridor boundary.
    native_center_offset.reset();
    native_lateral_used = false;
  }
  if (native_center_offset.has_value()) {
    desired_center += blend * std::max(0.0, config_.native_lateral_weight) *
                      Clamp(*native_center_offset, -2.5, 2.5);
  }
  std::vector<TrafficObservation>& traffic = traffic_scratch_;
  const TrafficObservation* traffic_data = input.traffic;
  std::size_t traffic_count = input.traffic != nullptr ? input.traffic_count : 0;
  TrackGuideConfig traffic_config = config_;
  std::uint32_t lane_variation = lane_variation_;
  if (traffic_count > 0) {
    traffic.assign(input.traffic, input.traffic + traffic_count);
    traffic_data = traffic.data();
    // This driver brakes with its own plan where the car ahead is braking, so
    // only braking beyond the plan there is a warning. Without this the whole
    // queue braked when its leader did (simulated: lap one 8% slower).
    const double own_share =
        (1.0 - config_.pace_skill_loss * (1.0 - skill)) *
        (1.0 + (aggression - 0.5) * 2.0 * aggression_risk) *
        (config_.learn_car_grip && std::isfinite(input.car_grip)
             ? std::sqrt(Clamp(input.car_grip, 0.5, 2.0))
             : 1.0);
    for (TrafficObservation& other : traffic) {
      if (!std::isfinite(other.s) || !(other.decel_mps2 > 0.0)) continue;
      const double here = plan_speed(other.s) * own_share;
      const double later = plan_speed(other.s + kPlanSlopeM) * own_share;
      const double plan_decel =
          std::max(0.0, (here * here - later * later) / (2.0 * kPlanSlopeM));
      other.decel_mps2 =
          std::max(0.0, other.decel_mps2 - plan_decel - kBrakeLightsSpareMps2);
    }
  }
  if (on_line) {
    for (TrafficObservation& other : traffic) {
      if (std::isfinite(other.s)) other.center_offset_m -= frame_origin(other.s);
    }
    // Everyone's lane is the same line, so a pass has to clear a car on it.
    const double clearance =
        std::max(1.0, config_.traffic_lateral_clearance_m) + 0.1;
    traffic_config.traffic_lane_shift_m =
        std::max(config_.traffic_lane_shift_m, clearance + 0.1);
    // Finish a pass on the side it started on.
    if (std::abs(lane_offset_m_) > 0.8) {
      lane_variation = lane_offset_m_ > 0.0 ? 2u : 0u;
    }
    const auto keep_clear = [&](double lateral) {
      return KeepClearOfAlongside(
          projection.s, input.speed_mps, projection.e, lateral, center_min,
          center_max, clearance, WrapLengthM(*path_), traffic_data,
          traffic_count, (lane_variation_ & 1u) != 0u);
    };
    desired_center = keep_clear(desired_center);
    if (overtake_committed_) {
      overtake_target_center_m_ = keep_clear(overtake_target_center_m_);
    }
  }
  const int crest_outside =
      in_corner_ || !(config_.crest_lane_hold_m >= 0.0)
          ? 0
          : CrestBendOutside(*path_, projection.s, input.speed_mps,
                             config_.crest_lane_support,
                             config_.crest_lane_ahead_sec);
  // Nothing drives near him: then the gaps between vehicles stay where they are
  // and a pass can use them. Among moving ones the same freedom hit more of them.
  bool road_quiet = true;
  for (std::size_t index = 0;
       on_line && input.objects != nullptr && index < input.object_count;
       ++index) {
    const RoadObject& object = input.objects[index];
    if (!std::isfinite(object.s) ||
        std::hypot(object.along_mps, object.lateral_mps) < kPassStandingMps) {
      continue;
    }
    const double gap = TrackDelta(projection.s, object.s, WrapLengthM(*path_));
    if (gap > -kPassMovingBehindM &&
        gap < kPassMovingAheadSec * std::max(15.0, input.speed_mps)) {
      road_quiet = false;
      break;
    }
  }
  TrafficPlan traffic_plan;
  traffic_plan.desired_center_offset_m = desired_center;
  if (input.traffic != nullptr && input.traffic_count > 0 && !hold_column &&
      lane_progress_m_ >= config_.traffic_start_distance_m) {
    // Somebody slower is still next to him or just ahead, out of his lane.
    const auto still_passing = [&]() {
      const double own = projection.e + path_->SampleAt(projection.s).n -
                         frame_origin(projection.s);
      for (std::size_t index = 0; index < traffic_count; ++index) {
        const TrafficObservation& other = traffic_data[index];
        if (!std::isfinite(other.s)) continue;
        const double gap =
            TrackDelta(projection.s, other.s, WrapLengthM(*path_));
        if (gap > -kPassDoneM && gap < kPassStillM &&
            other.speed_mps < input.speed_mps + 1.0 &&
            std::abs(other.center_offset_m - own) > kPassBesideM &&
            std::abs(other.center_offset_m - own) < 6.0) {
          return true;
        }
      }
      return false;
    };
    const double commit_distance = std::max(
        {5.0, config_.traffic_overtake_commit_m,
         std::max(0.0, input.speed_mps)});
    if (overtake_committed_ &&
        ((lane_progress_m_ - overtake_start_progress_m_ >= commit_distance &&
          !(config_.pass_to_the_end && road_quiet && still_passing())) ||
         // Held up at walking pace, the move has failed. Distance would never
         // end it, so look for another way round.
         (following_latched_ && input.speed_mps < kObstacleSpeedMps))) {
      overtake_committed_ = false;
    }
    // Avoid planning a fresh lane move into an imminent sharp corner. The
    // window is deliberately short: the previous 40--60 m blanket suppressed
    // almost every pass on this circuit and produced convoys.
    bool allow_new_overtake = !in_corner_;
    const double pass_window_m =
        std::max(18.0, 10.0 + std::max(0.0, input.speed_mps) * 0.45);
    const double future_corner_kappa = config_.corner_enter_kappa;
    for (double ahead = 6.0; ahead <= pass_window_m && allow_new_overtake;
         ahead += 4.0) {
      if (std::abs(path_->CurvatureAt(projection.s + ahead)) >=
          future_corner_kappa) {
        allow_new_overtake = false;
      }
    }
    if (single_file &&
        NarrowWithin(*path_, projection.s, input.speed_mps * kNarrowPassSec,
                     LaneEdgeMargin(config_, *path_))) {
      allow_new_overtake = false;  // One at a time through there.
    }
    // Held up: the car ahead sets his speed, though his plan allows more. What
    // it allows less the margin is what the other has to be slower than.
    const double held_up_pace =
        config_.pass_from_held_mps > 0.0 && following_latched_ && road_quiet &&
                input.speed_mps > held_at_mps_ - kHeldAtMps
            ? plan_speed(projection.s) *
                      (config_.learn_car_grip && std::isfinite(input.car_grip)
                           ? std::sqrt(Clamp(input.car_grip, 0.5, 2.0))
                           : 1.0) -
                  config_.pass_from_held_mps
            : 0.0;
    // Behind a car he does not see what drives in front of it, so among vehicles
    // that move he keeps his distance.
    if (!road_quiet) traffic_config.follow_close = 0.0;
    traffic_plan = PlanTraffic(
        projection.s, input.speed_mps,
        projection.e + path_->SampleAt(projection.s).n -
            frame_origin(projection.s),
        desired_center, center_min, center_max,
        WrapLengthM(*path_), traffic_data, traffic_count,
        traffic_config, aggression, lane_variation, allow_new_overtake,
        overtake_committed_,
        overtake_target_center_m_, following_latched_,
        config_.pass_sees_objects && on_line && input.objects != nullptr
            ? RoadAhead{&*path_, input.objects, input.object_count}
            : RoadAhead{},
        held_up_pace);
    if (traffic_plan.overtaking && !overtake_committed_) {
      overtake_committed_ = true;
      overtake_target_center_m_ = traffic_plan.desired_center_offset_m;
      overtake_start_progress_m_ = lane_progress_m_;
    }
    desired_center = traffic_plan.desired_center_offset_m;
    if (config_.wreck_caution > 0.0) {
      const double own_lateral = projection.e +
                                 path_->SampleAt(projection.s).n -
                                 frame_origin(projection.s);
      for (std::size_t index = 0; index < traffic_count; ++index) {
        if (!std::isfinite(traffic_data[index].s)) continue;
        SlowForWreck(projection.s, input.speed_mps, own_lateral, desired_center,
                     WrapLengthM(*path_), traffic_data[index],
                     plan_speed(traffic_data[index].s),
                     Clamp(config_.wreck_caution, 0.0, 1.0),
                     config_.wreck_clear_m, &traffic_plan);
      }
    }
    following_latched_ = traffic_plan.following;
    held_at_mps_ = traffic_plan.speed_cap_mps;
    if (input.speed_mps >= kHeldUpReleaseMps) {
      held_up_sec_ = 0.0;
    } else if (traffic_plan.following && input.speed_mps < kHeldUpSpeedMps) {
      held_up_sec_ += input.dt_sec;
    }
    if (held_up_sec_ >= kHeldUpPatienceSec) {
      traffic_plan.speed_cap_mps =
          std::max(traffic_plan.speed_cap_mps, kHeldUpCreepMps);
    }
  } else {
    overtake_committed_ = false;
    following_latched_ = false;
    held_up_sec_ = 0.0;
  }
  if (crest_outside != 0) {
    // Positions here are in the planning frame; the line sits at this offset.
    const double line = sample_a.n - frame_a;
    const double hold = config_.crest_lane_hold_m;
    desired_center = crest_outside < 0
                         ? std::max(desired_center, line - hold)
                         : std::min(desired_center, line + hold);
  }
  // A car may start outside the lanes, but a column held for a whole formation
  // has to follow the road where it narrows.
  constexpr double kColumnToleranceEndsM = 60.0;
  const double startup_tolerance =
      (1.0 - blend) * 4.0 *
      (lane_hold_progress_m_ > 0.0
           ? Clamp(1.0 - lane_progress_m_ / kColumnToleranceEndsM, 0.0, 1.0)
           : 1.0);
  desired_center = Clamp(desired_center, center_min - startup_tolerance,
                         center_max + startup_tolerance);
  const double desired_lane_offset = desired_center + frame_a - sample_a.n;
  const double allowed_min = lane_bounds.minimum_offset_m - startup_tolerance;
  const double allowed_max = lane_bounds.maximum_offset_m + startup_tolerance;
  if (initialize_lane_output) {
    lane_offset_m_ = Clamp(desired_lane_offset, allowed_min, allowed_max);
  } else {
    const double max_change =
        std::max(0.0, config_.lane_change_rate_mps) * input.dt_sec;
    lane_offset_m_ = Clamp(
        lane_offset_m_ +
            Clamp(desired_lane_offset - lane_offset_m_, -max_change,
                  max_change),
        allowed_min, allowed_max);
  }
  // Ordinary vehicles. The lane above is about racers; this moves aside from it
  // for as long as something is in the way.
  ObjectPlan object_plan;
  bool object_passing = false;
  if (config_.object_thread &&
      std::hypot(input.heading_x, input.heading_y) > 0.5) {
    const double heading = std::atan2(input.heading_y, input.heading_x);
    const double dx = input.x - course_from_.x;
    const double dy = input.y - course_from_.y;
    const double moved = std::hypot(dx, dy);
    if (!course_known_ || moved > 6.0) {
      course_angle_ = 0.0;
    } else if (moved >= kCourseStepM) {
      const double half_turn = 0.5 * TurnBetween(course_heading_, heading);
      const double angle = Clamp(
          TurnBetween(course_heading_ + half_turn, std::atan2(dy, dx)), -0.3,
          0.3);
      course_angle_ += 0.5 * (angle - course_angle_);
    }
    if (!course_known_ || moved >= kCourseStepM) {
      course_from_ = Vec2{input.x, input.y};
      course_heading_ = heading;
      course_known_ = true;
    }
  }
  if (config_.avoid_objects && on_line && !hold_column &&
      input.objects != nullptr && input.object_count > 0) {
    ObjectView view;
    view.s = projection.s;
    view.speed_mps = input.speed_mps;
    view.offset_m = projection.e + path_->SampleAt(projection.s).n;
    view.lane_m = lane_offset_m_ + object_shift_m_;
    view.wanted_lane_m = lane_offset_m_;
    view.chosen = object_lane_chosen_;
    view.chosen_lane_m = object_lane_m_;
    view.edge_margin_m = LaneEdgeMargin(config_, *path_);
    view.lag_m = object_lag_m_;
    view.ease_off = config_.object_ease_off;
    view.thread = config_.object_thread;
    view.thread_moving = config_.object_thread_moving;
    view.thread_driving = config_.object_thread_driving;
    view.pass_ease = config_.object_pass_ease;
    view.thread_last = static_cast<int>(config_.object_thread_last + 0.5);
    view.passing = overtake_committed_ && road_quiet;
    object_passing = view.passing && config_.object_pass_racer > 0.0;
    // A pass is a new decision. From then on he keeps to what he chooses.
    if (object_passing && !object_passing_) view.chosen = false;
    view.pass_racer = config_.object_pass_racer;
    if (config_.object_pass_look_sec > 0.0) {
      view.pass_look_sec = config_.object_pass_look_sec;
    }
    if (view.thread) {
      view.thread_kept = object_thread_;
      view.grip = output.wet_grip;
      const PlannedPathSample& at = sample_a.s == projection.s
                                        ? sample_a
                                        : path_->SampleAt(projection.s);
      const double along =
          input.heading_x * at.n_y - input.heading_y * at.n_x;
      if (along > 0.2) {
        view.slope =
            (input.heading_x * at.n_x + input.heading_y * at.n_y) / along;
      }
    }
    if (single_file) FindNarrow(*path_, &view);
    object_plan = PlanRoundObjects(
        *path_, view, input.objects, input.object_count, input.traffic,
        input.traffic != nullptr ? input.traffic_count : 0);
    if (input.speed_mps >= kHeldUpReleaseMps) {
      object_wait_sec_ = 0.0;
    } else if (object_plan.blocked && input.speed_mps < kHeldUpSpeedMps) {
      object_wait_sec_ += input.dt_sec;
    }
    if (object_wait_sec_ >= kHeldUpPatienceSec) {
      // No way past, and nobody moves. Push through at walking pace.
      object_plan.speed_cap_mps =
          std::max(object_plan.speed_cap_mps, kHeldUpCreepMps);
      object_plan.brake_decel_mps2 = 0.0;
    }
    traffic_plan.speed_cap_mps =
        std::min(traffic_plan.speed_cap_mps, object_plan.speed_cap_mps);
    traffic_plan.brake_decel_mps2 =
        std::max(traffic_plan.brake_decel_mps2, object_plan.brake_decel_mps2);
  } else {
    object_wait_sec_ = 0.0;
  }
  object_passing_ = object_passing;
  object_thread_ = object_plan.thread;
  object_lane_chosen_ = object_plan.active;
  object_lane_m_ = object_plan.lane_m;
  {
    const bool threading = object_plan.thread.count != 0;
    const double wanted =
        object_plan.active ? object_plan.lane_m - lane_offset_m_ : 0.0;
    double rate = object_plan.active ? config_.object_lane_rate_mps
                                     : config_.lane_change_rate_mps;
    // On his way past a racer there is no hurry unless something is in the way:
    // a pass at the pace of an escape spun cars in the wet.
    if (config_.pass_lane_rate_mps > 0.0 && object_passing &&
        !object_plan.blocked) {
      rate = std::min(rate, config_.pass_lane_rate_mps);
    }
    const double most = rate * input.dt_sec;
    const double move = Clamp(wanted - object_shift_m_, -most, most);
    // The path starts from where the car is, so there is nothing to ease into.
    object_shift_m_ = threading ? wanted : object_shift_m_ + move;
    object_steady_sec_ = !threading &&
                                 (std::abs(move) < 0.5 * most || most <= 0.0)
                             ? object_steady_sec_ + input.dt_sec
                             : 0.0;
    double lag = 0.0;
    if (object_plan.active && object_steady_sec_ > kLaneSettledSec) {
      const LaneBounds bounds =
          path_->LaneBoundsAt(projection.s, LaneEdgeMargin(config_, *path_));
      const double lane = lane_offset_m_ + object_shift_m_;
      lag = Clamp(projection.e + path_->SampleAt(projection.s).n -
                      path_->OffsetAt(projection.s) -
                      (bounds.minimum_offset_m <= bounds.maximum_offset_m
                           ? Clamp(lane, bounds.minimum_offset_m,
                                   bounds.maximum_offset_m)
                           : lane),
                  -kMostLagM, kMostLagM);
    }
    object_lag_m_ += (lag - object_lag_m_) *
                     (1.0 - std::exp(-input.dt_sec / kLagSmoothSec));
  }
  if (single_file && on_line && !hold_column) {
    // Whatever moved us aside, the car has to fit through what comes first.
    const LaneBounds room = RoomThroughNarrows(
        *path_, projection.s, input.speed_mps, LaneEdgeMargin(config_, *path_),
        config_.narrowing_return_mps);
    lane_offset_m_ =
        Clamp(lane_offset_m_, room.minimum_offset_m - startup_tolerance,
              room.maximum_offset_m + startup_tolerance);
    object_shift_m_ = Clamp(
        object_shift_m_,
        room.minimum_offset_m - startup_tolerance - lane_offset_m_,
        room.maximum_offset_m + startup_tolerance - lane_offset_m_);
  }
  const double pace = 1.0 - config_.pace_skill_loss * (1.0 - skill);
  const double aggression_factor =
      1.0 + (aggression - 0.5) * 2.0 * aggression_risk;
  // Corner speed goes with the square root of grip. Braking distances follow,
  // because the whole plan is scaled.
  const double grip_speed =
      config_.learn_car_grip && std::isfinite(input.car_grip)
          ? std::sqrt(Clamp(input.car_grip, 0.5, 2.0))
          : 1.0;
  const double driver_share = pace * aggression_factor * grip_speed;
  double mistake_share = 1.0;
  if (active_mistake_ == DrivingMistake::kTooFastEntry) {
    mistake_share = 1.0 + config_.mistake_fast_gain * config_.mistake_severity;
  } else if (active_mistake_ == DrivingMistake::kTooSlowExitCompromise) {
    mistake_share = std::max(
        0.0, 1.0 - config_.mistake_slow_loss * config_.mistake_severity);
  }
  double target_speed = profile_speed * pace * aggression_factor;
  target_speed *= grip_speed;
  target_speed *= mistake_share;
  if (config_.brake_to_plan > 0.0) {
    double needed = 0.0;
    for (double ahead = kBrakePlanFirstM; ahead <= kBrakePlanLastM;
         ahead += kBrakePlanStepM) {
      const double planned =
          plan_speed(projection.s + ahead) * driver_share * mistake_share +
          kBrakePlanSpareMps;
      if (planned >= input.speed_mps) continue;
      const double distance = std::max(
          kBrakePlanFirstM, ahead - input.speed_mps * kBrakePlanDelaySec);
      needed = std::max(needed, (input.speed_mps * input.speed_mps -
                                 planned * planned) /
                                    (2.0 * distance));
    }
    output.needed_decel_mps2 = Clamp(config_.brake_to_plan, 0.0, 1.0) * needed;
  }
  if (std::isfinite(traffic_plan.speed_cap_mps)) {
    target_speed = std::min(target_speed, traffic_plan.speed_cap_mps);
  }
  if (!output_speed_initialized_) {
    output_speed_mps_ = target_speed;
    output_speed_initialized_ = true;
  } else if (input.dt_sec > 0.0) {
    const double maximum_increase =
        std::max(0.0, config_.speed_accel_rate_mps2) * input.dt_sec;
    const double maximum_decrease =
        std::max(0.0, config_.speed_decel_rate_mps2) * input.dt_sec;
    output_speed_mps_ += Clamp(target_speed - output_speed_mps_,
                               -maximum_decrease, maximum_increase);
  }
  target_speed = output_speed_mps_;

  output.active = true;
  output.in_corner = in_corner_;
  output.s = projection.s;
  output.lateral_error_m = projection.e;
  output.path_distance_m = projection.distance_m;
  output.profile_speed_mps = profile_speed;
  const bool traffic_sets_speed =
      std::isfinite(traffic_plan.speed_cap_mps) &&
      traffic_plan.speed_cap_mps < profile_speed * grip_speed;
  output.planned_decel_mps2 =
      traffic_sets_speed
          ? 0.0
          : Clamp(config_.brake_feedforward, 0.0, 1.0) * planned_decel *
                (grip_speed * grip_speed);
  output.clear_share = clear_share_;
  output.course_brake_scale =
      config_.brake_late_by_course ? path_->brake_scale() : 1.0;
  output.throttle_gain =
      Lerp(kOriginalThrottleGain, config_.throttle_gain, skill);
  output.target_speed_mps = Clamp(target_speed, 0.0, 120.0);
  output.lane_offset_m = lane_offset_m_ + object_shift_m_;
  output.traffic_speed_cap_mps =
      std::isfinite(traffic_plan.speed_cap_mps)
          ? traffic_plan.speed_cap_mps
          : 120.0;
  output.native_lateral_used = native_lateral_used;
  output.traffic_following = traffic_plan.following;
  output.traffic_overtaking = traffic_plan.overtaking;
  output.avoiding_object = object_plan.active;
  output.object_blocked = object_plan.blocked;
  output.object_front_m = object_plan.object_front_m;
  output.object_lane_m = object_plan.object_lane_m;
  output.object_along_mps = object_plan.object_along_mps;
  output.object_shift_m = object_shift_m_;
  output.traffic_decel_mps2 =
      Clamp(config_.traffic_brake_share, 0.0, 1.0) *
      traffic_plan.brake_decel_mps2;
  bool nearby_traffic = false;
  if (input.traffic != nullptr) {
    const double clear_radius =
        std::max(0.0, config_.pace_boost_clear_radius_m);
    for (std::size_t index = 0; index < input.traffic_count; ++index) {
      const TrafficObservation& other = input.traffic[index];
      if (!std::isfinite(other.s)) continue;
      if (std::abs(TrackDelta(projection.s, other.s,
                              WrapLengthM(*path_))) < clear_radius) {
        nearby_traffic = true;
        break;
      }
    }
  }
  const bool pace_eligible =
      race_pace_active_ && !in_corner_ && !curvature_active &&
      !traffic_plan.following && !traffic_plan.overtaking && !nearby_traffic;
  if (config_.pace_trim_integral_gain > 1e-9) {
    const double release =
        std::max(0.0, config_.pace_trim_release_rate_mps2) * input.dt_sec;
    if (pace_eligible) {
      const double deficit = output_speed_mps_ - input.speed_mps -
                             std::max(0.0, config_.pace_trim_deadband_mps);
      if (deficit > 0.0) {
        pace_trim_mps_ += config_.pace_trim_integral_gain * deficit *
                          input.dt_sec;
      } else if (input.speed_mps >
                 output_speed_mps_ + config_.pace_trim_deadband_mps) {
        pace_trim_mps_ = std::max(0.0, pace_trim_mps_ - release);
      }
      pace_trim_mps_ = Clamp(pace_trim_mps_, 0.0,
                             std::max(0.0, config_.pace_trim_max_mps));
    } else {
      pace_trim_mps_ = std::max(0.0, pace_trim_mps_ - release);
    }
  }
  output.full_speed_control = pace_eligible;
  output.pace_boost_fraction =
      Clamp(config_.pace_boost_fraction, 0.0, 1.0);
  output.pace_boost_max_mps = std::max(0.0, config_.pace_boost_max_mps);
  output.pace_trim_mps = pace_trim_mps_;
  output.pace_trim_active = config_.pace_trim_integral_gain > 1e-9;
  output.mistake = active_mistake_;
  output.point_a = PlannedPathPoint{
      sample_a.x + lane_offset_m_ * sample_a.n_x,
      sample_a.y + lane_offset_m_ * sample_a.n_y, sample_a.z, sample_a.s,
      sample_a.n + lane_offset_m_};
  output.point_b = PlannedPathPoint{
      sample_b.x + lane_offset_m_ * sample_b.n_x,
      sample_b.y + lane_offset_m_ * sample_b.n_y, sample_b.z, sample_b.s,
      sample_b.n + lane_offset_m_};
  // Commanded lane offset from the racing line at another station. A racing
  // line offset holds everywhere; a fixed lane has to be re-expressed against
  // the line at that station, or it drifts by however far the line moved.
  const bool threading = object_plan.thread.count != 0;
  const auto lane_offset_at = [&](double s) {
    const double offset =
        threading ? ThreadOffsetAt(object_plan.thread, *path_, s) -
                        path_->OffsetAt(s)
        : on_line ? lane_offset_m_ + object_shift_m_
                  : sample_a.n + lane_offset_m_ - path_->OffsetAt(s);
    const LaneBounds bounds =
        path_->LaneBoundsAt(s, LaneEdgeMargin(config_, *path_));
    return Clamp(offset, bounds.minimum_offset_m - startup_tolerance,
                 bounds.maximum_offset_m + startup_tolerance);
  };
  output.lane_error_m = projection.e - lane_offset_at(projection.s);
  if (config_.merge_brake > 0.0 && !hold_column) {
    output.traffic_decel_mps2 = std::max(
        output.traffic_decel_mps2,
        Clamp(config_.merge_brake, 0.0, 1.0) *
            BrakeForMerging(*path_, projection.s, input.speed_mps,
                            projection.e + path_->SampleAt(projection.s).n,
                            lane_offset_at(projection.s), input.traffic,
                            input.traffic_count, aggression, config_));
  }
  const PlannedPathSample steer = path_->SampleAt(
      projection.s + (input.steering_lookahead_m > 0.0
                          ? input.steering_lookahead_m
                          : config_.lookahead_a_m));
  // The native car turns harder per unit of steering than the controller
  // assumes, which settles it well inside the commanded lane in corners. Aim
  // off by a bounded share of that measured error so the lane is followed.
  const double correction =
      Clamp(config_.lane_error_gain * output.lane_error_m,
            -config_.lane_error_correction_max_m,
            config_.lane_error_correction_max_m);
  // Above 1 on learned courses: the game's cars over-turn in proportion to
  // how tight the corner is (v0.64 races), so aim further out to cancel it.
  // Open bends want less of it (CornerAimShare).
  // On the simplest physics the response is known exactly, so there the aim is
  // the full one. The change of level comes in gradually.
  const double simple_wanted =
      input.physics == PhysicsLevel::kMinimal
          ? Clamp(config_.simple_physics_aim, 0.0, 1.0)
          : 0.0;
  constexpr double kSimplePerSec = 2.0;
  simple_physics_ += Clamp(simple_wanted - simple_physics_,
                           -kSimplePerSec * input.dt_sec,
                           kSimplePerSec * input.dt_sec);
  double tightest = 0.0;
  const double full_aim =
      CornerAimM(*path_, projection.s,
                 steer.s - projection.s > 0.0 ? steer.s - projection.s
                                              : input.steering_lookahead_m,
                 input.speed_mps, skill, &tightest, simple_physics_);
  const double corner_aim =
      Lerp(CornerAimShare(config_, path_->learned(), tightest), 1.0,
           simple_physics_) *
      full_aim;
  double steer_offset = lane_offset_at(steer.s) - correction + corner_aim;
  bool keeping_clear = false;
  if (config_.neighbour_clear_m > 0.0 && !start_guard_over_ &&
      lane_progress_m_ - lane_hold_progress_m_ >=
          config_.neighbour_clear_until_m) {
    // Letting go of cars still side by side only moved the crash to the next
    // corner (simulated: Intermediate, 500 m).
    start_guard_over_ = true;
    for (std::size_t index = 0;
         input.traffic != nullptr && index < input.traffic_count; ++index) {
      if (std::isfinite(input.traffic[index].s) &&
          std::abs(TrackDelta(projection.s, input.traffic[index].s,
                              WrapLengthM(*path_))) < kAlongsideWindowMaxM) {
        start_guard_over_ = false;
      }
    }
  }
  if (config_.neighbour_clear_m > 0.0 &&
      (!start_guard_over_ || config_.neighbour_clear_all_race) &&
      input.traffic != nullptr) {
    // Everything above is measured from the racing line, as if the neighbours
    // followed it too. Here the aim itself keeps clear of where they are.
    // The narrowest road between here and a little past the aim.
    LaneBounds bounds =
        path_->LaneBoundsAt(steer.s, LaneEdgeMargin(config_, *path_));
    double lowest = steer.n + bounds.minimum_offset_m;
    double highest = steer.n + bounds.maximum_offset_m;
    const double reach = std::max(0.0, steer.s - projection.s) * kRoomAheadShare;
    for (double ahead = 5.0; ahead <= reach; ahead += 5.0) {
      const double at = projection.s + ahead;
      bounds = path_->LaneBoundsAt(at, LaneEdgeMargin(config_, *path_));
      const double line = path_->OffsetAt(at);
      lowest = std::max(lowest, line + bounds.minimum_offset_m);
      highest = std::min(highest, line + bounds.maximum_offset_m);
    }
    if (lowest > highest) lowest = highest = 0.5 * (lowest + highest);
    const double own = projection.e + path_->SampleAt(projection.s).n;
    const double aim = steer.n + steer_offset;
    const double clear = KeepClearOfAlongside(
        projection.s, input.speed_mps, own, aim,
        std::min(aim, lowest - startup_tolerance),
        std::max(aim, highest + startup_tolerance),
        config_.neighbour_clear_m, WrapLengthM(*path_), input.traffic,
        input.traffic_count, (lane_variation_ & 1u) != 0u, start_guard_over_,
        config_.leave_room, lowest, highest);
    // His path already keeps clear of the racers beside him. Pushed right off
    // it, he hit the vehicle it led round.
    const double most = object_plan.thread_by_line && threading
                            ? kPathYieldM
                            : std::numeric_limits<double>::infinity();
    steer_offset += Clamp(clear - aim, -most, most);
    keeping_clear = std::abs(clear - aim) > 0.05;
  }
  if (config_.inside_edge_m > 0.0 && input.dt_sec > 1e-4 &&
      std::hypot(input.heading_x, input.heading_y) > 0.5) {
    const double heading = std::atan2(input.heading_y, input.heading_x);
    if (heading_known_) {
      constexpr double kTurnSmoothSec = 0.12;
      constexpr double kTurnMostRadps = 2.0;
      const double rate =
          Clamp(TurnBetween(last_heading_, heading) / input.dt_sec,
                -kTurnMostRadps, kTurnMostRadps);
      turn_rate_ += Clamp(input.dt_sec / kTurnSmoothSec, 0.0, 1.0) *
                    (rate - turn_rate_);
    }
    last_heading_ = heading;
    heading_known_ = true;
  }
  // Only in the opening, three and four side by side: later on it would send
  // cars wide out of fast bends.
  constexpr double kOpeningM = 600.0;
  if (config_.inside_edge_m > 0.0 && on_line && !hold_column && !threading &&
      lane_progress_m_ < kOpeningM) {
    // On the line the line itself knows the edge.
    constexpr double kOffLineFromM = 0.8;
    constexpr double kOffLineFullM = 1.8;
    const double own = projection.e + path_->SampleAt(projection.s).n;
    const double each =
        Clamp(config_.leave_room, 0.0, 1.0) * config_.neighbour_clear_m;
    const double low_cars =
        each * CarsBetween(projection.s, own, -1.0, WrapLengthM(*path_),
                           input.traffic, input.traffic_count);
    const double high_cars =
        each * CarsBetween(projection.s, own, 1.0, WrapLengthM(*path_),
                           input.traffic, input.traffic_count);
    const double share =
        low_cars > 0.0 || high_cars > 0.0
            ? 1.0
            : Smoothstep(Clamp((std::abs(projection.e) - kOffLineFromM) /
                                   (kOffLineFullM - kOffLineFromM),
                               0.0, 1.0));
    if (share > 0.0) {
      // Without what is added for a car that turns more than it is asked to.
      const double way_offset = steer_offset - corner_aim;
      const double narrowing = NarrowingShift(
          *path_, projection.s, own, input.speed_mps, steer.n + way_offset,
          steer.s - projection.s, config_.inside_edge_m, low_cars, high_cars);
      const double inside = InsideEdgeShift(
          *path_, projection.s, input,
          Vec2{steer.x + way_offset * steer.n_x,
               steer.y + way_offset * steer.n_y},
          steer.s - projection.s, config_.inside_edge_m, low_cars, high_cars,
          turn_rate_ / std::max(10.0, input.speed_mps));
      const double shift =
          share *
          (std::abs(inside) > std::abs(narrowing) ? inside : narrowing);
      if (std::abs(shift) > 1e-3) {
        // Not into the car beside him: door to door is as near as it gets.
        constexpr double kDoorToDoorM = 2.3;
        const double before = steer.n + steer_offset;
        const double wide = KeepClearOfAlongside(
            projection.s, input.speed_mps, own, before + shift, -1000.0, 1000.0,
            kDoorToDoorM, WrapLengthM(*path_), input.traffic,
            input.traffic_count, (lane_variation_ & 1u) != 0u, true);
        const double moved =
            shift > 0.0 ? Clamp(wide - before, 0.0, shift)
                        : Clamp(wide - before, shift, 0.0);
        steer_offset += moved;
        output.inside_shift_m = moved;
        keeping_clear = keeping_clear || std::abs(moved) > 0.05;
      }
    }
  }
  output.steer_point = PlannedPathPoint{
      steer.x + steer_offset * steer.n_x, steer.y + steer_offset * steer.n_y,
      steer.z, steer.s, steer.n + steer_offset};
  if (threading && !(object_plan.thread_by_line &&
                     input.speed_mps >= kByLineFromMps)) {
    // From the path itself, which may run nearer to the edge than lanes do.
    const double off = projection.e + path_->SampleAt(projection.s).n -
                       ThreadOffsetAt(object_plan.thread, *path_, projection.s);
    AimAlong(object_plan.thread, *path_, projection.s, input, course_angle_,
             off, skill, &output.steer_point);
  }
  if (config_.crest_steering > 0.0) {
    output.crest_calm = Clamp(config_.crest_steering, 0.0, 1.0) *
                        CrestCalmAt(*path_, projection.s, input.speed_mps);
    output.crest_steer_spare = std::max(0.0, config_.crest_steer_spare);
  }
  // A car that avoids, passes or brakes for another, or is changing lanes, needs
  // its quick steering.
  constexpr double kOffLaneM = 1.0;
  const bool busy = keeping_clear || traffic_plan.overtaking ||
                    object_plan.active ||
                    output.traffic_decel_mps2 > 0.5 ||
                    std::abs(output.lane_error_m) > kOffLaneM;
  if (config_.straight_calm > 0.0 && !busy) {
    output.straight_calm =
        Clamp(config_.straight_calm, 0.0, 1.0) *
        StraightCalmAt(*path_, projection.s, input.speed_mps);
  }
  output.road_curvature =
      path_->CurvatureAt(projection.s + 0.1 * input.speed_mps);
  last_written_center_offset_m_ = sample_a.n + lane_offset_m_;
  has_last_written_lane_ = true;
  // What a wet road shows is the weather, not the car, so it only counts for
  // what the car is trusted with in the wet.
  constexpr double kWetToLearn = 0.8;
  if (input.holding_back ||
      (config_.learn_car_grip && output.wet_grip < 1.0 &&
       !(config_.learn_wet_grip && input.road_wetness >= kWetToLearn))) {
    grip_watch_.Reset();
  } else if (config_.learn_car_grip) {
    GripWatchInput watch;
    watch.dt_sec = input.dt_sec;
    watch.speed_mps = input.speed_mps;
    // The car's limit is what a fully skilled driver would plan. A weak driver
    // who goes round slowly says nothing about it.
    double limit_speed = path_->VCapAt(projection.s);
    limit_speed += plan_share * (path_->GripVCapAt(projection.s) - limit_speed);
    limit_speed += Clamp(config_.pace_speed_plan, 0.0, 1.0) *
                   (path_->PaceVCapAt(projection.s) - limit_speed);
    if (output.wet_grip < 1.0) {
      limit_speed = WetPlanSpeed(
                        limit_speed, path_->CurvatureAt(projection.s),
                        output.wet_grip) *
                    wet_place_share(projection.s);
    }
    watch.planned_speed_mps = limit_speed * grip_speed;
    watch.curvature = path_->CurvatureAt(projection.s);
    watch.lane_error_m = output.lane_error_m;
    watch.undisturbed = race_pace_active_ && !globally_reprojected &&
                        active_mistake_ == DrivingMistake::kNone &&
                        !traffic_plan.overtaking && !object_plan.active;
    if (input.traffic != nullptr && watch.undisturbed) {
      for (std::size_t index = 0; index < input.traffic_count; ++index) {
        const TrafficObservation& other = input.traffic[index];
        if (std::isfinite(other.s) &&
            std::abs(TrackDelta(projection.s, other.s,
                                WrapLengthM(*path_))) < kGripAloneM) {
          watch.undisturbed = false;
          break;
        }
      }
    }
    output.grip_event = grip_watch_.Observe(watch);
  }
  return output;
}

namespace {

void ReadTuningNumber(const JsonValue& object, const char* key, double minimum,
                      double maximum, double* destination) {
  if (destination == nullptr) return;
  const JsonValue* value = object.Find(key);
  if (value == nullptr || !value->IsNumber()) return;
  const double number = value->AsNumber();
  if (!std::isfinite(number)) return;
  *destination = Clamp(number, minimum, maximum);
}

void ReadTuningBool(const JsonValue& object, const char* key, bool* destination) {
  if (destination == nullptr) return;
  const JsonValue* value = object.Find(key);
  if (value == nullptr || !value->IsBool()) return;
  *destination = value->AsBool();
}

}  // namespace

TrackGuideConfig TrackGuideConfigFromJson(const JsonValue& value,
                                          TrackGuideConfig base) {
  if (!value.IsObject()) return base;
  ReadTuningNumber(value, "lookaheadAM", 2.0, 80.0, &base.lookahead_a_m);
  ReadTuningNumber(value, "lookaheadBM", 2.0, 80.0, &base.lookahead_b_m);
  ReadTuningNumber(value, "laneEdgeMarginM", 0.0, 4.0,
                   &base.lane_edge_margin_m);
  ReadTuningNumber(value, "laneChangeRateMps", 0.1, 12.0,
                   &base.lane_change_rate_mps);
  ReadTuningNumber(value, "maximumNativeTargetDistanceM", 0.0, 50.0,
                   &base.maximum_native_target_distance_m);
  ReadTuningNumber(value, "nativePrimaryWeight", 0.0, 1.0,
                   &base.native_primary_weight);
  ReadTuningNumber(value, "nativeLateralWeight", 0.0, 1.0,
                   &base.native_lateral_weight);
  ReadTuningNumber(value, "laneBlendStartDistanceM", 0.0, 1000.0,
                   &base.lane_blend_start_distance_m);
  ReadTuningNumber(value, "laneBlendDistanceM", 1.0, 1000.0,
                   &base.lane_blend_distance_m);
  ReadTuningNumber(value, "trafficStartDistanceM", 0.0, 1500.0,
                   &base.traffic_start_distance_m);
  ReadTuningNumber(value, "trafficLateralClearanceM", 1.0, 8.0,
                   &base.traffic_lateral_clearance_m);
  ReadTuningNumber(value, "trafficLookaheadM", 10.0, 100.0,
                   &base.traffic_lookahead_m);
  ReadTuningNumber(value, "trafficLaneShiftM", 0.5, 8.0,
                   &base.traffic_lane_shift_m);
  ReadTuningNumber(value, "trafficMinGapM", 1.0, 30.0,
                   &base.traffic_min_gap_m);
  ReadTuningNumber(value, "trafficHeadwaySec", 0.0, 2.0,
                   &base.traffic_headway_sec);
  ReadTuningNumber(value, "trafficOvertakeCommitM", 5.0, 120.0,
                   &base.traffic_overtake_commit_m);
  ReadTuningNumber(value, "followingReleaseHysteresisM", 0.0, 15.0,
                   &base.following_release_hysteresis_m);
  ReadTuningNumber(value, "speedDecelRateMps2", 0.5, 50.0,
                   &base.speed_decel_rate_mps2);
  ReadTuningNumber(value, "speedAccelRateMps2", 0.5, 50.0,
                   &base.speed_accel_rate_mps2);
  ReadTuningNumber(value, "raceCommandStartDistanceM", 0.0, 1800.0,
                   &base.race_command_start_distance_m);
  ReadTuningNumber(value, "raceCommandMinSpeedMps", 0.0, 80.0,
                   &base.race_command_min_speed_mps);
  ReadTuningNumber(value, "paceBoostFraction", 0.0, 1.0,
                   &base.pace_boost_fraction);
  ReadTuningNumber(value, "paceBoostMaxMps", 0.0, 20.0,
                   &base.pace_boost_max_mps);
  ReadTuningNumber(value, "paceBoostClearRadiusM", 0.0, 200.0,
                   &base.pace_boost_clear_radius_m);
  ReadTuningNumber(value, "paceTrimIntegralGain", 0.0, 2.0,
                   &base.pace_trim_integral_gain);
  ReadTuningNumber(value, "paceTrimMaxMps", 0.0, 30.0,
                   &base.pace_trim_max_mps);
  ReadTuningNumber(value, "paceTrimDeadbandMps", 0.0, 20.0,
                   &base.pace_trim_deadband_mps);
  ReadTuningNumber(value, "paceTrimReleaseRateMps2", 0.0, 200.0,
                   &base.pace_trim_release_rate_mps2);
  ReadTuningNumber(value, "speedPreviewSec", 0.0, 1.0,
                   &base.speed_preview_sec);
  ReadTuningNumber(value, "previewSkillFloor", 0.0, 1.0,
                   &base.preview_skill_floor);
  ReadTuningNumber(value, "cornerEnterKappa", 0.001, 1.0,
                   &base.corner_enter_kappa);
  ReadTuningNumber(value, "cornerExitKappa", 0.0005, 1.0,
                   &base.corner_exit_kappa);
  ReadTuningNumber(value, "cornerProbeBaseM", 0.0, 50.0,
                   &base.corner_probe_base_m);
  ReadTuningNumber(value, "cornerProbeTimeSec", 0.0, 1.0,
                   &base.corner_probe_time_sec);
  ReadTuningNumber(value, "paceSkillLoss", 0.0, 0.5,
                   &base.pace_skill_loss);
  ReadTuningNumber(value, "aggressionRisk", 0.0, 0.25,
                   &base.aggression_risk);
  ReadTuningNumber(value, "mistakeRateMax", 0.0, 1.0,
                   &base.mistake_rate_max);
  ReadTuningNumber(value, "mistakeSeverity", 0.0, 1.0,
                   &base.mistake_severity);
  ReadTuningNumber(value, "mistakeFastShare", 0.0, 1.0,
                   &base.mistake_fast_share);
  ReadTuningNumber(value, "mistakeFastGain", 0.0, 1.0,
                   &base.mistake_fast_gain);
  ReadTuningNumber(value, "mistakeSlowLoss", 0.0, 1.0,
                   &base.mistake_slow_loss);
  ReadTuningNumber(value, "maximumPathDistanceM", 2.0, 100.0,
                   &base.maximum_path_distance_m);
  ReadTuningBool(value, "modeAControlEnabled", &base.mode_a_control_enabled);
  ReadTuningBool(value, "learnTracks", &base.learn_tracks);
  ReadTuningBool(value, "driveLearnedTracks", &base.drive_learned_tracks);
  ReadTuningBool(value, "racingLineHome", &base.racing_line_home);
  ReadTuningNumber(value, "companyLaneSplitM", 0.0, 8.0,
                   &base.company_lane_split_m);
  ReadTuningNumber(value, "companyRadiusM", 0.0, 200.0,
                   &base.company_radius_m);
  ReadTuningBool(value, "seePlayer", &base.see_player);
  ReadTuningNumber(value, "followingCatchUpGain", 0.0, 2.0,
                   &base.following_catch_up_gain);
  ReadTuningNumber(value, "trafficBrakeShare", 0.0, 1.0,
                   &base.traffic_brake_share);
  ReadTuningNumber(value, "catalogGripWeight", 0.0, 1.0,
                   &base.catalog_grip_weight);
  ReadTuningNumber(value, "carGripClimb", 0.0, 2.0, &base.car_grip_climb);
  ReadTuningNumber(value, "carGripFloor", 0.0, 2.0, &base.car_grip_floor);
  ReadTuningNumber(value, "gripSpeedPlan", 0.0, 1.0, &base.grip_speed_plan);
  ReadTuningNumber(value, "brakeFeedforward", 0.0, 1.0,
                   &base.brake_feedforward);
  ReadTuningNumber(value, "brakeToPlan", 0.0, 1.0, &base.brake_to_plan);
  ReadTuningNumber(value, "brakeLateFromMps2", 5.0, 16.0,
                   &base.brake_late_from_mps2);
  ReadTuningNumber(value, "brakeLateFullMps2", 5.5, 18.0,
                   &base.brake_late_full_mps2);
  ReadTuningBool(value, "brakeLateByCourse", &base.brake_late_by_course);
  ReadTuningNumber(value, "brakePedalMost", 0.3, 1.0, &base.brake_pedal_most);
  ReadTuningNumber(value, "brakePedalTurning", 0.0, 1.0,
                   &base.brake_pedal_turning);
  ReadTuningNumber(value, "paceTrailBrake", 0.0, 1.0, &base.pace_trail_brake);
  ReadTuningBool(value, "learnCarGrip", &base.learn_car_grip);
  ReadTuningBool(value, "recordCarData", &base.record_car_data);
  ReadTuningNumber(value, "paceSpeedPlan", 0.0, 1.0, &base.pace_speed_plan);
  ReadTuningNumber(value, "cornerCaution", 0.0, 1.0, &base.corner_caution);
  ReadTuningBool(value, "skillIsPace", &base.skill_is_pace);
  ReadTuningNumber(value, "easyCornerShare", 0.0, 1.0,
                   &base.easy_corner_share);
  ReadTuningNumber(value, "easyBrakeShare", 0.2, 1.0, &base.easy_brake_share);
  ReadTuningNumber(value, "crestSteering", 0.0, 1.0, &base.crest_steering);
  ReadTuningNumber(value, "straightCalm", 0.0, 1.0, &base.straight_calm);
  ReadTuningNumber(value, "straightCalmKept", 0.0, 1.0,
                   &base.straight_calm_kept);
  ReadTuningNumber(value, "straightCalmDamping", 0.0, 3.0,
                   &base.straight_calm_damping);
  ReadTuningNumber(value, "wetGripLoss", 0.0, 0.5, &base.wet_grip_loss);
  ReadTuningNumber(value, "wetGripLossCircuit", 0.0, 0.5,
                   &base.wet_grip_loss_circuit);
  ReadTuningNumber(value, "wetThrottleCut", 0.0, 0.8, &base.wet_throttle_cut);
  ReadTuningBool(value, "learnWetGrip", &base.learn_wet_grip);
  ReadTuningNumber(value, "wetLaneCut", 0.0, 1.0, &base.wet_lane_cut);
  ReadTuningNumber(value, "wetWideLift", 0.0, 0.9, &base.wet_wide_lift);
  ReadTuningNumber(value, "crestSteerSpare", 0.0, 0.8,
                   &base.crest_steer_spare);
  ReadTuningNumber(value, "crestLaneHoldM", -1.0, 6.0,
                   &base.crest_lane_hold_m);
  ReadTuningNumber(value, "crestLaneSupport", 0.0, 1.0,
                   &base.crest_lane_support);
  ReadTuningNumber(value, "crestLaneAheadSec", 0.0, 4.0,
                   &base.crest_lane_ahead_sec);
  ReadTuningNumber(value, "throttleGain", 0.05, 2.0, &base.throttle_gain);
  ReadTuningNumber(value, "paceTopSpeedMps", 40.0, 95.0,
                   &base.pace_top_speed_mps);
  ReadTuningNumber(value, "paceCornerSpeedScale", 0.8, 1.2,
                   &base.pace_corner_speed_scale);
  ReadTuningNumber(value, "paceBrakeDecelMps2", 8.0, 25.0,
                   &base.pace_brake_decel_mps2);
  ReadTuningNumber(value, "paceFieldGain", 0.0, 1.5, &base.pace_field_gain);
  ReadTuningNumber(value, "paceClearGain", 0.0, 1.8, &base.pace_clear_gain);
  ReadTuningNumber(value, "crestBendShare", 0.0, 1.0,
                   &base.crest_bend_share);
  ReadTuningNumber(value, "straightSmoothM", 0.0, 60.0,
                   &base.straight_smooth_m);
  ReadTuningNumber(value, "floorGripMps2", 0.0, 60.0, &base.floor_grip_mps2);
  ReadTuningNumber(value, "clearFarM", 10.0, 300.0, &base.clear_far_m);
  ReadTuningNumber(value, "clearNearM", 0.0, 200.0, &base.clear_near_m);
  ReadTuningBool(value, "useFastLine", &base.use_fast_line);
  ReadTuningBool(value, "useCornerPace", &base.use_corner_pace);
  ReadTuningNumber(value, "cornerPaceCompany", 0.0, 1.0,
                   &base.corner_pace_company);
  ReadTuningNumber(value, "carBrakeWeight", 0.0, 1.5, &base.car_brake_weight);
  ReadTuningBool(value, "mixedGrid", &base.mixed_grid);
  ReadTuningBool(value, "trialLines", &base.trial_lines);
  ReadTuningBool(value, "practicePlans", &base.practice_plans);
  ReadTuningBool(value, "keepFullPhysics", &base.keep_full_physics);
  ReadTuningBool(value, "recordWheelData", &base.record_wheel_data);
  ReadTuningBool(value, "gearCalls", &base.gear_calls);
  ReadTuningBool(value, "gearCallsHalfTest", &base.gear_calls_half_test);
  ReadTuningBool(value, "gearHold", &base.gear_hold);
  ReadTuningBool(value, "gearHoldHalfTest", &base.gear_hold_half_test);
  ReadTuningNumber(value, "verstappenPercent", 0.0, kMostSpeedHelp,
                   &base.speed_help_percent);
  ReadTuningNumber(value, "verstappenScale", 0.0, 3.0, &base.speed_help_scale);
  ReadTuningBool(value, "verstappenHalfTest", &base.speed_help_half_test);
  ReadTuningBool(value, "recordGearbox", &base.record_gearbox);
  ReadTuningNumber(value, "calmGameDrivers", 0.0, 1.0,
                   &base.calm_game_drivers);
  ReadTuningBool(value, "calmHalfTest", &base.calm_half_test);
  ReadTuningBool(value, "driveBikes", &base.drive_bikes);
  ReadTuningNumber(value, "bikeWreckCaution", 0.0, 1.0,
                   &base.bike.wreck_caution);
  ReadTuningNumber(value, "bikeBrakeMps2", 2.0, 12.0, &base.bike.brake_mps2);
  ReadTuningNumber(value, "bikeSideRoomM", 0.0, 3.0, &base.bike.side_room_m);
  ReadTuningBool(value, "engineLogs", &base.engine_logs);
  ReadTuningBool(value, "keepLogs", &base.keep_logs);
  ReadTuningNumber(value, "wetRoadTest", -1.0, 1.0, &base.wet_road_test);
  ReadTuningNumber(value, "slideFromDeg", 0.0, 45.0, &base.slide_from_deg);
  ReadTuningNumber(value, "slideFullDeg", 1.0, 60.0, &base.slide_full_deg);
  ReadTuningBool(value, "slideClearOnly", &base.slide_clear_only);
  ReadTuningBool(value, "holdGridColumns", &base.hold_grid_columns);
  ReadTuningNumber(value, "gripSteerSpare", 0.0, 0.8, &base.grip_steer_spare);
  ReadTuningNumber(value, "gripSteerFromMps", 5.0, 40.0,
                   &base.grip_steer_from_mps);
  ReadTuningNumber(value, "gripSteerFullMps", 6.0, 60.0,
                   &base.grip_steer_full_mps);
  ReadTuningNumber(value, "wideLift", 0.0, 1.0, &base.wide_lift);
  ReadTuningNumber(value, "wreckCaution", 0.0, 1.0, &base.wreck_caution);
  ReadTuningNumber(value, "wreckClearM", 2.5, 12.0, &base.wreck_clear_m);
  ReadTuningNumber(value, "neighbourClearM", 0.0, 5.0,
                   &base.neighbour_clear_m);
  ReadTuningNumber(value, "neighbourClearUntilM", 0.0, 100000.0,
                   &base.neighbour_clear_until_m);
  ReadTuningBool(value, "neighbourClearAllRace",
                 &base.neighbour_clear_all_race);
  ReadTuningNumber(value, "insideEdgeM", 0.0, 3.0, &base.inside_edge_m);
  ReadTuningNumber(value, "leaveRoom", 0.0, 1.0, &base.leave_room);
  ReadTuningNumber(value, "mergeBrake", 0.0, 1.0, &base.merge_brake);
  ReadTuningNumber(value, "mergeWidthM", 1.0, 5.0, &base.merge_width_m);
  ReadTuningNumber(value, "mergeRoomM", 4.0, 15.0, &base.merge_room_m);
  ReadTuningNumber(value, "mergeAheadSec", 0.0, 3.0, &base.merge_ahead_sec);
  ReadTuningNumber(value, "mergeSlowingSec", 0.0, 2.0,
                   &base.merge_slowing_sec);
  ReadTuningBool(value, "avoidObjects", &base.avoid_objects);
  ReadTuningBool(value, "objectEaseOff", &base.object_ease_off);
  ReadTuningBool(value, "objectThread", &base.object_thread);
  ReadTuningBool(value, "objectThreadMoving", &base.object_thread_moving);
  ReadTuningBool(value, "objectThreadDriving", &base.object_thread_driving);
  ReadTuningNumber(value, "objectPassEase", 0.0, 1.0, &base.object_pass_ease);
  ReadTuningNumber(value, "objectThreadLast", 0.0, 2.0,
                   &base.object_thread_last);
  ReadTuningBool(value, "passSeesObjects", &base.pass_sees_objects);
  ReadTuningBool(value, "passToTheEnd", &base.pass_to_the_end);
  ReadTuningNumber(value, "passLaneRateMps", 0.0, 12.0,
                   &base.pass_lane_rate_mps);
  ReadTuningNumber(value, "passOpenSec", 0.0, 3.0, &base.pass_open_sec);
  ReadTuningNumber(value, "followClose", 0.0, 1.0, &base.follow_close);
  ReadTuningNumber(value, "passFromHeldMps", 0.0, 20.0,
                   &base.pass_from_held_mps);
  ReadTuningNumber(value, "objectPassLookSec", 0.0, 10.0,
                   &base.object_pass_look_sec);
  ReadTuningNumber(value, "objectPassRacer", 0.0, 100.0,
                   &base.object_pass_racer);
  ReadTuningNumber(value, "trafficBrakeClearanceM", 0.0, 5.0,
                   &base.traffic_brake_clearance_m);
  ReadTuningBool(value, "narrowAhead", &base.narrow_ahead);
  ReadTuningNumber(value, "narrowingReturnMps", 0.0, 10.0,
                   &base.narrowing_return_mps);
  ReadTuningNumber(value, "objectLaneRateMps", 0.5, 12.0,
                   &base.object_lane_rate_mps);
  ReadTuningBool(value, "alignGameDriver", &base.align_game_driver);
  ReadTuningNumber(value, "funMostLoss", 0.0, 0.2, &base.fun_most_loss);
  ReadTuningNumber(value, "funSpacingSec", 0.0, 5.0, &base.fun_spacing_sec);
  ReadTuningNumber(value, "funYieldSec", 0.0, 3.0, &base.fun_yield_sec);
  ReadTuningNumber(value, "funCloseShare", 0.0, 1.0, &base.fun_close_share);
  ReadTuningNumber(value, "funCloseSec", 0.0, 10.0, &base.fun_close_sec);
  ReadTuningNumber(value, "funFullFromSec", 0.0, 30.0, &base.fun_full_from_sec);
  ReadTuningNumber(value, "funReleaseSec", 1.0, 120.0, &base.fun_release_sec);
  ReadTuningNumber(value, "funFarLoss", 0.0, 0.2, &base.fun_far_loss);
  ReadTuningNumber(value, "funFarFromSec", 0.0, 60.0, &base.fun_far_from_sec);
  ReadTuningNumber(value, "funFarFullSec", 0.0, 60.0, &base.fun_far_full_sec);
  ReadTuningNumber(value, "laneErrorGain", 0.0, 2.0, &base.lane_error_gain);
  ReadTuningNumber(value, "cornerAimShare", 0.0, 1.0, &base.corner_aim_share);
  ReadTuningNumber(value, "learnedCornerAimShare", 0.0, 2.0,
                   &base.learned_corner_aim_share);
  ReadTuningNumber(value, "openCornerAimShare", 0.0, 2.0,
                   &base.open_corner_aim_share);
  ReadTuningNumber(value, "simplePhysicsAim", 0.0, 1.0,
                   &base.simple_physics_aim);
  ReadTuningNumber(value, "laneErrorCorrectionMaxM", 0.0, 6.0,
                   &base.lane_error_correction_max_m);
  return base;
}

}  // namespace race_ai::core
