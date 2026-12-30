#pragma once

#include <windows.h>
#include <tlhelp32.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace race_ai::probe {

struct CodeRange {
  std::uint64_t start = 0;
  std::size_t length = 0;
};

// Stops every other thread of the process while a few bytes of code are
// exchanged. One of those threads may just then hold the lock of the heap, so
// between Stop and Resume nothing may ask for memory or give any back: whoever
// does waits for ever, and the game with it. Hence the room for the handles is
// taken beforehand, and errors are plain texts that are copied after Resume.
class ThreadPause final {
 public:
  ThreadPause() { handles_.reserve(kMost); }
  ~ThreadPause() { Resume(); }
  ThreadPause(const ThreadPause&) = delete;
  ThreadPause& operator=(const ThreadPause&) = delete;

  // Fails, with every thread running, if one still stands in the bytes to be
  // exchanged after some tries.
  bool Stop(std::uint64_t start, std::size_t length, const char** error) {
    const CodeRange range{start, length};
    return Stop(&range, 1, error);
  }

  bool Stop(const CodeRange* ranges, std::size_t count, const char** error) {
    for (int attempt = 0; attempt < kTries; ++attempt) {
      if (attempt != 0) Sleep(1);
      if (TryStop(ranges, count, error)) return true;
      Resume();
    }
    return false;
  }

  void Resume() {
    for (const HANDLE handle : handles_) {
      ResumeThread(handle);
      CloseHandle(handle);
    }
    handles_.clear();
  }

 private:
  static constexpr std::size_t kMost = 8192;
  static constexpr int kTries = 50;

  bool TryStop(const CodeRange* ranges, std::size_t count, const char** error) {
    const DWORD process_id = GetCurrentProcessId();
    const DWORD current_id = GetCurrentThreadId();
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
      *error = "CreateToolhelp32Snapshot failed";
      return false;
    }
    bool ok = true;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Thread32First(snapshot, &entry); ok && more != FALSE;
         more = Thread32Next(snapshot, &entry)) {
      if (entry.th32OwnerProcessID != process_id ||
          entry.th32ThreadID == current_id) {
        continue;
      }
      if (handles_.size() == handles_.capacity()) {
        *error = "more threads than there is room for";
        ok = false;
        break;
      }
      const HANDLE thread =
          OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                         THREAD_QUERY_INFORMATION,
                     FALSE, entry.th32ThreadID);
      if (thread == nullptr) continue;
      if (SuspendThread(thread) == static_cast<DWORD>(-1)) {
        CloseHandle(thread);
        continue;
      }
      handles_.push_back(thread);
      alignas(16) CONTEXT context{};
      context.ContextFlags = CONTEXT_CONTROL;
      if (GetThreadContext(thread, &context) == FALSE) continue;
      for (std::size_t index = 0; index < count; ++index) {
        if (context.Rip >= ranges[index].start &&
            context.Rip - ranges[index].start < ranges[index].length) {
          *error = "a thread is executing inside the bytes to be replaced";
          ok = false;
        }
      }
    }
    CloseHandle(snapshot);
    return ok;
  }

  std::vector<HANDLE> handles_;
};

}  // namespace race_ai::probe
