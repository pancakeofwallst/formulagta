#include "inline_detour.hpp"
#include "crash_log.hpp"
#include "gateway_unwind.hpp"
#include "thread_pause.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>
#include <intrin.h>

namespace race_ai::probe {
namespace {

constexpr std::size_t kGatewaySize = 0x1000;
constexpr std::size_t kShortJump = 5;  // e9 and how far

std::uint64_t AddressOf(const void* p) {
  return reinterpret_cast<std::uint64_t>(p);
}

void Append(std::vector<std::uint8_t>* code, std::initializer_list<std::uint8_t> bytes) {
  code->insert(code->end(), bytes.begin(), bytes.end());
}

void AppendU64(std::vector<std::uint8_t>* code, std::uint64_t value) {
  for (unsigned shift = 0; shift < 64; shift += 8) {
    code->push_back(static_cast<std::uint8_t>(value >> shift));
  }
}

bool ReadMemory(std::uint64_t address, void* out, std::size_t size) noexcept {
  SIZE_T got = 0;
  return ReadProcessMemory(GetCurrentProcess(),
                           reinterpret_cast<const void*>(address), out, size,
                           &got) != FALSE &&
         got == size;
}

struct Jump {
  std::uint64_t target = 0;
  std::size_t size = 0;
};

// Reads a jump in one of the forms that hooks have. Only one that leads to code
// counts, because the bytes may be anything.
bool ReadJump(std::uint64_t site, const std::uint8_t* bytes, std::size_t size,
              Jump* jump) noexcept {
  std::int32_t relative = 0;
  if (size >= 5 && bytes[0] == 0xe9) {  // jmp rel32
    std::memcpy(&relative, bytes + 1, sizeof(relative));
    jump->target = site + 5 + static_cast<std::int64_t>(relative);
    jump->size = 5;
  } else if (size >= 6 && bytes[0] == 0xff && bytes[1] == 0x25) {
    // jmp [rip + rel32], mostly with the address right behind it
    std::memcpy(&relative, bytes + 2, sizeof(relative));
    if (!ReadMemory(site + 6 + static_cast<std::int64_t>(relative),
                    &jump->target, sizeof(jump->target))) {
      return false;
    }
    jump->size = 6;
  } else if (size >= 12 && bytes[0] == 0x48 && bytes[1] == 0xb8 &&
             bytes[10] == 0xff && bytes[11] == 0xe0) {
    std::memcpy(&jump->target, bytes + 2, sizeof(jump->target));
    jump->size = 12;  // mov rax, imm64; jmp rax
  } else {
    return false;
  }
  constexpr DWORD kRuns = PAGE_EXECUTE | PAGE_EXECUTE_READ |
                          PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
  MEMORY_BASIC_INFORMATION memory{};
  return VirtualQuery(reinterpret_cast<const void*>(jump->target), &memory,
                      sizeof(memory)) != 0 &&
         memory.State == MEM_COMMIT && (memory.Protect & kRuns) != 0;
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
  *error = L"no executable allocation within +/-2 GiB of the hook site";
  return nullptr;
}

bool WriteProtected(std::uint64_t address, const std::uint8_t* bytes,
                    std::size_t length, const char** error) {
  DWORD old_protect = 0;
  if (VirtualProtect(reinterpret_cast<void*>(address), length,
                     PAGE_EXECUTE_READWRITE, &old_protect) == FALSE) {
    *error = "VirtualProtect(PAGE_EXECUTE_READWRITE) failed";
    return false;
  }
  // A 16-byte compare-exchange commits the first sixteen bytes as one
  // operation. The remaining bytes are never executed after the jump lands. On
  // the way back they are, so there it takes the ThreadPause of the caller.
  if (length >= 16 && address % 16 == 0) {
    std::uint64_t replacement_lo = 0;
    std::uint64_t replacement_hi = 0;
    std::memcpy(&replacement_lo, bytes, 8);
    std::memcpy(&replacement_hi, bytes + 8, 8);
    bool exchanged = false;
    auto* destination = reinterpret_cast<volatile __int64*>(address);
    for (unsigned attempt = 0; attempt < 16 && !exchanged; ++attempt) {
      // Both halves, the lower first. The exchange reads and writes all of it.
      alignas(16) __int64 comparison[2] = {
          _InterlockedCompareExchange64(destination, 0, 0),
          _InterlockedCompareExchange64(destination + 1, 0, 0)};
      if (_InterlockedCompareExchange128(
              destination, static_cast<__int64>(replacement_hi),
              static_cast<__int64>(replacement_lo), comparison) != 0) {
        exchanged = true;
      }
    }
    if (!exchanged) {
      DWORD ignored = 0;
      VirtualProtect(reinterpret_cast<void*>(address), length, old_protect, &ignored);
      *error = "hook bytes changed concurrently";
      return false;
    }
    if (length > 16) {
      std::memcpy(reinterpret_cast<void*>(address + 16), bytes + 16, length - 16);
    }
  } else {
    std::memcpy(reinterpret_cast<void*>(address), bytes, length);
  }
  FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(address), length);
  // The new bytes are in place and run even if this fails. It must not count as
  // a failure: the caller would free the gateway that they already jump to.
  DWORD ignored = 0;
  VirtualProtect(reinterpret_cast<void*>(address), length, old_protect, &ignored);
  return true;
}

// The first instructions of every gateway.
std::vector<std::uint8_t> SaveRegisters() {
  std::vector<std::uint8_t> code;
  code.reserve(320);
  code.push_back(0x9c);  // pushfq
  const std::uint8_t pushes[] = {0x50, 0x51, 0x52, 0x53, 0x55, 0x56, 0x57};
  code.insert(code.end(), std::begin(pushes), std::end(pushes));
  for (std::uint8_t low = 0x50; low <= 0x57; ++low) {
    code.push_back(0x41);
    code.push_back(low);
  }
  Append(&code, {0x48, 0x81, 0xec, 0x88, 0x00, 0x00, 0x00});  // sub rsp, 0x88
  for (std::uint8_t x = 0; x < 6; ++x) {
    Append(&code, {0x66, 0x0f, 0x7f, static_cast<std::uint8_t>(0x44 + (x << 3)),
                   0x24, static_cast<std::uint8_t>(0x20 + x * 16)});
  }
  return code;
}

// Whether that is the gateway of a detour like this one.
bool IsGateway(std::uint64_t address) {
  const std::vector<std::uint8_t> ours = SaveRegisters();
  std::vector<std::uint8_t> there(ours.size());
  return ReadMemory(address, there.data(), there.size()) && there == ours;
}

// Runs `trampoline`, then the replaced `prologue` if there is one, and goes on
// at `resume`.
std::vector<std::uint8_t> MakeGateway(const InlineDetour* owner,
                                      bool (*trampoline)(void*, void*, void*,
                                                         const void*) noexcept,
                                      std::uint64_t resume,
                                      const std::uint8_t* prologue,
                                      std::size_t prologue_size,
                                      std::size_t* covered) {
  std::vector<std::uint8_t> code = SaveRegisters();
  Append(&code, {0x48, 0xb9});  // movabs rcx, owner
  AppendU64(&code, AddressOf(owner));
  Append(&code, {0x48, 0x8b, 0x94, 0x24, 0xf0, 0x00, 0x00, 0x00});  // original rcx
  Append(&code, {0x4c, 0x8b, 0x84, 0x24, 0xe8, 0x00, 0x00, 0x00});  // original rdx
  Append(&code, {0x49, 0x89, 0xe1});  // r9 = saved-register stack base
  Append(&code, {0x48, 0xb8});  // movabs rax, Gateway
  AppendU64(&code, AddressOf(trampoline));
  Append(&code, {0xff, 0xd0});  // call rax
  Append(&code, {0x84, 0xc0});  // test al, al: true replays the original
  const std::size_t bypass_branch = code.size();
  Append(&code, {0x0f, 0x84, 0x00, 0x00, 0x00, 0x00});  // jz bypass
  const auto append_restore = [&code]() {
    for (std::uint8_t x = 0; x < 6; ++x) {
      Append(&code, {0x66, 0x0f, 0x6f,
                     static_cast<std::uint8_t>(0x44 + (x << 3)), 0x24,
                     static_cast<std::uint8_t>(0x20 + x * 16)});
    }
    Append(&code, {0x48, 0x81, 0xc4, 0x88, 0x00, 0x00, 0x00});  // add rsp, 0x88
    for (int low = 0x5f; low >= 0x58; --low) {
      code.push_back(0x41);
      code.push_back(static_cast<std::uint8_t>(low));
    }
    const std::uint8_t pops[] = {0x5f, 0x5e, 0x5d, 0x5b, 0x5a, 0x59, 0x58, 0x9d};
    code.insert(code.end(), std::begin(pops), std::end(pops));
  };
  *covered = code.size();
  append_restore();
  code.insert(code.end(), prologue, prologue + prologue_size);
  Append(&code, {0xff, 0x25, 0x00, 0x00, 0x00, 0x00});
  AppendU64(&code, resume);
  const std::size_t bypass_target = code.size();
  const std::int32_t bypass_relative = static_cast<std::int32_t>(
      bypass_target - (bypass_branch + 6));
  std::memcpy(code.data() + bypass_branch + 2, &bypass_relative,
              sizeof(bypass_relative));
  append_restore();
  code.push_back(0xc3);  // return to the original caller without replaying
  return code;
}

}  // namespace

