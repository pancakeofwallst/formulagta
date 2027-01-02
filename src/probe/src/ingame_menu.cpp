#include "ingame_menu.hpp"

#include "crash_report.hpp"
#include "max_sound.hpp"
#include "menu_canvas.hpp"
#include "menu_view.hpp"
#include "race_setup_view.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <thread>
#include <utility>

namespace {

using race_ai::menu::Action;
using race_ai::menu::Screen;

constexpr wchar_t kClassName[] = L"RaceAiSettingsScreen";
constexpr char kReadyText[] =
    "Changes are saved and work at once, even in a race.";
// The question after a crash waits until the game's window has been in front
// for this long, and then takes no answer for a moment: people press Enter to
// get through the start of a game.
constexpr std::uint64_t kAskAfterMs = 3000;
constexpr std::uint64_t kNoAnswerMs = 1000;

// The lock of what the screen shares with WorkerMain, let go of when a copy
// made under it throws too: the other thread would wait for ever.
class Reading {
 public:
  explicit Reading(SRWLOCK* lock) : lock_(lock) { AcquireSRWLockShared(lock_); }
  ~Reading() { ReleaseSRWLockShared(lock_); }
  Reading(const Reading&) = delete;
  Reading& operator=(const Reading&) = delete;

 private:
  SRWLOCK* lock_;
};
class Writing {
 public:
  explicit Writing(SRWLOCK* lock) : lock_(lock) {
    AcquireSRWLockExclusive(lock_);
  }
  ~Writing() { ReleaseSRWLockExclusive(lock_); }
  Writing(const Writing&) = delete;
  Writing& operator=(const Writing&) = delete;

 private:
  SRWLOCK* lock_;
};

bool Ours(HWND window) {
  DWORD process = 0;
  if (window != nullptr) GetWindowThreadProcessId(window, &process);
  return process == GetCurrentProcessId();
}

// One key of the screen: pressed now, or held long enough to repeat.
class Key {
 public:
  Key(int code, bool repeats) : code_(code), repeats_(repeats) {}
  // Forgets the key until it has been let go.
  void Ignore() { ignore_ = true; }
  bool Hit(std::uint64_t now) {
    const SHORT state = GetAsyncKeyState(code_);
    // The low bit also catches a tap between two looks.
    const bool down = (state & 0x8000) != 0;
    const bool tapped = (state & 0x0001) != 0;
    if (ignore_) {
      ignore_ = down;
      was_down_ = down;
      return false;
    }
    const bool pressed = (down && !was_down_) || (tapped && !down && !was_down_);
    was_down_ = down;
    if (pressed) {
      next_repeat_ = now + 350;
      return true;
    }
    if (down && repeats_ && now >= next_repeat_) {
      next_repeat_ = now + 85;
      return true;
    }
    return false;
  }

 private:
  int code_;
  bool repeats_;
  bool was_down_ = false;
  bool ignore_ = false;
  std::uint64_t next_repeat_ = 0;
};

// The game hears the keyboard even while this screen is in front, so Esc would
// open its menu too. While the screen is open the few keys it uses are kept for
// it; all others, the driving keys among them, go on to the game. In CNF 2.0's
// full-game build the launcher also observes F12, and a hidden menu's press
// could make the game react and leave the menu briefly unresponsive. 1.1.1-rc.1
// installs the hook for the lifetime of the screen and consumes F12 from
// startup, before CNF or the game sees it. Each press is queued in the hook
// itself. This was tested and confirmed in the full game with Scarlett
// Doppler's cnf-loader for CNF 2.0.
//
// Every key press on the PC waits for the hook, and Windows drops one that
// takes too long, without a word. So it has a thread to itself that does
// nothing else: drawing and saving, which can take their time, are for the
// screen's thread. That one also looks at the keys, and when it sees a press
// that the hook has not heard of, it takes the press itself and has the hook
// put in again.
class KeptKeys {
 public:
  struct Press {
    int code;
    bool repeated;
  };

  static constexpr std::array<int, 9> kCodes{
      VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_RETURN, 'R', VK_ESCAPE, VK_BACK,
      VK_F12};
  static constexpr std::size_t kF12 = 8;

  KeptKeys() = default;
  KeptKeys(const KeptKeys&) = delete;
  KeptKeys& operator=(const KeptKeys&) = delete;
  ~KeptKeys() { Finish(); }

  // Starts listening without taking any key but F12. Called once as the screen
  // starts, so even the first F12 belongs to the menu. `screen` is woken by
  // each press that is kept for it.
  void Listen(HMODULE module, HWND screen) {
    if (thread_.joinable()) return;
    screen_.store(screen, std::memory_order_release);
    const HANDLE up = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (up == nullptr) return;
    try {
      thread_ = std::thread([this, module, up] {
        thread_id_ = GetCurrentThreadId();
        Main(module, up);
      });
      WaitForSingleObject(up, INFINITE);
    } catch (...) {
      // Then the keys are only looked at.
    }
    CloseHandle(up);
  }

