#pragma once

#include <windows.h>

#include <filesystem>
#include <string>

// Writes down why the game crashed: what happened, where, and how the program
// got there, as places in its modules. No memory of the game is saved, because
// that can hold anything, and a report is public. Nothing here sends anything.
namespace race_ai::crash {

// Beside the settings. Empty for as long as the game has not crashed.
inline constexpr wchar_t kFileName[] = L"crash.log";

// From here on a crash is written into this folder. Whoever handled crashes
// before still gets to, afterwards.
bool Install(const std::filesystem::path& folder, HMODULE module,
             const char* version);
// The game or another mod may have put its own handler in front since.
void StayFirst() noexcept;
void Uninstall() noexcept;
// The process ends: takes the log away if it is empty, and waits for nobody.
void AtExit() noexcept;

// What was going on, to be written down with the crash.
void SetRace(const std::string& text) noexcept;
void SetGameKnown(bool known) noexcept;

}  // namespace race_ai::crash
