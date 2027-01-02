#pragma once

#include "race_ai/core/live_menu.hpp"
#include "race_ai/core/race_setup.hpp"

#include <cstdint>
#include <string>

// The settings screen without any window: what it says, what a key or click
// does to it, and how it is drawn. Sizes are pixels on a 1080-line screen.
namespace race_ai::menu {

inline constexpr float kPanelW = 760.0f;
// With the sliders folded out, the tallest it gets.
inline constexpr float kPanelMaxH = 1082.0f;

enum Row : int {
  kRowCatchup = 0,
  kRowPolicy,
  kRowVerstappen,
  kRowFun,
  kRowSlipstream,
  kRowNitrous,
  kRowDifficulty,
  kRowTweaks,
  kRowPace,
  kRowAggression,
  kRowCamera,
  kRowReset,
  kRowSetup,
  kRowReport,
  kRowCount,
};

enum class Action { kUp, kDown, kLeft, kRight, kEnter, kReset };

// The page "Race setup", see race_setup_view.hpp.
struct SetupPage {
  bool open = false;
  int selected = 0;
  core::RaceSetup setup{};
  core::SetupPhase phase = core::SetupPhase::kOff;
  // What this version can do. The rest has no row.
  core::SetupParts parts{};
  std::string status;
  bool status_is_error = false;
};

struct Screen {
  core::LiveMenuConfig state{};
  int selected = 0;
  // The sliders under the difficulty are folded out.
  bool tweaks_open = false;
  // The mod can change the view in this game. Without that there is no such row.
  bool camera_works = false;
  // The same for nitrous in opponents' cars.
  bool nitrous_works = false;
  // Races are being recorded for a problem report. Never saved: it is off again
  // at every start of the game.
  bool recording = false;
  std::string course;
  SetupPage setup;
  // The mod does nothing, because this is not the game it was made for.
  bool off = false;
  std::string status;
  bool status_is_error = false;
};

// Draws somewhere. Colours are 0xRRGGBBAA; align is 0 left, 1 centre, 2 right.
class Canvas {
 public:
  virtual ~Canvas() = default;
  virtual void Rect(float x, float y, float w, float h, std::uint32_t rgba) = 0;
  virtual void Text(const char* text, float x, float y, float size,
                    std::uint32_t rgba, int align, bool bold) = 0;
};

// What the settings become. Only moves the selection for up and down.
[[nodiscard]] core::LiveMenuConfig Apply(Screen* screen, Action action,
                                         const core::LiveMenuConfig& defaults);
// The same for a click or a drag at a place on the panel. A drag only moves
// the slider it started on.
[[nodiscard]] core::LiveMenuConfig Click(Screen* screen, float x, float y,
                                         bool drag,
                                         const core::LiveMenuConfig& defaults);
// The row at this place, or -1.
[[nodiscard]] int RowAt(const Screen& screen, float x, float y);
// Where a row begins and how tall it is; folded away it has no height.
[[nodiscard]] float RowTop(const Screen& screen, int row);
[[nodiscard]] float RowHeight(const Screen& screen, int row);
// Whether a row does anything now. The others are grey.
[[nodiscard]] bool RowWorks(const core::LiveMenuConfig& state, int row);
[[nodiscard]] float PanelHeight(const Screen& screen);
// Shows or hides the row for the view, and never leaves a hidden one selected.
void SetCameraWorks(Screen* screen, bool works);
void SetNitrousWorks(Screen* screen, bool works);

void Draw(const Screen& screen, const char* version, Canvas* canvas);
// The empty panel for a page of its own, and whether the mod is off.
void DrawFrame(float height, const char* version, bool off, Canvas* canvas);

// The question after a crash, in the same window.
enum CrashChoice : int {
  kCrashReport = 0,
  kCrashNotNow,
  kCrashNever,
  kCrashChoiceCount,
};
struct CrashScreen {
  int selected = kCrashReport;
  std::string what;
  std::string where;
  std::string file;   // The zip in the folder reports, or empty.
  bool off = false;   // As on the settings screen.
  std::string status;
  bool status_is_error = false;
};
[[nodiscard]] float CrashPanelHeight();
// The choice at this place, or -1.
[[nodiscard]] int CrashChoiceAt(float x, float y);
void DrawCrash(const CrashScreen& screen, const char* version, Canvas* canvas);

}  // namespace race_ai::menu
