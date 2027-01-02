#include "nitrous_trace.hpp"

#include "hook_sites.hpp"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cstring>
#include <iterator>

namespace race_ai::probe {
namespace {

// What scripts do with nitrous. The mod calls none of them. Addresses and names
// are those of rage.tools and VISE (both MIT), which agree; names with an
// underscore are theirs and not the game's.
struct WatchedNative {
  std::uint32_t rva;
  const char* name;
};
constexpr WatchedNative kWatched[] = {
    {0x04A90730u, "_SET_NITROUS_AI_ENABLED"},
    {0x04A8C300u, "_OVERRIDE_NITROUS_CAPACITY"},
    {0x04A907B0u, "_SET_NITROUS_LEVEL"},
    {0x04A89130u, "IS_NITROUS_ACTIVE"},
    {0x04A88170u, "_HAS_NITROUS"},
    {0x04A8A660u, "_IS_VEHICLE_RUNNING_MISSION_TASK"},
};
constexpr std::uint32_t kFirstQuestion = 3;  // From here on they only ask.

// Parts of a car. Only the first is known from the game's whole function; the
// others follow the same rule.
constexpr std::uint32_t kControlsPart = 0x0c;
constexpr std::uint32_t kUpgradesPart = 0x1e;
constexpr std::uint32_t kTasksPart = 0x2c;
constexpr std::uint32_t kDriveTask = 0x1df;
constexpr std::uint64_t kImageBytes = 0x0b06d000u;

bool Plausible(std::uint64_t address) noexcept {
  return address >= 0x10000ull && address < 0x00007fffffff0000ull;
}

// Throws nothing. It does not say so, because clang for MinGW, which the test is
// built with, ends the program when __try meets noexcept.
bool Copy(std::uint64_t address, void* out, std::size_t bytes) {
  if (!Plausible(address)) return false;
  __try {
    std::memcpy(out, reinterpret_cast<const void*>(address), bytes);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

// The same for what may be no address at all. A look at a guard page would take
// its guard away, which the __try does not undo.
bool CopyUnsure(std::uint64_t address, void* out, std::size_t bytes) {
  MEMORY_BASIC_INFORMATION about{};
  return Plausible(address) &&
         VirtualQuery(reinterpret_cast<const void*>(address), &about,
                      sizeof(about)) != 0 &&
         about.State == MEM_COMMIT &&
         (about.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0 &&
         address + bytes <= reinterpret_cast<std::uint64_t>(about.BaseAddress) +
                                about.RegionSize &&
         Copy(address, out, bytes);
}

template <typename T>
T At(const std::uint8_t* bytes, std::size_t offset) noexcept {
  T value{};
  std::memcpy(&value, bytes + offset, sizeof(value));
  return value;
}

}  // namespace

bool NitrousTrace::Bind(std::uint64_t game_base, FindPart find) {
  static_assert(std::size(kWatched) == kNatives);
  find_ = find;
  base_.store(game_base, std::memory_order_release);
  std::uint8_t code[core::kPartAccessorBytes] = {};
  known_ = Copy(game_base + hook_sites::kNitrousPartLookupRva, code,
                sizeof(code)) &&
           core::IsPartAccessor(code, hook_sites::kNitrousPartLookupRva,
                                core::kNitrousComponent,
                                {hook_sites::kPartColumnsRva,
                                 hook_sites::kPartTableRva,
                                 hook_sites::kPartStoresRva});
  return known_;
}

void NitrousTrace::SeeRacer(std::uint64_t vehicle) noexcept {
  if (!watching() || !Plausible(vehicle)) return;
  const std::uint64_t now = GetTickCount64();
  for (Racer& racer : racers_) {
    if (racer.vehicle.load(std::memory_order_relaxed) == vehicle) {
      racer.tick.store(now, std::memory_order_release);
      return;
    }
  }
  for (Racer& racer : racers_) {
    std::uint64_t old = racer.vehicle.load(std::memory_order_relaxed);
    if (old != 0 && now < racer.tick.load(std::memory_order_acquire) + 5000u) {
      continue;
    }
    if (racer.vehicle.compare_exchange_strong(old, vehicle,
                                              std::memory_order_acq_rel)) {
      racer.tick.store(now, std::memory_order_release);
      return;
    }
  }
}

std::size_t NitrousTrace::Racers(std::uint64_t* out,
                                 std::size_t capacity) const noexcept {
  const std::uint64_t now = GetTickCount64();
  std::size_t count = 0;
  for (const Racer& racer : racers_) {
    const std::uint64_t vehicle = racer.vehicle.load(std::memory_order_acquire);
    const std::uint64_t tick = racer.tick.load(std::memory_order_acquire);
    // Two threads may have noted the same car at once.
    if (vehicle == 0 || now > tick + 1000u || count == capacity ||
        std::find(out, out + count, vehicle) != out + count) {
      continue;
    }
    out[count++] = vehicle;
  }
  return count;
}

void NitrousTrace::OnNative(const void* call_context, const void* handler,
                            std::uint32_t script) noexcept {
  if (!watching() || call_context == nullptr) return;
  const std::uint64_t base = base_.load(std::memory_order_relaxed);
  const std::uint64_t rva = reinterpret_cast<std::uint64_t>(handler) - base;
  std::uint32_t native = 0;
  while (native < kNatives && kWatched[native].rva != rva) ++native;
  if (base == 0 || native == kNatives) return;
  // The call as NativeTrace reads it: arguments, results, number of arguments.
  struct {
    std::uint64_t args;
    std::uint64_t result;
    std::int32_t cells;
    std::int32_t reserved;
  } frame{};
  if (!Copy(reinterpret_cast<std::uint64_t>(call_context), &frame,
            sizeof(frame)) ||
      frame.cells < 1) {
    return;
  }
  Call call;
  call.tsc = __rdtsc();
  call.script = script;
  call.native = native;
  call.cells = static_cast<std::uint32_t>(
      std::min<std::int32_t>(frame.cells, static_cast<std::int32_t>(kCells)));
  if (!Copy(frame.args, call.args, call.cells * sizeof(call.args[0]))) return;
  // The handler is done by now.
  if (frame.result != 0) Copy(frame.result, &call.result, sizeof(call.result));
  const bool question = native >= kFirstQuestion;
  // Scripts ask the same every picture: once, when it changes, and now and then.
  std::uint64_t hash = 1469598103934665603ull ^ script;
  for (const std::uint64_t cell : call.args) {
    hash = (hash ^ cell) * 1099511628211ull;
  }
  if (native == 0 || question) hash ^= call.result & 0xffu;
  const std::uint64_t now = GetTickCount64();
  if (calls_lock_.test_and_set(std::memory_order_acquire)) return;
  // Questions come every picture and for many cars. They must not push out what
  // matters most, a script that sets something, maybe long before the race.
  const std::uint64_t pause = now - heard_ms_[native];
  const bool again = (heard_hash_[native] == hash && pause < 5000u) ||
                     (question && pause < 100u);
  if (!again) {
    if (calls_count_ < (question ? kCalls / 2u : kCalls)) {
      calls_[calls_count_++] = call;
      heard_hash_[native] = hash;
      heard_ms_[native] = now;
    } else {
      ++calls_lost_;
    }
  }
  calls_lock_.clear(std::memory_order_release);
}

bool NitrousTrace::Begin(const std::wstring& path, const char* version,
                         double tsc_hz) {
  End();
  file_ = _wfopen(path.c_str(), L"wb");
  if (file_ == nullptr) return false;
  tsc_hz_ = tsc_hz;
  const int bytes = std::fprintf(
      file_,
      "# formula-gta nitrous trace 1 version=%s. Each line begins with what it "
      "is:\n"
      "#car,t,who,driver,vehicle,model,x,y,hx,hy,speed_t,speed,throttle,brake,"
      "sane,level,capacity,active,would,bytes_90\n"
      "#upgrade,t,vehicle,items,boost_item,kind\n"
      "#controls,t,vehicle,list,entries,bytes\n"
      "#tree,t,vehicle,bytes\n"
      "#task,t,vehicle,number,class_rva,places_of_1DF,bytes_0,bytes_5D0\n"
      "#call,t,script,name,args,result\n"
      "#settings,t,text\n",
      version);
  written_ = bytes > 0 ? static_cast<std::uint64_t>(bytes) : 0;
  return std::fflush(file_) == 0;
}

void NitrousTrace::End() noexcept {
  if (file_ != nullptr) std::fclose(file_);
  file_ = nullptr;
  written_ = 0;
  looked_ = {};
}

bool NitrousTrace::Room() {
  return file_ != nullptr && written_ <= kMostBytes;
}

void NitrousTrace::Hex(const std::uint8_t* bytes, std::size_t count) {
  static constexpr char kDigits[] = "0123456789ABCDEF";
  char text[0x402];
  count = std::min(count, sizeof(text) / 2u);
  for (std::size_t at = 0; at < count; ++at) {
    text[2 * at] = kDigits[bytes[at] >> 4];
    text[2 * at + 1] = kDigits[bytes[at] & 15u];
  }
  written_ += std::fwrite(text, 1, 2 * count, file_);
}

void NitrousTrace::Settings(double now_sec, const char* text) {
  if (!Room()) return;
  const int bytes = std::fprintf(file_, "settings,%.3f,%s part_known=%d\n", now_sec,
                                 text, known_ ? 1 : 0);
  written_ += bytes > 0 ? static_cast<std::uint64_t>(bytes) : 0;
}

void NitrousTrace::Car(const NitrousSample& car) {
  if (!Room() || find_ == nullptr) return;
  std::uint64_t part_bytes = 0;
  const std::uint64_t part =
      find_(car.vehicle, core::kNitrousComponent, &part_bytes);
  // From a little before the tank to behind the petrol tanks' list.
  constexpr std::size_t kFrom = 0x90;
  std::uint8_t bytes[0x40] = {};
  const bool read = part != 0 && part_bytes >= kFrom + sizeof(bytes) &&
                    Copy(part + kFrom, bytes, sizeof(bytes));
  std::uint8_t tank[core::kNitrousBytes];
  std::memcpy(tank, bytes + core::kNitrousOffset - kFrom, sizeof(tank));
  const auto nitrous = read ? core::ReadNitrous(tank) : std::nullopt;
  int count = std::fprintf(
      file_,
      "car,%.3f,%c,%s,%llX,%08X,%.3f,%.3f,%.4f,%.4f,%.3f,%.3f,%.3f,%.3f,%d,"
      "%.5g,%.5g,%d,%s,",
      car.at_sec, car.player ? 'p' : 'o', car.ours ? "mod" : "game",
      static_cast<unsigned long long>(car.vehicle), car.model, car.x, car.y,
      car.heading_x, car.heading_y, car.speed_at_sec, car.speed_mps,
      car.throttle, car.brake, nitrous ? 1 : 0, nitrous ? nitrous->level : -1.0,
      nitrous ? nitrous->capacity : -1.0, nitrous ? nitrous->active : -1,
      car.would);
  written_ += count > 0 ? static_cast<std::uint64_t>(count) : 0;
  if (read) Hex(bytes, sizeof(bytes));
  std::fputc('\n', file_);
  if (car.player) Controls(car);
  // The rest changes seldom.
  Looked* look = nullptr;
  for (Looked& one : looked_) {
    if (one.vehicle == car.vehicle) look = &one;
  }
  if (look == nullptr) {
    look = &*std::min_element(looked_.begin(), looked_.end(),
                              [](const Looked& a, const Looked& b) {
                                return a.at_sec < b.at_sec;
                              });
    *look = Looked{car.vehicle, 0.0};
  }
  if (look->at_sec != 0.0 && car.at_sec < look->at_sec + 1.0) return;
  look->at_sec = car.at_sec;
  Upgrade(car);
  Tasks(car);
}

// The named controls of a car: pedals, steering and whatever else its driver can
// do. If firing is one of them, it is in one of these lists while the player does.
void NitrousTrace::Controls(const NitrousSample& car) {
  std::uint64_t part_bytes = 0;
  const std::uint64_t part = find_(car.vehicle, kControlsPart, &part_bytes);
  std::uint8_t bytes[0x150] = {};
  if (part == 0 || part_bytes < sizeof(bytes) ||
      !Copy(part, bytes, sizeof(bytes))) {
    return;
  }
  // Each list: how many, then where.
  constexpr std::size_t kLists[] = {0x1c, 0x5c, 0x9c};
  for (const std::size_t list : kLists) {
    const auto entries = At<std::uint32_t>(bytes, list);
    const auto where = At<std::uint64_t>(bytes, list + 4);
    std::uint8_t content[0x200] = {};
    const bool known = entries != 0 && entries <= 64 &&
                       CopyUnsure(where, content, sizeof(content));
    const int count = std::fprintf(
        file_, "controls,%.3f,%llX,%zX,%u,", car.at_sec,
        static_cast<unsigned long long>(car.vehicle), list, entries);
    written_ += count > 0 ? static_cast<std::uint64_t>(count) : 0;
    if (known) Hex(content, sizeof(content));
    std::fputc('\n', file_);
  }
  const int count =
      std::fprintf(file_, "controls,%.3f,%llX,0,0,", car.at_sec,
                   static_cast<unsigned long long>(car.vehicle));
  written_ += count > 0 ? static_cast<std::uint64_t>(count) : 0;
  Hex(bytes, sizeof(bytes));
  std::fputc('\n', file_);
}

// Which upgrade is in the slot that nitrous and KERS share.
void NitrousTrace::Upgrade(const NitrousSample& car) {
  std::uint64_t part_bytes = 0;
  const std::uint64_t part = find_(car.vehicle, kUpgradesPart, &part_bytes);
  std::uint32_t items = 0;
  std::uint64_t list = 0;
  if (part == 0 || part_bytes < 0x310u ||
      !Copy(part + 0x304, &items, sizeof(items)) || items > 256u ||
      (items != 0 && !Copy(part + 0x308, &list, sizeof(list)))) {
    return;
  }
  std::uint32_t boost = 0;
  for (std::uint32_t at = 0; at < items; ++at) {
    std::uint64_t item = 0;
    std::uint64_t about = 0;
    std::uint32_t slot = 0;
    if (CopyUnsure(list + 8ull * at, &item, sizeof(item)) &&
        CopyUnsure(item + 0x10, &about, sizeof(about)) &&
        CopyUnsure(about + 0x0c, &slot, sizeof(slot)) && slot == core::kBoostSlot) {
      CopyUnsure(item + 0x20, &boost, sizeof(boost));
      break;
    }
  }
  const int count = std::fprintf(
      file_, "upgrade,%.3f,%llX,%u,%08X,%s\n", car.at_sec,
      static_cast<unsigned long long>(car.vehicle), items, boost,
      core::NitrousKindName(core::NitrousKindOf(boost)));
  written_ += count > 0 ? static_cast<std::uint64_t>(count) : 0;
}

// What the game's driver is doing. How a tree of tasks looks is not public, so this
// takes everything in it that looks like a task, and the tasks below those.
void NitrousTrace::Tasks(const NitrousSample& car) {
  const std::uint64_t base = base_.load(std::memory_order_relaxed);
  const auto in_image = [base](std::uint64_t address) {
    return address >= base && address < base + kImageBytes;
  };
  std::uint64_t part_bytes = 0;
  const std::uint64_t part = find_(car.vehicle, kTasksPart, &part_bytes);
  std::uint64_t tree = 0;
  std::uint8_t bytes[0x80] = {};
  if (part == 0 || part_bytes < 0x80u || !Copy(part + 0x78, &tree, sizeof(tree)) ||
      !CopyUnsure(tree, bytes, sizeof(bytes))) {
    return;
  }
  int count = std::fprintf(file_, "tree,%.3f,%llX,", car.at_sec,
                           static_cast<unsigned long long>(car.vehicle));
  written_ += count > 0 ? static_cast<std::uint64_t>(count) : 0;
  Hex(bytes, sizeof(bytes));
  std::fputc('\n', file_);
  std::uint64_t tasks[10] = {};
  std::size_t found = 0;
  const auto add = [&](std::uint64_t task) {
    std::uint64_t kind = 0;
    if (found == std::size(tasks) || (task & 7u) != 0 || task == tree ||
        in_image(task) || std::find(tasks, tasks + found, task) != tasks + found ||
        !CopyUnsure(task, &kind, sizeof(kind)) || !in_image(kind)) {
      return;
    }
    tasks[found++] = task;
  };
  for (std::size_t at = 0; at < sizeof(bytes); at += 8) {
    add(At<std::uint64_t>(bytes, at));
  }
  for (std::size_t number = 0; number < found; ++number) {
    const std::uint64_t task = tasks[number];
    std::uint8_t head[0xe0] = {};
    std::uint8_t nitrous[0x28] = {};
    if (!CopyUnsure(task, head, sizeof(head))) continue;
    add(At<std::uint64_t>(head, 0x18));
    count = std::fprintf(
        file_, "task,%.3f,%llX,%zu,%08llX,", car.at_sec,
        static_cast<unsigned long long>(car.vehicle), number,
        static_cast<unsigned long long>(At<std::uint64_t>(head, 0) - base));
    written_ += count > 0 ? static_cast<std::uint64_t>(count) : 0;
    for (std::size_t at = 8; at + 2 <= sizeof(head); at += 2) {
      if (At<std::uint16_t>(head, at) == kDriveTask) {
        std::fprintf(file_, "%zX ", at);
      }
    }
    std::fputc(',', file_);
    Hex(head, sizeof(head));
    std::fputc(',', file_);
    if (CopyUnsure(task + 0x5d0, nitrous, sizeof(nitrous))) {
      Hex(nitrous, sizeof(nitrous));
    }
    std::fputc('\n', file_);
  }
}

void NitrousTrace::Poll() {
  if (file_ == nullptr) return;
  std::array<Call, kCalls> calls;
  while (calls_lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
  const std::size_t count = calls_count_;
  const std::uint32_t lost = calls_lost_;
  std::copy_n(calls_.begin(), count, calls.begin());
  calls_count_ = 0;
  calls_lost_ = 0;
  calls_lock_.clear(std::memory_order_release);
  for (std::size_t at = 0; at < count && Room(); ++at) {
    const Call& call = calls[at];
    int bytes = std::fprintf(file_, "call,%.3f,%08X,%s,",
                             static_cast<double>(call.tsc) / tsc_hz_, call.script,
                             kWatched[call.native].name);
    for (std::uint32_t cell = 0; cell < call.cells; ++cell) {
      bytes += std::fprintf(file_, cell == 0 ? "%llX" : " %llX",
                            static_cast<unsigned long long>(call.args[cell]));
    }
    bytes += std::fprintf(file_, ",%02X\n",
                          static_cast<unsigned>(call.result & 0xffu));
    written_ += bytes > 0 ? static_cast<std::uint64_t>(bytes) : 0;
  }
  if (lost != 0 && Room()) std::fprintf(file_, "# calls lost=%u\n", lost);
  std::fflush(file_);
}

const char* NitrousShadow::Would(std::uint64_t vehicle, core::NitrousView view,
                                 double now_sec) {
  Car* car = nullptr;
  for (Car& one : cars_) {
    if (one.vehicle == vehicle) {
      car = &one;
      break;
    }
    if (car == nullptr || one.last_sec < car->last_sec) car = &one;
  }
  if (car->vehicle != vehicle) {
    *car = Car{};
    car->vehicle = vehicle;
    car->last_sec = now_sec;
  }
  const double dt = std::clamp(now_sec - car->last_sec, 0.0, 1.0);
  car->last_sec = now_sec;
  if (car->moving_since_sec < 0.0 && view.speed_mps > 3.0) {
    car->moving_since_sec = now_sec;
  }
  view.now_sec = now_sec;
  view.since_start_sec =
      car->moving_since_sec < 0.0 ? 0.0 : now_sec - car->moving_since_sec;
  view.level = car->tank.Step(dt, car->driver.firing(), view.throttle);
  return core::NitrousSayName(car->driver.Step(view));
}

}  // namespace race_ai::probe
