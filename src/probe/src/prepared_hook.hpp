#pragma once

#include "thread_pause.hpp"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace race_ai::probe {

// A hook that has everything but its jump in the game's code. InlineDetour says
// what the steps are.
class PreparedHook {
 public:
  // The bytes that no thread may stand in while the jump is written.
  virtual CodeRange Replaced() const noexcept = 0;
  virtual bool Write(const char** problem) noexcept = 0;
  virtual bool Finish(bool written, const char* problem, std::string* error) = 0;
  // Prepares it anew after the site had changed. False if it cannot be done.
  virtual bool PrepareAgain(std::string* error) = 0;

 protected:
  ~PreparedHook() = default;
};

struct WaitingHook {
  PreparedHook* hook = nullptr;
  std::string went_in;  // what the log says if it does
  std::string failed;   // and if not
  std::string error;    // empty if it went in
  bool stopped = false;  // the threads stood still for it
  bool written = false;
  int tries = 0;
  const char* problem = "";
};

// Writes all of them while the threads stand still once. Another mod that hooks
// the game at the same moment stops the threads too, and if the two stop each
// other at the same instant, nobody is left to let anyone go on. Every pause less
// is one chance less for that.
//
// If the threads cannot be stopped for all of them, each hook gets a pause of its
// own, so that one place that is always busy costs one hook and not all.
inline void WriteOnce(const std::vector<WaitingHook*>& hooks) {
  std::vector<CodeRange> replaced;
  replaced.reserve(hooks.size());
  for (const WaitingHook* waiting : hooks) {
    replaced.push_back(waiting->hook->Replaced());
  }
  ThreadPause others;
  const char* problem = "";
  if (others.Stop(replaced.data(), replaced.size(), &problem)) {
    for (WaitingHook* waiting : hooks) {
      waiting->stopped = true;
      waiting->written = waiting->hook->Write(&waiting->problem);
    }
    others.Resume();
  } else {
    for (std::size_t index = 0; index < hooks.size(); ++index) {
      WaitingHook& waiting = *hooks[index];
      waiting.stopped = others.Stop(&replaced[index], 1, &waiting.problem);
      waiting.written =
          waiting.stopped && waiting.hook->Write(&waiting.problem);
      others.Resume();
    }
  }
  for (WaitingHook* waiting : hooks) {
    ++waiting->tries;
    waiting->error.clear();
    waiting->hook->Finish(waiting->written, waiting->problem, &waiting->error);
  }
}

// A site that another mod changed after Prepare is looked at anew and gets a few
// more tries, outside the pause.
inline void WriteTogether(std::vector<WaitingHook>* hooks) {
  std::vector<WaitingHook*> now;
  for (WaitingHook& waiting : *hooks) now.push_back(&waiting);
  for (int round = 0; round < 4 && !now.empty(); ++round) {
    if (round != 0) {
      Sleep(25);
      std::vector<WaitingHook*> ready;
      for (WaitingHook* waiting : now) {
        if (waiting->hook->PrepareAgain(&waiting->error)) ready.push_back(waiting);
      }
      now = std::move(ready);
      if (now.empty()) return;
    }
    WriteOnce(now);
    std::vector<WaitingHook*> again;
    for (WaitingHook* waiting : now) {
      if (waiting->stopped && !waiting->written) again.push_back(waiting);
    }
    now = std::move(again);
  }
}

}  // namespace race_ai::probe
