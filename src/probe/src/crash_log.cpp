#include "crash_log.hpp"

#include <array>
#include <atomic>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <system_error>

// When the game crashes, the thread it happened on may hold the lock of the
// heap or of the loader, and have no stack left. So a thread that is waiting
// from the start does the work, into a file that is open from the start, and
// nothing between the crash and the end of Write may ask for memory, load
// anything or look up a module by name.
namespace race_ai::crash {
namespace {

// How long the crashed thread waits for that. Then the game closes regardless.
constexpr DWORD kPatienceMs = 5000;
constexpr int kMostFrames = 48;
constexpr int kMostSteps = 4096;
constexpr DWORD kGaveUp = 0x40000015;  // STATUS_FATAL_APP_EXIT
constexpr std::size_t kMostOwnedRanges = 128;
constexpr std::uint64_t kClaiming = ~std::uint64_t{0};

// NtQueryVirtualMemory, which tells what file an address belongs to without
// the lock that GetModuleFileName takes.
using QueryMemory = LONG(NTAPI*)(HANDLE, void*, int, void*, SIZE_T, SIZE_T*);
constexpr int kMappedFileName = 2;

HMODULE g_module = nullptr;
HANDLE g_file = INVALID_HANDLE_VALUE;
HANDLE g_writer = nullptr;
HANDLE g_asked = nullptr;
HANDLE g_written = nullptr;
HANDLE g_quit = nullptr;
DWORD g_writer_id = 0;
QueryMemory g_query = nullptr;
ULONGLONG g_started = 0;
std::filesystem::path g_path;
// Put together beforehand: the version, Windows, and the mods beside this one.
char g_version[64] = {};
char g_windows[48] = {};
char g_others[1024] = {};
std::array<std::atomic<char>, 96> g_race{};
// Gateways are executable allocations without a module. Each is published by
// putting its end in place first, then its start with release ordering.
std::array<std::atomic<std::uint64_t>, kMostOwnedRanges> g_owned_begin{};
std::array<std::atomic<std::uint64_t>, kMostOwnedRanges> g_owned_end{};
std::atomic<bool> g_game_known{false};
std::atomic<std::uint64_t> g_catchup_calls{0};
std::atomic<std::uint64_t> g_catchup_skipped{0};
std::atomic<std::uint64_t> g_catchup_at{0};
std::atomic<DWORD> g_catchup_thread{0};
std::atomic<bool> g_catchup_last{false};
std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> g_next{nullptr};
std::atomic<DWORD> g_crashed_thread{0};
const EXCEPTION_POINTERS* g_crash = nullptr;
std::uint64_t g_stack_end = 0;  // of the crashed thread
// Two handlers that each call the one before them would do so for ever.
thread_local bool t_inside = false;

// Text for the file, without the C library, which may want memory for it.
class Paper {
 public:
  Paper& Text(const char* text) {
    for (; *text != '\0'; ++text) Put(*text);
    return *this;
  }
  Paper& Hex(std::uint64_t value, int digits = 1) {
    char text[17] = {};
    int at = 16;
    do {
      text[--at] = "0123456789ABCDEF"[value & 0xFu];
      value >>= 4;
    } while (at > 0 && (value != 0 || 16 - at < digits));
    return Text("0x").Text(text + at);
  }
  Paper& Number(std::uint64_t value, int digits = 1) {
    char text[21] = {};
    int at = 20;
    do {
      text[--at] = static_cast<char>('0' + value % 10u);
      value /= 10u;
    } while (at > 0 && (value != 0 || 20 - at < digits));
    return Text(text + at);
  }
  Paper& Line() { return Text("\r\n"); }
  // Everything so far is safe from whatever goes wrong next.
  void Save() {
    DWORD written = 0;
    WriteFile(g_file, text_, static_cast<DWORD>(size_), &written, nullptr);
    size_ = 0;
  }