InlineDetour::~InlineDetour() {
  // This runs only when the process ends. The other threads are gone by then,
  // perhaps in the middle of a callback, so there is nobody to wait for.
  active_.store(false, std::memory_order_release);
}

bool __cdecl InlineDetour::Gateway(void* self, void* original_arg0,
                                  void* original_arg1,
                                  const void* capture_base) noexcept {
  auto* detour = static_cast<InlineDetour*>(self);
  detour->in_flight_.fetch_add(1, std::memory_order_acquire);
  bool replay_original = true;
  if (detour->active_.load(std::memory_order_acquire) && detour->callback_ != nullptr) {
    detour->callback_(detour->site_, original_arg0, original_arg1);
    if (detour->floating_callback_ != nullptr) {
      const auto* base = static_cast<const std::uint8_t*>(capture_base);
      const auto read_u64 = [base](std::size_t offset) noexcept {
        std::uint64_t value = 0;
        std::memcpy(&value, base + offset, sizeof(value));
        return value;
      };
      OriginalEntryState state;
      state.rax = read_u64(0xf8);
      state.rcx = read_u64(0xf0);
      state.rdx = read_u64(0xe8);
      state.rbx = read_u64(0xe0);
      state.rbp = read_u64(0xd8);
      state.rsi = read_u64(0xd0);
      state.rdi = read_u64(0xc8);
      state.r8 = read_u64(0xc0);
      state.r9 = read_u64(0xb8);
      state.r10 = read_u64(0xb0);
      state.r11 = read_u64(0xa8);
      state.r12 = read_u64(0xa0);
      state.r13 = read_u64(0x98);
      state.r14 = read_u64(0x90);
      state.r15 = read_u64(0x88);
      state.return_address = read_u64(0x108);
      state.rsp = AddressOf(base) + 0x110;
      const float* original_xmm =
          reinterpret_cast<const float*>(base + 0x20);
      detour->floating_callback_(detour->site_, original_arg0, original_arg1,
                                  original_xmm, &state);
    }
    replay_original = !detour->bypass_original_.load(std::memory_order_acquire);
  }
  detour->in_flight_.fetch_sub(1, std::memory_order_release);
  return replay_original;
}

