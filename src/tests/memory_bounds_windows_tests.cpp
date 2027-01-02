// What the mod reads must end where the memory ends. Each test puts its data
// right before a page nobody may touch, so that one byte too many is a crash.
//
// On Linux, from src. clang compiles it, as GCC has no __try, and GCC links.
//   C="clang++ --target=x86_64-w64-mingw32 -std=c++17 -fms-extensions -mavx
//     -mcx16 -Icore/include -Iprobe/include"
//   $C -c probe/src/native_trace.cpp -o a_bounds.o
//   $C -c probe/src/build_identity.cpp -o b_bounds.o
//   $C -c tests/memory_bounds_windows_tests.cpp -o c_bounds.o
//   x86_64-w64-mingw32-g++ -static *_bounds.o -o memory_bounds_tests.exe
//   wine memory_bounds_tests.exe
#include "race_ai/probe/build_identity.hpp"
#include "race_ai/probe/native_trace.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <vector>

using namespace race_ai::probe;

namespace {

int failures = 0;
#define CHECK(what)                                         \
  do {                                                      \
    if (!(what)) {                                          \
      ++failures;                                           \
      std::printf("FAILED line %d: %s\n", __LINE__, #what); \
    }                                                       \
  } while (false)

constexpr std::size_t kPage = 4096;

// The end of a page with nothing readable behind it.
std::uint8_t* EndOfMemory() {
  auto* pages = static_cast<std::uint8_t*>(
      VirtualAlloc(nullptr, 2 * kPage, MEM_RESERVE, PAGE_NOACCESS));
  VirtualAlloc(pages, kPage, MEM_COMMIT, PAGE_READWRITE);
  return pages + kPage;
}

template <typename T>
void Put(std::uint8_t* at, T value) {
  std::memcpy(at, &value, sizeof(value));
}

// A program file's header that is cut off after `size` bytes.
bool ReadCutOff(std::size_t size) {
  constexpr std::uint32_t kPe = 0x40;
  std::vector<std::uint8_t> whole(0x400);
  Put<std::uint16_t>(whole.data(), 0x5a4d);
  Put<std::uint32_t>(whole.data() + 0x3c, kPe);
  Put<std::uint32_t>(whole.data() + kPe, 0x00004550);
  Put<std::uint16_t>(whole.data() + kPe + 24, 0x20b);
  Put<std::uint32_t>(whole.data() + kPe + 24 + 56, 0x1000);
  std::uint8_t* header = EndOfMemory() - size;
  std::memcpy(header, whole.data(), size);
  PeEvidence evidence;
  const bool read = ReadPeEvidence(header, size, &evidence);
  return read && evidence.image_size == 0x1000;
}

// As the game hands it to the function that a script calls.
struct Call {
  std::uint64_t* args;
  std::uint64_t* result;
  std::int32_t arg_count;
  std::int32_t reserved;
};

constexpr std::uint64_t kBase = 0x140000000ull;
constexpr std::uint32_t kRaceFinished = 0x044646E0u;
constexpr std::uint32_t kScript = 0x1234u;

// A call whose result has only `values` values before the memory ends, or
// before a page that can be read as well. All three records of it must hold
// what there is, and 0 for the rest.
void ResultAtTheEnd(int values, bool goes_on) {
  static NativeTrace trace;
  CHECK(trace.Configure(kBase));
  // Each script of its own, as the histogram keeps the first call only.
  const std::uint32_t script =
      kScript + static_cast<std::uint32_t>(values) + (goes_on ? 100u : 0u);
  trace.SetCurrentScript(script, 1);
  std::uint8_t* end = EndOfMemory();
  if (goes_on) VirtualAlloc(end, kPage, MEM_COMMIT, PAGE_READWRITE);
  auto* result = reinterpret_cast<std::uint64_t*>(end) - values;
  const int there = goes_on ? 4 : values;
  for (int i = 0; i < there && i < 4; ++i) result[i] = 11u * (i + 1u);
  std::uint64_t args[1] = {7};
  Call call{args, result, 1, 0};
  trace.Observe(&call, reinterpret_cast<void*>(kBase + kRaceFinished));

  const auto right = [there](const std::uint64_t (&kept)[4]) {
    for (int i = 0; i < 4; ++i) {
      if (kept[i] != (i < there ? 11u * (i + 1u) : 0u)) return false;
    }
    return true;
  };
  NativeEvent event;
  CHECK(trace.Drain(&event, 1) == 1 && right(event.result));
  BurstCall burst;
  CHECK(trace.DrainCalls(&burst, 1) == 1 && right(burst.result));
  std::vector<NativeHistogramEntry> histogram;
  trace.Histogram(&histogram);
  bool found = false;
  for (const NativeHistogramEntry& entry : histogram) {
    if (entry.source_script != script) continue;
    found = true;
    CHECK(right(entry.sample_result));
  }
  CHECK(found);
}

}  // namespace

int main() {
  // Unbuffered, so that a crash does not take the lines before it along.
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  // One byte after the other, past the place that was checked two bytes short.
  constexpr std::size_t kNeeded = 0x40 + 24 + 112 + 7 * 8;
  for (std::size_t size = 0; size < kNeeded; ++size) CHECK(!ReadCutOff(size));
  CHECK(ReadCutOff(kNeeded));
  std::printf("headers done\n");
  for (int values = 5; values >= 1; --values) {
    ResultAtTheEnd(values, true);
    ResultAtTheEnd(values, false);
  }
  std::printf("results done\n");
  std::printf(failures == 0 ? "ALL GOOD\n" : "%d FAILED\n", failures);
  return failures == 0 ? 0 : 1;
}