  // The screen opens. A key that is down already belongs to the game.
  void Hold() {
    const auto now_down = Down();
    {
      const Writing lock(&lock_);
      toggle_ = false;
      letting_go_ = false;
      head_ = tail_ = 0;
      for (std::size_t i = 0; i < kCodes.size(); ++i) {
        // Preserve F12 captured on the way in. Its repeats and release must
        // stay paired with that press or holding F12 can become another fresh
        // toggle.
        early_[i] = taken_[i] || now_down[i];
      }
    }
    for (Key& key : looked_at_) key.Ignore();
    if (!installed()) PutIn();
  }
  // Takes no more keys. The one that closed the screen is still kept until it
  // is let go, or the game would hear the end of it.
  void LetGo() {
    const Writing lock(&lock_);
    letting_go_ = true;
    for (Key& key : looked_at_) key.Ignore();
  }
  // Keep the hook between uses. Reinstalling a global hook for every opening
  // is needless, and some launchers gate hook registration differently after
  // the first one. While hidden Proc consumes only F12 and passes every other
  // key through; only the final teardown removes the hook.
  void Finish() {
    if (!thread_.joinable()) return;
    PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
    thread_.join();
    const Writing lock(&lock_);
    taken_.fill(false);
  }

  [[nodiscard]] static bool installed() noexcept {
    return installed_.load(std::memory_order_acquire);
  }
  // How often a press went past the hook, so that it was put in again.
  [[nodiscard]] std::uint32_t lost() const noexcept { return lost_; }

  // F12 pressed while the screen is hidden. The hook consumes that press so
  // neither the game nor the launcher also acts on the settings key.
  bool TakeToggle() {
    const Writing lock(&lock_);
    return std::exchange(toggle_, false);
  }

  // Looks at the keys as well, those of the open screen or F12 alone, and deals
  // with presses that the hook did not hear of. Those that it keeps should not
  // show here at all. Without a hook this is all there is. It cannot keep the
  // keys from the game, but the screen remains usable and can be closed.
  void Look(bool open, bool here, std::uint64_t now) {
    const std::uint64_t before = std::exchange(looked_, now);
    bool missed = false;
    for (std::size_t i = open ? 0 : kF12; i < kCodes.size(); ++i) {
      if (!looked_at_[i].Hit(now) || !here || Shortcut()) continue;
      const Writing lock(&lock_);
      // The hook may know of this one: it hears of each before it shows here,
      // and other programs' hooks can hold it up in between.
      if (told_[i] + kHeldUpMs >= before) continue;
      missed = true;
      if (open) {
        Push(kCodes[i], false);
      } else {
        toggle_ = true;
      }
    }
    if (!missed || !installed()) return;
    ++lost_;
    PutIn();
  }

  // The next press in the order Windows delivered it. Only the screen thread
  // takes from the queue.
  bool Take(Press* press) {
    const Writing lock(&lock_);
    if (head_ == tail_) return false;
    *press = presses_[head_++ % kQueued];
    return true;
  }

 private:
  static constexpr std::uint32_t kQueued = 64;
  static constexpr std::uint64_t kHeldUpMs = 1000;
  static constexpr UINT kPutIn = WM_APP + 1;

  static std::array<bool, 9> Down() {
    std::array<bool, 9> down{};
    for (std::size_t i = 0; i < kCodes.size(); ++i) {
      down[i] = (GetAsyncKeyState(kCodes[i]) & 0x8000) != 0;
    }
    return down;
  }

  void PutIn() {
    if (thread_.joinable()) PostThreadMessageW(thread_id_, kPutIn, 0, 0);
  }

  // The hook's own thread. Windows calls Proc on it while it waits here.
  static void Main(HMODULE module, HANDLE up) noexcept {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    MSG message;
    // Only after this can the thread be sent a message.
    PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    HHOOK hook = nullptr;
    Install(module, &hook);
    SetEvent(up);
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      if (message.message == kPutIn) Install(module, &hook);
    }
    if (hook != nullptr) UnhookWindowsHookEx(hook);
    installed_.store(false, std::memory_order_release);
  }
  static void Install(HMODULE module, HHOOK* hook) noexcept {
    const auto now_down = Down();
    {
      const Writing lock(&lock_);
      // What the last one had taken is over, and it will hear no end of it.
      early_ = now_down;
      taken_.fill(false);
    }
    const HHOOK next =
        SetWindowsHookExW(WH_KEYBOARD_LL, &KeptKeys::Proc, module, 0);
    if (next == nullptr) return;
    if (*hook != nullptr) UnhookWindowsHookEx(*hook);
    *hook = next;
    installed_.store(true, std::memory_order_release);
  }

