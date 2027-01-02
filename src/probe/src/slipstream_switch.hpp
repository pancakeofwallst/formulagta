#pragma once

#include "race_ai/core/slipstream.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

namespace race_ai::probe {

// The game's own slipstream switch: one byte for every vehicle there is. Used from
// the worker thread only, except for ScriptAsked.
class StockSlipstream {
 public:
  // Call it every time the worker comes round. `address` is where the byte is, 0
  // while the game is not known. Returns whether the byte is as wished.
  bool Hold(std::uint64_t address, core::SlipstreamWish wish) noexcept;
  // Gives the byte back what was there. For every way the worker can end.
  void GiveBack() noexcept { Hold(address_, core::SlipstreamWish::kLeaveAlone); }

  // One of the game's scripts called SET_ENABLE_VEHICLE_SLIPSTREAMING.
  void ScriptAsked(bool on) noexcept {
    asked_.store(on ? 1 : 0, std::memory_order_relaxed);
    calls_.fetch_add(1, std::memory_order_relaxed);
  }

  // The byte as last read, or -1.
  [[nodiscard]] int now() const noexcept { return now_; }
  [[nodiscard]] bool holding() const noexcept { return keeper_.holding(); }
  [[nodiscard]] std::uint32_t overruled() const noexcept {
    return keeper_.overruled();
  }
  [[nodiscard]] std::uint32_t script_calls() const noexcept {
    return calls_.load(std::memory_order_relaxed);
  }

 private:
  core::SlipstreamKeeper keeper_;
  std::uint64_t address_ = 0;
  int now_ = -1;
  std::atomic<int> asked_{-1};
  std::atomic<std::uint32_t> calls_{0};
};

// One car at one moment of the on/off test.
struct SlipstreamSample {
  double at_sec = 0.0;     // When place and wake were read.
  double speed_at_sec = 0.0;
  bool player = false;
  std::uint64_t vehicle = 0;
  std::uint32_t model = 0;
  double x = 0.0;
  double y = 0.0;
  double heading_x = 0.0;
  double heading_y = 0.0;
  double speed_mps = 0.0;
  double throttle = -1.0;  // Below 0: not known.
  double brake = -1.0;
  bool corner = false;
  int physics_level = 0;
  // What the game keeps about this car's slipstream, as found. The meaning of the
  // numbers is what the test is to show.
  bool wake_known = false;
  float wake = 0.0f;
  float other = 0.0f;
  float timer = 0.0f;
  std::uint32_t flags = 0;
};

// Writes slipstream_test_<stamp>.csv, which tools/slipstream_test.py reads.
class SlipstreamTestFile {
 public:
  ~SlipstreamTestFile() { Close(); }
  SlipstreamTestFile() = default;
  SlipstreamTestFile(const SlipstreamTestFile&) = delete;
  SlipstreamTestFile& operator=(const SlipstreamTestFile&) = delete;

  bool Open(const std::wstring& path, const char* version);
  [[nodiscard]] bool is_open() const noexcept { return file_ != nullptr; }
  // A new block: what was wished, and the settings it is raced with.
  void Block(const core::SlipstreamBlocks::Block& block, const char* settings);
  void Row(const core::SlipstreamBlocks::Block& block, int byte,
           const SlipstreamSample& sample);
  void Close() noexcept;

 private:
  std::FILE* file_ = nullptr;
};

}  // namespace race_ai::probe