 private:
  void Put(char letter) {
    if (size_ == sizeof(text_)) Save();
    text_[size_++] = letter;
  }
  char text_[2048];
  std::size_t size_ = 0;
};

struct Spot {
  std::uint64_t base = 0;  // of its module, or zero when it is in none
  bool code = false;
  bool owned = false;
  char name[64] = {};
};

bool Owned(std::uint64_t address) noexcept {
  for (std::size_t i = 0; i < g_owned_begin.size(); ++i) {
    const std::uint64_t begin =
        g_owned_begin[i].load(std::memory_order_acquire);
    if (begin == 0 || begin == kClaiming) continue;
    if (address >= begin &&
        address < g_owned_end[i].load(std::memory_order_relaxed)) {
      return true;
    }
  }
  return false;
}

bool Peek(std::uint64_t address, void* out, std::size_t bytes) {
  SIZE_T copied = 0;
  return ReadProcessMemory(GetCurrentProcess(),
                           reinterpret_cast<const void*>(address), out, bytes,
                           &copied) != FALSE &&
         copied == bytes;
}

Spot Find(std::uint64_t address) {
  Spot spot;
  MEMORY_BASIC_INFORMATION info{};
  if (VirtualQuery(reinterpret_cast<const void*>(address), &info,
                   sizeof(info)) == 0 ||
      info.State != MEM_COMMIT) {
    return spot;
  }
  spot.code = (info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |
                               PAGE_EXECUTE_READWRITE |
                               PAGE_EXECUTE_WRITECOPY)) != 0;
  spot.owned = spot.code && Owned(address);
  if (info.Type != MEM_IMAGE) return spot;
  spot.base = reinterpret_cast<std::uint64_t>(info.AllocationBase);
  struct {
    USHORT bytes;
    USHORT room;
    const wchar_t* text;
    wchar_t space[1024];
  } file{};
  SIZE_T used = 0;
  std::size_t from = 0;
  std::size_t end = 0;
  if (g_query != nullptr &&
      g_query(GetCurrentProcess(), info.AllocationBase, kMappedFileName, &file,
              sizeof(file), &used) >= 0 &&
      file.text != nullptr) {
    end = file.bytes / sizeof(wchar_t);
    // Only the name: the folders can hold that of the player.
    for (std::size_t i = 0; i < end; ++i) {
      if (file.text[i] == L'\\' || file.text[i] == L'/') from = i + 1;
    }
  }
  std::size_t size = 0;
  for (; from < end && size + 1 < sizeof(spot.name); ++from) {
    const wchar_t letter = file.text[from];
    spot.name[size++] = letter > 32 && letter < 127 ? static_cast<char>(letter)
                                                    : '_';
  }
  if (size == 0) std::memcpy(spot.name, "unnamed", 8);
  return spot;
}

void Place(Paper* paper, std::uint64_t address, const Spot& spot) {
  if (spot.base != 0) {
    paper->Text(spot.name).Text("+").Hex(address - spot.base);
  } else {
    paper->Hex(address);
    // Such as the jumps that this and other mods put into the game.
    if (spot.code) paper->Text(" (code made by a mod or the game)");
  }
}

// Whether the instruction in front of this address is a call, as it is for
// every address that a call left on the stack.
bool AfterCall(std::uint64_t address) {
  std::uint8_t before[7] = {};
  if (address < sizeof(before) ||
      !Peek(address - sizeof(before), before, sizeof(before))) {
    return false;
  }
  if (before[2] == 0xE8) return true;
  for (std::size_t at = 0; at + 1 < sizeof(before); ++at) {
    if (before[at] == 0xFF && ((before[at + 1] >> 3) & 7) == 2) return true;
  }
  return false;
}

enum class Step { kKnown, kNoTable, kFailed };

// Goes to the caller by the tables that every module has for this.
Step Unwind(CONTEXT* at) noexcept {
  __try {
    DWORD64 base = 0;
    const PRUNTIME_FUNCTION function =
        RtlLookupFunctionEntry(at->Rip, &base, nullptr);
    if (function == nullptr) return Step::kNoTable;
    void* data = nullptr;
    DWORD64 frame = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, at->Rip, function, at, &data,
                     &frame, nullptr);
    return Step::kKnown;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return Step::kFailed;
  }
}

struct Module {
  std::uint64_t base = 0;
  char name[64] = {};
};

