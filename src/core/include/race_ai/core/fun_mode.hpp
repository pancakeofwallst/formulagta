#pragma once

#include "race_ai/core/path.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace race_ai::core {

struct FunModeOptions {
  // The most lap time a driver ahead gives away on top of the difficulty's, as a
  // share of a lap, while he is not far up the road (far_loss).
  double most_loss = 0.10;
  // The first driver ahead of the player waits for him, the next one this many
  // seconds further up the road, and so on, so that he catches them one by one.
  double spacing_sec = 0.8;
  // How far behind the player the first one would settle. Above 0 he can be
  // passed and not only caught.
  double yield_sec = 0.6;
  // Right behind a driver who gives away the most, the player sees him brake far
  // too early. So within close_sec of the player he gives away no more than this
  // share of the most, from full_from_sec on up to all of it, and in between
  // something in between.
  double close_share = 0.5;
  double close_sec = 1.0;
  double full_from_sec = 3.0;
  // A driver far up the road gives away more than that, so that the field closes
  // up and the player can come back from a crash: nothing extra up to
  // far_from_sec ahead of him, rising to far_loss from far_full_sec on. This
  // counts for everybody out there, however many are in between.
  double far_loss = 0.20;
  double far_from_sec = 5.0;
  double far_full_sec = 8.0;
  // Once the player is past, a driver takes this long to be back at his own
  // pace, however much he gave away. At once, and he is past again in the next
  // corner.
  double release_sec = 25.0;
};

// Fun mode: whoever is ahead of the player gives away lap time until the player
// has caught him, and whoever is behind drives as the difficulty says. Nobody is
// ever made faster. This only says how much time a driver gives away; he loses it
// as on a lower difficulty, by braking earlier and cornering slower.
//
// A fixed loss for a given gap does not do: the gap settles where the loss makes
// up for the difference in pace, and the player never gets there. So the loss
// keeps growing for as long as the gap is there.
//
// It keeps nothing from one race to the next and writes nothing down.
class FunMode {
 public:
  static constexpr std::size_t kCars = 64;
  // The course's clock is kept at this many places.
  static constexpr std::size_t kPlaces = 2048;
  // Without a sign of the player for this long nobody waits for him any more.
  // Until then he is where he was last seen: he may be off the road.
  static constexpr double kPlayerGoneSec = 15.0;

  // Null leaves it without a course: nobody gives anything away.
  void SetCourse(const PlannedPath* path) noexcept;
  // Forgets everybody.
  void NewRace() noexcept;

  // Where the player is on the course.
  void SeePlayer(double s, double now_sec) noexcept;

  // One reading of an opponent. Returns the lap time he gives away, as a share.
  // `together` says that the field is still in one place, as after the start:
  // the gap is then less than half a lap, whoever is ahead. Later on the laps
  // between two cars are counted. `on` is off for a car that is not ours to slow
  // and while the mode is off; the car is followed all the same, so that the
  // mode can be switched on in the middle of a race.
  double See(std::uint64_t id, double s, double now_sec, bool together, bool on,
             const FunModeOptions& options) noexcept;

  // How far this car was ahead of the player when last seen, in seconds, for the
  // log. 0 when unknown.
  [[nodiscard]] double GapSec(std::uint64_t id) const noexcept;

 private:
  struct Car {
    std::uint64_t id = 0;
    double seen_sec = 0.0;
    double gap_sec = 0.0;
    bool placed = false;  // The gap is known.
    double held = 0.0;    // What the gap has built up so far.
    double loss = 0.0;
    double passed_at = 0.0;  // His loss when he last waited.
  };

  // How long the course's plan takes to get here from its start.
  [[nodiscard]] double ClockAt(double s) const noexcept;

  std::array<Car, kCars> cars_{};
  std::array<float, kPlaces + 1> clock_{};
  double length_m_ = 0.0;  // 0: no course.
  double lap_sec_ = 0.0;
  bool closed_ = false;
  bool player_known_ = false;
  double player_clock_ = 0.0;
  double player_seen_sec_ = 0.0;
};

}  // namespace race_ai::core
