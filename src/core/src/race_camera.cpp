#include "race_ai/core/race_camera.hpp"

#include <algorithm>
#include <cmath>

namespace race_ai::core {

const char* RaceCameraKey(RaceCamera camera) {
  return camera == RaceCamera::kCockpit ? "cockpit" : "game";
}

RaceCamera RaceCameraFromKey(std::string_view key) {
  return key == "cockpit" ? RaceCamera::kCockpit : RaceCamera::kGame;
}

bool RaceCameraGate::Step(const Input& input) {
  if (!input.wanted) {  // The player's own word counts at once.
    *this = RaceCameraGate{};
    return false;
  }
  // The sign of life comes from another thread and can be a little newer.
  const auto age = static_cast<std::int32_t>(input.now_ms - input.race_ms);
  const bool racing = input.race_seen && age <= kRaceMs && age >= -kRaceMs;
  const bool next = racing && input.in_vehicle;
  if (next == on_) {
    pending_ = false;
  } else if (!pending_) {
    pending_ = true;
    pending_since_ = input.now_ms;
  } else if (input.now_ms - pending_since_ >= kSettleMs) {
    on_ = next;
    pending_ = false;
  }
  return on_;
}

std::optional<RaceViewKeeper::Write> RaceViewKeeper::Step(
    bool want, std::int32_t shown, std::int32_t request, std::uint32_t now_ms) {
  const auto leave = [&]() -> Write {
    state_ = State::kLeaving;
    leave_since_ = now_ms;
    return Write{request, kViewThird};
  };
  switch (state_) {
    case State::kAsking:
      if (request != kViewFirst) {  // Somebody else's turn.
        ++yielded_;
        state_ = State::kIdle;
        return std::nullopt;
      }
      if (want) return std::nullopt;
      if (!brought_first_) {
        state_ = State::kIdle;
        return Write{kViewFirst, kViewNobody};
      }
      return leave();
    case State::kLeaving:
      if (request != kViewThird) {
        state_ = State::kIdle;
        return std::nullopt;
      }
      if (shown == kViewFirst && now_ms - leave_since_ < kLeaveMs) {
        return std::nullopt;
      }
      state_ = State::kIdle;
      brought_first_ = false;
      return Write{kViewThird, kViewNobody};
    case State::kIdle:
      break;
  }
  if (shown != kViewFirst) brought_first_ = false;
  if (request != kViewNobody) return std::nullopt;
  if (want) {
    if (shown != kViewFirst) brought_first_ = true;
    state_ = State::kAsking;
    return Write{kViewNobody, kViewFirst};
  }
  // Whoever took over has gone again and left our first person standing.
  if (brought_first_) return leave();
  return std::nullopt;
}

std::optional<CameraOffset> SeenFromCar(const CarPose& car, double x, double y,
                                        double z) {
  const double size = std::hypot(car.heading_x, car.heading_y);
  if (!(size > 1.0e-3) || !std::isfinite(size)) return std::nullopt;
  const double fx = car.heading_x / size;
  const double fy = car.heading_y / size;
  const double dx = x - car.x;
  const double dy = y - car.y;
  return CameraOffset{dx * fy - dy * fx, dx * fx + dy * fy, z - car.z};
}

std::optional<CameraPose> CameraOnCar(const CarPose& car,
                                      const CameraOffset& offset,
                                      bool looking_behind) {
  const double size = std::hypot(car.heading_x, car.heading_y);
  if (!(size > 1.0e-3) || !std::isfinite(size)) return std::nullopt;
  const double fx = car.heading_x / size;
  const double fy = car.heading_y / size;
  const double way = looking_behind ? -1.0 : 1.0;
  return CameraPose{car.x + fx * offset.forward_m + fy * offset.right_m,
                    car.y + fy * offset.forward_m - fx * offset.right_m,
                    car.z + offset.up_m, way * fx, way * fy};
}

std::optional<CameraOffset> CameraOffsets::For(std::uint32_t model) const {
  const auto found = offsets_.find(model);
  if (found == offsets_.end()) return std::nullopt;
  return found->second;
}

CameraPose CameraSmoother::Step(const CameraPose& wanted, double dt_sec) {
  const bool jumped =
      known_ && std::hypot(wanted.x - last_.x, wanted.y - last_.y) > kJumpM;
  CameraPose next = wanted;
  if (known_ && !jumped && follow_sec_ > 0.0) {
    const double share =
        1.0 - std::exp(-std::max(dt_sec, 0.0) / follow_sec_);
    const double from = std::atan2(last_.forward_y, last_.forward_x);
    const double turn = std::remainder(
        std::atan2(wanted.forward_y, wanted.forward_x) - from,
        6.283185307179586);
    next.forward_x = std::cos(from + turn * share);
    next.forward_y = std::sin(from + turn * share);
  }
  known_ = true;
  last_ = next;
  return next;
}

}  // namespace race_ai::core
