#include "race_camera.hpp"

#include "hook_sites.hpp"

#include <windows.h>
#include <intrin.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <optional>

namespace race_ai::probe {
namespace {

// The game's pictures are about this far apart. The request lasts, so more often
// is never needed.
constexpr std::uint64_t kStepMs = 15;
constexpr std::uint64_t kRaceSeen = 1ull << 32;

// What the game's scripts can do with cameras, as far as it matters to a view in
// a race. Only for the discovery log; the mod calls none of them. The addresses
// are those of rage.tools and VISE (both MIT), which agree. Names with an
// underscore are theirs and not the game's.
struct WatchedNative {
  std::uint32_t rva;
  const char* name;
};
constexpr WatchedNative kNatives[] = {
    {0x03CD41A0u, "IS_FIRST_PERSON_CAMERA_ACTIVE"},
    {0x03CD4150u, "IS_FIRST_PERSON_AIM_CAM_ACTIVE"},
    {0x03CD43A0u, "_IS_IN_GAMEPLAY_CAM_VIEW_MODE"},
    {0x03CD4350u, "_IS_IN_FULL_FIRST_PERSON_MODE"},
    {0x03CD8C10u, "_SET_VIEW_MODE_FIRST_PERSON"},
    {0x03CCDCE0u, "_CAM_SET_VIEW_MODE_LOCKED"},
    {0x03CD7460u, "SET_FOLLOW_PED_CAM_VIEW_MODE"},
    {0x03CCE2B0u, "_CLEAR_FOLLOW_PED_CAM_VIEW_MODE"},
    {0x03CD8BC0u, "_SET_GAMEPLAY_CAM_BASE_VIEW_MODE"},
    {0x03CD8AF0u, "_FORCE_VIEW_FLAG"},
    {0x03CCE270u, "_CLEAR_CAM_BOOL_OVERRIDE"},
    {0x03212B20u, "_CREATE_CAMERA_VIEW_MODE_OVERRIDE"},
    {0x03CD5EE0u, "RENDER_SCRIPT_CAMS"},
    {0x03CD9430u, "STOP_RENDERING_SCRIPT_CAMS_USING_CATCH_UP"},
    {0x03CD93D0u, "_STOP_RENDERING_SCRIPT_CAMS_USING_BLEND"},
    {0x03CCFE80u, "CREATE_CAMERA"},
    {0x03CCFEE0u, "CREATE_CAMERA_WITH_PARAMS"},
    {0x03CD00E0u, "DESTROY_CAM"},
    {0x03CD64A0u, "SET_CAM_ACTIVE"},
    {0x03CD6440u, "SET_CAM_ACTIVE_WITH_INTERP"},
    {0x03CCD8E0u, "ATTACH_CAM_TO_ENTITY"},
};

bool Plausible(std::uint64_t address) noexcept {
  return address >= 0x10000ull && address < 0x00007fffffff0000ull;
}

// These three throw nothing. They do not say so, because clang for MinGW, which
// the test is built with, ends the program when __try meets noexcept.
bool Copy(std::uint64_t address, void* out, std::size_t bytes) {
  if (!Plausible(address)) return false;
  __try {
    std::memcpy(out, reinterpret_cast<const void*>(address), bytes);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

// Writes the request if it still is what it was. False only when the memory is
// not there: a request somebody changed meanwhile is theirs.
bool Swap(std::uint64_t address, std::int32_t from, std::int32_t to) {
  if (!Plausible(address)) return false;
  __try {
    _InterlockedCompareExchange(reinterpret_cast<volatile long*>(address),
                                static_cast<long>(to), static_cast<long>(from));
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

bool AskForView(std::uint64_t function, std::uint64_t* view) {
  __try {
    *view = reinterpret_cast<std::uint64_t(__fastcall*)()>(function)();
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

template <std::size_t kSize>
bool Same(std::uint64_t address, const std::uint8_t (&expected)[kSize]) noexcept {
  std::uint8_t actual[kSize] = {};
  return Copy(address, actual, kSize) &&
         std::memcmp(actual, expected, kSize) == 0;
}

bool SaneMode(std::int32_t mode) noexcept { return mode >= -1 && mode <= 8; }

}  // namespace

bool RaceCameraRuntime::Bind(std::uint64_t game_base, std::string* error) {
  static_assert(std::size(kNatives) <= kMostNatives);
  std::uint64_t update = 0;
  const char* wrong = nullptr;
  if (!Same(game_base + hook_sites::kViewObjectRva,
            hook_sites::kViewObjectCode)) {
    wrong = "view_object";
  } else if (!Same(game_base + hook_sites::kViewSwitchRva,
                   hook_sites::kViewSwitchCode) ||
             !Same(game_base + hook_sites::kViewCompareRva,
                   hook_sites::kViewCompareCode)) {
    wrong = "view_switch";
  } else if (!Copy(game_base + hook_sites::kViewTableRva + 5u * 8u, &update,
                   sizeof(update)) ||
             update != game_base + hook_sites::kViewUpdateRva) {
    wrong = "view_table";
  }
  // Another mod may have changed this code. Then the view is that mod's.
  if (wrong != nullptr) {
    *error = std::string("unexpected code at ") + wrong;
    return false;
  }
  base_.store(game_base, std::memory_order_release);
  bound_.store(true, std::memory_order_release);
  return true;
}

void RaceCameraRuntime::SeeRace() noexcept {
  const std::uint64_t base = base_.load(std::memory_order_acquire);
  std::uint32_t game_ms = 0;
  if (base == 0 ||
      !Copy(base + hook_sites::kGameTimeMsRva, &game_ms, sizeof(game_ms))) {
    return;
  }
  race_.store(kRaceSeen | game_ms, std::memory_order_release);
}

void RaceCameraRuntime::SwitchOff() noexcept {
  wanted_.store(false, std::memory_order_release);
  tracing_.store(false, std::memory_order_release);
}

bool RaceCameraRuntime::WaitUntilBack(std::uint32_t most_ms) noexcept {
  const std::uint64_t until = GetTickCount64() + most_ms;
  for (;;) {
    // Nobody is in the middle of a step that began before SwitchOff.
    bool back = false;
    if (!stepping_.test_and_set(std::memory_order_acquire)) {
      back = !busy_.load(std::memory_order_relaxed);
      stepping_.clear(std::memory_order_release);
    }
    if (back) return true;
    if (GetTickCount64() >= until) return false;
    Sleep(5);
  }
}

bool RaceCameraRuntime::News(std::string* line) {
  if (lines_left_ <= 0) return false;
  if (failed_.load(std::memory_order_acquire)) {
    if (told_failure_) return false;
    told_failure_ = true;
    *line = std::string("race_camera_failed until=restart reason=") +
            reason_.load(std::memory_order_acquire);
    return true;
  }
  const std::uint64_t now = status_.load(std::memory_order_acquire);
  if (now == told_) return false;
  told_ = now;
  --lines_left_;
  char text[160];
  std::snprintf(text, sizeof(text),
                "race_camera cockpit=%s asking=%s shown=%d request=%d yielded=%u",
                (now & 0xf) != 0 ? "true" : "false",
                ((now >> 4) & 0xf) != 0 ? "true" : "false",
                static_cast<int>((now >> 8) & 0xf) - 1,
                static_cast<int>((now >> 12) & 0xf) - 1,
                static_cast<unsigned>(now >> 16));
  *line = text;
  return true;
}

void RaceCameraRuntime::OnNative(
    const void* call_context, const void* handler, std::uint32_t script,
    const core::PlayerVehicleTracker& player) noexcept {
  const bool trace = tracing();
  if (trace) NoteNative(call_context, handler, script);
  if (!trace && !wanted_.load(std::memory_order_relaxed) &&
      !busy_.load(std::memory_order_relaxed)) {
    return;
  }
  if (!works()) return;
  const std::uint64_t now = GetTickCount64();
  if (now < next_ms_.load(std::memory_order_relaxed) ||
      stepping_.test_and_set(std::memory_order_acquire)) {
    return;
  }
  next_ms_.store(now + kStepMs, std::memory_order_relaxed);
  Step(player);
  stepping_.clear(std::memory_order_release);
}

std::uint64_t RaceCameraRuntime::FindView() noexcept {
  const std::uint64_t base = base_.load(std::memory_order_relaxed);
  std::uint64_t view = 0;
  if (!AskForView(base + hook_sites::kViewObjectRva, &view)) {
    Fail("view_object_fault");
    return 0;
  }
  if (view == 0) return 0;  // The game is loading.
  std::uint64_t table = 0;
  if ((view & 7u) != 0 || !Copy(view, &table, sizeof(table)) ||
      table != base + hook_sites::kViewTableRva) {
    Fail("not_a_view_object");
    return 0;
  }
  return view;
}

void RaceCameraRuntime::Step(const core::PlayerVehicleTracker& player) noexcept {
  const std::uint64_t base = base_.load(std::memory_order_relaxed);
  core::RaceCameraGate::Input input;
  if (!Copy(base + hook_sites::kGameTimeMsRva, &input.now_ms,
            sizeof(input.now_ms))) {
    Fail("game_time");
    return;
  }
  const std::uint64_t race = race_.load(std::memory_order_acquire);
  input.wanted = wanted_.load(std::memory_order_acquire);
  input.race_seen = (race & kRaceSeen) != 0;
  input.race_ms = static_cast<std::uint32_t>(race);
  input.in_vehicle = player.InVehicle();
  const bool on = gate_.Step(input);
  // Between races the game's camera is left alone, and not even looked for.
  if (!on && !keeper_.busy() && !tracing()) {
    busy_.store(false, std::memory_order_relaxed);
    status_.store(status_.load(std::memory_order_relaxed) & ~0xffull,
                  std::memory_order_release);
    return;
  }
  const std::uint64_t view = FindView();
  // Without one just now: the same one may come back, with our request in it.
  if (view == 0) return;
  if (view != view_) {
    view_ = view;
    keeper_.Forget();
  }
  std::int32_t shown = 0;
  std::int32_t request = 0;
  if (!Copy(view + hook_sites::kViewShown, &shown, sizeof(shown)) ||
      !Copy(view + hook_sites::kViewRequest, &request, sizeof(request)) ||
      !SaneMode(shown) || !SaneMode(request)) {
    // From here on nobody looks after the view any more. Without this a request
    // of ours would stay and hold first person until the game is restarted.
    if (keeper_.asking()) {
      Swap(view + hook_sites::kViewRequest, core::kViewFirst,
           core::kViewNobody);
    }
    Fail("view_fields");
    return;
  }
  const std::optional<core::RaceViewKeeper::Write> write =
      keeper_.Step(on, shown, request, input.now_ms);
  busy_.store(keeper_.busy(), std::memory_order_relaxed);
  if (write &&
      !Swap(view + hook_sites::kViewRequest, write->from, write->to)) {
    Fail("view_write");
    return;
  }
  const auto nibble = [](std::int32_t value) {
    return static_cast<std::uint64_t>(value + 1) & 0xfu;
  };
  status_.store((on ? 1ull : 0ull) | ((keeper_.asking() ? 1ull : 0ull) << 4) |
                    (nibble(shown) << 8) |
                    (nibble(write ? write->to : request) << 12) |
                    (static_cast<std::uint64_t>(keeper_.yielded()) << 16),
                std::memory_order_release);
  if (tracing()) NoteView(view);
}

void RaceCameraRuntime::Fail(const char* reason) noexcept {
  reason_.store(reason, std::memory_order_release);
  failed_.store(true, std::memory_order_release);
  busy_.store(false, std::memory_order_relaxed);
}

void RaceCameraRuntime::NoteView(std::uint64_t view) noexcept {
  const std::uint64_t now = GetTickCount64();
  if (now < next_view_ms_) return;
  next_view_ms_ = now + 500;
  Record record;
  record.kind = Record::Kind::kView;
  if (!Copy(view, record.view, sizeof(record.view))) return;
  Push(record);
}

void RaceCameraRuntime::NoteNative(const void* call_context,
                                   const void* handler,
                                   std::uint32_t script) noexcept {
  const std::uint64_t base = base_.load(std::memory_order_relaxed);
  if (base == 0 || call_context == nullptr) return;
  const std::uint64_t rva = reinterpret_cast<std::uint64_t>(handler) - base;
  std::uint32_t native = 0;
  while (native < std::size(kNatives) && kNatives[native].rva != rva) ++native;
  if (native == std::size(kNatives)) return;
  // The call as NativeTrace reads it: arguments, results, number of arguments.
  struct {
    std::uint64_t args;
    std::uint64_t result;
    std::int32_t cells;
    std::int32_t reserved;
  } call{};
  const auto context = reinterpret_cast<std::uint64_t>(call_context);
  if (!Copy(context, &call, sizeof(call)) || call.cells < 0) return;
  Record record;
  record.kind = Record::Kind::kNative;
  record.script = script;
  record.native = native;
  record.cells = static_cast<std::uint32_t>(call.cells < 8 ? call.cells : 8);
  if (record.cells != 0 &&
      !Copy(call.args, record.args, record.cells * sizeof(record.args[0]))) {
    return;
  }
  Copy(call.result, &record.result, sizeof(record.result));
  // Scripts ask the same every picture: once, when it changes, and now and then.
  std::uint64_t hash = 1469598103934665603ull ^ script;
  for (const std::uint64_t cell : record.args) {
    hash = (hash ^ cell) * 1099511628211ull;
  }
  if (stepping_.test_and_set(std::memory_order_acquire)) return;
  const std::uint64_t now = GetTickCount64();
  Heard& heard = heard_[native];
  const std::uint64_t pause = hash == heard.args_hash ? 10000u : 100u;
  const bool due = heard.at_ms == 0 || now - heard.at_ms >= pause;
  if (due) heard = Heard{hash, now};
  stepping_.clear(std::memory_order_release);
  if (due) Push(record);
}

void RaceCameraRuntime::SeePlayersCar(const core::VehicleReading& car) noexcept {
  const std::uint64_t base = base_.load(std::memory_order_relaxed);
  const std::uint64_t now = GetTickCount64();
  if (!tracing() || base == 0 ||
      now < next_eye_ms_.load(std::memory_order_relaxed)) {
    return;
  }
  next_eye_ms_.store(now + 500, std::memory_order_relaxed);
  // Right, forward and up with four numbers each, then the place, which counts
  // from a block of 32 m as in ReadVehicle, the angle of view and the near edge.
  float camera[22] = {};
  if (!Copy(base + hook_sites::kPictureCameraRva, camera, sizeof(camera))) return;
  std::int16_t blocks[2] = {};
  std::memcpy(blocks, &camera[15], sizeof(blocks));
  const core::CarPose pose{car.x, car.y, car.z, car.heading_x, car.heading_y};
  const auto eye = core::SeenFromCar(pose, camera[12] + 32.0 * blocks[0],
                                     camera[13] + 32.0 * blocks[1], camera[14]);
  if (!eye) return;
  Record record;
  record.kind = Record::Kind::kEye;
  record.model = car.model;
  record.eye = *eye;
  constexpr double kDegrees = 57.29577951308232;
  const double ahead = camera[4] * car.heading_x + camera[5] * car.heading_y;
  const double left = camera[5] * car.heading_x - camera[4] * car.heading_y;
  record.numbers[0] = static_cast<float>(std::atan2(left, ahead) * kDegrees);
  record.numbers[1] = static_cast<float>(
      std::atan2(camera[6], std::hypot(camera[4], camera[5])) * kDegrees);
  record.numbers[2] = static_cast<float>(
      std::atan2(camera[2], std::hypot(camera[0], camera[1])) * kDegrees);
  record.numbers[3] = camera[20];
  record.numbers[4] = camera[21];
  record.numbers[5] = static_cast<float>(car.half_length_m);
  record.numbers[6] = static_cast<float>(car.half_width_m);
  Push(record);
}

void RaceCameraRuntime::Push(const Record& record) noexcept {
  if (records_lock_.test_and_set(std::memory_order_acquire)) return;
  if (count_ < kRecords) {
    Record& slot = records_[(first_ + count_++) % kRecords];
    slot = record;
    Copy(base_.load(std::memory_order_relaxed) + hook_sites::kGameTimeMsRva,
         &slot.game_ms, sizeof(slot.game_ms));
  } else {
    ++lost_;
  }
  records_lock_.clear(std::memory_order_release);
}

bool RaceCameraRuntime::NextTraceLine(std::string* line) {
  Record record;
  std::uint32_t lost = 0;
  while (records_lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
  const bool any = count_ != 0;
  if (any) {
    record = records_[first_];
    first_ = (first_ + 1) % kRecords;
    --count_;
    lost = lost_;
    lost_ = 0;
  }
  records_lock_.clear(std::memory_order_release);
  if (!any) return false;

  char text[256];
  if (record.kind == Record::Kind::kView) {
    const auto number = [&record](std::size_t at) {
      std::int32_t value = 0;
      std::memcpy(&value, record.view + at, sizeof(value));
      return static_cast<int>(value);
    };
    std::snprintf(text, sizeof(text),
                  "camera_view game_ms=%u shown=%d previous=%d once=%d request=%d "
                  "bytes_80=",
                  record.game_ms, number(hook_sites::kViewShown), number(0x9c),
                  number(0xa4), number(hook_sites::kViewRequest));
    *line = text;
    for (std::size_t at = 0x80; at < sizeof(record.view); ++at) {
      std::snprintf(text, sizeof(text), "%02X", record.view[at]);
      line->append(text);
    }
  } else if (record.kind == Record::Kind::kNative) {
    const WatchedNative& native = kNatives[record.native];
    std::snprintf(text, sizeof(text),
                  "camera_native game_ms=%u script=%08X rva=0x%08X name=%s args=",
                  record.game_ms, record.script, native.rva, native.name);
    *line = text;
    for (std::uint32_t cell = 0; cell < record.cells; ++cell) {
      std::snprintf(text, sizeof(text), cell == 0 ? "%llX" : ",%llX",
                    static_cast<unsigned long long>(record.args[cell]));
      line->append(text);
    }
    std::snprintf(text, sizeof(text), " result=%llX",
                  static_cast<unsigned long long>(record.result));
    line->append(text);
  } else {
    std::snprintf(text, sizeof(text),
                  "camera_eye game_ms=%u model=%08X right=%.3f forward=%.3f "
                  "up=%.3f yaw=%.1f pitch=%.1f roll=%.1f fov=%.1f near=%.3f "
                  "half_length=%.2f half_width=%.2f",
                  record.game_ms, record.model, record.eye.right_m,
                  record.eye.forward_m, record.eye.up_m, record.numbers[0],
                  record.numbers[1], record.numbers[2], record.numbers[3],
                  record.numbers[4], record.numbers[5], record.numbers[6]);
    *line = text;
  }
  if (lost != 0) line->append(" lost_before=").append(std::to_string(lost));
  return true;
}

}  // namespace race_ai::probe
