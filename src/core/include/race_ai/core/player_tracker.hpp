#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace race_ai::core {

// Where the human player's car is at one instant, in world coordinates.
struct PlayerVehicleState {
  double x = 0.0;
  double y = 0.0;
  double velocity_x = 0.0;
  double velocity_y = 0.0;
};

// A driver's position is taken this far ahead of the one read for the player, on
// the car's own axis.
inline constexpr double kPlayerReadingBehindM = 2.0;

// The player's state at the point of the car the drivers' positions refer to.
// Below walking pace the direction is unknown, so nothing is moved.
[[nodiscard]] inline PlayerVehicleState AtDriversPoint(
    PlayerVehicleState player) noexcept {
  const double speed = std::hypot(player.velocity_x, player.velocity_y);
  if (speed < 3.0) return player;
  player.x += player.velocity_x / speed * kPlayerReadingBehindM;
  player.y += player.velocity_y / speed * kPlayerReadingBehindM;
  return player;
}

// Whether the car a driver has at (x, y) is the player's own: the game's AI
// drives that one too, for the first ten seconds of a rolling start. A driver's
// position is taken 2.0 m ahead of the one read for the player, on the car's own
// axis (four rolling starts, v0.81: 1.2 to 2.3 m along, under 0.6 m across). No
// opponent came that close during a start.
[[nodiscard]] inline bool IsPlayersCar(const PlayerVehicleState& player,
                                       double x, double y) noexcept {
  const double dx = x - player.x;
  const double dy = y - player.y;
  const double speed = std::hypot(player.velocity_x, player.velocity_y);
  if (speed < 3.0) return std::hypot(dx, dy) < 2.6;
  const double along =
      (dx * player.velocity_x + dy * player.velocity_y) / speed;
  const double across =
      (dy * player.velocity_x - dx * player.velocity_y) / speed;
  return along > -1.5 && along < 3.2 && std::abs(across) < 1.0;
}

// Follows the player's car using only answers the game already gives its own
// scripts. They ask who the player is, which vehicle the player is using, and
// read that player's position and velocity every frame, so nothing is called or
// written here. Reports nothing while the player is on foot or the data is stale.
// Safe to feed from the script thread while driver threads read it.
class PlayerVehicleTracker {
 public:
  // Longest time a reading is carried forward. Readings arrive every frame, so
  // an older one means a pause, a loading screen or the end of a race.
  static constexpr double kMaximumAgeSec = 0.35;

  void Reset() noexcept {
    Lock lock(flag_);
    player_ = vehicle_ = position_qpc_ = velocity_qpc_ = 0;
    named_ = false;
  }

  // The game's own answer to who the player is. Its scripts ask about other
  // drivers' vehicles too, and following one of those lost the player for a
  // whole race (Rialto Run, 2026-12-24).
  void OnPlayerNamed(std::uint64_t player) noexcept {
    if (player == 0) return;
    Lock lock(flag_);
    named_ = true;
    Follow(player);
  }

  [[nodiscard]] bool IsNamedPlayer(std::uint64_t entity) const noexcept {
    Lock lock(flag_);
    return named_ && entity != 0 && (entity == player_ || entity == vehicle_);
  }

  // `vehicle` is zero when the player is not in one.
  void OnVehicleInUse(std::uint64_t player, std::uint64_t vehicle) noexcept {
    if (player == 0) return;
    Lock lock(flag_);
    if (named_ && player != player_) return;
    Follow(player);
    vehicle_ = vehicle;
  }

  void OnPosition(std::uint64_t entity, double x, double y,
                  std::uint64_t qpc) noexcept {
    if (entity == 0 || !std::isfinite(x) || !std::isfinite(y)) return;
    Lock lock(flag_);
    if ((entity != player_ && entity != vehicle_) || qpc < position_qpc_) {
      return;
    }
    // Scripts read the same frame many times. Keep the first reading of each
    // new position, which is the one closest to when it became true.
    if (position_qpc_ != 0 && x == state_.x && y == state_.y &&
        !IsStopped()) {
      return;
    }
    state_.x = x;
    state_.y = y;
    position_qpc_ = qpc;
  }

  void OnVelocity(std::uint64_t entity, double x, double y,
                  std::uint64_t qpc) noexcept {
    if (entity == 0 || !std::isfinite(x) || !std::isfinite(y) ||
        std::hypot(x, y) > 150.0) {
      return;
    }
    Lock lock(flag_);
    if ((entity != player_ && entity != vehicle_) || qpc < velocity_qpc_) {
      return;
    }
    state_.velocity_x = x;
    state_.velocity_y = y;
    velocity_qpc_ = qpc;
  }

  // State at `qpc`, carried forward from the last reading at its velocity.
  [[nodiscard]] bool At(std::uint64_t qpc, double ticks_per_sec,
                        PlayerVehicleState* out) const noexcept {
    if (out == nullptr || !(ticks_per_sec > 1.0)) return false;
    Lock lock(flag_);
    if (vehicle_ == 0 || position_qpc_ == 0 || velocity_qpc_ == 0) {
      return false;
    }
    const double age = Age(qpc, position_qpc_, ticks_per_sec);
    if (std::abs(age) > kMaximumAgeSec ||
        std::abs(Age(qpc, velocity_qpc_, ticks_per_sec)) > kMaximumAgeSec) {
      return false;
    }
    *out = state_;
    out->x += state_.velocity_x * age;
    out->y += state_.velocity_y * age;
    return true;
  }

  // The game's identifier for the vehicle the player is using, when both its
  // position and velocity readings are current. Zero while on foot or stale.
  [[nodiscard]] std::uint64_t VehicleAt(std::uint64_t qpc,
                                        double ticks_per_sec) const noexcept {
    if (!(ticks_per_sec > 1.0)) return 0;
    Lock lock(flag_);
    if (vehicle_ == 0 || position_qpc_ == 0 || velocity_qpc_ == 0 ||
        std::abs(Age(qpc, position_qpc_, ticks_per_sec)) > kMaximumAgeSec ||
        std::abs(Age(qpc, velocity_qpc_, ticks_per_sec)) > kMaximumAgeSec) {
      return 0;
    }
    return vehicle_;
  }

 private:
  class Lock {
   public:
    explicit Lock(std::atomic_flag& flag) noexcept : flag_(flag) {
      while (flag_.test_and_set(std::memory_order_acquire)) {
      }
    }
    ~Lock() { flag_.clear(std::memory_order_release); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;

   private:
    std::atomic_flag& flag_;
  };

  static double Age(std::uint64_t now, std::uint64_t then,
                    double ticks_per_sec) noexcept {
    return static_cast<double>(static_cast<std::int64_t>(now - then)) /
           ticks_per_sec;
  }

  void Follow(std::uint64_t player) noexcept {
    if (player == player_) return;
    player_ = player;
    vehicle_ = 0;
    position_qpc_ = velocity_qpc_ = 0;
  }

  [[nodiscard]] bool IsStopped() const noexcept {
    return std::hypot(state_.velocity_x, state_.velocity_y) < 0.5;
  }

  mutable std::atomic_flag flag_ = ATOMIC_FLAG_INIT;
  std::uint64_t player_ = 0;
  bool named_ = false;
  std::uint64_t vehicle_ = 0;
  std::uint64_t position_qpc_ = 0;
  std::uint64_t velocity_qpc_ = 0;
  PlayerVehicleState state_;
};

}  // namespace race_ai::core
