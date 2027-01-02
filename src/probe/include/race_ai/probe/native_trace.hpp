#pragma once

#include "race_ai/core/player_tracker.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace race_ai::probe {

enum class NativeKind : std::uint16_t {
  kRubberClear = 1,
  kRubberSet,
  kRubberParams,
  kGlobalRaceMode,
  kDriverAbility,
  kDriverAggressiveness,
  kCollisionAvoidanceRadius,
  kDriveToCoord,
  kDrivingStyle,
  kRaceFinished,
  kRecordRaceResult,
  kGetEntityCoords,
  kGetEntityVelocity,
  kGetEntityHeading,
  kGetEntitySpeed,
  kGetEntityUpright,
  kGetVehiclePedIsUsing,
  kGetPlayerPedId,
  kHasCollided,
  kGetCollidingEntity,
  kCollisionIntensity,
  kEngineHealth,
  kBodyHealth,
  kEstimatedMaxSpeed,
  kSteeringAngle,
  kWheelTraction,
  kEntityModel,
  kDriverRacingModifier,
  kTaskDriveToCoord2,
  kTaskDriveToDestination,
  kTaskDriveToDestination2,
  kTaskDriveToPoint2,
  kTaskDriveStraightToPoint,
  kDriveTaskCruiseSpeed,
  kDriveTaskMaxCruiseSpeed,
  kBlipAddForCoords,
  kBlipAddForRadius,
  kSetBlipCoords,
};

const char* NativeKindName(NativeKind kind) noexcept;

struct NativeEvent {
  std::uint64_t qpc = 0;
  std::uint32_t source_script = 0;
  std::uint32_t source_thread = 0;
  std::uint32_t os_thread = 0;
  std::uint16_t kind = 0;
  std::uint16_t arg_count = 0;
  std::uint64_t args[6] = {};
  std::uint64_t result[4] = {};
};

// A complete script-native call retained in a rolling buffer. Unlike
// NativeEvent, this includes handlers that the normal trace filters out.
struct BurstCall {
  std::uint64_t sequence = 0;
  std::uint64_t qpc = 0;
  std::uint32_t handler_rva = 0;
  std::uint32_t source_script = 0;
  std::uint32_t source_thread = 0;
  std::uint32_t os_thread = 0;
  std::uint16_t kind = 0;
  std::uint16_t arg_count = 0;
  std::uint64_t args[14] = {};
  std::uint64_t result[4] = {};
};

enum class BurstTriggerKind : std::uint16_t {
  kCoordinateJump = 1,
  kRubberParams = 2,
};

struct BurstTrigger {
  std::uint64_t qpc = 0;
  std::uint64_t entity = 0;
  std::uint32_t handler_rva = 0;
  std::uint32_t elapsed_ticks = 0;
  float metres = 0.0f;
  std::uint16_t kind = 0;
};

struct DriveCommandEvent {
  std::uint64_t qpc = 0;
  std::uint64_t target = 0;
  std::uint8_t bytes[32] = {};
};

struct ScalarSetterEvent {
  std::uint64_t qpc = 0;
  std::uint64_t target = 0;
  std::uint32_t handler_rva = 0;
  std::uint32_t reserved = 0;
  float applied_xmm1 = 0.0f;
  std::uint16_t policy_flags = 0;
  std::uint8_t mistake = 0;
  std::uint8_t padding = 0;
  float xmm[6] = {};
};

// Read-only diagnostic snapshot of the AI vehicle object reached by the
// longitudinal-demand setter. The known speed demand lives at +0x1d4, the
// native world position at +0x70, and the AI target vector written by the
// vehicle task at +0x560. Keeping the whole 0x800-byte prefix lets the next
// race identify the remaining steering/pedal fields by correlating bounded
// floats against measured yaw and acceleration instead of guessing first.
struct VehicleFieldSample {
  std::uint64_t qpc = 0;
  std::uint64_t target = 0;
  std::uint8_t bytes[0x800] = {};
};

