#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <vector>

// Tells Windows how to get from a gateway back to its caller, as a compiler
// does for every function. Without that, a crash in one of our callbacks, or in
// a function of the game that a gateway called, leads nowhere: Windows searches
// the stack for a way up, takes a wrong one, and nobody hears of the crash.
namespace race_ai::probe {

// Where in the page of the gateway this stands, well behind its code.
inline constexpr std::size_t kUnwindEntryAt = 0xe00;
inline constexpr std::size_t kUnwindDataAt = 0xe10;

// Both gateways push the flags and then fifteen registers. `pushes` is where
// that begins, `room` what the instruction right behind it (of 7 bytes) takes
// from the stack in addition, or 0. `covered` is the length of the code up to
// where all that is given back. A gateway in the middle of a function is a part
// of that function, its `parent`; `base` is then the start of the module, and
// lies below the gateway. `before` is what the instruction in front of `pushes`
// takes from the stack, or 0. Call this while the page can still be written.
inline void WriteUnwind(std::uint8_t* gateway, std::uint64_t base,
                        std::size_t pushes, std::uint32_t room,
                        std::size_t covered, const RUNTIME_FUNCTION* parent,
                        std::uint32_t before = 0) {
  constexpr std::uint8_t kPush = 0;       // UWOP_PUSH_NONVOL
  constexpr std::uint8_t kTakeLarge = 1;  // UWOP_ALLOC_LARGE
  constexpr std::uint8_t kTakeEight = 2;  // UWOP_ALLOC_SMALL
  constexpr std::uint8_t kChained = 4;    // UNW_FLAG_CHAININFO
  // rax, rcx, rdx, rbx, rbp, rsi, rdi, r8 to r15. Only those that a function
  // has to keep are put back; the others are just so much stack.
  constexpr int kOrder[] = {0, 1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  std::vector<std::uint8_t> codes;  // the last instruction first
  const auto add = [&codes](std::size_t end, std::uint8_t what, int info) {
    const std::uint8_t code[] = {
        static_cast<std::uint8_t>(end),
        static_cast<std::uint8_t>(what | info << 4)};
    codes.insert(codes.begin(), std::begin(code), std::end(code));
  };
  if (before != 0) {
    add(pushes, kTakeEight, static_cast<int>(before / 8u - 1u));
  }
  std::size_t at = pushes + 1;
  add(at, kTakeEight, 0);
  for (const int which : kOrder) {
    at += which < 8 ? 1u : 2u;
    const bool kept = which == 3 || (which >= 5 && which <= 7) || which >= 12;
    add(at, kept ? kPush : kTakeEight, kept ? which : 0);
  }
  if (room != 0) {
    at += 7;
    const std::uint32_t eights = room / 8u;
    codes.insert(codes.begin(), {static_cast<std::uint8_t>(eights),
                                 static_cast<std::uint8_t>(eights >> 8)});
    add(at, kTakeLarge, 0);
  }
  std::vector<std::uint8_t> data{
      static_cast<std::uint8_t>(1 | (parent != nullptr ? kChained << 3 : 0)),
      static_cast<std::uint8_t>(at),
      static_cast<std::uint8_t>(codes.size() / 2u), 0};
  data.insert(data.end(), codes.begin(), codes.end());
  if (data.size() % 4u != 0) data.resize(data.size() + 2u);
  if (parent != nullptr) {
    const auto* raw = reinterpret_cast<const std::uint8_t*>(parent);
    data.insert(data.end(), raw, raw + sizeof(*parent));
  }
  std::memcpy(gateway + kUnwindDataAt, data.data(), data.size());
  RUNTIME_FUNCTION entry{};
  const auto offset = static_cast<DWORD>(
      reinterpret_cast<std::uint64_t>(gateway) - base);
  entry.BeginAddress = offset;
  entry.EndAddress = offset + static_cast<DWORD>(covered);
  entry.UnwindData = offset + static_cast<DWORD>(kUnwindDataAt);
  std::memcpy(gateway + kUnwindEntryAt, &entry, sizeof(entry));
}

// From here on Windows knows it. Asks for memory, so not in a ThreadPause.
inline void AddUnwind(void* gateway, std::uint64_t base) {
  RtlAddFunctionTable(reinterpret_cast<PRUNTIME_FUNCTION>(
                          static_cast<std::uint8_t*>(gateway) + kUnwindEntryAt),
                      1, base);
}

}  // namespace race_ai::probe