// Who called whom. True when this mod is among them.
bool WriteStack(Paper* paper, CONTEXT* at, std::array<Module, 24>* modules) {
  bool ours = false;
  bool sure = true;
  int shown = 0;
  for (int step = 0; step < kMostSteps && shown < kMostFrames; ++step) {
    const Spot spot = Find(at->Rip);
    const bool real = spot.code && (sure || AfterCall(at->Rip));
    if (real) {
      paper->Text(sure ? "  " : "  ? ");
      Place(paper, at->Rip, spot);
      paper->Line();
      ++shown;
      // A scanned word below an incomplete stack can point into this DLL
      // without ever having been a return address. Only frames that the
      // unwinder confirms count as the mod being on the crash stack.
      ours = ours ||
             (sure && (spot.base == reinterpret_cast<std::uint64_t>(g_module) ||
                       spot.owned));
      for (Module& module : *modules) {
        if (spot.base == 0 || module.base == spot.base) break;
        if (module.base != 0) continue;
        module.base = spot.base;
        std::memcpy(module.name, spot.name, sizeof(module.name));
        break;
      }
    }
    const std::uint64_t before = at->Rsp;
    const Step way = real ? Unwind(at) : Step::kNoTable;
    if (way == Step::kFailed) break;
    if (way == Step::kNoTable) {
      // In a module that is a function which calls nobody, and its caller is on
      // top. Anywhere else, as in our jumps, that has to be looked for.
      if (!Peek(at->Rsp, &at->Rip, sizeof(at->Rip))) break;
      at->Rsp += sizeof(at->Rip);
      sure = real && spot.base != 0;
    } else {
      sure = true;
    }
    if (at->Rsp <= before || at->Rsp >= g_stack_end || (sure && at->Rip == 0)) break;
  }
  return ours;
}

const char* Name(DWORD code) {
  switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
      return "access violation";
    case EXCEPTION_STACK_OVERFLOW:
      return "stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION:
      return "illegal instruction";
    case EXCEPTION_PRIV_INSTRUCTION:
      return "privileged instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
      return "division by zero";
    case EXCEPTION_IN_PAGE_ERROR:
      return "file could not be read";
    case EXCEPTION_BREAKPOINT:
      return "breakpoint";
    case 0xC0000374:
      return "heap corruption";
    case 0xE06D7363:
      return "C++ exception";
    case kGaveUp:
      return "abort in the mod";
    default:
      return "exception";
  }
}