// v0.16 diagnostic snapshot from the vehicle-mission update. The v0.15
// controller target owns only guidance points and speed; the real vehicle
// entity is the update's rdx argument. Capturing both lets the next race find
// normalized steering/pedal fields on the entity without installing any write.
struct VehicleEntitySample {
  std::uint64_t qpc = 0;
  std::uint64_t vehicle = 0;
  std::uint64_t task = 0;
  std::uint64_t controller = 0;
  std::uint32_t vehicle_handle = 0;
  std::uint32_t reserved = 0;
  std::uint8_t vehicle_bytes[0x2000] = {};
  std::uint8_t task_bytes[0x800] = {};
};

// One entry call to the longitudinal speed setter. The register order is
// rax,rbx,rcx,rdx,rsi,rdi,rbp,rsp,r8,r9,r10,r11,r12,r13,r14,r15. The hook is
// proven to run; this identifies the game call site without guessing task
// subclasses.
struct CallOriginEvent {
  std::uint64_t qpc = 0;
  std::uint64_t target = 0;
  std::uint64_t return_address = 0;
  std::uint64_t registers[16] = {};
};

// First readable heap-like object reached from each caller register at a
// newly observed speed-setter return address. It is read-only discovery used
// to recover the real vehicle entity from the proven setter call.
struct OriginObjectSample {
  std::uint64_t qpc = 0;
  std::uint64_t target = 0;
  std::uint64_t return_address = 0;
  std::uint32_t register_id = 0;
  std::uint32_t reserved = 0;
  std::uint8_t bytes[0x2000] = {};
};

// Full-prefix snapshot of the race vehicle physics body. The first 0x2000
// bytes contain transforms/orientation but no normalized pedal fields; 64 KiB
// covers deeper inline control/transmission blocks and their small children.
struct WideVehicleBodySample {
  std::uint64_t qpc = 0;
  std::uint64_t target = 0;
  std::uint8_t bytes[0x10000] = {};
};

constexpr std::uint16_t kPolicyAnticipation = 0x0001u;
constexpr std::uint16_t kPolicyAggression = 0x0002u;
constexpr std::uint16_t kPolicyMistakeFast = 0x0004u;
constexpr std::uint16_t kPolicyMistakeSlow = 0x0008u;
constexpr std::uint16_t kPolicyCorner = 0x0010u;
constexpr std::uint16_t kPolicyCornerEntered = 0x0020u;
constexpr std::uint16_t kPolicyTrackGuided = 0x0040u;
constexpr std::uint16_t kPolicyTrackSpeedCapped = 0x0080u;
constexpr std::uint16_t kPolicyTrackCorner = 0x0100u;
constexpr std::uint16_t kPolicyTrackFastMistake = 0x0200u;
constexpr std::uint16_t kPolicyTrackSlowMistake = 0x0400u;
constexpr std::uint16_t kPolicyTrackSpeedCommanded = 0x0800u;

// Read-only discovery output for the M5 capability spike. A fixed-size
// open-addressed table records one sample for every (script, handler RVA)
// pair without allocating or taking a lock on the game's interpreter thread.
// It lets a race expose its complete native vocabulary without retaining a
// multi-million-line call stream. The table is drained only after the hook is
// restored, so all atomic reads have a happens-before edge with the producer.
struct NativeHistogramEntry {
  std::uint32_t source_script = 0;
  std::uint32_t source_thread = 0;
  std::uint32_t os_thread = 0;
  std::uint32_t handler_rva = 0;
  std::uint16_t arg_count = 0;
  std::uint64_t calls = 0;
  std::uint64_t sample_args[14] = {};
  std::uint64_t sample_result[4] = {};
};

// Allocation-free producer storage. One consumer drains completed records in
// order. The read-only capability probe needs a longer capture than the
// shipping runtime: at the measured GTA VI 1.0.2.1 rate, 262144 records filled
// after about 12 minutes. Two million records cover roughly an hour so five
// completed runs can be collected in one launch. The storage is committed by
// the OS only as records are written.
class NativeTrace {
 public:
  static constexpr std::size_t kCapacity = 2097152;
  static constexpr std::size_t kHistogramCapacity = 131072;
  static constexpr std::size_t kBurstCapacity = 262144;
  static constexpr std::size_t kBurstTriggerCapacity = 4096;
  static constexpr std::size_t kDriveCommandCapacity = 262144;
  static constexpr std::size_t kScalarSetterCapacity = 262144;
  static constexpr std::size_t kVehicleFieldCapacity = 8192;
  static constexpr std::uint32_t kVehicleFieldPrefixBytes = 0x800;
  static constexpr std::size_t kVehicleEntityCapacity = 4096;
  static constexpr std::uint32_t kVehicleEntityVehicleBytes = 0x2000;
  static constexpr std::uint32_t kVehicleEntityTaskBytes = 0x800;
  static constexpr std::size_t kCallOriginCapacity = 4096;
  static constexpr std::size_t kOriginObjectCapacity = 2048;
  static constexpr std::uint32_t kOriginObjectBytes = 0x2000;
  static constexpr std::size_t kWideVehicleBodyCapacity = 1024;
  static constexpr std::uint32_t kWideVehicleBodyBytes = 0x10000;

