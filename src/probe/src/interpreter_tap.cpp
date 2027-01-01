#include "interpreter_tap.hpp"
#include "crash_log.hpp"
#include "gateway_unwind.hpp"
#include "thread_pause.hpp"

#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>

namespace race_ai::probe {
namespace {

constexpr std::size_t kGatewaySize = 0x1000;
// A nop and then the jump. The function that the interpreter called returns to
// the first of these bytes, and when Windows unwinds from there it takes a jump
// out of the function for the end of it: it would then look for the caller in
// the wrong place, and the game could no longer catch its own exceptions.
constexpr std::size_t kPatchSize = 6;
// mov eax, [rip + disp32], the instruction that the jump takes the place of.
constexpr std::uint8_t kReplaced[2] = {0x8b, 0x05};
constexpr std::size_t kReplacedSize = 6;
// The launchers of Tequila and Suspect rewrite that load in memory as
// mov eax, 0; nop. It fills the same six bytes and is what the game runs, so
// the gateway has to replay it and Restore has to put it back.
constexpr std::uint8_t kReplacedWithZero[] = {
    0xb8, 0x00, 0x00, 0x00, 0x00, 0x90};
// Behind the address that the gateway pushes, so that a call from it finds the
// stack as Windows wants it.
constexpr std::uint32_t kAlignment = 0x08;
// What Windows lets every called function use above its return address.
constexpr std::uint32_t kCallbackRoom = 0x20;

std::uint64_t AddressOf(const void* pointer) {
  return reinterpret_cast<std::uint64_t>(pointer);
}

void Append(std::vector<std::uint8_t>* code, std::initializer_list<std::uint8_t> bytes) {
  code->insert(code->end(), bytes.begin(), bytes.end());
}

void AppendU64(std::vector<std::uint8_t>* code, std::uint64_t value) {
  for (unsigned shift = 0; shift < 64; shift += 8) {
    code->push_back(static_cast<std::uint8_t>(value >> shift));
  }
}

void* AllocateGatewayNear(std::uint64_t target, std::wstring* error) {
  constexpr std::uint64_t kStep = 0x10000;
  constexpr std::uint64_t kMaxDistance = 0x70000000;
  const std::uint64_t origin = target & ~(kStep - 1);
  for (std::uint64_t distance = kStep; distance < kMaxDistance; distance += kStep) {
    const std::uint64_t candidates[2] = {origin + distance, origin - distance};
    for (std::uint64_t candidate : candidates) {
      if (candidate < kStep ||
          std::llabs(static_cast<long long>(candidate - target)) >= INT32_MAX) {
        continue;
      }
      void* memory = VirtualAlloc(reinterpret_cast<void*>(candidate), kGatewaySize,
                                  MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
      if (memory != nullptr) {
        return memory;
      }
    }
  }
  *error = L"no executable allocation within +/-2 GiB of the interpreter tap";
  return nullptr;
}

bool WriteCode(std::uint64_t address, const std::uint8_t* bytes, std::size_t length,
               const char** error) {
  DWORD old_protect = 0;
  if (VirtualProtect(reinterpret_cast<void*>(address), length,
                     PAGE_EXECUTE_READWRITE, &old_protect) == FALSE) {
    *error = "VirtualProtect(PAGE_EXECUTE_READWRITE) failed";
    return false;
  }
  // Every other process thread is suspended by the caller.
  std::memcpy(reinterpret_cast<void*>(address), bytes, length);
  FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(address), length);
  // The new bytes are in place and run even if this fails. It must not count as
  // a failure: the caller would free the gateway that they already jump to.
  DWORD ignored = 0;
  VirtualProtect(reinterpret_cast<void*>(address), length, old_protect, &ignored);
  return true;
}

std::vector<std::uint8_t> MakeGateway(std::uint64_t site,
                                      const std::uint8_t* original,
                                      InterpreterTap::Callback callback,
                                      std::size_t* pushes,
                                      std::size_t* covered) {
  std::vector<std::uint8_t> code;
  code.reserve(256);
  // The stack is made to look as if the interpreter had called this gateway: the
  // address where it goes on lies on top. Whoever unwinds from here then finds
  // the interpreter as if there were no tap, wherever the gateway lies.
  Append(&code, {0xff, 0x35, 0x00, 0x00, 0x00, 0x00});  // push [resume]
  const std::size_t after_push = code.size();
  static_assert(kAlignment == 0x08);
  Append(&code, {0x48, 0x83, 0xec, 0x08});  // sub rsp, 8
  *pushes = code.size();
  code.push_back(0x9c);
  const std::uint8_t first_pushes[] = {0x50, 0x51, 0x52, 0x53, 0x55, 0x56, 0x57};
  code.insert(code.end(), std::begin(first_pushes), std::end(first_pushes));
  for (std::uint8_t low = 0x50; low <= 0x57; ++low) {
    code.push_back(0x41);
    code.push_back(low);
  }
  static_assert(kCallbackRoom == 0x20);
  Append(&code, {0x48, 0x81, 0xec, 0x20, 0x00, 0x00, 0x00});  // sub rsp, 0x20
  // The handler was in r15, which it had to keep, and what it was called with at
  // rsp+0xa8. That is now rsp+0x158: 0x20 for the callback, 0x80 pushed, eight
  // for the alignment, and the address.
  Append(&code, {0x48, 0x8b, 0x54, 0x24, 0x20});
  Append(&code, {0x48, 0x8d, 0x8c, 0x24, 0x58, 0x01, 0x00, 0x00});
  Append(&code, {0x48, 0xb8});
  AppendU64(&code, AddressOf(callback));
  Append(&code, {0xff, 0xd0});
  // One more, because the address that the call returns to counts as well.
  *covered = code.size() + 1;
  Append(&code, {0x48, 0x81, 0xc4, 0x20, 0x00, 0x00, 0x00});  // add rsp, 0x20
  for (int low = 0x5f; low >= 0x58; --low) {
    code.push_back(0x41);
    code.push_back(static_cast<std::uint8_t>(low));
  }
  const std::uint8_t restores[] = {0x5f, 0x5e, 0x5d, 0x5b, 0x5a, 0x59, 0x58, 0x9d};
  code.insert(code.end(), std::begin(restores), std::end(restores));
  Append(&code, {0x48, 0x8d, 0x64, 0x24, 0x10});  // lea rsp, [rsp+0x10]
  if (std::memcmp(original, kReplacedWithZero, kReplacedSize) == 0) {
    // A launcher zeroed the result. Nothing here depends on its own address.
    Append(&code, {0xb8, 0x00, 0x00, 0x00, 0x00, 0x90});
  } else {
    // The replaced instruction, which reads a place relative to its own:
    // mov rax, that place; mov eax, [rax].
    std::int32_t relative = 0;
    std::memcpy(&relative, original + sizeof(kReplaced), sizeof(relative));
    Append(&code, {0x48, 0xb8});
    AppendU64(&code, site + kReplacedSize + static_cast<std::int64_t>(relative));
    Append(&code, {0x8b, 0x00});
  }
  Append(&code, {0xff, 0x25, 0x00, 0x00, 0x00, 0x00});
  const std::int32_t resume = static_cast<std::int32_t>(code.size() - after_push);
  std::memcpy(code.data() + after_push - sizeof(resume), &resume, sizeof(resume));
  AppendU64(&code, site + kReplacedSize);
  return code;
}

}  // namespace

InterpreterTap::~InterpreterTap() {
  // As in ~InlineDetour: the process ends, and there is nobody to wait for.
  active_.store(false, std::memory_order_release);
}

void __cdecl InterpreterTap::Dispatch(void* call_context, void* handler) noexcept {
  InterpreterTap* self = current_.load(std::memory_order_acquire);
  if (self == nullptr) {
    return;
  }
  self->in_flight_.fetch_add(1, std::memory_order_acquire);
  if (self->active_.load(std::memory_order_acquire) && self->callback_ != nullptr) {
    self->callback_(call_context, handler);
  }
  self->in_flight_.fetch_sub(1, std::memory_order_release);
}

bool InterpreterTap::Install(std::uint64_t interpreter_site,
                             const std::uint8_t* expected_site_bytes,
                             std::size_t expected_size, Callback callback,
                             std::string* error) {
  if (!Prepare(interpreter_site, expected_site_bytes, expected_size, callback,
               error)) {
    return false;
  }
  ThreadPause others;
  const char* problem = "";
  const bool written =
      others.Stop(AddressOf(site_), kReplacedSize, &problem) && Write(&problem);
  others.Resume();
  return Finish(written, problem, error);
}

bool InterpreterTap::Prepare(std::uint64_t interpreter_site,
                             const std::uint8_t* expected_site_bytes,
                             std::size_t expected_size, Callback callback,
                             std::string* error) {
  if (installed() || expected_site_bytes == nullptr || callback == nullptr ||
      expected_size < kReplacedSize || expected_size > sizeof(expected_) ||
      std::memcmp(expected_site_bytes, kReplaced, sizeof(kReplaced)) != 0) {
    *error = "invalid interpreter tap request";
    return false;
  }
  auto* site = reinterpret_cast<std::uint8_t*>(interpreter_site);
  std::uint8_t actual[sizeof(expected_)] = {};
  std::memcpy(actual, expected_site_bytes, expected_size);
  if (std::memcmp(site, expected_site_bytes, expected_size) != 0) {
    const bool replaced_with_zero =
        expected_size >= kReplacedSize &&
        std::memcmp(site, kReplacedWithZero, kReplacedSize) == 0 &&
        std::memcmp(site + kReplacedSize,
                    expected_site_bytes + kReplacedSize,
                    expected_size - kReplacedSize) == 0;
    if (!replaced_with_zero) {
      *error = "expected interpreter bytes do not match the live image";
      return false;
    }
    std::memcpy(actual, kReplacedWithZero, kReplacedSize);
  }
  std::wstring wide_error;
  gateway_ = AllocateGatewayNear(interpreter_site, &wide_error);
  if (gateway_ == nullptr) {
    error->assign(wide_error.begin(), wide_error.end());
    return false;
  }
  std::size_t pushes = 0;
  std::size_t covered = 0;
  const std::vector<std::uint8_t> gateway =
      MakeGateway(interpreter_site, actual,
                  &InterpreterTap::Dispatch, &pushes, &covered);
  if (gateway.size() > kUnwindEntryAt ||
      std::llabs(static_cast<long long>(AddressOf(gateway_) - interpreter_site)) >= INT32_MAX) {
    VirtualFree(gateway_, 0, MEM_RELEASE);
    gateway_ = nullptr;
    *error = "interpreter gateway construction failed";
    return false;
  }
  std::memcpy(gateway_, gateway.data(), gateway.size());
  WriteUnwind(static_cast<std::uint8_t*>(gateway_), AddressOf(gateway_), pushes,
              kCallbackRoom, covered, nullptr, kAlignment);
  DWORD old_gateway_protect = 0;
  if (VirtualProtect(gateway_, kGatewaySize, PAGE_EXECUTE_READ,
                     &old_gateway_protect) == FALSE) {
    VirtualFree(gateway_, 0, MEM_RELEASE);
    gateway_ = nullptr;
    *error = "interpreter gateway VirtualProtect failed";
    return false;
  }
  FlushInstructionCache(GetCurrentProcess(), gateway_, gateway.size());
  site_ = site;
  callback_ = callback;
  current_.store(this, std::memory_order_release);
  std::memcpy(expected_, actual, expected_size);
  return true;
}

CodeRange InterpreterTap::Replaced() const noexcept {
  return {AddressOf(site_), kReplacedSize};
}

bool InterpreterTap::Write(const char** problem) noexcept {
  // Another mod may have been here since Prepare.
  if (std::memcmp(site_, expected_, kReplacedSize) != 0) {
    *problem = "the bytes at the hook site changed before the jump was written";
    return false;
  }
  std::uint8_t replacement[kPatchSize] = {};
  replacement[0] = 0x90;
  replacement[1] = 0xe9;
  const std::uint64_t patch_site = AddressOf(site_);
  const std::int32_t relative = static_cast<std::int32_t>(
      AddressOf(gateway_) - (patch_site + kPatchSize));
  std::memcpy(replacement + 2, &relative, sizeof(relative));
  active_.store(true, std::memory_order_release);
  const bool written =
      WriteCode(patch_site, replacement, sizeof(replacement), problem);
  if (!written) active_.store(false, std::memory_order_release);
  if (written) race_ai::crash::OwnCode(gateway_, kGatewaySize);
  return written;
}

bool InterpreterTap::Finish(bool written, const char* problem,
                            std::string* error) {
  if (!written) {
    *error = problem;
    VirtualFree(gateway_, 0, MEM_RELEASE);
    gateway_ = nullptr;
    return false;
  }
  installed_.store(true, std::memory_order_release);
  AddUnwind(gateway_, AddressOf(gateway_));
  return true;
}

bool InterpreterTap::Restore(std::string* error) {
  if (!installed() || site_ == nullptr) {
    *error = "interpreter tap is not installed";
    return false;
  }
  active_.store(false, std::memory_order_release);
  const std::uint64_t patch_site = AddressOf(site_);
  const auto* bytes = reinterpret_cast<const std::uint8_t*>(patch_site);
  if (bytes[0] != 0x90 || bytes[1] != 0xe9) {
    *error = "interpreter tap site no longer contains our jump; left untouched";
    return false;
  }
  std::int32_t relative = 0;
  std::memcpy(&relative, bytes + 2, sizeof(relative));
  if (patch_site + kPatchSize + static_cast<std::int64_t>(relative) !=
      AddressOf(gateway_)) {
    *error = "interpreter tap site belongs to another detour; left untouched";
    return false;
  }
  ThreadPause others;
  const char* problem = "";
  const bool taken_out =
      others.Stop(patch_site, kReplacedSize, &problem) &&
      WriteCode(patch_site, expected_, kPatchSize, &problem);
  others.Resume();
  if (!taken_out) {
    *error = problem;
    return false;
  }
  installed_.store(false, std::memory_order_release);
  // Whoever is still in the callback gets the time to leave it.
  for (unsigned attempt = 0; attempt < 1000 && in_flight() != 0; ++attempt) {
    Sleep(1);
  }
  // The gateway stays in memory, and known to Windows: nothing counts a thread on
  // its first or last instructions.
  gateway_ = nullptr;
  current_.store(nullptr, std::memory_order_release);
  site_ = nullptr;
  return true;
}

}  // namespace race_ai::probe