void Write(const EXCEPTION_POINTERS& crash) {
  const EXCEPTION_RECORD& record = *crash.ExceptionRecord;
  CONTEXT context = *crash.ContextRecord;
  const auto address = reinterpret_cast<std::uint64_t>(record.ExceptionAddress);
  // The most useful first, should this go wrong as well.
  Paper paper;
  paper.Text("Formula GTA crash log").Line();
  paper.Text("mod: ").Text(g_version).Line();
  paper.Text("what: ").Text(Name(record.ExceptionCode)).Text(" (");
  paper.Hex(record.ExceptionCode, 8).Text(")");
  if ((record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION ||
       record.ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
      record.NumberParameters >= 2) {
    const ULONG_PTR how = record.ExceptionInformation[0];
    paper.Text(how == 0   ? " reading "
               : how == 1 ? " writing "
                          : " running ");
    paper.Hex(record.ExceptionInformation[1]);
  }
  paper.Line().Text("where: ");
  Place(&paper, address, Find(address));
  paper.Line();
  SYSTEMTIME now{};
  GetSystemTime(&now);
  paper.Text("when: ").Number(now.wYear, 4).Text("-").Number(now.wMonth, 2);
  paper.Text("-").Number(now.wDay, 2).Text(" ").Number(now.wHour, 2).Text(":");
  paper.Number(now.wMinute, 2).Text(":").Number(now.wSecond, 2).Text(" UTC, ");
  paper.Number((GetTickCount64() - g_started) / 1000u);
  paper.Text(" s after the start").Line();
  paper.Text("game: ")
      .Text(g_game_known.load(std::memory_order_relaxed)
                ? "build 1.0.2.1"
                : "not recognised, or not yet")
      .Line();
  paper.Text("windows: ").Text(g_windows).Line();
  char race[sizeof(g_race) + 1] = {};
  for (std::size_t i = 0; i < g_race.size(); ++i) {
    race[i] = g_race[i].load(std::memory_order_relaxed);
  }
  paper.Text("race: ").Text(race[0] != '\0' ? race : "none").Line();
  paper.Text("catch-up: ");
  if (const std::uint64_t calls =
          g_catchup_calls.load(std::memory_order_relaxed);
      calls == 0) {
    paper.Text("never called").Line();
  } else {
    const std::uint64_t last = g_catchup_at.load(std::memory_order_relaxed);
    const std::uint64_t ticks = GetTickCount64();
    paper.Text("called ").Number(calls).Text(" times, skipped ");
    paper.Number(g_catchup_skipped.load(std::memory_order_relaxed));
    paper.Text(", last ").Number(ticks > last ? ticks - last : 0);
    paper.Text(" ms before on ");
    paper.Text(g_catchup_thread.load(std::memory_order_relaxed) ==
                       g_crashed_thread.load(std::memory_order_relaxed)
                   ? "this thread and "
                   : "another thread and ");
    paper.Text(g_catchup_last.load(std::memory_order_relaxed) ? "skipped"
                                                              : "run");
    paper.Line();
  }
  paper.Text("other mods: ").Text(g_others[0] != '\0' ? g_others : "none");
  paper.Line();
  paper.Text("registers:").Line();
  const struct {
    const char* name;
    std::uint64_t value;
  } registers[] = {
      {"rax ", context.Rax}, {"rbx ", context.Rbx}, {"rcx ", context.Rcx},
      {"rdx ", context.Rdx}, {"rsi ", context.Rsi}, {"rdi ", context.Rdi},
      {"rbp ", context.Rbp}, {"rsp ", context.Rsp}, {"r8  ", context.R8},
      {"r9  ", context.R9},  {"r10 ", context.R10}, {"r11 ", context.R11},
      {"r12 ", context.R12}, {"r13 ", context.R13}, {"r14 ", context.R14},
      {"r15 ", context.R15}};
  int column = 0;
  for (const auto& one : registers) {
    paper.Text("  ").Text(one.name).Hex(one.value, 16);
    if (++column % 4 == 0) paper.Line();
  }
  paper.Save();

  std::array<Module, 24> modules{};
  paper.Text("stack:").Line();
  const bool ours = WriteStack(&paper, &context, &modules);
  paper.Text("mod in the stack: ").Text(ours ? "yes" : "no").Line();
  paper.Save();

  // Which build of each, for the places above.
  paper.Text("modules:").Line();
  for (const Module& module : modules) {
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 head{};
    if (module.base == 0 || !Peek(module.base, &dos, sizeof(dos)) ||
        !Peek(module.base + static_cast<std::uint64_t>(dos.e_lfanew), &head,
              sizeof(head))) {
      continue;
    }
    paper.Text("  ").Text(module.name).Text(" size ");
    paper.Hex(head.OptionalHeader.SizeOfImage).Text(" stamp ");
    paper.Hex(head.FileHeader.TimeDateStamp, 8).Line();
  }
  paper.Text("end").Line();
  paper.Save();
  FlushFileBuffers(g_file);
}

DWORD WINAPI WriterMain(void*) {
  SetEvent(g_written);  // Install waits for this.
  const HANDLE either[] = {g_quit, g_asked};
  while (WaitForMultipleObjects(2, either, FALSE, INFINITE) ==
         WAIT_OBJECT_0 + 1) {
    Write(*g_crash);
    SetEvent(g_written);
  }
  return 0;
}

// Has it written down, once: the first crash is the one that counts.
void Record(const EXCEPTION_POINTERS* crash) {
  const DWORD here = GetCurrentThreadId();
  if (here == g_writer_id) return;
  DWORD nobody = 0;
  if (g_crashed_thread.compare_exchange_strong(nobody, here)) {
    g_crash = crash;
    g_stack_end = reinterpret_cast<std::uint64_t>(
        reinterpret_cast<const NT_TIB*>(NtCurrentTeb())->StackBase);
    SetEvent(g_asked);
  }
  // The thread too, because it is gone when the game is already closing.
  const HANDLE either[] = {g_written, g_writer};
  WaitForMultipleObjects(2, either, FALSE, kPatienceMs);
}

LONG WINAPI Filter(EXCEPTION_POINTERS* crash) {
  if (t_inside) return EXCEPTION_CONTINUE_SEARCH;
  t_inside = true;
  Record(crash);
  const LPTOP_LEVEL_EXCEPTION_FILTER next =
      g_next.load(std::memory_order_acquire);
  const LONG answer = next != nullptr ? next(crash) : EXCEPTION_CONTINUE_SEARCH;
  if (answer == EXCEPTION_CONTINUE_EXECUTION &&
      g_crashed_thread.load(std::memory_order_acquire) ==
          GetCurrentThreadId() &&
      WaitForSingleObject(g_written, 0) == WAIT_OBJECT_0) {
    // The game put it right and goes on, so that was no crash.
    SetFilePointer(g_file, 0, nullptr, FILE_BEGIN);
    SetEndOfFile(g_file);
    ResetEvent(g_written);
    g_crashed_thread.store(0, std::memory_order_release);
  }
  t_inside = false;
  return answer;
}

// The C library this mod carries ends the game without asking the filter.
void GaveUp() {
  CONTEXT context{};
  RtlCaptureContext(&context);
  EXCEPTION_RECORD record{};
  record.ExceptionCode = kGaveUp;
  record.ExceptionAddress = reinterpret_cast<void*>(context.Rip);
  const EXCEPTION_POINTERS crash{&record, &context};
  Record(&crash);
}

void __cdecl OnAbort(int) { GaveUp(); }

void __cdecl OnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*,
                                unsigned int, std::uintptr_t) {
  std::abort();
}