  // What to set memory aside for. Without any of it the calls are only used to
  // follow the player's car; nothing is kept.
  struct Keep {
    bool histogram = true;
    bool events = true;
  };
  bool Configure(std::uint64_t game_base, Keep keep) noexcept;
  bool Configure(std::uint64_t game_base) noexcept {
    return Configure(game_base, Keep{});
  }
  // Bytes set aside for what is kept.
  [[nodiscard]] std::uint64_t storage_bytes() const noexcept;
  void SetCurrentScript(std::uint32_t source_script,
                        std::uint32_t source_thread) noexcept;
  // The script this thread is running.
  [[nodiscard]] static std::uint32_t CurrentScript() noexcept;
  void Observe(void* call_context, void* handler) noexcept;
  void ObserveDriveCommand(void* target, const void* command) noexcept;
  void ObserveScalarSetter(std::uint32_t handler_rva, void* target,
                           const float* xmm, float applied_xmm1,
                           std::uint16_t policy_flags = 0,
                           std::uint8_t mistake = 0) noexcept;
  void ObserveVehicleFields(void* target, std::uint64_t qpc) noexcept;
  void ObserveVehicleEntity(void* vehicle, void* task,
                            std::uint64_t qpc,
                            std::uint32_t source_rva = 0) noexcept;
  void ObserveCallOrigin(void* target, std::uint64_t qpc,
                         std::uint64_t return_address,
                         const std::uint64_t registers[16]) noexcept;
  void ObserveOriginObject(void* target, std::uint64_t qpc,
                           std::uint64_t return_address,
                           std::uint32_t register_id,
                           const void* object) noexcept;
  void ObserveWideVehicleBody(void* target, std::uint64_t qpc,
                              const void* body) noexcept;

