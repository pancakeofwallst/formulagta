#include "race_setup_view.hpp"

#include <array>
#include <cstddef>
#include <iterator>

namespace race_ai::menu {
namespace {

constexpr std::uint32_t kSelected = 0x2C3D5CFFu;
constexpr std::uint32_t kText = 0xF4F7FFFFu;
constexpr std::uint32_t kMuted = 0x9DAABFFFu;
constexpr std::uint32_t kAccent = 0xFF5CA8FFu;
constexpr std::uint32_t kGood = 0x5CDD96FFu;
constexpr std::uint32_t kBad = 0xFF6B6BFFu;
constexpr std::uint32_t kOff = 0x7D8AA3FFu;
constexpr std::uint32_t kDead = 0x5A657BFFu;
constexpr std::uint32_t kBorder = 0x63779BC4u;

constexpr float kLeft = 34.0f;
constexpr float kRight = kPanelW - 34.0f;
constexpr float kFirst = 164.0f;
constexpr float kRowH = 60.0f;
constexpr float kAboutH = 122.0f;
constexpr float kFootH = 86.0f;

constexpr char kAsInGame[] = "As in the game";

constexpr const char* kLabels[kSetupRowCount] = {
    "Length", "Cars in the race", "Road", "Use it for the next race", "Back"};

// The next of these numbers, staying at the ends. One that is not among them
// counts as the first.
template <std::size_t N>
int Step(const int (&choices)[N], int now, int by) {
  int at = 0;
  for (int i = 0; i < static_cast<int>(N); ++i) {
    if (choices[i] == now) at = i;
  }
  at += by;
  if (at < 0 || at >= static_cast<int>(N)) return now;
  return choices[at];
}

core::RoadChoice StepRoad(core::RoadChoice now, int by) {
  constexpr int kLast = static_cast<int>(core::RoadChoice::kWet);
  const int next = static_cast<int>(now) + by;
  return next < 0 || next > kLast ? now : static_cast<core::RoadChoice>(next);
}

const char* RoadName(core::RoadChoice road) {
  return road == core::RoadChoice::kDamp  ? "Damp"
         : road == core::RoadChoice::kWet ? "Wet"
                                          : kAsInGame;
}

std::string ValueText(const SetupPage& page, int row) {
  const core::RaceSetup& setup = page.setup;
  switch (row) {
    case kSetupLaps:
      return setup.laps == 0 ? kAsInGame
                             : "At least " + std::to_string(setup.laps) + " laps";
    case kSetupCars:
      return setup.cars == 0 ? kAsInGame
                             : "At most " + std::to_string(setup.cars);
    case kSetupRoad:
      return RoadName(setup.road);
    case kSetupUse:
      return page.phase == core::SetupPhase::kOff ? "OFF" : "ON";
    default:
      return "Enter";
  }
}

using Lines = std::array<std::string, 4>;

Lines Describe(const SetupPage& page) {
  switch (page.selected) {
    case kSetupLaps:
      return {"Races over several laps get at least this many. They never get shorter,",
              "and races from one place to another stay as they are."};
    case kSetupCars:
      return {"The field has no more cars than this, yours included."};
    case kSetupRoad:
      return {"Makes the road wet for the race, without rain: less grip for everybody.",
              "Your opponents know about it and take more care.",
              "The road is as the game has it again after the race."};
    case kSetupUse:
      if (!SetupRowWorks(page, kSetupUse)) {
        return {"Everything above is as in the game, so there is nothing to switch on."};
      }
      return {"On: the next race you start is run like this, whichever it is.",
              "It counts once and then switches itself off. Starting that race over before",
              "its finish keeps it. It is also off whenever the game starts."};
    default:
      return {"Back to the other settings."};
  }
}

SetupWish Keep(const SetupPage& page) {
  return {page.setup, page.phase != core::SetupPhase::kOff, false};
}

SetupWish Change(const SetupPage& page, int row, int by, bool enter) {
  SetupWish wish = Keep(page);
  if (!SetupRowWorks(page, row)) return wish;
  switch (row) {
    case kSetupLaps:
      wish.setup.laps = Step(core::kLapChoices, page.setup.laps, by);
      break;
    case kSetupCars:
      wish.setup.cars = Step(core::kCarChoices, page.setup.cars, by);
      break;
    case kSetupRoad:
      wish.setup.road = StepRoad(page.setup.road, by);
      // With Enter or the mouse there is only one way, so it goes round.
      if (enter && wish.setup.road == page.setup.road) {
        wish.setup.road = core::RoadChoice::kGame;
      }
      break;
    case kSetupUse:
      wish.on = !wish.on;
      break;
    default:
      wish.close = enter;
      break;
  }
  if (enter && row == kSetupLaps && wish.setup.laps == page.setup.laps) {
    wish.setup.laps = 0;
  }
  if (enter && row == kSetupCars && wish.setup.cars == page.setup.cars) {
    wish.setup.cars = 0;
  }
  return wish;
}

}  // namespace

bool SetupRowShown(const SetupPage& page, int row) {
  return row == kSetupLaps   ? page.parts.laps
         : row == kSetupCars ? page.parts.cars
         : row == kSetupRoad ? page.parts.road
                             : true;
}

bool SetupRowWorks(const SetupPage& page, int row) {
  if (row == kSetupUse) return core::ChangesAnything(page.setup, page.parts);
  return SetupRowShown(page, row);
}

float SetupRowTop(const SetupPage& page, int row) {
  float top = kFirst;
  for (int i = 0; i < row; ++i) {
    if (SetupRowShown(page, i)) top += kRowH;
  }
  return top;
}

float SetupPanelHeight(const SetupPage& page) {
  return SetupRowTop(page, kSetupRowCount) + kAboutH + kFootH;
}

int SetupRowAt(const SetupPage& page, float x, float y) {
  if (x < 14.0f || x > kPanelW - 14.0f) return -1;
  for (int row = 0; row < kSetupRowCount; ++row) {
    const float top = SetupRowTop(page, row);
    if (SetupRowShown(page, row) && y >= top && y < top + kRowH) return row;
  }
  return -1;
}

void OpenSetup(SetupPage* page) {
  page->open = true;
  page->selected = 0;
  while (!SetupRowShown(*page, page->selected)) ++page->selected;
}

SetupWish SetupPress(SetupPage* page, Action action) {
  switch (action) {
    case Action::kUp:
    case Action::kDown:
      do {
        page->selected = (page->selected +
                          (action == Action::kDown ? 1 : kSetupRowCount - 1)) %
                         kSetupRowCount;
      } while (!SetupRowShown(*page, page->selected));
      return Keep(*page);
    case Action::kReset:
      return {};
    default:
      return Change(*page, page->selected, action == Action::kLeft ? -1 : 1,
                    action == Action::kEnter);
  }
}

SetupWish SetupClick(SetupPage* page, float x, float y) {
  const int row = SetupRowAt(*page, x, y);
  if (row < 0) return Keep(*page);
  page->selected = row;
  return Change(*page, row, 1, true);
}

std::string SetupSummary(const SetupPage& page) {
  if (page.phase == core::SetupPhase::kWaiting) return "Next race";
  if (page.phase == core::SetupPhase::kRacing) return "This race";
  return "Off";
}

void DrawSetup(const SetupPage& page, bool off, const char* version,
               Canvas* canvas) {
  const float height = SetupPanelHeight(page);
  DrawFrame(height, version, off, canvas);
  canvas->Text("Race setup", kLeft, 108.0f, 26.0f, kText, 0, true);
  const char* const state =
      page.phase == core::SetupPhase::kWaiting  ? "Waiting for the next race"
      : page.phase == core::SetupPhase::kRacing ? "In use in this race"
                                                : "Off: races are as in the game";
  canvas->Text(state, kRight, 114.0f, 18.0f,
               page.phase == core::SetupPhase::kOff ? kMuted : kGood, 2, false);
  for (int row = 0; row < kSetupRowCount; ++row) {
    if (!SetupRowShown(page, row)) continue;
    const float top = SetupRowTop(page, row);
    const bool works = SetupRowWorks(page, row);
    if (row == page.selected) {
      canvas->Rect(14.0f, top + 2.0f, kPanelW - 28.0f, kRowH - 4.0f, kSelected);
    }
    canvas->Text(kLabels[row], kLeft, top + 13.0f, 24.0f, works ? kText : kDead,
                 0, false);
    const bool on =
        row == kSetupUse && page.phase != core::SetupPhase::kOff;
    const std::uint32_t colour = !works              ? kDead
                                 : on                ? kGood
                                 : row == kSetupUse  ? kOff
                                 : row == kSetupBack ? kMuted
                                                     : kAccent;
    canvas->Text(ValueText(page, row).c_str(), kRight,
                 row == kSetupUse ? top + 13.0f : top + 16.0f,
                 row == kSetupUse ? 24.0f : 20.0f, colour, 2,
                 row == kSetupUse);
  }
  const Lines lines = Describe(page);
  float y = SetupRowTop(page, kSetupRowCount) + 10.0f;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    canvas->Text(lines[i].c_str(), kLeft, y, 18.0f, i == 0 ? kText : kMuted, 0,
                 false);
    y += 25.0f;
  }
  const float foot = height - kFootH;
  canvas->Rect(kLeft, foot, kRight - kLeft, 1.0f, kBorder);
  canvas->Text("Arrow keys or mouse      R  Reset      Esc  Back      F12  Close",
               kLeft, foot + 10.0f, 16.0f, kMuted, 0, false);
  canvas->Text(page.status.c_str(), kLeft, foot + 40.0f, 17.0f,
               page.status_is_error ? kBad : kAccent, 0, false);
}

}  // namespace race_ai::menu
