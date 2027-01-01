#pragma once

#include <atomic>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

// Turns the log of a crash into a problem report that the player looks over
// and submits on GitHub in their own browser. The mod itself sends nothing.
namespace race_ai::crash {

struct Facts {
  std::string version;
  std::string what;
  std::string where;
  std::string race;
  std::string others;
  bool ours = false;  // The unwinder confirmed the mod or a gateway was on the stack.
  std::vector<std::string> stack;
};
[[nodiscard]] Facts ReadLog(const std::string& text);

// Windows does not open longer addresses.
inline constexpr std::size_t kLongestUrl = 2000;
// The form for problems, filled in. As much of the stack as there is room for;
// the rest is in the file, whose name goes where it is to be attached.
[[nodiscard]] std::string IssueUrl(const Facts& facts, const std::string& file);

// Shows the file in the Explorer and the form in the browser. On a thread of
// its own, because Windows can take its time for both.
class Opener {
 public:
  ~Opener() { Stop(); }
  void Start(const std::string& url, const std::filesystem::path& file);
  // True once after each start. Whether the browser took it.
  bool Finished(bool* opened);
  void Stop() {
    if (thread_.joinable()) thread_.join();
  }

 private:
  std::thread thread_;
  std::atomic<bool> busy_{false};
  bool opened_ = false;
  bool told_ = true;
};

}  // namespace race_ai::crash