  std::size_t Drain(NativeEvent* out, std::size_t capacity) noexcept;
  std::size_t DrainCalls(BurstCall* out, std::size_t capacity) noexcept;
  std::size_t DrainTriggers(BurstTrigger* out, std::size_t capacity) noexcept;
  std::size_t DrainDriveCommands(DriveCommandEvent* out,
                                 std::size_t capacity) noexcept;
  std::size_t DrainScalarSetters(ScalarSetterEvent* out,
                                 std::size_t capacity) noexcept;
  std::size_t DrainVehicleFields(VehicleFieldSample* out,
                                 std::size_t capacity) noexcept;
  std::size_t DrainVehicleEntities(VehicleEntitySample* out,
                                   std::size_t capacity) noexcept;
  std::size_t DrainCallOrigins(CallOriginEvent* out,
                               std::size_t capacity) noexcept;
  std::size_t DrainOriginObjects(OriginObjectSample* out,
                                 std::size_t capacity) noexcept;
  std::size_t DrainWideVehicleBodies(WideVehicleBodySample* out,
                                     std::size_t capacity) noexcept;
  void Histogram(std::vector<NativeHistogramEntry>* out) const;
  // The player's car, followed from calls the race scripts already make.
  [[nodiscard]] const race_ai::core::PlayerVehicleTracker& player()
      const noexcept {
    return player_;
  }
  std::uint64_t dropped() const noexcept {
    return dropped_.load(std::memory_order_relaxed);
  }
  std::uint64_t observed() const noexcept {
    return observed_.load(std::memory_order_relaxed);
  }
  std::uint64_t histogram_dropped() const noexcept {
    return histogram_dropped_.load(std::memory_order_relaxed);
  }
  std::uint64_t burst_trigger_dropped() const noexcept {
    return burst_trigger_dropped_.load(std::memory_order_relaxed);
  }
  std::uint64_t drive_commands_observed() const noexcept {
    return drive_commands_observed_.load(std::memory_order_relaxed);
  }
  std::uint64_t drive_commands_dropped() const noexcept {
    return drive_commands_dropped_.load(std::memory_order_relaxed);
  }
  std::uint64_t scalar_setters_observed() const noexcept {
    return scalar_setters_observed_.load(std::memory_order_relaxed);
  }
  std::uint64_t scalar_setters_dropped() const noexcept {
    return scalar_setters_dropped_.load(std::memory_order_relaxed);
  }
  std::uint64_t vehicle_fields_observed() const noexcept {
    return vehicle_fields_observed_.load(std::memory_order_relaxed);
  }
  std::uint64_t vehicle_fields_dropped() const noexcept {
    return vehicle_fields_dropped_.load(std::memory_order_relaxed);
  }
  std::uint64_t vehicle_entities_observed() const noexcept {
    return vehicle_entities_observed_.load(std::memory_order_relaxed);
  }
  std::uint64_t vehicle_entities_dropped() const noexcept {
    return vehicle_entities_dropped_.load(std::memory_order_relaxed);
  }
  std::uint64_t call_origins_observed() const noexcept {
    return call_origins_observed_.load(std::memory_order_relaxed);
  }
  std::uint64_t origin_objects_observed() const noexcept {
    return origin_objects_observed_.load(std::memory_order_relaxed);
  }
  std::uint64_t origin_objects_dropped() const noexcept {
    return origin_objects_dropped_.load(std::memory_order_relaxed);
  }
  std::uint64_t wide_vehicle_bodies_observed() const noexcept {
    return wide_vehicle_bodies_observed_.load(std::memory_order_relaxed);
  }
  std::uint64_t wide_vehicle_bodies_dropped() const noexcept {
    return wide_vehicle_bodies_dropped_.load(std::memory_order_relaxed);
  }

 private:
  struct alignas(64) Record {
    std::atomic<std::uint64_t> sequence{0};
    NativeEvent event{};
  };

  struct alignas(64) HistogramSlot {
    std::atomic<std::uint64_t> key{0};
    std::atomic<std::uint64_t> calls{0};
    std::uint32_t source_thread = 0;
    std::uint32_t os_thread = 0;
    std::uint16_t arg_count = 0;
    std::uint64_t sample_args[14] = {};
    std::uint64_t sample_result[4] = {};
  };

  struct alignas(64) BurstCallSlot {
    std::atomic<std::uint64_t> sequence{0};
    BurstCall call{};
  };

  struct alignas(64) BurstTriggerSlot {
    std::atomic<std::uint64_t> sequence{0};
    BurstTrigger trigger{};
  };

  struct alignas(64) DriveCommandSlot {
    std::atomic<std::uint64_t> sequence{0};
    DriveCommandEvent event{};
  };

  struct alignas(64) ScalarSetterSlot {
    std::atomic<std::uint64_t> sequence{0};
    ScalarSetterEvent event{};
  };

  struct alignas(64) VehicleFieldSlot {
    std::atomic<std::uint64_t> sequence{0};
    VehicleFieldSample event{};
  };

  struct alignas(64) VehicleEntitySlot {
    std::atomic<std::uint64_t> sequence{0};
    VehicleEntitySample event{};
  };

  struct alignas(64) CallOriginSlot {
    std::atomic<std::uint64_t> sequence{0};
    CallOriginEvent event{};
  };

  struct alignas(64) OriginObjectSlot {
    std::atomic<std::uint64_t> sequence{0};
    OriginObjectSample event{};
  };

  struct alignas(64) WideVehicleBodySlot {
    std::atomic<std::uint64_t> sequence{0};
    WideVehicleBodySample event{};
  };

  struct CoordinateTrack {
    std::uint64_t entity = 0;
    std::uint64_t qpc = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
  };

  bool Interesting(std::uint32_t source) const noexcept;
  void ObserveHistogram(std::uint32_t source, std::uint32_t handler_rva,
                        const void* call_context) noexcept;
  void PublishCall(std::uint64_t qpc, std::uint32_t handler_rva,
                   std::uint32_t source, std::uint16_t kind,
                   const void* call_context) noexcept;
  void ObservePlayer(NativeKind kind, std::uint32_t source, std::uint64_t qpc,
                     const void* call_context) noexcept;
  void ObserveCoordinateJump(std::uint64_t qpc, std::uint64_t entity,
                             const void* call_context) noexcept;
  void PublishTrigger(const BurstTrigger& trigger) noexcept;

