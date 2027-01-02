#pragma once

#include "race_ai/core/rng.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace race_ai::core {

// The menu's choice, one for everybody on the road: the player, our drivers, the
// game's own and ordinary traffic.
enum class Slipstream : std::uint8_t {
  kOff = 0,
  // The effect the game has, but leaves switched off.
  kGame = 1,
};
inline constexpr int kSlipstreamChoices = 2;

// How live_controls.json spells it. A word this version does not know means off,
// so that a file of a later version still works.
[[nodiscard]] const char* SlipstreamName(Slipstream choice);
[[nodiscard]] Slipstream SlipstreamFromName(std::string_view name);

// What to do with the game's switch.
enum class SlipstreamWish : std::uint8_t { kLeaveAlone, kHoldOff, kHoldOn };

// Decides what to write into the game's switch, a byte that is 0 or 1, and what it
// has to be given back. It only asks for a write, so that it can be tested without
// the game. While it is left alone nothing is ever written.
class SlipstreamKeeper {
 public:
  struct Step {
    bool write = false;
    std::uint8_t value = 0;
  };

  // `now` is what the byte holds. Call it again and again: scripts can set the
  // byte too, and what they last put there is what it gets back.
  [[nodiscard]] Step Next(SlipstreamWish wish, std::uint8_t now);
  // A script asked the game for this. Seen because a script that asks for what
  // we hold already leaves no trace in the byte.
  void ScriptAsked(bool on);

  // The byte holds our number and not the game's.
  [[nodiscard]] bool holding() const { return holding_; }
  // What it gets back.
  [[nodiscard]] std::uint8_t original() const { return original_; }
  // Times somebody else changed the byte while we held it.
  [[nodiscard]] std::uint32_t overruled() const { return overruled_; }

 private:
  bool holding_ = false;
  std::uint8_t original_ = 0;
  std::uint8_t written_ = 0;
  std::uint32_t overruled_ = 0;
};

// The test that settles what the game's effect does: it is switched on and off
// within a race, in pairs of blocks, one on and one off in random order, each 20
// to 30 s long. So the same cars, course and traffic are compared with and without
// it, and nobody can tell from the time which one it is.
class SlipstreamBlocks {
 public:
  static constexpr double kShortestSec = 20.0;
  static constexpr double kLongestSec = 30.0;

  struct Block {
    // Counts from 0 through all races. Blocks 2k and 2k+1 are a pair.
    std::uint32_t number = 0;
    bool on = false;
    double from_sec = 0.0;
    double to_sec = 0.0;
  };

  explicit SlipstreamBlocks(std::uint32_t seed = 0) : rng_(seed) {}

  // The next call of At begins a new pair. What is left of the last one is lost.
  void NewRace() { started_ = false; }
  // The block at this time. Time only goes forward.
  const Block& At(double now_sec);

 private:
  void Begin(double at_sec);

  SeededRng rng_;
  Block block_;
  std::uint32_t next_number_ = 0;
  bool first_on_ = false;
  bool started_ = false;
};

}  // namespace race_ai::core