// "one.dll, two.asi": other mods are the first thing to ask about.
void ListOthers(const std::filesystem::path& folder) {
  std::string list;
  std::error_code error;
  for (std::filesystem::directory_iterator at(folder, error), end;
       !error && at != end; at.increment(error)) {
    const std::wstring name = at->path().filename().wstring();
    const std::wstring kind = at->path().extension().wstring();
    if ((_wcsicmp(kind.c_str(), L".dll") != 0 &&
         _wcsicmp(kind.c_str(), L".asi") != 0) ||
        _wcsicmp(name.c_str(), L"race_ai.dll") == 0) {
      continue;
    }
    if (!list.empty()) list += ", ";
    for (const wchar_t letter : name) {
      list += letter >= 32 && letter < 127 ? static_cast<char>(letter) : '_';
    }
  }
  std::snprintf(g_others, sizeof(g_others), "%s", list.c_str());
}

void Close(HANDLE* handle) {
  if (*handle != nullptr) CloseHandle(*handle);
  *handle = nullptr;
}

void CloseFile() {
  if (g_file == INVALID_HANDLE_VALUE) return;
  LARGE_INTEGER size{};
  const bool empty = GetFileSizeEx(g_file, &size) != FALSE && size.QuadPart == 0;
  CloseHandle(g_file);
  g_file = INVALID_HANDLE_VALUE;
  if (empty) DeleteFileW(g_path.c_str());
}

}  // namespace

void OwnCode(void* address, std::size_t size) noexcept {
  if (address == nullptr || size == 0) return;
  const std::uint64_t begin = reinterpret_cast<std::uint64_t>(address);
  const std::uint64_t end = begin + size;
  if (end < begin) return;
  for (std::size_t i = 0; i < g_owned_begin.size(); ++i) {
    std::uint64_t empty = 0;
    if (!g_owned_begin[i].compare_exchange_strong(
            empty, kClaiming, std::memory_order_acq_rel,
            std::memory_order_relaxed)) {
      continue;
    }
    g_owned_end[i].store(end, std::memory_order_relaxed);
    g_owned_begin[i].store(begin, std::memory_order_release);
    return;
  }
}