bool InlineDetour::Install(void* site, const std::uint8_t* expected,
                           std::size_t expected_size, std::size_t patch_size,
                           Callback callback, std::string* error) {
  return Install(site, expected, expected_size, patch_size, callback, nullptr,
                 error);
}

bool InlineDetour::Install(void* site, const std::uint8_t* expected,
                           std::size_t expected_size, std::size_t patch_size,
                           Callback callback, FloatingCallback floating_callback,
                           std::string* error) {
  if (!Prepare(site, expected, expected_size, patch_size, callback,
               floating_callback, error)) {
    return false;
  }
  std::vector<WaitingHook> alone(1);
  alone.front().hook = this;
  WriteTogether(&alone);
  *error = alone.front().error;
  return installed();
}

bool InlineDetour::Prepare(void* site, const std::uint8_t* expected,
                           std::size_t expected_size, std::size_t patch_size,
                           Callback callback, FloatingCallback floating_callback,
                           std::string* error) {
  if (installed() || site == nullptr || expected == nullptr || callback == nullptr ||
      patch_size < kShortJump || expected_size < patch_size ||
      expected_size > sizeof(expected_)) {
    *error = "invalid detour request";
    return false;
  }
  bypass_original_.store(false, std::memory_order_release);
  if (AddressOf(site) % 16 != 0) {
    *error = "hook site must be 16-byte aligned for an atomic prologue commit";
    return false;
  }
  site_ = site;
  callback_ = callback;
  floating_callback_ = floating_callback;
  asked_ = expected;
  asked_size_ = expected_size;
  asked_patch_size_ = patch_size;
  // Another mod may be at work on the same place just now.
  for (int attempt = 0; attempt < 4; ++attempt) {
    if (attempt != 0) Sleep(25);
    if (PrepareAgain(error)) return true;
  }
  return false;
}

bool InlineDetour::IsJump(std::uint64_t site, const std::uint8_t* bytes,
                          std::size_t size) noexcept {
  Jump jump;
  return ReadJump(site, bytes, size, &jump);
}

