#include "race_ai/core/fun_mode.hpp"

#include <algorithm>
#include <cmath>

namespace race_ai::core {
namespace {

// Tuned in a simulator of its own, on the plans of all courses (cars that do not
// touch, fields from 2% slower to 8% faster than the player).
// Lap time given away per second of gap too much,
constexpr double kLossPerGap = 0.03;
// and what is added to it every second for each of those.
constexpr double kLossPerGapSec = 0.0006;
// How fast a driver ahead may change his pace, in lap time per second. Faster,
// and he would brake for no reason in front of the player.
constexpr double kChangePerSec = 0.02;
// A longer time between two readings was a pause or a hitch.
constexpr double kMostStepSec = 0.5;
// Cars not seen for this long are not in anybody's way.
constexpr double kStillThereSec = 2.0;
// An ordinary car, for the course's clock.
constexpr double kPullMps2 = 6.0;
constexpr double kTopMps = 75.0;
constexpr double kLeastMps = 3.0;

}  // namespace

void FunMode::SetCourse(const PlannedPath* path) noexcept {
  NewRace();
  length_m_ = lap_sec_ = 0.0;
  if (path == nullptr) return;
  const double length = path->centerline().length;
  if (!(length > 10.0) || !std::isfinite(length)) return;
  closed_ = path->centerline().closed;
  // Steps of about two metres, or a hairpin would be missed.
  const int steps = std::max(
      1, static_cast<int>(std::ceil(length / (2.0 * static_cast<double>(kPlaces)))));
  const double step_m = length / static_cast<double>(kPlaces) / steps;
  double speed = closed_ ? 30.0 : kLeastMps;
  double clock = 0.0;
  // The first lap of a circuit only finds out how fast the start line is passed.
  for (int lap = closed_ ? 0 : 1; lap < 2; ++lap) {
    clock = 0.0;
    for (std::size_t place = 0; place < kPlaces; ++place) {
      clock_[place] = static_cast<float>(clock);
      for (int step = 0; step < steps; ++step) {
        const double s =
            (static_cast<double>(place) * steps + step) * step_m;
        const double pull = kPullMps2 * std::max(0.0, 1.0 - speed / kTopMps);
        const double cap = path->PaceVCapAt(s);
        const double next = std::max(
            kLeastMps,
            std::min(std::isfinite(cap) ? cap : kTopMps,
                     std::sqrt(speed * speed + 2.0 * pull * step_m)));
        clock += 2.0 * step_m / (speed + next);
        speed = next;
      }
    }
  }
  clock_[kPlaces] = static_cast<float>(clock);
  lap_sec_ = clock;
  length_m_ = length;
}

void FunMode::NewRace() noexcept {
  cars_ = {};
  player_known_ = false;
}

double FunMode::ClockAt(double s) const noexcept {
  if (closed_) s -= length_m_ * std::floor(s / length_m_);
  const double at = std::clamp(s / length_m_, 0.0, 1.0) *
                    static_cast<double>(kPlaces);
  const std::size_t place =
      std::min(kPlaces - 1, static_cast<std::size_t>(at));
  const double share = at - static_cast<double>(place);
  return clock_[place] + share * (clock_[place + 1] - clock_[place]);
}

void FunMode::SeePlayer(double s, double now_sec) noexcept {
  if (!(length_m_ > 0.0) || !std::isfinite(s) || !std::isfinite(now_sec)) {
    return;
  }
  player_clock_ = ClockAt(s);
  player_seen_sec_ = now_sec;
  player_known_ = true;
}

double FunMode::See(std::uint64_t id, double s, double now_sec, bool together,
                    bool on, const FunModeOptions& options) noexcept {
  if (!(length_m_ > 0.0) || id == 0 || !std::isfinite(s) ||
      !std::isfinite(now_sec)) {
    return 0.0;
  }
  Car* car = nullptr;
  Car* oldest = &cars_[0];
  for (Car& seat : cars_) {
    if (seat.id == id) {
      car = &seat;
      break;
    }
    if (oldest->id != 0 && (seat.id == 0 || seat.seen_sec < oldest->seen_sec)) {
      oldest = &seat;
    }
  }
  if (car == nullptr) {
    car = oldest;
    *car = Car{};
    car->id = id;
    car->seen_sec = now_sec;
  }
  const double since = now_sec - car->seen_sec;
  const double dt = since > 0.0 && since <= kMostStepSec ? since : 0.0;
  car->seen_sec = now_sec;
  if (player_known_) {
    double gap = ClockAt(s) - player_clock_;
    if (closed_) {
      // Whole laps come out of where he was a moment ago.
      const double before = together || !car->placed ? 0.0 : car->gap_sec;
      gap += lap_sec_ * std::round((before - gap) / lap_sec_);
    }
    car->gap_sec = gap;
    car->placed = true;
  }
  const double most = std::clamp(options.most_loss, 0.0, 1.0);
  const double far_loss = std::clamp(options.far_loss, 0.0, 1.0);
  if (!on || !(std::max(most, far_loss) > 0.0)) {
    car->held = car->loss = car->passed_at = 0.0;
    return 0.0;
  }
  const bool waiting = car->placed && !together && car->gap_sec > 0.0 &&
                       now_sec - player_seen_sec_ <= kPlayerGoneSec;
  if (waiting) {
    int between = 0;
    for (const Car& other : cars_) {
      if (other.id != 0 && other.id != id && other.placed &&
          now_sec - other.seen_sec < kStillThereSec && other.gap_sec > 0.0 &&
          other.gap_sec < car->gap_sec) {
        ++between;
      }
    }
    const double too_far =
        car->gap_sec - options.spacing_sec * between + options.yield_sec;
    const double close = std::clamp(options.close_share, 0.0, 1.0);
    const double away =
        std::clamp((car->gap_sec - options.close_sec) /
                       std::max(0.1, options.full_from_sec - options.close_sec),
                   0.0, 1.0);
    const double here = most * (close + (1.0 - close) * away);
    car->held =
        std::clamp(car->held + kLossPerGapSec * too_far * dt, 0.0, here);
    const double far =
        std::clamp((car->gap_sec - options.far_from_sec) /
                       std::max(0.1, options.far_full_sec - options.far_from_sec),
                   0.0, 1.0);
    const double wanted =
        std::max(std::clamp(car->held + kLossPerGap * too_far, 0.0, here),
                 far * far_loss);
    car->loss +=
        std::clamp(wanted - car->loss, -kChangePerSec * dt, kChangePerSec * dt);
    car->passed_at = car->loss;
  } else {
    car->loss = std::max(
        0.0, car->loss - car->passed_at / std::max(0.1, options.release_sec) * dt);
    // Should he get past again, he goes on from here.
    car->held = std::min(car->held, car->loss);
  }
  car->loss = std::min(car->loss, std::max(most, far_loss));
  return car->loss;
}

double FunMode::GapSec(std::uint64_t id) const noexcept {
  for (const Car& car : cars_) {
    if (car.id == id && id != 0) return car.placed ? car.gap_sec : 0.0;
  }
  return 0.0;
}

}  // namespace race_ai::core