  // Under the lock, like everything that both threads use.
  static void Push(int code, bool repeated) noexcept {
    // The screen drains on every wake-up. A full queue can only be a burst
    // longer than that from keyboard repeat; the latest state is still shown,
    // and a fresh press is more useful than an old repeat.
    if (tail_ - head_ == kQueued) {
      if (repeated) return;
      ++head_;
    }
    presses_[tail_++ % kQueued] = Press{code, repeated};
  }

  static LRESULT CALLBACK Proc(int code, WPARAM what, LPARAM param) {
    if (code == HC_ACTION &&
        Keeps(what, *reinterpret_cast<const KBDLLHOOKSTRUCT*>(param))) {
      PostMessageW(screen_.load(std::memory_order_acquire), WM_NULL, 0, 0);
      return 1;
    }
    return CallNextHookEx(nullptr, code, what, param);
  }
  static bool Keeps(WPARAM what, const KBDLLHOOKSTRUCT& key) noexcept {
    for (std::size_t i = 0; i < kCodes.size(); ++i) {
      if (static_cast<DWORD>(kCodes[i]) != key.vkCode) continue;
      const Writing lock(&lock_);
      if (what != WM_KEYDOWN && what != WM_SYSKEYDOWN) {
        // A key pressed before the screen opened is let go in the game.
        early_[i] = false;
        if (!taken_[i]) return false;
        taken_[i] = false;
        told_[i] = 0;  // Over, so if the key shows again that is a new press.
        return true;
      }
      told_[i] = GetTickCount64();
      if (taken_[i]) {
        // While letting go they are those of the key that closed the screen.
        if (!letting_go_) Push(kCodes[i], true);
        return true;
      }
      // With Alt, Ctrl or the Windows key it is a shortcut, not for here.
      if ((letting_go_ && i != kF12) || early_[i] || Shortcut() ||
          !Ours(GetForegroundWindow())) {
        return false;
      }
      taken_[i] = true;
      if (letting_go_) {
        toggle_ = true;
      } else {
        Push(kCodes[i], false);
      }
      return true;
    }
    return false;
  }
  static bool Shortcut() noexcept {
    for (const int code : {VK_MENU, VK_CONTROL, VK_LWIN, VK_RWIN}) {
      if ((GetAsyncKeyState(code) & 0x8000) != 0) return true;
    }
    return false;
  }

  static inline std::atomic<bool> installed_{false};
  static inline std::atomic<HWND> screen_{nullptr};
  static inline SRWLOCK lock_{};
  static inline bool letting_go_ = true;
  static inline bool toggle_ = false;
  static inline std::array<bool, 9> early_{};
  static inline std::array<bool, 9> taken_{};
  static inline std::array<std::uint64_t, 9> told_{};
  static inline std::array<Press, kQueued> presses_{};
  static inline std::uint32_t head_ = 0;
  static inline std::uint32_t tail_ = 0;

  // Of the screen's thread alone.
  std::thread thread_;
  DWORD thread_id_ = 0;
  std::uint64_t looked_ = 0;
  std::uint32_t lost_ = 0;
  std::array<Key, 9> looked_at_{
      Key(VK_UP, true),      Key(VK_DOWN, true),   Key(VK_LEFT, true),
      Key(VK_RIGHT, true),   Key(VK_RETURN, false), Key('R', false),
      Key(VK_ESCAPE, false), Key(VK_BACK, false),  Key(VK_F12, false)};
};

bool BoundAction(int code, Action* action) {
  switch (code) {
    case VK_UP:
      *action = Action::kUp;
      return true;
    case VK_DOWN:
      *action = Action::kDown;
      return true;
    case VK_LEFT:
      *action = Action::kLeft;
      return true;
    case VK_RIGHT:
      *action = Action::kRight;
      return true;
    case VK_RETURN:
      *action = Action::kEnter;
      return true;
    case 'R':
      *action = Action::kReset;
      return true;
    default:
      return false;
  }
}

bool RepeatsBoundAction(Action action) {
  return action == Action::kUp || action == Action::kDown ||
         action == Action::kLeft || action == Action::kRight;
}

}  // namespace

// The window and what is on it. Lives on the screen's own thread.
struct IngameMenuRuntime::Window {
  IngameMenuRuntime* owner = nullptr;
  HWND handle = nullptr;
  HWND game = nullptr;
  RECT game_area{};
  float scale = 1.0f;
  Screen screen;
  bool dirty = false;
  bool dragging = false;
  bool unsaved = false;
  std::uint64_t changed_at = 0;
  std::uint64_t focus_until = 0;
  std::uint64_t report_seen = 0;
  KeptKeys keys;
  MaxSound sound;
  // The question after a crash is shown instead of the settings.
  bool asking = false;
  std::uint64_t answers_from = 0;
  race_ai::menu::CrashScreen crash;
  race_ai::crash::Opener opener;