bool InlineDetour::PrepareAgain(std::string* error) {
  const std::uint64_t site_address = AddressOf(site_);
  std::size_t patch_size = asked_patch_size_;
  std::uint8_t found[sizeof(expected_)] = {};
  std::memcpy(found, site_, sizeof(found));
  std::size_t found_size = asked_size_;
  Jump jump;
  const bool before_a_jump =
      ReadJump(site_address, found, sizeof(found), &jump);
  if (before_a_jump) {
    if (IsGateway(jump.target)) {
      *error = "another copy of this mod is already here";
      return false;
    }
    // What lies behind the first five bytes stays, and is never run.
    found_size = jump.size;
    patch_size = kShortJump;
  } else if (std::memcmp(found, asked_, asked_size_) != 0) {
    *error = "expected prologue bytes do not match the live image";
    return false;
  }
  std::wstring wide_error;
  gateway_ = AllocateGatewayNear(site_address, &wide_error);
  if (gateway_ == nullptr) {
    error->assign(wide_error.begin(), wide_error.end());
    return false;
  }
  std::size_t covered = 0;
  const std::vector<std::uint8_t> gateway =
      MakeGateway(this, &InlineDetour::Gateway,
                  before_a_jump ? jump.target : site_address + patch_size,
                  asked_, before_a_jump ? 0 : patch_size, &covered);
  if (gateway.size() > kUnwindEntryAt ||
      std::llabs(static_cast<long long>(AddressOf(gateway_) - site_address)) >= INT32_MAX) {
    VirtualFree(gateway_, 0, MEM_RELEASE);
    gateway_ = nullptr;
    *error = "gateway construction failed";
    return false;
  }
  std::memcpy(gateway_, gateway.data(), gateway.size());
  WriteUnwind(static_cast<std::uint8_t*>(gateway_), AddressOf(gateway_), 0,
              0x88, covered, nullptr);
  DWORD old_gateway_protect = 0;
  if (VirtualProtect(gateway_, kGatewaySize, PAGE_EXECUTE_READ,
                     &old_gateway_protect) == FALSE) {
    VirtualFree(gateway_, 0, MEM_RELEASE);
    gateway_ = nullptr;
    *error = "gateway VirtualProtect failed";
    return false;
  }
  FlushInstructionCache(GetCurrentProcess(), gateway_, gateway.size());

  patch_size_ = patch_size;
  found_size_ = found_size;
  before_a_jump_ = before_a_jump;
  std::memcpy(expected_, found, sizeof(expected_));
  return true;
}

CodeRange InlineDetour::Replaced() const noexcept {
  return {AddressOf(site_), std::max(patch_size_, found_size_)};
}

bool InlineDetour::Write(const char** problem) noexcept {
  // Another mod may have been here since Prepare.
  if (std::memcmp(site_, expected_, std::max(patch_size_, found_size_)) != 0) {
    *problem = "another mod changed the hook site meanwhile";
    return false;
  }
  const std::uint64_t site_address = AddressOf(site_);
  std::array<std::uint8_t, 32> replacement{};
  replacement.fill(0xcc);
  replacement[0] = 0xe9;
  const std::int32_t relative = static_cast<std::int32_t>(
      AddressOf(gateway_) - (site_address + 5));
  std::memcpy(replacement.data() + 1, &relative, sizeof(relative));
  active_.store(true, std::memory_order_release);
  const bool written = WriteProtected(site_address, replacement.data(),
                                      patch_size_, problem);
  if (!written) active_.store(false, std::memory_order_release);
  if (written) race_ai::crash::OwnCode(gateway_, kGatewaySize);
  return written;
}

bool InlineDetour::Finish(bool written, const char* problem,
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

bool InlineDetour::Restore(std::string* error) {
  if (!installed()) {
    *error = "detour is not installed";
    return false;
  }
  bypass_original_.store(false, std::memory_order_release);
  active_.store(false, std::memory_order_release);
  const std::uint64_t site_address = AddressOf(site_);
  const auto* site_bytes = static_cast<const std::uint8_t*>(site_);
  if (site_bytes[0] != 0xe9) {
    *error = "hook site no longer contains our jump; left untouched";
    return false;
  }
  std::int32_t relative = 0;
  std::memcpy(&relative, site_bytes + 1, sizeof(relative));
  if (site_address + 5 + static_cast<std::int64_t>(relative) != AddressOf(gateway_)) {
    *error = "hook site now belongs to another detour; left untouched";
    return false;
  }
  ThreadPause others;
  const char* problem = "";
  const bool taken_out =
      others.Stop(site_address, patch_size_, &problem) &&
      WriteProtected(site_address, expected_, patch_size_, &problem);
  others.Resume();
  if (!taken_out) {
    *error = problem;
    return false;
  }
  installed_.store(false, std::memory_order_release);
  // Whoever is still in a callback gets the time to leave it.
  for (unsigned attempt = 0; attempt < 1000 && in_flight() != 0; ++attempt) {
    Sleep(1);
  }
  // The gateway stays in memory, and known to Windows: nothing counts a thread
  // on its first or last instructions, and another mod may have kept our jump.
  gateway_ = nullptr;
  if (in_flight() == 0) {
    site_ = nullptr;
    callback_ = nullptr;
    floating_callback_ = nullptr;
  }
  return true;
}

}  // namespace race_ai::probe
