#pragma once

#include "race_ai/core/driver_policy.hpp"
#include "race_ai/core/nitrous.hpp"
#include "race_ai/core/slipstream.hpp"
#include "race_ai/core/race_camera.hpp"

#include <string>
#include <string_view>

namespace race_ai::core {

// The in-game Luau panel writes one atomic object through vise.storage. Keep
// this small contract separate from the full configuration schema: the full
// file supplies calibration values, while the live panel only owns these
// user-facing controls.
struct LiveMenuConfig {
  bool enabled = true;
  // The chosen difficulty. Verstappen mode leaves it alone, so that it is still
  // there when the mode is switched off.
  double skill = 1.0;
  // Max Verstappen mode ("verstappen"). Files of older versions do not have it,
  // which means off.
  bool extra_speed = false;
  // Fun mode ("funMode"), missing in older files as well. Verstappen mode and
  // Better Drivers off leave the choice alone, but it does nothing meanwhile.
  bool fun_mode = false;
  // The slipstream ("slipstream"), missing in older files too. No driver setting:
  // it counts whoever drives, and for the player as well.
  Slipstream slipstream = Slipstream::kOff;
  // Nitrous and KERS for opponents ("opponentNitrous"). Missing means off.
  OpponentNitrous opponent_nitrous = OpponentNitrous::kOff;
  double aggression = 0.5;
  bool native_catchup_disabled = true;
  // The view while racing ("raceCamera"). Missing means the game's own.
  RaceCamera race_camera = RaceCamera::kGame;
};

// Whether fun mode does anything with these settings. While it does, the plugin
// keeps the game's own catch-up off, whatever the switch for it says. The choice
// here stays as the player made it.
[[nodiscard]] bool FunModeCounts(const LiveMenuConfig& config);

enum class LiveMenuParseStatus {
  kMissing,
  kInvalid,
  kOk,
};

struct LiveMenuParseResult {
  LiveMenuParseStatus status = LiveMenuParseStatus::kMissing;
  LiveMenuConfig config{};
  std::string error;
};

// Parses VISE's <script_stem>.json storage wrapper. `key` is the single entry
// written by RaceAIMenu.luau (`live_controls`). A missing key means there is no
// live override and callers should fall back to race_ai.json. Malformed or
// out-of-range values are rejected so callers can keep the last good state.
LiveMenuParseResult ParseLiveMenuStorage(std::string_view text,
                                         std::string_view key = "live_controls");

// Encodes the same single-entry JSON object for atomic persistence by the
// in-game overlay. Values are rounded to two decimals, matching the 0.05 UI
// slider steps and the staged experiment's precision.
std::string SerializeLiveMenuStorage(const LiveMenuConfig& config);

// Applies the menu-owned driver controls over a full driver-policy config and
// catch-up bypass setting. All calibration values remain untouched. In
// Verstappen mode the drivers have full skill whatever the difficulty says.
void ApplyLiveMenuConfig(const LiveMenuConfig& overlay,
                         DriverPolicyConfig* policy,
                         bool* native_catchup_disabled);

}  // namespace race_ai::core
