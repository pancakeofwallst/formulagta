#include "menu_view.hpp"

#include "race_setup_view.hpp"

#include "race_ai/core/driver_policy.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>

namespace race_ai::menu {
namespace {

constexpr std::uint32_t kPanelBg = 0x101622F4u;
constexpr std::uint32_t kHeaderBg = 0x1C263BFFu;
constexpr std::uint32_t kBorder = 0x63779BC4u;
constexpr std::uint32_t kSelected = 0x2C3D5CFFu;
constexpr std::uint32_t kText = 0xF4F7FFFFu;
constexpr std::uint32_t kMuted = 0x9DAABFFFu;
constexpr std::uint32_t kAccent = 0xFF5CA8FFu;
constexpr std::uint32_t kGood = 0x5CDD96FFu;
constexpr std::uint32_t kBad = 0xFF6B6BFFu;
constexpr std::uint32_t kOff = 0x7D8AA3FFu;
constexpr std::uint32_t kTrack = 0x39455EFFu;
constexpr std::uint32_t kDead = 0x5A657BFFu;
constexpr std::uint32_t kPanelInk = 0x101622FFu;

constexpr float kHeaderH = 72.0f;
constexpr float kFirstRow = 118.0f;
constexpr float kLeft = 34.0f;
constexpr float kRight = kPanelW - 34.0f;
// The sliders stand in a little, under the difficulty they belong to.
constexpr float kNested = kLeft + 26.0f;
constexpr float kAboutH = 122.0f;
constexpr float kFootH = 86.0f;
// The buttons for the levels.
constexpr float kLevelW = 118.0f;
constexpr float kLevelGap = 6.0f;
constexpr float kLevelsLeft =
    kRight - core::kDifficultyLevelCount * kLevelW -
    (core::kDifficultyLevelCount - 1) * kLevelGap;

enum class Kind {
  kSwitch, kChoice, kNitrous, kLevels, kFold, kSlider, kCamera, kAction, kPage,
  kReport
};
struct RowInfo {
  const char* label;
  Kind kind;
  float height;
};
constexpr RowInfo kRows[kRowCount] = {
    {"Disable catch-up (rubber banding)", Kind::kSwitch, 60.0f},
    {"Better Drivers", Kind::kSwitch, 60.0f},
    {"Verstappen mode", Kind::kSwitch, 60.0f},
    {"Fun mode", Kind::kSwitch, 60.0f},
    {"Slipstream", Kind::kChoice, 60.0f},
    {"Opponent nitrous", Kind::kNitrous, 46.0f},
    {"Difficulty", Kind::kLevels, 60.0f},
    {"Fine-tune", Kind::kFold, 50.0f},
    {"Pace", Kind::kSlider, 72.0f},
    {"Aggression", Kind::kSlider, 72.0f},
    {"Race camera", Kind::kCamera, 50.0f},
    {"Reset to defaults", Kind::kAction, 52.0f},
    {"Race setup", Kind::kPage, 46.0f},
    {"Record for a problem report", Kind::kReport, 46.0f},
};

// For %g, which then leaves out a decimal that is zero. A step of the slider is
// seldom a whole percent of a lap.
double OneDecimal(double value) { return std::round(value * 10.0) / 10.0; }

// The menu is sized for its tallest. A row more needs a larger kPanelMaxH, and
// above 1036 everything on a 1080-line screen gets smaller.
// The row for nitrous is not always there. While it is, the big rows make room
// for it, so that nothing gets smaller because of it.
constexpr float kBigRow = 60.0f;
constexpr float kBigRowPacked = 52.0f;
constexpr float HeightOf(int row, bool nitrous) {
  if (row == kRowNitrous && !nitrous) return 0.0f;
  return nitrous && kRows[row].height == kBigRow ? kBigRowPacked
                                                 : kRows[row].height;
}
constexpr float TallestPanel(bool nitrous) {
  float height = kFirstRow + kAboutH + kFootH;
  for (int row = 0; row < kRowCount; ++row) height += HeightOf(row, nitrous);
  return height;
}
static_assert(TallestPanel(false) <= kPanelMaxH);
static_assert(TallestPanel(true) <= kPanelMaxH);

double Round2(double value) { return std::round(value * 100.0) / 100.0; }

double SliderValue(int row, const core::LiveMenuConfig& state) {
  return row == kRowPace ? state.skill : state.aggression;
}

void SetSlider(int row, double value, core::LiveMenuConfig* state) {
  value = std::clamp(Round2(value), 0.0, 1.0);
  (row == kRowPace ? state->skill : state->aggression) = value;
}

bool* SwitchOf(int row, core::LiveMenuConfig* state) {
  return row == kRowCatchup  ? &state->native_catchup_disabled
         : row == kRowPolicy ? &state->enabled
         : row == kRowFun    ? &state->fun_mode
                             : &state->extra_speed;
}

const char* AggressionName(double aggression) {
  if (aggression < 0.35) return "Careful";
  if (aggression <= 0.65) return "Normal";
  return "Bold";
}

// A few lines about the selected row.
constexpr int kAboutLines = 4;
using RowText = std::array<std::string, kAboutLines>;

RowText DescribeRow(int row, const core::LiveMenuConfig& state, bool recording) {
  if (!RowWorks(state, row)) {
    if (row == kRowCatchup) {
      return {"Fun mode is on, and it keeps the game's own catch-up off.",
              "Your own choice is back when you switch the mode off."};
    }
    if (!state.enabled) {
      return {"Turn Better Drivers on first.", "Until then the game drives your opponents, as without the mod."};
    }
    if (row == kRowNitrous) {
      return {"Verstappen mode is on. It has extra speed of its own, so this has no say.",
              "It is still here when you switch the mode off."};
    }
    return {"Verstappen mode is on, so this has no say.",
            "It is still here when you switch the mode off."};
  }
  const double loss = core::LapLossForSkill(state.skill);
  char text[120];
  switch (row) {
    case kRowCatchup:
      return {"On: only driving decides the race. This is the fair setting.",
              "Off: the game speeds up cars behind you and slows those ahead."};
    case kRowPolicy:
      return {"On: this mod drives your opponents.",
              "Off: the game drives them, as without the mod."};
    case kRowVerstappen:
      return {
          "This mode goes after 99% of the laptime that's possible in each car. In equal",
          "machinery, most people will either lose or have to cheat to win. Right now it",
          "cheats slightly to get 3% more top speed and 15% more acceleration on the straights,",
          "but just imagine Max is using the flexi-wing before it got banned. Good luck!"};
    case kRowFun:
      return {"For close races. Drivers ahead of you wait: they brake earlier and corner slower",
              "until you catch them. Those behind race as the difficulty says, and nobody gets",
              "extra speed or grip. Drivers you pass get back up to speed bit by bit.",
              "It works best with opponents about as fast as you."};
    case kRowSlipstream:
      if (state.slipstream == core::Slipstream::kOff) {
        return {"Off: the mod leaves the slipstream to the game, which normally has it off.",
                "Switch this on to be pulled along behind another car on the straights."};
      }
      return {"The game's own slipstream, which is normally off. It counts for you, your",
              "opponents and traffic alike, and only during a race. This is a try-out: how",
              "much it pulls is still being measured. Corners should feel the same as before."};
    case kRowNitrous:
      if (state.opponent_nitrous == core::OpponentNitrous::kOff) {
        return {"Off: the mod gives opponents no nitrous or KERS, even when your own car has it.",
                "Like mine: they get the same upgrade as the car you race in."};
      }
      return {"If your car has nitrous or KERS, every opponent has the same: as strong as yours,",
              "as much of it, and it runs out and refills as yours does. If your car has none,",
              "nobody has. They use it on straights with room ahead, and never in the wet.",
              "Apart from that, nothing about their cars is changed."};
    case kRowDifficulty:
    case kRowPace:
      if (loss < 0.005) {
        return {"Opponents drive as fast as they can.",
                "They earn it: nothing about their cars is changed."};
      }
      std::snprintf(text, sizeof(text),
                    "Opponents take about %g%% longer for a lap: %.1f s on a "
                    "90 s lap.",
                    OneDecimal(loss * 100.0), loss * 90.0);
      return {text, "They brake earlier and corner slower, just as cleanly."};
    case kRowTweaks:
      return {"Two sliders for those who want it exactly their way:",
              "the pace in small steps, and how closely opponents race you."};
    case kRowAggression:
      return {state.aggression < 0.35
                  ? "They leave more room and wait for a clear gap."
              : state.aggression <= 0.65
                  ? "They race close and pass where there is room."
                  : "They follow closely and go for small gaps.",
              "This does not change how fast they are."};
    case kRowCamera:
      if (state.race_camera == core::RaceCamera::kCockpit) {
        return {"Cockpit: you see the race through your driver's eyes.",
                "It is the game's own first-person view. It comes on when you race. Your usual",
                "camera is back after the race, when you get out, or when you switch this off.",
                "Where the game holds the camera itself, the game comes first."};
      }
      return {"The game's own cameras, as without the mod.",
              "Cockpit shows your races through your driver's eyes."};
    case kRowSetup:
      return {"Choose what the next race is like. Everything is as in the game until you",
              "switch it on, and it counts for one race."};
    case kRowReport:
      if (recording) {
        return {"Recording. Race until you have seen the problem, then switch this off.",
                "That puts one file into the mod's folder race_ai\\reports."};
      }
      return {"Something wrong? Switch this on, race until it happens, switch it off again.",
              "That puts one file into the mod's folder race_ai\\reports: where the cars",
              "were and what their drivers did. Attach it to your report to help us fix it.",
              "The mod itself never sends anything, and records nothing while this is off."};
    default:
      return {"Back to the settings this mod came with."};
  }
}

std::string PaceText(const core::LiveMenuConfig& state) {
  const double loss = core::LapLossForSkill(state.skill);
  if (loss < 0.005) return "Full";
  char text[40];
  std::snprintf(text, sizeof(text), "Laps %g%% longer",
                OneDecimal(loss * 100.0));
  return text;
}

std::string AggressionText(const core::LiveMenuConfig& state) {
  char text[40];
  std::snprintf(text, sizeof(text), "%s, %.0f%%",
                AggressionName(state.aggression), state.aggression * 100.0);
  return text;
}

// The panel itself and what stands at the top of it.
void DrawPanel(float height, const char* version, Canvas* canvas) {
  canvas->Rect(0.0f, 0.0f, kPanelW, height, kPanelBg);
  canvas->Rect(0.0f, 0.0f, kPanelW, kHeaderH, kHeaderBg);
  canvas->Rect(0.0f, kHeaderH - 2.0f, kPanelW, 2.0f, kAccent);
  canvas->Rect(0.0f, 0.0f, kPanelW, 1.5f, kBorder);
  canvas->Rect(0.0f, height - 1.5f, kPanelW, 1.5f, kBorder);
  canvas->Rect(0.0f, 0.0f, 1.5f, height, kBorder);
  canvas->Rect(kPanelW - 1.5f, 0.0f, 1.5f, height, kBorder);
  canvas->Text("FORMULA GTA", kLeft, 14.0f, 32.0f, kText, 0, true);
  char corner[48];
  std::snprintf(corner, sizeof(corner), "v%s", version);
  canvas->Text(corner, kRight, 14.0f, 17.0f, kMuted, 2, false);
  // Its notice asks for this where the player sees it.
  canvas->Text("worldsmith by worldsmithh", kRight, 38.0f, 14.0f, kMuted, 2,
               false);
}

constexpr char kOffText[] =
    "Formula GTA is off: it does not recognise this game (made for build 1.0.2.1).";

constexpr const char* kCrashChoices[kCrashChoiceCount] = {
    "Report it on GitHub", "Not now", "Don't ask again"};
constexpr float kCrashFirst = 372.0f;
constexpr float kCrashRowH = 50.0f;

// The small arrow of the fold: right when closed, down when open.
void DrawArrow(float x, float y, bool open, std::uint32_t colour,
               Canvas* canvas) {
  for (int i = 0; i < 7; ++i) {
    const float at = static_cast<float>(i);
    const float length = 14.0f - 2.0f * at;
    if (open) {
      canvas->Rect(x + at, y + 3.0f + at, length, 1.0f, colour);
    } else {
      canvas->Rect(x + 3.0f + at, y + at, 1.0f, length, colour);
    }
  }
}

}  // namespace

bool RowWorks(const core::LiveMenuConfig& state, int row) {
  if (row == kRowCatchup) return !core::FunModeCounts(state);
  if (row == kRowVerstappen || row == kRowAggression) return state.enabled;
  if (row == kRowDifficulty || row == kRowPace || row == kRowFun ||
      row == kRowNitrous) {
    return state.enabled && !state.extra_speed;
  }
  return true;
}

float RowHeight(const Screen& screen, int row) {
  const bool hidden =
      (!screen.tweaks_open && (row == kRowPace || row == kRowAggression)) ||
      (!screen.camera_works && row == kRowCamera);
  return hidden ? 0.0f : HeightOf(row, screen.nitrous_works);
}

float RowTop(const Screen& screen, int row) {
  float y = kFirstRow;
  for (int i = 0; i < row; ++i) y += RowHeight(screen, i);
  return y;
}

float PanelHeight(const Screen& screen) {
  return RowTop(screen, kRowCount) + kAboutH + kFootH;
}

void SetCameraWorks(Screen* screen, bool works) {
  screen->camera_works = works;
  if (!works && screen->selected == kRowCamera) screen->selected = kRowReset;
}

void SetNitrousWorks(Screen* screen, bool works) {
  screen->nitrous_works = works;
  if (!works && screen->selected == kRowNitrous) {
    screen->selected = kRowSlipstream;
  }
}

int RowAt(const Screen& screen, float x, float y) {
  if (x < 14.0f || x > kPanelW - 14.0f) return -1;
  for (int row = 0; row < kRowCount; ++row) {
    const float top = RowTop(screen, row);
    if (y >= top && y < top + RowHeight(screen, row)) return row;
  }
  return -1;
}

core::LiveMenuConfig Apply(Screen* screen, Action action,
                           const core::LiveMenuConfig& defaults) {
  core::LiveMenuConfig next = screen->state;
  const int row = screen->selected;
  const Kind kind = kRows[row].kind;
  if (action == Action::kReset) return defaults;
  if (action == Action::kUp || action == Action::kDown) {
    const int step = action == Action::kDown ? 1 : kRowCount - 1;
    do {
      screen->selected = (screen->selected + step) % kRowCount;
    } while (RowHeight(*screen, screen->selected) <= 0.0f);
    return next;
  }
  if (!RowWorks(next, row)) return next;
  const bool enter = action == Action::kEnter;
  const int direction = action == Action::kRight ? 1 : -1;
  switch (kind) {
    case Kind::kSwitch: {
      bool* const on = SwitchOf(row, &next);
      *on = !*on;
      break;
    }
    case Kind::kChoice: {
      const int step = enter || direction > 0 ? 1 : core::kSlipstreamChoices - 1;
      next.slipstream = static_cast<core::Slipstream>(
          (static_cast<int>(next.slipstream) + step) % core::kSlipstreamChoices);
      break;
    }
    case Kind::kNitrous:  // Two choices, so every way leads to the other one.
      next.opponent_nitrous =
          next.opponent_nitrous == core::OpponentNitrous::kOff
              ? core::OpponentNitrous::kLikeMine
              : core::OpponentNitrous::kOff;
      break;
    case Kind::kLevels:
      if (!enter) {
        const int level = core::NextDifficulty(next.skill, direction);
        if (level >= 0) next.skill = core::kDifficultyLevels[level].skill;
      }
      break;
    case Kind::kFold:
      screen->tweaks_open = enter ? !screen->tweaks_open : direction > 0;
      break;
    case Kind::kSlider:
      if (!enter) {
        SetSlider(row, SliderValue(row, next) + 0.05 * direction, &next);
      }
      break;
    case Kind::kCamera:  // Two views, so every way leads to the other one.
      next.race_camera = next.race_camera == core::RaceCamera::kGame
                             ? core::RaceCamera::kCockpit
                             : core::RaceCamera::kGame;
      break;
    case Kind::kAction:
      if (enter) next = defaults;
      break;
    case Kind::kPage:
      if (enter || direction > 0) OpenSetup(&screen->setup);
      break;
    case Kind::kReport:
      screen->recording = enter ? !screen->recording : direction > 0;
      break;
  }
  return next;
}

core::LiveMenuConfig Click(Screen* screen, float x, float y, bool drag,
                           const core::LiveMenuConfig& defaults) {
  core::LiveMenuConfig next = screen->state;
  if (!drag) {
    const int row = RowAt(*screen, x, y);
    if (row < 0) return next;
    screen->selected = row;
  }
  const int row = screen->selected;
  const Kind kind = kRows[row].kind;
  if (kind == Kind::kSlider) {
    // On the slider the nearest step, above it only the selection.
    if (RowWorks(next, row) && (drag || y > RowTop(*screen, row) + 34.0f)) {
      const double share = (x - kNested) / (kRight - kNested);
      SetSlider(row, std::round(share * 20.0) / 20.0, &next);
    }
    return next;
  }
  if (drag) return next;
  if (kind == Kind::kLevels) {
    for (int level = 0; level < core::kDifficultyLevelCount; ++level) {
      const float left =
          kLevelsLeft + static_cast<float>(level) * (kLevelW + kLevelGap);
      if (RowWorks(next, row) && x >= left && x < left + kLevelW) {
        next.skill = core::kDifficultyLevels[level].skill;
      }
    }
    return next;
  }
  return Apply(screen, Action::kEnter, defaults);
}

void Draw(const Screen& screen, const char* version, Canvas* canvas) {
  const core::LiveMenuConfig& state = screen.state;
  const float height = PanelHeight(screen);
  DrawPanel(height, version, canvas);
  if (screen.off) {
    canvas->Text(kOffText, kLeft, 82.0f, 17.0f, kBad, 0, false);
  } else if (!screen.course.empty()) {
    canvas->Text(screen.course.c_str(), kLeft, 82.0f, 17.0f, kAccent, 0, false);
  }

  if (screen.tweaks_open) {
    // Ties the sliders to the row they belong to.
    const float top = RowTop(screen, kRowPace);
    canvas->Rect(kLeft + 6.0f, top, 2.0f,
                 RowTop(screen, kRowCamera) - top - 14.0f, kTrack);
  }
  for (int row = 0; row < kRowCount; ++row) {
    const float tall = RowHeight(screen, row);
    if (tall <= 0.0f) continue;
    const float y = RowTop(screen, row);
    const Kind kind = kRows[row].kind;
    const bool works = RowWorks(state, row);
    const std::uint32_t ink = works ? kText : kDead;
    if (row == screen.selected) {
      const float left = kind == Kind::kSlider ? kNested - 12.0f : 14.0f;
      canvas->Rect(left, y + 2.0f, kPanelW - 14.0f - left, tall - 4.0f,
                   kSelected);
    }
    const float label_y =
        kind == Kind::kSlider ? y + 8.0f : y + (tall - 34.0f) * 0.5f;
    const float label_x = kind == Kind::kSlider ? kNested
                          : kind == Kind::kFold ? kLeft + 26.0f
                                                : kLeft;
    canvas->Text(kRows[row].label, label_x, label_y,
                 kind == Kind::kFold || kind == Kind::kSlider ||
                         kind == Kind::kCamera || kind == Kind::kNitrous ||
                         kind == Kind::kPage ||
                         kind == Kind::kReport
                     ? 21.0f
                     : 24.0f,
                 ink, 0, false);
    switch (kind) {
      case Kind::kSwitch: {
        core::LiveMenuConfig copy = state;
        const bool on = *SwitchOf(row, &copy) ||
                        (row == kRowCatchup && core::FunModeCounts(state));
        const std::uint32_t colour = !works ? kDead
                                     : !on  ? kOff
                                     : row == kRowVerstappen ? kAccent
                                                             : kGood;
        canvas->Rect(kRight - 74.0f, label_y + 9.0f, 16.0f, 16.0f, colour);
        canvas->Text(on ? "ON" : "OFF", kRight, label_y, 24.0f, colour, 2, true);
        break;
      }
      case Kind::kChoice: {
        const bool on = state.slipstream != core::Slipstream::kOff;
        canvas->Text(on ? "GAME'S OWN" : "OFF", kRight, label_y, 24.0f,
                     on ? kGood : kOff, 2, true);
        break;
      }
      case Kind::kNitrous: {
        const bool on = state.opponent_nitrous != core::OpponentNitrous::kOff;
        canvas->Text(on ? "LIKE MINE" : "OFF", kRight, label_y, 21.0f,
                     !works ? kDead
                     : on   ? kGood
                            : kOff,
                     2, true);
        break;
      }
      case Kind::kLevels: {
        const int chosen = core::DifficultyLevelFor(state.skill);
        for (int level = 0; level < core::kDifficultyLevelCount; ++level) {
          const float left =
              kLevelsLeft + static_cast<float>(level) * (kLevelW + kLevelGap);
          const bool mine = level == chosen;
          canvas->Rect(left, y + 11.0f, kLevelW, tall - 22.0f,
                       mine && works ? kAccent : kTrack);
          canvas->Text(core::kDifficultyLevels[level].name,
                       left + kLevelW * 0.5f, y + (tall - 26.0f) * 0.5f, 19.0f,
                       !works  ? kDead
                       : mine ? kPanelInk
                              : kText,
                       1, mine);
        }
        if (chosen < 0) {
          canvas->Text("custom", kLeft + 112.0f, label_y + 7.0f, 17.0f, kMuted,
                       0, false);
        }
        break;
      }
      case Kind::kFold: {
        DrawArrow(kLeft + 1.0f, label_y + 8.0f, screen.tweaks_open, kAccent,
                  canvas);
        if (!screen.tweaks_open) {
          const std::string both = "Pace: " + PaceText(state) +
                                   "      Aggression: " + AggressionText(state);
          canvas->Text(both.c_str(), kRight, label_y + 3.0f, 17.0f,
                       RowWorks(state, kRowPace) ? kMuted : kDead, 2, false);
        }
        break;
      }
      case Kind::kSlider: {
        const std::string text =
            row == kRowPace ? PaceText(state) : AggressionText(state);
        canvas->Text(text.c_str(), kRight, label_y, 21.0f, ink, 2, false);
        const float bar_y = y + 46.0f;
        const float width = kRight - kNested;
        const float fill = width * static_cast<float>(std::clamp(
                                       SliderValue(row, state), 0.0, 1.0));
        canvas->Rect(kNested, bar_y, width, 8.0f, kTrack);
        canvas->Rect(kNested, bar_y, fill, 8.0f, works ? kAccent : kDead);
        if (row == kRowPace) {
          // Where the named levels are.
          for (const core::DifficultyLevel& level : core::kDifficultyLevels) {
            canvas->Rect(kNested + width * static_cast<float>(level.skill) - 2.0f,
                         bar_y + 11.0f, 2.0f, 6.0f, kMuted);
          }
        }
        canvas->Rect(kNested + std::clamp(fill - 5.0f, 0.0f, width - 10.0f),
                     bar_y - 6.0f, 10.0f, 20.0f, ink);
        break;
      }
      case Kind::kCamera: {
        const bool cockpit = state.race_camera == core::RaceCamera::kCockpit;
        canvas->Text(cockpit ? "Cockpit" : "Game's own", kRight, label_y, 21.0f,
                     cockpit ? kGood : kOff, 2, true);
        break;
      }
      case Kind::kAction:
        canvas->Text("Enter", kRight, label_y + 5.0f, 18.0f, kMuted, 2, false);
        break;
      case Kind::kPage:
        canvas->Text(SetupSummary(screen.setup).c_str(), kRight - 26.0f,
                     label_y + 2.0f, 18.0f,
                     screen.setup.phase == core::SetupPhase::kOff ? kMuted
                                                                  : kGood,
                     2, false);
        DrawArrow(kRight - 14.0f, label_y + 7.0f, false, kAccent, canvas);
        break;
      case Kind::kReport: {
        const std::uint32_t colour = screen.recording ? kBad : kOff;
        canvas->Rect(kRight - 74.0f, label_y + 9.0f, 14.0f, 14.0f, colour);
        canvas->Text(screen.recording ? "ON" : "OFF", kRight, label_y, 21.0f,
                     colour, 2, true);
        break;
      }
    }
  }

  const RowText about = DescribeRow(screen.selected, state, screen.recording);
  const float bottom = RowTop(screen, kRowCount) + 10.0f;
  for (int line = 0; line < kAboutLines; ++line) {
    const auto at = static_cast<std::size_t>(line);
    canvas->Text(about[at].c_str(), kLeft,
                 bottom + 25.0f * static_cast<float>(line), 18.0f,
                 line == 0 || screen.selected == kRowVerstappen ||
                         screen.selected == kRowFun ||
                         screen.selected == kRowSlipstream ||
                         screen.selected == kRowNitrous
                     ? kText
                     : kMuted,
                 0, false);
  }
  const float foot = height - kFootH;
  canvas->Rect(kLeft, foot, kRight - kLeft, 1.0f, kBorder);
  canvas->Text("Arrow keys or mouse      Enter  Change      R  Reset      F12  Close",
               kLeft, foot + 10.0f, 16.0f, kMuted, 0, false);
  // Catch-up writes the same setting of the game's as the extra speed.
  const bool in_the_way = state.enabled && state.extra_speed &&
                          !state.native_catchup_disabled;
  if (in_the_way && !screen.status_is_error) {
    canvas->Text("Disable catch-up as well, or Max gets no extra speed.", kLeft,
                 foot + 40.0f, 17.0f, kBad, 0, false);
  } else {
    canvas->Text(screen.status.c_str(), kLeft, foot + 40.0f, 17.0f,
                 screen.status_is_error ? kBad : kAccent, 0, false);
  }
}

void DrawFrame(float height, const char* version, bool off, Canvas* canvas) {
  DrawPanel(height, version, canvas);
  if (off) canvas->Text(kOffText, kLeft, 82.0f, 17.0f, kBad, 0, false);
}

float CrashPanelHeight() {
  return kCrashFirst + kCrashRowH * kCrashChoiceCount + 14.0f + kFootH;
}

int CrashChoiceAt(float x, float y) {
  if (x < 14.0f || x > kPanelW - 14.0f || y < kCrashFirst) return -1;
  const int choice = static_cast<int>((y - kCrashFirst) / kCrashRowH);
  return choice < kCrashChoiceCount ? choice : -1;
}

void DrawCrash(const CrashScreen& screen, const char* version, Canvas* canvas) {
  const float height = CrashPanelHeight();
  DrawPanel(height, version, canvas);
  canvas->Text("The game crashed last time", kLeft, 88.0f, 26.0f, kText, 0,
               true);
  canvas->Text(screen.what.c_str(), kLeft, 128.0f, 17.0f, kMuted, 0, false);
  canvas->Text(("in " + screen.where).c_str(), kLeft, 150.0f, 17.0f, kMuted, 0,
               false);
  // Whoever keeps the log gets asked about a crash, also when it is not theirs.
  canvas->Text(
      "Formula GTA logs every crash of the game, no matter what caused it.",
      kLeft, 184.0f, 18.0f, kAccent, 0, false);
  const char* const fair[] = {
      "That alone does not make it the cause. Its code was running in this one, "
      "so",
      "we want to look, but the game, a driver or another mod can be behind it "
      "too."};
  float y = 214.0f;
  for (const char* const line : fair) {
    canvas->Text(line, kLeft, y, 17.0f, kText, 0, false);
    y += 23.0f;
  }
  const char* const lines[] = {
      "Reporting opens a form on GitHub in your browser, already filled in, and the",
      "folder with the crash file. Drag that file into the form and submit it there.",
      "You need a GitHub account, and anyone can read what you submit.",
      "The mod itself sends nothing."};
  y += 8.0f;
  for (const char* const line : lines) {
    canvas->Text(line, kLeft, y, 17.0f, kMuted, 0, false);
    y += 23.0f;
  }
  for (int choice = 0; choice < kCrashChoiceCount; ++choice) {
    const float top = kCrashFirst + kCrashRowH * static_cast<float>(choice);
    if (choice == screen.selected) {
      canvas->Rect(14.0f, top + 2.0f, kPanelW - 28.0f, kCrashRowH - 4.0f,
                   kSelected);
    }
    canvas->Text(kCrashChoices[choice], kLeft, top + 8.0f, 24.0f, kText, 0,
                 false);
  }
  const float foot = height - kFootH;
  canvas->Rect(kLeft, foot, kRight - kLeft, 1.0f, kBorder);
  canvas->Text("Arrow keys or mouse      Enter  Choose      Esc  Not now", kLeft,
               foot + 10.0f, 16.0f, kMuted, 0, false);
  const std::string file =
      screen.file.empty() ? "" : "Saved in race_ai\\reports: " + screen.file;
  canvas->Text(screen.status.empty() ? file.c_str() : screen.status.c_str(),
               kLeft, foot + (screen.off ? 32.0f : 40.0f), 17.0f,
               screen.status_is_error ? kBad : kAccent, 0, false);
  if (screen.off) {
    canvas->Text(kOffText, kLeft, foot + 54.0f, 17.0f, kBad, 0, false);
  }
}

}  // namespace race_ai::menu