  // On every way out of ThreadMain, so that nothing stays on top of the game
  // and no key is kept from it.
  ~Window() {
    if (handle == nullptr) return;
    Close();
    keys.Finish();
    DestroyWindow(handle);
    // Only then the sound and the browser, which can take their time to end.
  }

  // Windows calls this, and no exception may get out into Windows.
  static LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM wide,
                               LPARAM param) {
    try {
      return Handle(window, message, wide, param);
    } catch (...) {
      const auto* self = reinterpret_cast<const Window*>(
          GetWindowLongPtrW(window, GWLP_USERDATA));
      if (self != nullptr) {
        self->owner->failed_.store(true, std::memory_order_release);
      }
      return 0;
    }
  }

  static LRESULT Handle(HWND window, UINT message, WPARAM wide, LPARAM param) {
    auto* self = reinterpret_cast<Window*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
      SetWindowLongPtrW(
          window, GWLP_USERDATA,
          reinterpret_cast<LONG_PTR>(
              reinterpret_cast<CREATESTRUCTW*>(param)->lpCreateParams));
    }
    if (self != nullptr) {
      const float x = static_cast<float>(static_cast<short>(LOWORD(param))) /
                      self->scale;
      const float y = static_cast<float>(static_cast<short>(HIWORD(param))) /
                      self->scale;
      if (self->asking && message == WM_LBUTTONDOWN) {
        const int choice = race_ai::menu::CrashChoiceAt(x, y);
        if (choice >= 0 && GetTickCount64() >= self->answers_from) {
          self->Choose(choice);
        }
        return 0;
      }
      if (self->screen.setup.open && message == WM_LBUTTONDOWN) {
        self->ChangeSetup(
            race_ai::menu::SetupClick(&self->screen.setup, x, y));
        return 0;
      }
      switch (message) {
        case WM_CLOSE:
          self->Dismiss();
          return 0;
        case WM_LBUTTONDOWN:
          SetCapture(window);
          self->dragging = race_ai::menu::RowAt(self->screen, x, y) >= 0;
          self->Change(race_ai::menu::Click(&self->screen, x, y, false,
                                            self->owner->Defaults()));
          return 0;
        case WM_MOUSEMOVE:
          if (self->dragging && (wide & MK_LBUTTON) != 0) {
            self->Change(race_ai::menu::Click(&self->screen, x, y, true,
                                              self->owner->Defaults()));
          }
          return 0;
        case WM_LBUTTONUP:
          self->dragging = false;
          ReleaseCapture();
          self->Save();
          return 0;
        default:
          break;
      }
    }
    return DefWindowProcW(window, message, wide, param);
  }

  bool Create(HMODULE module) {
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.lpfnWndProc = &Window::Proc;
    type.hInstance = module;
    type.hCursor =
        LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // the arrow
    type.lpszClassName = kClassName;
    if (RegisterClassExW(&type) == 0 &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
      return false;
    }
    handle = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                             kClassName, L"Formula GTA settings", WS_POPUP, 0, 0, 1,
                             1, nullptr, nullptr, module, this);
    return handle != nullptr;
  }

  // Where the game's picture is now; false when it is not on the screen.
  bool ReadArea(RECT* area) const {
    if (!IsWindow(game) || IsIconic(game)) return false;
    RECT client{};
    POINT corner{0, 0};
    if (GetClientRect(game, &client) == FALSE ||
        ClientToScreen(game, &corner) == FALSE) {
      return false;
    }
    *area = {corner.x, corner.y, corner.x + client.right,
             corner.y + client.bottom};
    return client.right > 200 && client.bottom > 150;
  }

  bool Open(HWND front) {
    game = front;
    if (!ReadArea(&game_area)) return false;
    asking = false;
    const bool tweaks_open = screen.tweaks_open;
    screen = Screen{};
    screen.tweaks_open = tweaks_open;
    screen.state = owner->Snapshot();
    screen.course = owner->CourseStatus();
    screen.camera_works = owner->camera_works_.load(std::memory_order_acquire);
    screen.nitrous_works =
        owner->nitrous_works_.load(std::memory_order_acquire);
    TellOff();
    if (!screen.off) screen.status = kReadyText;
    screen.recording = owner->report_wanted();
    if (screen.recording) TellReport();
    TellSetup();
    return Appear();
  }

  // The same for the question after a crash.
  bool Ask(HWND front) {
    game = front;
    if (!ReadArea(&game_area)) return false;
    asking = true;
    crash = race_ai::menu::CrashScreen{};
    const race_ai::crash::Facts facts = CrashFacts();
    crash.what = facts.what;
    crash.where = facts.where;
    crash.file = CrashZip().filename().string();
    TellOff();
    answers_from = GetTickCount64() + kNoAnswerMs;
    return Appear();
  }

  bool Appear() {
    if (!Show()) return false;
    owner->open_.store(true, std::memory_order_release);
    keys.Hold();
    // For the mouse, which the game holds while it is in front.
    SetForegroundWindow(handle);
    focus_until = GetTickCount64() + 500;
    return true;
  }

  // SetForegroundWindow can be refused for a moment while a launcher's own
  // overlay hands the desktop back. Keep trying briefly, but only while the
  // foreground belongs to the game; another program must still take us away.
  void KeepFocus(std::uint64_t now) {
    if (now <= focus_until && GetForegroundWindow() == game &&
        IsWindowVisible(handle)) {
      SetForegroundWindow(handle);
    }
  }

  void Close() {
    if (!owner->open()) return;
    owner->open_.store(false, std::memory_order_release);
    keys.LetGo();
    focus_until = 0;
    if (GetCapture() == handle) ReleaseCapture();
    dragging = false;
    try {
      Save();
    } catch (...) {
      // Also on the way out because there is no memory: it stays as it was.
    }
    const bool give_back = GetForegroundWindow() == handle;
    ShowWindow(handle, SW_HIDE);
    if (give_back && IsWindow(game)) SetForegroundWindow(game);
  }

  race_ai::crash::Facts CrashFacts() const {
    std::string log;
    {
      const Reading lock(&owner->state_lock_);
      log = owner->crash_log_;
    }
    return race_ai::crash::ReadLog(log);
  }
  std::filesystem::path CrashZip() const {
    const Reading lock(&owner->state_lock_);
    return owner->crash_zip_;
  }

  // The player's answer to the question after a crash.
  void Choose(int choice) {
    crash.selected = choice;
    dirty = true;
    if (choice == race_ai::menu::kCrashNever && !StopAsking()) {
      crash.status = "Could not save that. You will be asked again.";
      crash.status_is_error = true;
      return;
    }
    owner->crash_waiting_.store(false, std::memory_order_release);
    if (choice != race_ai::menu::kCrashReport) {
      Close();
      return;
    }
    crash.status = "Opening your browser...";
    crash.status_is_error = false;
    opener.Start(race_ai::crash::IssueUrl(CrashFacts(), crash.file), CrashZip());
  }

  bool StopAsking() const {
    const std::filesystem::path flag =
        std::filesystem::path(owner->StoragePath()).parent_path() / kDoNotAsk;
    const HANDLE file =
        CreateFileW(flag.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    return true;
  }

  void Press(Action action) {
    if (!asking && screen.setup.open) {
      ChangeSetup(race_ai::menu::SetupPress(&screen.setup, action));
      return;
    }
    if (!asking) {
      Change(race_ai::menu::Apply(&screen, action, owner->Defaults()));
      return;
    }
    if (GetTickCount64() < answers_from) return;
    const int count = race_ai::menu::kCrashChoiceCount;
    if (action == Action::kUp || action == Action::kDown) {
      const int step = action == Action::kDown ? 1 : count - 1;
      crash.selected = (crash.selected + step) % count;
      dirty = true;
    } else if (action == Action::kEnter) {
      Choose(crash.selected);
    }
  }

  // Closed by the player, which also answers the question.
  void Dismiss() {
    if (asking) owner->crash_waiting_.store(false, std::memory_order_release);
    Close();
  }

  // Says what became of the browser.
  void TellOpened() {
    bool opened = false;
    if (!asking || !opener.Finished(&opened)) return;
    crash.status_is_error = !opened;
    crash.status = opened ? "The form is in your browser. Drag the file in, "
                            "then submit it."
                          : "Could not open your browser. The file is in "
                            "race_ai\\reports.";
    dirty = true;
  }

  // Says that the mod is off, or no longer.
  void TellOff() {
    const bool off = owner->off_.load(std::memory_order_acquire);
    bool& shown = asking ? crash.off : screen.off;
    if (off == shown) return;
    shown = off;
    dirty = true;
  }

  void TellCamera() {
    const bool works = owner->camera_works_.load(std::memory_order_acquire);
    if (works == screen.camera_works) return;
    race_ai::menu::SetCameraWorks(&screen, works);
    dirty = true;
  }

  void TellNitrous() {
    const bool works = owner->nitrous_works_.load(std::memory_order_acquire);
    if (works == screen.nitrous_works) return;
    race_ai::menu::SetNitrousWorks(&screen, works);
    dirty = true;
  }

  // Says how it stands with the recording for a report.
  void TellReport() {
    report_seen = owner->report_news_.load(std::memory_order_acquire);
    screen.recording = owner->report_wanted();
    const Reading lock(&owner->state_lock_);
    screen.status = owner->report_status_;
    screen.status_is_error = owner->report_failed_;
    dirty = true;
  }

  // Shows the race setup as it is now; the mod switches it off after the race.
  void TellSetup() {
    if (owner->race_setup_ == nullptr) return;
    race_ai::menu::SetupPage& page = screen.setup;
    const race_ai::core::RaceSetup setup = owner->race_setup_->setup();
    const race_ai::core::SetupPhase phase = owner->race_setup_->phase();
    if (setup == page.setup && phase == page.phase) return;
    page.setup = setup;
    page.phase = phase;
    dirty = true;
  }

  void ChangeSetup(const race_ai::menu::SetupWish& wish) {
    race_ai::menu::SetupPage& page = screen.setup;
    dirty = true;
    if (wish.close) page.open = false;
    race_ai::core::RaceSetupDesk* const desk = owner->race_setup_;
    if (desk == nullptr) return;
    // Only when the player asked for it: the race may just have ended. Off comes
    // first, as it has to work even when nothing can be saved.
    const bool shown_on = page.phase != race_ai::core::SetupPhase::kOff;
    if (shown_on && !wish.on) desk->Switch(false);
    if (wish.setup != page.setup) {
      page.status_is_error = !desk->Save(wish.setup);
      page.status = page.status_is_error
                        ? "Could not save. The old setup still applies."
                        : "Saved.";
    }
    if (wish.on && !shown_on) desk->Switch(true);
    TellSetup();
  }

  void Change(const race_ai::core::LiveMenuConfig& next) {
    const auto& now = screen.state;
    dirty = true;
    if (screen.recording != owner->report_wanted()) {
      owner->report_wanted_.store(screen.recording, std::memory_order_release);
      screen.status_is_error = false;
      screen.status = screen.recording ? "Starting to record..."
                                       : "Packing the report...";
      return;
    }
    if (next.enabled == now.enabled && next.skill == now.skill &&
        next.extra_speed == now.extra_speed &&
        next.fun_mode == now.fun_mode &&
        next.slipstream == now.slipstream &&
        next.opponent_nitrous == now.opponent_nitrous &&
        next.aggression == now.aggression &&
        next.native_catchup_disabled == now.native_catchup_disabled &&
        next.race_camera == now.race_camera) {
      return;
    }
    screen.state = next;
    unsaved = true;
    changed_at = GetTickCount64();
    // A slider that is being drawn along changes with every move of the mouse,
    // and each save waits for the disk.
    if (!dragging) Save();
  }

  // Writes down what was changed. Applying it is up to WorkerMain.
  void Save() {
    if (!std::exchange(unsaved, false)) return;
    const race_ai::core::LiveMenuConfig old = owner->Snapshot();
    dirty = true;
    screen.status_is_error = !owner->SaveState(screen.state);
    if (screen.status_is_error) {
      screen.state = old;
      screen.status = "Could not save. The old settings still apply.";
    } else {
      const bool was = old.enabled && old.extra_speed;
      const bool is = screen.state.enabled && screen.state.extra_speed;
      screen.status = "Saved.";
      if (is && !was) {
        const std::wstring settings = owner->StoragePath();
        sound.Play(settings.substr(0, settings.find_last_of(L"\\/")));
      }
      if (was && !is) sound.Stop();
    }
  }

  // Draws the screen and puts it in the middle of the game's picture.
  bool Show() {
    const float width = static_cast<float>(game_area.right - game_area.left);
    const float height = static_cast<float>(game_area.bottom - game_area.top);
    // The scale and the top edge are those of the tallest it gets, so that
    // nothing jumps when the sliders fold out.
    scale = std::min({height / 1080.0f,
                      height * 0.96f / race_ai::menu::kPanelMaxH,
                      width * 0.96f / race_ai::menu::kPanelW});
    const int w = static_cast<int>(std::lround(race_ai::menu::kPanelW * scale));
    const float panel = asking ? race_ai::menu::CrashPanelHeight()
                        : screen.setup.open
                            ? race_ai::menu::SetupPanelHeight(screen.setup)
                            : race_ai::menu::PanelHeight(screen);
    const float tallest = asking ? panel : race_ai::menu::kPanelMaxH;
    const int h = static_cast<int>(std::lround(panel * scale));
    HDC desk = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(desk);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    HBITMAP bitmap =
        CreateDIBSection(desk, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    bool shown = false;
    if (bitmap != nullptr && memory != nullptr) {
      {
        Gdiplus::Bitmap picture(w, h, w * 4, PixelFormat32bppPARGB,
                                static_cast<BYTE*>(pixels));
        race_ai::menu::GdiCanvas canvas(&picture, scale);
        if (asking) {
          race_ai::menu::DrawCrash(crash, RACE_AI_PROBE_VERSION, &canvas);
        } else if (screen.setup.open) {
          race_ai::menu::DrawSetup(screen.setup, screen.off,
                                   RACE_AI_PROBE_VERSION, &canvas);
        } else {
          race_ai::menu::Draw(screen, RACE_AI_PROBE_VERSION, &canvas);
        }
      }
      HGDIOBJ old = SelectObject(memory, bitmap);
      POINT to{game_area.left + (static_cast<int>(width) - w) / 2,
               game_area.top +
                   static_cast<int>((height - tallest * scale) * 0.5f)};
      SIZE size{w, h};
      POINT from{0, 0};
      BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
      shown = UpdateLayeredWindow(handle, desk, &to, &size, memory, &from, 0,
                                  &blend, ULW_ALPHA) != FALSE;
      SelectObject(memory, old);
      if (shown) {
        SetWindowPos(handle, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
      }
    }
    if (bitmap != nullptr) DeleteObject(bitmap);
    if (memory != nullptr) DeleteDC(memory);
    ReleaseDC(nullptr, desk);
    dirty = false;
    return shown;
  }
};

IngameMenuRuntime::~IngameMenuRuntime() {
  // At process end the thread is gone already; joining it here could hang.
  if (thread_.joinable()) thread_.detach();
}

void IngameMenuRuntime::SetStoragePath(const std::wstring& path) {
  const Writing lock(&state_lock_);
  storage_path_ = path;
}

void IngameMenuRuntime::SetSnapshot(
    const race_ai::core::LiveMenuConfig& snapshot) {
  const Writing lock(&state_lock_);
  snapshot_ = snapshot;
}

void IngameMenuRuntime::SetDefaults(
    const race_ai::core::LiveMenuConfig& defaults) {
  const Writing lock(&state_lock_);
  defaults_ = defaults;
}

void IngameMenuRuntime::SetReportStatus(const std::string& status,
                                        bool failed) {
  {
    const Writing lock(&state_lock_);
    report_status_ = status.substr(0, 90);
    report_failed_ = failed;
  }
  report_news_.fetch_add(1, std::memory_order_acq_rel);
}

void IngameMenuRuntime::AskAboutCrash(const std::string& log,
                                      const std::filesystem::path& zip) {
  {
    const Writing lock(&state_lock_);
    crash_log_ = log;
    crash_zip_ = zip;
  }
  crash_waiting_.store(true, std::memory_order_release);
}

void IngameMenuRuntime::SetCourseStatus(const std::string& status) {
  const Writing lock(&state_lock_);
  course_status_ = status.substr(0, 90);
}

race_ai::core::LiveMenuConfig IngameMenuRuntime::Snapshot() const {
  const Reading lock(&state_lock_);
  return snapshot_;
}

race_ai::core::LiveMenuConfig IngameMenuRuntime::Defaults() const {
  const Reading lock(&state_lock_);
  return defaults_;
}

std::string IngameMenuRuntime::CourseStatus() const {
  const Reading lock(&state_lock_);
  return course_status_;
}

std::wstring IngameMenuRuntime::StoragePath() const {
  const Reading lock(&state_lock_);
  return storage_path_;
}

bool IngameMenuRuntime::Start(HMODULE module, std::string* error) {
  if (thread_.joinable()) return true;
  module_ = module;
  stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (stop_event_ == nullptr) {
    if (error) *error = "no event";
    return false;
  }
  try {
    thread_ = std::thread([this] { ThreadMain(); });
  } catch (...) {
    CloseHandle(stop_event_);
    stop_event_ = nullptr;
    if (error) *error = "no thread";
    return false;
  }
  return true;
}

void IngameMenuRuntime::Stop() {
  if (!thread_.joinable()) return;
  SetEvent(stop_event_);
  thread_.join();
  CloseHandle(stop_event_);
  stop_event_ = nullptr;
}

bool IngameMenuRuntime::SaveState(const race_ai::core::LiveMenuConfig& state) {
  const std::wstring path = StoragePath();
  if (path.empty()) return false;

  const std::string json = race_ai::core::SerializeLiveMenuStorage(state);
  const std::wstring temporary =
      path + L".tmp." + std::to_wstring(GetCurrentProcessId());
  HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  std::size_t total = 0;
  bool ok = true;
  while (total < json.size()) {
    const DWORD chunk = static_cast<DWORD>(
        std::min<std::size_t>(json.size() - total, 1024u));
    DWORD written = 0;
    if (WriteFile(file, json.data() + total, chunk, &written, nullptr) == FALSE ||
        written == 0) {
      ok = false;
      break;
    }
    total += written;
  }
  if (ok && FlushFileBuffers(file) == FALSE) ok = false;
  CloseHandle(file);
  if (!ok ||
      MoveFileExW(temporary.c_str(), path.c_str(),
                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
    DeleteFileW(temporary.c_str());
    return false;
  }
  SetSnapshot(state);
  saves_.fetch_add(1, std::memory_order_acq_rel);
  return true;
}

void IngameMenuRuntime::ThreadMain() {
  ULONG_PTR gdi = 0;
  const Gdiplus::GdiplusStartupInput input;
  if (Gdiplus::GdiplusStartup(&gdi, &input, nullptr) != Gdiplus::Ok) return;
  try {
    Window window;
    window.owner = this;
    if (window.Create(module_)) {
      window.keys.Listen(module_, window.handle);
      hook_installed_.store(window.keys.installed(), std::memory_order_release);
      ready_.store(true, std::memory_order_release);
      std::uint64_t away_since = 0;
      HWND in_front = nullptr;
      std::uint64_t in_front_since = 0;
      for (;;) {
        const DWORD woke = MsgWaitForMultipleObjects(
            1, &stop_event_, FALSE, open() ? 15 : 30, QS_ALLINPUT);
        if (woke == WAIT_OBJECT_0) break;
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != FALSE) {
          DispatchMessageW(&message);
        }
        if (failed()) break;
        const std::uint64_t now = GetTickCount64();
        const HWND front = GetForegroundWindow();
        const bool here = Ours(front);
        if (front != in_front) {
          in_front = front;
          in_front_since = now;
        }
        window.keys.Look(open(), here, now);
        hook_installed_.store(window.keys.installed(),
                              std::memory_order_release);
        hook_lost_.store(window.keys.lost(), std::memory_order_release);
        if (!open()) {
          const bool toggled = window.keys.TakeToggle() && here;
          const bool elsewhere = here && front != window.handle;
          bool ask = false;
          if (elsewhere && !toggled &&
              crash_waiting_.load(std::memory_order_acquire) &&
              now - in_front_since >= kAskAfterMs) {
            in_front_since = now;  // If it cannot be shown now, a while later.
            ask = window.Ask(front);
          }
          if (ask || (toggled && elsewhere && window.Open(front))) {
            // Keys already held belong to the game.
            away_since = 0;
          }
          continue;
        }
        window.KeepFocus(now);
        // Another program in front for a moment: the screen goes away with the
        // game.
        if (here) {
          away_since = 0;
        } else if (away_since == 0) {
          away_since = now;
        }
        RECT area{};
        if (!window.ReadArea(&area) ||
            (away_since != 0 && now - away_since > 400)) {
          window.Close();
          continue;
        }
        if (here) {
          bool closing = false;
          KeptKeys::Press press{};
          while (window.keys.Take(&press)) {
            if (press.code != VK_F12 && !window.asking &&
                window.screen.setup.open &&
                (press.code == VK_ESCAPE || press.code == VK_BACK)) {
              if (!press.repeated) {
                window.screen.setup.open = false;
                window.dirty = true;
              }
              continue;
            }
            if (press.code == VK_F12 || press.code == VK_ESCAPE ||
                press.code == VK_BACK) {
              if (!press.repeated &&
                  !(window.asking && now < window.answers_from)) {
                closing = true;
                break;
              }
              continue;
            }
            Action action{};
            if (BoundAction(press.code, &action) &&
                (!press.repeated || RepeatsBoundAction(action))) {
              window.Press(action);
              if (!open()) break;  // That was an answer.
            }
          }
          if (closing) {
            window.Dismiss();
            continue;
          }
          if (!open()) continue;
        }
        // The window hears nothing of it when the button is let go elsewhere.
        if (window.unsaved && now > window.changed_at + 300 &&
            (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
          window.Save();
        }
        window.TellOpened();
        window.TellOff();
        window.TellCamera();
        window.TellNitrous();
        if (!window.asking) window.TellSetup();
        if (!window.asking && report_news_.load(std::memory_order_acquire) !=
            window.report_seen) {
          window.TellReport();
        }
        if (EqualRect(&area, &window.game_area) == FALSE) {
          window.game_area = area;
          window.dirty = true;
        }
        if (window.dirty) window.Show();
      }
    }
  } catch (...) {
    // What gets out of a thread ends the game. WorkerMain writes it down.
    failed_.store(true, std::memory_order_release);
  }
  ready_.store(false, std::memory_order_release);
  // Nobody can switch the recording off any more, so it is packed now.
  if (failed()) EndReport();
  if (failed() && race_setup_ != nullptr) race_setup_->Switch(false);
  UnregisterClassW(kClassName, module_);
  Gdiplus::GdiplusShutdown(gdi);
}
