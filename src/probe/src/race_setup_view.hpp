#pragma once

#include "menu_view.hpp"

#include "race_ai/core/race_setup.hpp"

#include <string>

// The page "Race setup" of the settings window, without any window: what it says
// and what a key or click does. Menu_view.hpp opens it from a row of its own.
namespace race_ai::menu {

enum SetupRow : int {
  kSetupLaps = 0,
  kSetupCars,
  kSetupRoad,
  kSetupUse,
  kSetupBack,
  kSetupRowCount,
};

// What a key or click asks for. The page itself only moves its selection.
struct SetupWish {
  core::RaceSetup setup{};
  bool on = false;
  bool close = false;
};

// Opens the page on its first row.
void OpenSetup(SetupPage* page);
[[nodiscard]] SetupWish SetupPress(SetupPage* page, Action action);
[[nodiscard]] SetupWish SetupClick(SetupPage* page, float x, float y);
// A row this version has nothing for is not there.
[[nodiscard]] bool SetupRowShown(const SetupPage& page, int row);
// Whether a row does anything now. The others are grey.
[[nodiscard]] bool SetupRowWorks(const SetupPage& page, int row);
[[nodiscard]] float SetupRowTop(const SetupPage& page, int row);
[[nodiscard]] float SetupPanelHeight(const SetupPage& page);
// The row at this place, or -1.
[[nodiscard]] int SetupRowAt(const SetupPage& page, float x, float y);
void DrawSetup(const SetupPage& page, bool off, const char* version,
               Canvas* canvas);
// A few words for the row that opens the page.
[[nodiscard]] std::string SetupSummary(const SetupPage& page);

}  // namespace race_ai::menu
