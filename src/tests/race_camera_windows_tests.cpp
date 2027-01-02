// The part of the race camera that touches the game, against a stand-in for it:
// a piece of memory with the game's own bytes where the mod looks for them, and
// a few instructions of ours behind them. It shows that the mod finds, asks and
// gives back as it should, and that it keeps its hands off everything that looks
// different. It does not show that the real game answers like this.
//
// On Linux, from src. clang compiles it, because GCC has no __try, and GCC links:
//   for f in tests/race_camera_windows_tests probe/src/race_camera core/src/race_camera; do
//     clang++ --target=x86_64-w64-mingw32 -std=c++17 -fms-extensions -Icore/include
//       -Iprobe/include -Iprobe/src -c $f.cpp -o $(echo $f | tr / _).o; done
//   x86_64-w64-mingw32-g++ -static *race_camera*.o -o race_camera_windows_tests.exe
//   wine race_camera_windows_tests.exe
// With Visual Studio: cl /std:c++17 /EHsc /W4, and the same folders and files. Not tried.

#include "hook_sites.hpp"
#include "race_camera.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

using namespace race_ai;
namespace sites = race_ai::probe::hook_sites;

namespace {

int failures = 0;
#define CHECK(what)                                                 \
  do {                                                              \
    if (!(what)) {                                                  \
      ++failures;                                                   \
      std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #what); \
    }                                                               \
  } while (false)

constexpr std::size_t kImage = 0x0B06D000;

struct Game {
  std::uint8_t* image = nullptr;
  alignas(16) std::uint8_t view[0x100] = {};
  core::PlayerVehicleTracker player;
  std::uint32_t ms = 100000;
  std::uint32_t asked_at = 0;
  std::int32_t last = -1;

  Game() {
    image = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, kImage, MEM_RESERVE, PAGE_NOACCESS));
    Put(sites::kViewObjectRva, sites::kViewObjectCode,
        sizeof(sites::kViewObjectCode));
    Put(sites::kViewSwitchRva, sites::kViewSwitchCode,
        sizeof(sites::kViewSwitchCode));
    Put(sites::kViewCompareRva, sites::kViewCompareCode,
        sizeof(sites::kViewCompareCode));
    // Where the function above goes: is there an object, and which one?
    const std::uint8_t there[] = {0xb0, 0x01, 0xc3};  // mov al, 1; ret
    Put(sites::kViewObjectRva + 0xb0, there, sizeof(there));
    PointAt(view);
    const std::uint64_t update = Address(sites::kViewUpdateRva);
    Put(sites::kViewTableRva + 40, &update, sizeof(update));
    Commit(sites::kPictureCameraRva);
    Clock();
    const std::uint64_t table = Address(sites::kViewTableRva);
    std::memcpy(view, &table, sizeof(table));
    Set(sites::kViewRequest, -1);
    player.OnPlayerNamed(5);
    player.OnVehicleInUse(5, 9);
  }
  ~Game() { VirtualFree(image, 0, MEM_RELEASE); }

  std::uint64_t Address(std::uint64_t rva) const {
    return reinterpret_cast<std::uint64_t>(image) + rva;
  }
  void Commit(std::uint64_t rva) {
    VirtualAlloc(image + rva, 0x200, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
  }
  void Put(std::uint64_t rva, const void* bytes, std::size_t size) {
    Commit(rva);
    std::memcpy(image + rva, bytes, size);
  }
  void PointAt(const void* object) {
    std::uint8_t code[11] = {0x48, 0xb8};  // mov rax, object; ret
    std::memcpy(code + 2, &object, sizeof(object));
    code[10] = 0xc3;
    Put(sites::kViewObjectRva + 0x20, code, sizeof(code));
    FlushInstructionCache(GetCurrentProcess(), image + sites::kViewObjectRva, 64);
  }
  void Clock() { Put(sites::kGameTimeMsRva, &ms, sizeof(ms)); }
  std::int32_t Get(std::uint64_t at) const {
    std::int32_t value = 0;
    std::memcpy(&value, view + at, sizeof(value));
    return value;
  }
  void Set(std::uint64_t at, std::int32_t value) {
    std::memcpy(view + at, &value, sizeof(value));
  }
  // One picture: a script calls something, and the game follows the request.
  void Picture(probe::RaceCameraRuntime* camera, bool racing,
               std::uint64_t native = 0x1234, std::uint64_t argument = 0) {
    Sleep(16);
    ms += 50;
    Clock();
    if (racing) camera->SeeRace();
    std::uint64_t result[2] = {1, 0};
    struct {
      std::uint64_t* args;
      std::uint64_t* result;
      std::int32_t count;
      std::int32_t reserved;
    } call{&argument, result, 1, 0};
    camera->OnNative(&call, image + native, 0xABCDu, player);
    const std::int32_t request = Get(sites::kViewRequest);
    if (request != last) {
      last = request;
      asked_at = ms;
    }
    if (request != -1 && ms - asked_at >= 100) Set(sites::kViewShown, request);
  }
  void Run(probe::RaceCameraRuntime* camera, bool racing, int pictures) {
    for (int i = 0; i < pictures; ++i) Picture(camera, racing);
  }
};

