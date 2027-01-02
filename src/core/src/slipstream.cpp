#include "race_ai/core/slipstream.hpp"

namespace race_ai::core {

const char* SlipstreamName(Slipstream choice) {
  return choice == Slipstream::kGame ? "game" : "off";
}

Slipstream SlipstreamFromName(std::string_view name) {
  return name == "game" ? Slipstream::kGame : Slipstream::kOff;
}

SlipstreamKeeper::Step SlipstreamKeeper::Next(SlipstreamWish wish,
                                              std::uint8_t now) {
  if (holding_ && now != written_) {
    // Somebody else's number now, and theirs to keep.
    original_ = now;
    ++overruled_;
    holding_ = false;
  }
  if (wish == SlipstreamWish::kLeaveAlone) {
    const bool give_back = holding_ && original_ != now;
    holding_ = false;
    return give_back ? Step{true, original_} : Step{};
  }
  const bool on = wish == SlipstreamWish::kHoldOn;
  // The game takes anything but 0 for on.
  if ((now != 0) == on) return {};
  if (!holding_) original_ = now;
  written_ = on ? 1u : 0u;
  // Back to what it was: nothing of ours is left in there.
  holding_ = written_ != original_;
  return {true, written_};
}

void SlipstreamKeeper::ScriptAsked(bool on) {
  if (holding_) original_ = on ? 1u : 0u;
}

const SlipstreamBlocks::Block& SlipstreamBlocks::At(double now_sec) {
  if (!started_) {
    started_ = true;
    next_number_ += next_number_ % 2u;
    Begin(now_sec);
  }
  while (now_sec >= block_.to_sec) {
    // Nobody looked for a long time, as while the game was paused: the blocks
    // in between were never raced.
    const bool missed = now_sec - block_.to_sec > kLongestSec;
    if (missed) next_number_ += next_number_ % 2u;
    Begin(missed ? now_sec : block_.to_sec);
  }
  return block_;
}

void SlipstreamBlocks::Begin(double at_sec) {
  block_.number = next_number_++;
  if (block_.number % 2u == 0) first_on_ = rng_.Bool();
  block_.on = first_on_ == (block_.number % 2u == 0);
  block_.from_sec = at_sec;
  block_.to_sec = at_sec + rng_.Uniform(kShortestSec, kLongestSec);
}

}  // namespace race_ai::core