  std::uint64_t base_ = 0;
  // Allocate on the probe worker thread from Configure, before the hooks are
  // installed. Keeping this out of the DLL image avoids a multi-hundred-MiB
  // zero-initialized BSS section and keeps compilation and load time small.
  std::unique_ptr<Record[]> records_;
  std::unique_ptr<HistogramSlot[]> histogram_;
  std::unique_ptr<BurstCallSlot[]> burst_calls_;
  std::unique_ptr<BurstTriggerSlot[]> burst_triggers_;
  std::unique_ptr<DriveCommandSlot[]> drive_commands_;
  std::unique_ptr<ScalarSetterSlot[]> scalar_setters_;
  std::unique_ptr<VehicleFieldSlot[]> vehicle_fields_;
  std::unique_ptr<VehicleEntitySlot[]> vehicle_entities_;
  std::unique_ptr<CallOriginSlot[]> call_origins_;
  std::unique_ptr<OriginObjectSlot[]> origin_objects_;
  std::unique_ptr<WideVehicleBodySlot[]> wide_vehicle_bodies_;
  std::atomic<std::uint64_t> next_{0};
  std::atomic<std::uint64_t> dropped_{0};
  std::atomic<std::uint64_t> observed_{0};
  std::atomic<std::uint64_t> histogram_dropped_{0};
  std::atomic<std::uint64_t> burst_call_next_{0};
  std::atomic<std::uint64_t> burst_trigger_next_{0};
  std::atomic<std::uint64_t> burst_trigger_dropped_{0};
  std::atomic<std::uint64_t> drive_command_next_{0};
  std::atomic<std::uint64_t> drive_commands_observed_{0};
  std::atomic<std::uint64_t> drive_commands_dropped_{0};
  std::atomic<std::uint64_t> scalar_setter_next_{0};
  std::atomic<std::uint64_t> scalar_setters_observed_{0};
  std::atomic<std::uint64_t> scalar_setters_dropped_{0};
  std::atomic<std::uint64_t> vehicle_field_next_{0};
  std::atomic<std::uint64_t> vehicle_fields_observed_{0};
  std::atomic<std::uint64_t> vehicle_fields_dropped_{0};
  std::atomic<std::uint64_t> vehicle_entity_next_{0};
  std::atomic<std::uint64_t> vehicle_entities_observed_{0};
  std::atomic<std::uint64_t> vehicle_entities_dropped_{0};
  std::atomic<std::uint64_t> call_origin_next_{0};
  std::atomic<std::uint64_t> call_origins_observed_{0};
  std::atomic<std::uint64_t> origin_object_next_{0};
  std::atomic<std::uint64_t> origin_objects_observed_{0};
  std::atomic<std::uint64_t> origin_objects_dropped_{0};
  std::atomic<std::uint64_t> wide_vehicle_body_next_{0};
  std::atomic<std::uint64_t> wide_vehicle_bodies_observed_{0};
  std::atomic<std::uint64_t> wide_vehicle_bodies_dropped_{0};
  std::atomic_flag coordinate_lock_ = ATOMIC_FLAG_INIT;
  std::array<CoordinateTrack, 512> coordinate_tracks_{};
  std::array<std::atomic<std::uint32_t>, 64> interesting_{};
  race_ai::core::PlayerVehicleTracker player_;
  std::size_t read_cursor_ = 0;
  std::uint64_t call_read_cursor_ = 0;
  std::size_t trigger_read_cursor_ = 0;
  std::uint64_t drive_command_read_cursor_ = 0;
  std::uint64_t scalar_setter_read_cursor_ = 0;
  std::uint64_t vehicle_field_read_cursor_ = 0;
  std::uint64_t vehicle_entity_read_cursor_ = 0;
  std::uint64_t call_origin_read_cursor_ = 0;
  std::uint64_t origin_object_read_cursor_ = 0;
  std::uint64_t wide_vehicle_body_read_cursor_ = 0;
};

}  // namespace race_ai::probe