void Race() {
  auto game = std::make_unique<Game>();
  auto camera = std::make_unique<probe::RaceCameraRuntime>();
  std::string error;
  CHECK(!camera->works());
  CHECK(camera->Bind(game->Address(0), &error));
  CHECK(camera->works());

  // The game's own camera: the object is not even asked for.
  game->PointAt(reinterpret_cast<const void*>(0x10));
  game->Run(camera.get(), true, 30);
  CHECK(camera->works() && game->Get(sites::kViewRequest) == -1);
  game->Run(camera.get(), false, 70);  // The race is long over.
  camera->Want(core::RaceCamera::kCockpit);
  game->Run(camera.get(), false, 30);  // Not without a race either.
  CHECK(camera->works() && game->Get(sites::kViewRequest) == -1);

  game->PointAt(game->view);
  game->Run(camera.get(), true, 30);
  CHECK(game->Get(sites::kViewShown) == 2);
  std::string line;
  CHECK(camera->News(&line) && line.find("asking=true") != std::string::npos);
  CHECK(!camera->News(&line));

  game->PointAt(nullptr);  // Loading, and then the same object again.
  game->Run(camera.get(), true, 5);
  game->PointAt(game->view);
  game->player.OnVehicleInUse(5, 0);  // Gets out.
  game->Run(camera.get(), true, 20);
  CHECK(game->Get(sites::kViewShown) == 0);
  CHECK(game->Get(sites::kViewRequest) == -1);
  game->player.OnVehicleInUse(5, 9);
  game->Run(camera.get(), true, 20);
  CHECK(game->Get(sites::kViewShown) == 2);
  game->Run(camera.get(), false, 90);  // The race is over.
  CHECK(game->Get(sites::kViewShown) == 0);
  CHECK(game->Get(sites::kViewRequest) == -1);

  // The mod stops in the middle of a race.
  game->Run(camera.get(), true, 20);
  CHECK(game->Get(sites::kViewShown) == 2);
  camera->SwitchOff();
  CHECK(!camera->WaitUntilBack(50));  // No script ran meanwhile.
  game->Run(camera.get(), true, 10);
  CHECK(camera->WaitUntilBack(50));
  CHECK(game->Get(sites::kViewShown) == 0);
  CHECK(game->Get(sites::kViewRequest) == -1);
}

