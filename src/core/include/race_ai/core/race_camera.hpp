#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string_view>

namespace race_ai::core {

// The view the player wants while racing ("raceCamera" in the settings).
enum class RaceCamera {
  kGame = 0,  // Whatever the game shows. The mod does not look at the camera.
  kCockpit,   // The game's own first-person view.
};
[[nodiscard]] const char* RaceCameraKey(RaceCamera camera);
// A word of a newer version means the game's own camera, like a missing one.
[[nodiscard]] RaceCamera RaceCameraFromKey(std::string_view key);

// The game's own view modes, in its view-mode object. Two numbers there count
// here: the mode it shows, and a request that it follows by its own means.
// Found by ChuangHoward902/first-person-native (MIT) and confirmed from the
// program by Kerosene (MIT) and rage.tools (MIT).
inline constexpr std::int32_t kViewNobody = -1;  // Request: nobody asks.
inline constexpr std::int32_t kViewThird = 0;
inline constexpr std::int32_t kViewFirst = 2;

// Whether the cockpit view should be on. Runs on the game's own clock, which
// stands still in a pause: the view stays as it is there, and a race that is
// left from the pause menu is over as soon as time goes on.
class RaceCameraGate {
 public:
  // A race counts for this long after its last sign of life.
  static constexpr std::int32_t kRaceMs = 3000;
  // Getting in and out, and the gaps in what the scripts say, settle first.
  static constexpr std::uint32_t kSettleMs = 250;

  struct Input {
    bool wanted = false;      // The player's choice.
    bool in_vehicle = false;
    bool race_seen = false;   // Ever, and then when, in game time.
    std::uint32_t race_ms = 0;
    std::uint32_t now_ms = 0;
  };
  [[nodiscard]] bool Step(const Input& input);

 private:
  bool on_ = false;
  bool pending_ = false;
  std::uint32_t pending_since_ = 0;
};

// Asks the game for its first-person view and gives the view back.
//
// The request is not ours alone. The game's scripts put 0 there to hold the view
// in third person and take away only their own 0, and launchers and other mods
// use the view too. So this asks only while nobody does, steps back when somebody
// else asks, and leaves a first-person view alone that was there before.
// A request taken away does not bring third person back: that has to be asked
// for, until it is there.
class RaceViewKeeper {
 public:
  // In game time. A launcher that holds first person itself never lets go.
  static constexpr std::uint32_t kLeaveMs = 2000;

  // What to write over the request, and only while it still is `from`.
  struct Write {
    std::int32_t from = 0;
    std::int32_t to = 0;
  };
  [[nodiscard]] std::optional<Write> Step(bool want, std::int32_t shown,
                                          std::int32_t request,
                                          std::uint32_t now_ms);
  // The game has another view object now, which knows nothing of us.
  void Forget() { *this = RaceViewKeeper{}; }

  // Something of ours is still to be taken back.
  [[nodiscard]] bool busy() const {
    return state_ != State::kIdle || brought_first_;
  }
  [[nodiscard]] bool asking() const { return state_ == State::kAsking; }
  // Times somebody else took the request from us.
  [[nodiscard]] std::uint32_t yielded() const { return yielded_; }

 private:
  enum class State { kIdle, kAsking, kLeaving };

  State state_ = State::kIdle;
  // First person is there because of us.
  bool brought_first_ = false;
  std::uint32_t leave_since_ = 0;
  std::uint32_t yielded_ = 0;
};

// The geometry of a camera on a car. The game places its own first-person camera,
// so in this version only the discovery log uses the first half, to write down
// where that camera is in each car. The second half is what a bonnet view or a
// camera of our own would need; nothing in the plugin uses it.
struct CarPose {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double heading_x = 1.0;  // Any length; the car is taken as level.
  double heading_y = 0.0;
};
struct CameraOffset {
  double right_m = 0.0;
  double forward_m = 0.0;
  double up_m = 0.0;
};
struct CameraPose {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double forward_x = 1.0;
  double forward_y = 0.0;
};
// Where a place in the world is as seen from the car. Nothing without a heading.
[[nodiscard]] std::optional<CameraOffset> SeenFromCar(const CarPose& car,
                                                      double x, double y,
                                                      double z);
[[nodiscard]] std::optional<CameraPose> CameraOnCar(const CarPose& car,
                                                    const CameraOffset& offset,
                                                    bool looking_behind = false);

// Offsets measured per car model. Unmeasured models have none.
class CameraOffsets {
 public:
  void Set(std::uint32_t model, const CameraOffset& offset) {
    offsets_[model] = offset;
  }
  [[nodiscard]] std::optional<CameraOffset> For(std::uint32_t model) const;

 private:
  std::map<std::uint32_t, CameraOffset> offsets_;
};

// Lets the view follow the car's heading a moment later. The place is never
// smoothed: at speed the camera would fall out of the car.
class CameraSmoother {
 public:
  static constexpr double kJumpM = 10.0;  // Put back on the road, say.

  explicit CameraSmoother(double follow_sec) : follow_sec_(follow_sec) {}
  [[nodiscard]] CameraPose Step(const CameraPose& wanted, double dt_sec);
  void Reset() { known_ = false; }

 private:
  double follow_sec_;
  bool known_ = false;
  CameraPose last_;
};

}  // namespace race_ai::core
