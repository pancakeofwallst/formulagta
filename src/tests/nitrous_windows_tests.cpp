// The nitrous recording against a stand-in for the game: made-up memory laid out as
// the public notes describe it. It shows that the recording writes down what is
// there, takes no nonsense for a tank, survives pointers into nowhere, and changes
// nothing. It does not show that the real game looks like this.
//
// On Linux, from src. clang compiles it, because GCC has no __try, and GCC links.
// Without -fasync-exceptions clang leaves the memcpy in a __try unguarded, which
// MSVC does not; with it, clang 18 cannot compile the other two files.
//   C="clang++ --target=x86_64-w64-mingw32 -std=c++17 -fms-extensions
//     -Icore/include -Iprobe/src"
//   $C -fasync-exceptions -c probe/src/nitrous_trace.cpp -o a_nitrous.o
//   $C -c core/src/nitrous.cpp -o b_nitrous.o
//   $C -c tests/nitrous_windows_tests.cpp -o c_nitrous.o
//   x86_64-w64-mingw32-g++ -static *nitrous*.o -o nitrous_windows_tests.exe
//   wine nitrous_windows_tests.exe
#include "nitrous_trace.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace race_ai;

namespace {

int failures = 0;
#define CHECK(what)                                         \
  do {                                                      \
    if (!(what)) {                                          \
      ++failures;                                           \
      std::printf("FAILED line %d: %s\n", __LINE__, #what); \
    }                                                       \
  } while (false)

using Bytes = std::vector<std::uint8_t>;
std::map<std::uint32_t, Bytes>* g_parts = nullptr;

std::uint64_t Find(std::uint64_t, std::uint32_t part,
                   std::uint64_t* bytes) noexcept {
  const auto found = g_parts->find(part);
  if (found == g_parts->end()) return 0;
  *bytes = found->second.size();
  return reinterpret_cast<std::uint64_t>(found->second.data());
}

template <typename T>
void Put(Bytes* bytes, std::size_t at, T value) {
  std::memcpy(bytes->data() + at, &value, sizeof(value));
}
std::uint64_t Where(const Bytes& bytes) {
  return reinterpret_cast<std::uint64_t>(bytes.data());
}

std::string ReadAll() {
  std::string text;
  if (std::FILE* file = std::fopen("nitrous_test.csv", "rb")) {
    char some[4096];
    for (std::size_t count; (count = std::fread(some, 1, sizeof(some), file)) != 0;) {
      text.append(some, count);
    }
    std::fclose(file);
  }
  return text;
}

}  // namespace

int main() {
  // The "game": only addresses count, nothing in it is ever run or read but the
  // place of one function.
  constexpr std::size_t kImage = 0x0b06d000u;
  void* const image = VirtualAlloc(nullptr, kImage, MEM_RESERVE | MEM_COMMIT,
                                   PAGE_READWRITE);
  CHECK(image != nullptr);
  if (image == nullptr) return 1;
  const auto base = reinterpret_cast<std::uint64_t>(image);

  std::map<std::uint32_t, Bytes> parts;
  g_parts = &parts;
  Bytes& tank = parts[0x12] = Bytes(0x100);
  Put(&tank, 0xa4, 25.0f);
  Put(&tank, 0xa8, 100.0f);
  tank[0xac] = 1;
  Bytes& controls = parts[0x0c] = Bytes(0x180);
  Bytes entries(0x400);
  Put(&entries, 0x00, 0x0E83633Cu);
  Put(&controls, 0x1c, 3u);
  Put(&controls, 0x20, Where(entries));
  Put(&controls, 0x5c, 2u);
  Put(&controls, 0x60, std::uint64_t{0x123456789000});  // Nowhere.
  Bytes& upgrades = parts[0x1e] = Bytes(0x400);
  Bytes about(0x20), item(0x30), other_about(0x20), other(0x30), list(16);
  Put(&about, 0x0c, core::kBoostSlot);
  Put(&item, 0x10, Where(about));
  Put(&item, 0x20, core::kKersItem);
  Put(&other_about, 0x0c, 1u);
  Put(&other, 0x10, Where(other_about));
  Put(&list, 0, Where(other));
  Put(&list, 8, Where(item));
  Put(&upgrades, 0x304, 2u);
  Put(&upgrades, 0x308, Where(list));
  Bytes& tasks = parts[0x2c] = Bytes(0x100);
  Bytes tree(0x100), task(0x600), child(0x600);
  Put(&tasks, 0x78, Where(tree));
  Put(&tree, 0x00, base + 0x1000);
  Put(&tree, 0x20, Where(task));
  Put(&tree, 0x28, std::uint64_t{0x123456789000});
  Put(&task, 0x00, base + 0x66BE710);
  Put(&task, 0x18, Where(child));
  Put(&child, 0x00, base + 0x66BE800);
  Put(&child, 0x18, Where(task));  // A ring must not go on for ever.
  Put(&child, 0x40, std::uint16_t{0x1df});
  Put(&child, 0x5d8, std::uint32_t{0xA1B2C3D4});

  const auto before = parts;
  const auto before_list = std::vector<Bytes>{entries, about, item, list, tree, task, child};

  probe::NitrousTrace trace;
  CHECK(!trace.Bind(base, &Find));  // There is no function in there.
  // Not asked for: nothing is noted, nothing is opened.
  trace.SeeRacer(Where(tank));
  std::uint64_t racers[4] = {};
  CHECK(trace.Racers(racers, 4) == 0 && !trace.recording());
  trace.Car(probe::NitrousSample{});
  trace.Poll();

  trace.Watch(true);
  trace.SeeRacer(0x1000000);
  trace.SeeRacer(0x1000000);
  trace.SeeRacer(0x2000000);
  CHECK(trace.Racers(racers, 4) == 2 && trace.Racers(racers, 1) == 1);

  // A script sets a level before the race, and asks far too often.
  std::uint64_t args[8] = {0xAA, 0xBB, 0x3f800000};
  std::uint64_t answer = 0xFF2A;
  struct {
    const void* args;
    void* result;
    std::int32_t cells;
    std::int32_t rest;
  } frame{args, &answer, 3, 0};
  const auto call = [&](std::uint32_t rva) {
    trace.OnNative(&frame, reinterpret_cast<const void*>(base + rva), 0xC0DE);
  };
  for (int at = 0; at < 1000; ++at) {
    args[0] = 1000u + static_cast<unsigned>(at);
    call(0x04A89130u);
  }
  args[0] = 0xAA;
  call(0x04A907B0u);
  call(0x04A907B0u);
  call(0x12345u);
  frame.args = reinterpret_cast<const void*>(0x123456789000);
  call(0x04A907B0u);
  trace.OnNative(nullptr, reinterpret_cast<const void*>(base + 0x04A907B0u), 1);

  CHECK(trace.Begin(L"nitrous_test.csv", "test", 1.0e9));
  trace.Settings(1.0, "drivers=1");
  probe::NitrousSample car;
  car.at_sec = 10.0;
  car.player = true;
  car.vehicle = 0xABC0;
  car.would = "fire";
  trace.Car(car);
  car.at_sec = 10.1;
  Put(&tank, 0xa4, 900.0f);  // More than it holds.
  trace.Car(car);
  Put(&tank, 0xa4, 25.0f);
  trace.Poll();
  trace.End();

  const std::string text = ReadAll();
  const auto count = [&text](const std::string& what) {
    int times = 0;
    for (std::size_t at = 0; (at = text.find(what, at)) != std::string::npos; ++at) {
      ++times;
    }
    return times;
  };
  CHECK(count("\ncar,") == 2);
  CHECK(count(",1,25,100,1,fire,") == 1);
  CHECK(count(",0,-1,-1,-1,fire,") == 1);
  CHECK(count("\nupgrade,10.000,ABC0,2,1B6F6504,kers\n") == 1);
  CHECK(count("\ncontrols,10.000,ABC0,1C,3,3C63830E") == 1);
  CHECK(count("\ncontrols,10.000,ABC0,5C,2,\n") == 1);
  CHECK(count("\ntree,") == 1);
  CHECK(count("\ntask,") == 2);
  CHECK(count(",1,066BE800,40 ,") == 1);
  CHECK(count("D4C3B2A1") == 1);
  CHECK(count("\nsettings,1.000,drivers=1 part_known=0\n") == 1);
  CHECK(count(",0000C0DE,_SET_NITROUS_LEVEL,AA BB 3F800000,2A\n") == 1);
  CHECK(count("IS_NITROUS_ACTIVE,") >= 1 && count("IS_NITROUS_ACTIVE,") <= 20);

  // Nothing of the game has changed, and with no parts at all it gets by.
  CHECK(parts == before);
  CHECK((before_list ==
         std::vector<Bytes>{entries, about, item, list, tree, task, child}));
  parts.clear();
  CHECK(trace.Begin(L"nitrous_test.csv", "test", 1.0e9));
  trace.Car(car);
  trace.End();
  CHECK(ReadAll().find(",0,-1,-1,-1,fire,\n") != std::string::npos);
  CHECK(!trace.Begin(L"no_such_folder\\x.csv", "test", 1.0e9) &&
        !trace.recording());
  trace.Car(car);
  DeleteFileW(L"nitrous_test.csv");

  // Beside the race: a wait after the start, then he would fire until it is empty,
  // and more cars than there are places do no harm.
  probe::NitrousShadow shadow;
  core::NitrousView view;
  view.speed_mps = 45.0;
  view.throttle = 1.0;
  view.brake = 0.0;
  view.corner = view.held_up = view.holding_back = view.recovering = false;
  view.sideways = 0.0;
  view.wet_grip = 1.0;
  view.gap_ahead_m = core::kNoCarAheadM;
  view.room_sec = 30.0;
  std::map<std::string, int> said;
  for (int at = 0; at < 300; ++at) ++said[shadow.Would(1, view, 500.0 + 0.1 * at)];
  CHECK(said["start"] > 100 && said["fire"] > 30 && said["empty"] > 30);
  for (std::uint64_t at = 1; at < 200; ++at) (void)shadow.Would(at, view, 600.0);

  VirtualFree(image, 0, MEM_RELEASE);
  std::printf("nitrous recording: %s\n", failures == 0 ? "all passed" : "FAILED");
  return failures == 0 ? 0 : 1;
}