void Strange() {
  for (const std::uint64_t rva :
       {sites::kViewObjectRva + 28, sites::kViewSwitchRva,
        sites::kViewCompareRva + 6, sites::kViewTableRva + 40}) {
    auto game = std::make_unique<Game>();
    game->image[rva] ^= 1;
    probe::RaceCameraRuntime camera;
    std::string error;
    CHECK(!camera.Bind(game->Address(0), &error) && !error.empty());
    camera.Want(core::RaceCamera::kCockpit);
    camera.Trace(true);
    game->Run(&camera, true, 10);
    CHECK(!camera.works() && game->Get(sites::kViewRequest) == -1);
  }
  for (int what = 0; what < 4; ++what) {
    auto game = std::make_unique<Game>();
    probe::RaceCameraRuntime camera;
    std::string error;
    CHECK(camera.Bind(game->Address(0), &error));
    camera.Want(core::RaceCamera::kCockpit);
    if (what == 0) game->PointAt(reinterpret_cast<const void*>(0x10));
    if (what == 1) game->view[0] ^= 8;                // Another class.
    if (what == 2) game->Set(sites::kViewShown, 77);  // Not a view mode.
    if (what == 3) {                                  // The function faults.
      const std::uint8_t bad[] = {0x31, 0xc0, 0x8b, 0x00, 0xc3};
      game->Put(sites::kViewObjectRva + 0x20, bad, sizeof(bad));
    }
    game->Run(&camera, true, 15);
    CHECK(!camera.works() && game->Get(sites::kViewRequest) == -1);
    std::string line;
    CHECK(camera.News(&line) && line.find("failed") != std::string::npos);
    CHECK(!camera.News(&line));
  }
}

// The game shows something unknown while we hold first person. The mod stops for
// good, and must not leave its request behind.
void StrangeWhileAsking() {
  auto game = std::make_unique<Game>();
  probe::RaceCameraRuntime camera;
  std::string error;
  CHECK(camera.Bind(game->Address(0), &error));
  camera.Want(core::RaceCamera::kCockpit);
  game->Run(&camera, true, 30);
  CHECK(game->Get(sites::kViewRequest) == 2);
  game->Set(sites::kViewShown, 77);
  game->Run(&camera, true, 1);
  CHECK(!camera.works() && game->Get(sites::kViewRequest) == -1);
  game->Run(&camera, true, 5);
  CHECK(game->Get(sites::kViewRequest) == -1);
}

void Trace() {
  auto game = std::make_unique<Game>();
  probe::RaceCameraRuntime camera;
  std::string error;
  CHECK(camera.Bind(game->Address(0), &error));
  camera.Trace(true);
  // The picture's camera: 0.4 m left of, 0.3 m ahead of and 0.9 m above a car
  // that faces north at (100, 200), looking 90 degrees to its left.
  float picture[24] = {};
  picture[1] = 1.0f;   // right is north
  picture[4] = -1.0f;  // forward is west
  picture[10] = 1.0f;
  picture[12] = 99.6f - 96.0f;
  picture[13] = 200.3f - 192.0f;
  picture[14] = 10.9f;
  const std::int16_t blocks[2] = {3, 6};
  std::memcpy(&picture[15], blocks, sizeof(blocks));
  picture[20] = 54.0f;
  picture[21] = 0.05f;
  game->Put(sites::kPictureCameraRva, picture, sizeof(picture));
  core::VehicleReading car;
  car.x = 100.0;
  car.y = 200.0;
  car.z = 10.0;
  car.heading_x = 0.0;
  car.heading_y = 1.0;
  car.model = 0xCAFE;
  camera.SeePlayersCar(car);
  std::string line;
  CHECK(camera.NextTraceLine(&line));
  CHECK(line.find("camera_eye") == 0 &&
        line.find("right=-0.400 forward=0.300 up=0.900 yaw=90.0") !=
            std::string::npos);
  std::printf("%s\n", line.c_str());
  CHECK(!camera.NextTraceLine(&line));

  for (int i = 0; i < 20; ++i) {
    game->Picture(&camera, true, 0x03CCDCE0, i < 10 ? 1 : 0);
  }
  int natives = 0;
  int views = 0;
  while (camera.NextTraceLine(&line)) {
    natives += line.find("camera_native") == 0 ? 1 : 0;
    views += line.find("camera_view") == 0 ? 1 : 0;
    if (natives + views <= 2) std::printf("%s\n", line.c_str());
  }
  CHECK(natives == 2);  // Once with each argument.
  CHECK(views >= 1);
  // It only looks.
  CHECK(game->Get(sites::kViewRequest) == -1 && game->Get(sites::kViewShown) == 0);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  Race();
  Strange();
  StrangeWhileAsking();
  Trace();
  std::printf(failures == 0 ? "race camera in Windows: all passed\n"
                            : "race camera in Windows: %d failed\n",
              failures);
  return failures == 0 ? 0 : 1;
}
