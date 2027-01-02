#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace race_ai::probe {

enum class ConfigTraceKind : std::uint16_t {
  kWriter = 1,
  kConsumer = 2,
};

constexpr std::uint16_t kWriterSuppressed = 0x0001u;
constexpr std::uint16_t kConsumerBypassed = 0x0002u;

struct ConfigTraceEvent {
  std::uint64_t tsc = 0;
  std::uint64_t target = 0;
  std::uint64_t config_pointer = 0;
  std::uint64_t table_hash = 0;
  std::uint64_t consumer_calls = 0;
  std::uint32_t source_script = 0;
  std::uint32_t source_thread = 0;
  std::uint32_t os_thread = 0;
  std::uint32_t table_count = 0;
  std::uint16_t kind = 0;
  // Set when the opt-in experiment replaced the writable buffer with zeros
  // after preserving the original bytes above.
  std::uint16_t reserved = 0;
  std::uint8_t config[0x60] = {};
};

// Fixed-capacity observation channel for the build-specific per-vehicle race
// configuration. It is read-only unless the caller explicitly requests the
// zero-source control experiment. Producers perform no allocation or locking.
// A single worker drains the ordered ring and writes it after the hooks have
// been restored, matching the existing probe's shutdown contract.
class ConfigTrace {
 public:
  static constexpr std::size_t kCapacity = 131072;
  static constexpr std::uint64_t kTableCountRva = 0x0A4B9C6Cu;
  static constexpr std::uint64_t kTableRva = 0x0A4B9C58u;
  static constexpr std::uint64_t kRecordStride = 0x88u;
  static constexpr std::uint64_t kRecordConfigOffset = 0x2Cu;

  // Without keeping anything it still counts, and does the zero-source control.
  bool Configure(std::uint64_t game_base, bool keep = true) noexcept;
  // Bytes set aside for what is kept.
  [[nodiscard]] std::uint64_t storage_bytes() const noexcept {
    return records_ ? kCapacity * sizeof(Record) : 0;
  }
  void SetCurrentScript(std::uint32_t source_script,
                        std::uint32_t source_thread) noexcept;
  void ObserveWriter(void* target, void* config, bool suppress = false) noexcept;
  void ObserveConsumer(bool bypassed = false) noexcept;
  // How many settings for a race's catch-up the game holds now, or -1 when that
  // cannot be read.
  int settings() const noexcept;

  std::size_t Drain(ConfigTraceEvent* out, std::size_t capacity) noexcept;
  std::uint64_t writers() const noexcept {
    return writers_.load(std::memory_order_relaxed);
  }
  std::uint64_t consumer_calls() const noexcept {
    return consumer_calls_.load(std::memory_order_relaxed);
  }
  std::uint64_t suppressed_writers() const noexcept {
    return suppressed_writers_.load(std::memory_order_relaxed);
  }
  std::uint64_t bypassed_consumers() const noexcept {
    return bypassed_consumers_.load(std::memory_order_relaxed);
  }
  std::uint64_t observed() const noexcept {
    return observed_.load(std::memory_order_relaxed);
  }
  std::uint64_t dropped() const noexcept {
    return dropped_.load(std::memory_order_relaxed);
  }

 private:
  struct alignas(64) Record {
    std::atomic<std::uint64_t> sequence{0};
    ConfigTraceEvent event{};
  };

  void Publish(const ConfigTraceEvent& event) noexcept;
  bool SnapshotTable(std::uint64_t* hash, std::uint32_t* count) const noexcept;

  std::uint64_t base_ = 0;
  std::unique_ptr<Record[]> records_;
  std::atomic<std::uint64_t> next_{0};
  std::atomic<std::uint64_t> observed_{0};
  std::atomic<std::uint64_t> dropped_{0};
  std::atomic<std::uint64_t> writers_{0};
  std::atomic<std::uint64_t> suppressed_writers_{0};
  std::atomic<std::uint64_t> writer_epoch_{0};
  std::atomic<std::uint64_t> consumer_calls_{0};
  std::atomic<std::uint64_t> bypassed_consumers_{0};
  std::atomic<std::uint64_t> drained_writer_epoch_{0};
  std::size_t read_cursor_ = 0;
};

}  // namespace race_ai::probe