bool Install(const std::filesystem::path& folder, HMODULE module,
             const char* version) {
  if (g_writer != nullptr) return true;
  g_module = module;
  g_started = GetTickCount64();
  std::snprintf(g_version, sizeof(g_version), "%s", version);
  const HMODULE system = GetModuleHandleW(L"ntdll.dll");
  if (system != nullptr) {
    // By way of void*, which is how a FARPROC is meant to be turned into this.
    g_query = reinterpret_cast<QueryMemory>(reinterpret_cast<void*>(
        GetProcAddress(system, "NtQueryVirtualMemory")));
    using GetVersion = LONG(NTAPI*)(OSVERSIONINFOW*);
    const auto get_version = reinterpret_cast<GetVersion>(
        reinterpret_cast<void*>(GetProcAddress(system, "RtlGetVersion")));
    OSVERSIONINFOW windows{};
    windows.dwOSVersionInfoSize = sizeof(windows);
    if (get_version != nullptr && get_version(&windows) >= 0) {
      std::snprintf(g_windows, sizeof(g_windows), "%lu.%lu.%lu",
                    windows.dwMajorVersion, windows.dwMinorVersion,
                    windows.dwBuildNumber);
    }
  }
  try {
    ListOthers(folder.parent_path());
    g_path = folder / kFileName;
  } catch (...) {
    return false;
  }
  // The next session may take it away while a crashed one is still closing.
  g_file = CreateFileW(g_path.c_str(), GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  g_asked = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  g_written = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  g_quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (g_file != INVALID_HANDLE_VALUE && g_asked != nullptr &&
      g_written != nullptr && g_quit != nullptr) {
    g_writer = CreateThread(nullptr, 0, &WriterMain, nullptr, 0, &g_writer_id);
  }
  // A thread needs the locks of the heap and the loader itself to get going.
  if (g_writer == nullptr ||
      WaitForSingleObject(g_written, kPatienceMs) != WAIT_OBJECT_0) {
    Uninstall();
    return false;
  }
  ResetEvent(g_written);
  g_crashed_thread.store(0, std::memory_order_release);
  StayFirst();
  std::signal(SIGABRT, &OnAbort);
  _set_invalid_parameter_handler(&OnInvalidParameter);
  return true;
}

void StayFirst() noexcept {
  if (g_writer == nullptr) return;
  const LPTOP_LEVEL_EXCEPTION_FILTER before =
      SetUnhandledExceptionFilter(&Filter);
  if (before != &Filter) g_next.store(before, std::memory_order_release);
}

void Uninstall() noexcept {
  if (g_writer != nullptr) {
    _set_invalid_parameter_handler(nullptr);
    std::signal(SIGABRT, SIG_DFL);
    // If another handler stands in front of ours by now, it stays there.
    const LPTOP_LEVEL_EXCEPTION_FILTER first =
        SetUnhandledExceptionFilter(g_next.load(std::memory_order_acquire));
    if (first != &Filter) SetUnhandledExceptionFilter(first);
    SetEvent(g_quit);
    WaitForSingleObject(g_writer, INFINITE);
  }
  Close(&g_writer);
  g_writer_id = 0;
  Close(&g_asked);
  Close(&g_written);
  Close(&g_quit);
  CloseFile();
}

void AtExit() noexcept { CloseFile(); }

void SetRace(const std::string& text) noexcept {
  for (std::size_t i = 0; i < g_race.size(); ++i) {
    g_race[i].store(i < text.size() ? text[i] : '\0',
                    std::memory_order_relaxed);
  }
}

void SetGameKnown(bool known) noexcept {
  g_game_known.store(known, std::memory_order_relaxed);
}

void NoteCatchUp(bool skipped) noexcept {
  g_catchup_calls.fetch_add(1, std::memory_order_relaxed);
  if (skipped) g_catchup_skipped.fetch_add(1, std::memory_order_relaxed);
  g_catchup_at.store(GetTickCount64(), std::memory_order_relaxed);
  g_catchup_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
  g_catchup_last.store(skipped, std::memory_order_relaxed);
}

}  // namespace race_ai::crash
