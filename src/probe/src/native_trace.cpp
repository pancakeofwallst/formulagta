#include "race_ai/probe/native_trace.hpp"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace race_ai::probe {
namespace {

struct Gta6NativeCallCtx {
  std::uint64_t* args;
  std::uint64_t* result;
  std::int32_t arg_count;
  std::int32_t reserved;
};

thread_local std::uint32_t tls_source_script = 0;
thread_local std::uint32_t tls_source_thread = 0;

constexpr std::uint64_t kRubberClear = 0x04A8C830u;
constexpr std::uint64_t kRubberSet = 0x04A8C870u;
constexpr std::uint64_t kRubberParams = 0x04A910E0u;
constexpr std::uint64_t kGlobalRaceMode = 0x04A8FAA0u;
constexpr std::uint64_t kDriverAbility = 0x04BD6770u;
constexpr std::uint64_t kDriverAggressiveness = 0x04BD6800u;
constexpr std::uint64_t kDriverRacingModifier = 0x04BD6890u;
constexpr std::uint64_t kCollisionAvoidanceRadius = 0x04BD8610u;
constexpr std::uint64_t kDriveToCoord = 0x044C9120u;
constexpr std::uint64_t kTaskDriveToCoord2 = 0x044C9090u;
constexpr std::uint64_t kTaskDriveToDestination = 0x044C9250u;
constexpr std::uint64_t kTaskDriveToDestination2 = 0x044C91C0u;
constexpr std::uint64_t kTaskDriveToPoint2 = 0x044C9310u;
constexpr std::uint64_t kTaskDriveStraightToPoint = 0x044C9390u;
constexpr std::uint64_t kDrivingStyle = 0x044C2DB0u;
constexpr std::uint64_t kDriveTaskCruiseSpeed = 0x044C2D50u;
constexpr std::uint64_t kDriveTaskMaxCruiseSpeed = 0x044C2E30u;
constexpr std::uint64_t kBlipAddForCoords = 0x044BBFE0u;
constexpr std::uint64_t kBlipAddForRadius = 0x044BC1C0u;
constexpr std::uint64_t kSetBlipCoords = 0x044C28C0u;
constexpr std::uint64_t kRaceFinished = 0x044646E0u;
constexpr std::uint64_t kRecordRaceResult = 0x04464740u;
constexpr std::uint64_t kGetEntityCoords = 0x03C09D00u;
constexpr std::uint64_t kGetEntityVelocity = 0x03C0AAB0u;
constexpr std::uint64_t kGetEntityHeading = 0x03C09ED0u;
constexpr std::uint64_t kGetEntitySpeed = 0x03C0A900u;
constexpr std::uint64_t kGetEntityUpright = 0x03C0AA40u;
constexpr std::uint64_t kGetVehiclePedIsUsing = 0x04BF5050u;
constexpr std::uint64_t kGetPlayerPedId = 0x04504480u;
constexpr std::uint64_t kHasCollided = 0x03C0D360u;
constexpr std::uint64_t kGetCollidingEntity = 0x03C09C30u;
constexpr std::uint64_t kCollisionIntensity = 0x03C08FF0u;
constexpr std::uint64_t kEngineHealth = 0x04A865D0u;
constexpr std::uint64_t kBodyHealth = 0x04A86150u;
constexpr std::uint64_t kEstimatedMaxSpeed = 0x04A866B0u;
constexpr std::uint64_t kSteeringAngle = 0x04A87160u;
constexpr std::uint64_t kWheelTraction = 0x04A97BB0u;
constexpr std::uint64_t kEntityModel = 0x03C0A460u;

bool IsRaceSignal(NativeKind kind) noexcept {
  switch (kind) {
    case NativeKind::kRubberClear:
    case NativeKind::kRubberSet:
    case NativeKind::kRubberParams:
    case NativeKind::kGlobalRaceMode:
    case NativeKind::kBlipAddForCoords:
    case NativeKind::kBlipAddForRadius:
    case NativeKind::kSetBlipCoords:
    case NativeKind::kRaceFinished:
    case NativeKind::kRecordRaceResult:
      return true;
    default:
      return false;
  }
}

bool IsEntityRead(NativeKind kind) noexcept {
  switch (kind) {
    case NativeKind::kGetEntityCoords:
    case NativeKind::kGetEntityVelocity:
    case NativeKind::kGetEntityHeading:
    case NativeKind::kGetEntitySpeed:
    case NativeKind::kGetEntityUpright:
    case NativeKind::kHasCollided:
    case NativeKind::kGetCollidingEntity:
    case NativeKind::kCollisionIntensity:
    case NativeKind::kEngineHealth:
    case NativeKind::kBodyHealth:
    case NativeKind::kEstimatedMaxSpeed:
    case NativeKind::kSteeringAngle:
    case NativeKind::kWheelTraction:
    case NativeKind::kEntityModel:
      return true;
    default:
      return false;
  }
}

bool Readable(std::uint64_t address) noexcept {
  MEMORY_BASIC_INFORMATION about{};
  return VirtualQuery(reinterpret_cast<const void*>(address), &about,
                      sizeof(about)) != 0 &&
         about.State == MEM_COMMIT &&
         (about.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0;
}

// Most results are one or two values long. What lies behind them is only for the
// log, and the script's memory may end there. It can only end where a page does,
// so Windows is asked about values on another page than the first, and no others.
// What cannot be read is 0.
void CopyResult(const std::uint64_t* from, std::uint64_t (&to)[4]) noexcept {
  constexpr std::uint64_t kPage = 4096;
  const std::uint64_t start = reinterpret_cast<std::uint64_t>(from);
  for (std::uint64_t& value : to) value = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    const std::uint64_t last_byte = start + (i + 1) * sizeof(*from) - 1;
    if (last_byte / kPage != start / kPage && !Readable(last_byte)) return;
    to[i] = from[i];
  }
}

}  // namespace

const char* NativeKindName(NativeKind kind) noexcept {
  switch (kind) {
    case NativeKind::kRubberClear: return "race_clear_rubber";
    case NativeKind::kRubberSet: return "race_set_rubber";
    case NativeKind::kRubberParams: return "set_rubber_params";
    case NativeKind::kGlobalRaceMode: return "set_global_race_mode";
    case NativeKind::kDriverAbility: return "set_driver_ability";
    case NativeKind::kDriverAggressiveness: return "set_driver_aggressiveness";
    case NativeKind::kCollisionAvoidanceRadius: return "set_collision_avoidance_radius";
    case NativeKind::kDriveToCoord: return "task_vehicle_drive_to_coord";
    case NativeKind::kDrivingStyle: return "set_drive_task_driving_style";
    case NativeKind::kRaceFinished: return "stat_race_finished";
    case NativeKind::kRecordRaceResult: return "stat_record_vehicle_race_result";
    case NativeKind::kGetEntityCoords: return "get_entity_coords";
    case NativeKind::kGetEntityVelocity: return "get_entity_velocity";
    case NativeKind::kGetEntityHeading: return "get_entity_heading";
    case NativeKind::kGetEntitySpeed: return "get_entity_speed";
    case NativeKind::kGetEntityUpright: return "get_entity_upright";
    case NativeKind::kGetVehiclePedIsUsing: return "get_vehicle_ped_is_using";
    case NativeKind::kGetPlayerPedId: return "get_player_ped_id";
    case NativeKind::kHasCollided: return "has_entity_collided";
    case NativeKind::kGetCollidingEntity: return "get_entity_colliding_entity";
    case NativeKind::kCollisionIntensity: return "get_collision_intensity";
    case NativeKind::kEngineHealth: return "get_vehicle_engine_health";
    case NativeKind::kBodyHealth: return "get_vehicle_body_health";
    case NativeKind::kEstimatedMaxSpeed: return "get_vehicle_estimated_max_speed";
    case NativeKind::kSteeringAngle: return "get_vehicle_steering_angle";
    case NativeKind::kWheelTraction: return "get_vehicle_wheel_traction";
    case NativeKind::kEntityModel: return "get_entity_model";
    case NativeKind::kDriverRacingModifier: return "set_driver_racing_modifier";
    case NativeKind::kTaskDriveToCoord2: return "task_vehicle_drive_to_coord_2";
    case NativeKind::kTaskDriveToDestination: return "task_vehicle_drive_to_destination";
    case NativeKind::kTaskDriveToDestination2: return "task_vehicle_drive_to_destination_2";
    case NativeKind::kTaskDriveToPoint2: return "task_vehicle_drive_to_point_2";
    case NativeKind::kTaskDriveStraightToPoint: return "task_vehicle_drive_straight_to_point";
    case NativeKind::kDriveTaskCruiseSpeed: return "set_drive_task_cruise_speed";
    case NativeKind::kDriveTaskMaxCruiseSpeed: return "set_drive_task_max_cruise_speed";
    case NativeKind::kBlipAddForCoords: return "blip_add_for_coords";
    case NativeKind::kBlipAddForRadius: return "blip_add_for_radius";
    case NativeKind::kSetBlipCoords: return "set_blip_coords";
  }
  return "unknown";
}

std::uint64_t NativeTrace::storage_bytes() const noexcept {
  std::uint64_t bytes = 0;
  if (records_) bytes += kCapacity * sizeof(Record);
  if (histogram_) bytes += kHistogramCapacity * sizeof(HistogramSlot);
  if (burst_calls_) bytes += kBurstCapacity * sizeof(BurstCallSlot);
  if (burst_triggers_) {
    bytes += kBurstTriggerCapacity * sizeof(BurstTriggerSlot);
  }
  if (drive_commands_) {
    bytes += kDriveCommandCapacity * sizeof(DriveCommandSlot);
  }
  if (scalar_setters_) {
    bytes += kScalarSetterCapacity * sizeof(ScalarSetterSlot);
  }
  if (vehicle_fields_) {
    bytes += kVehicleFieldCapacity * sizeof(VehicleFieldSlot);
  }
  if (vehicle_entities_) {
    bytes += kVehicleEntityCapacity * sizeof(VehicleEntitySlot);
  }
  if (call_origins_) bytes += kCallOriginCapacity * sizeof(CallOriginSlot);
  if (origin_objects_) {
    bytes += kOriginObjectCapacity * sizeof(OriginObjectSlot);
  }
  if (wide_vehicle_bodies_) {
    bytes += kWideVehicleBodyCapacity * sizeof(WideVehicleBodySlot);
  }
  return bytes;
}

bool NativeTrace::Configure(std::uint64_t game_base, Keep keep) noexcept {
  try {
    if (keep.histogram && !histogram_) {
      histogram_ = std::make_unique<HistogramSlot[]>(kHistogramCapacity);
    }
    if (!keep.events) {
      base_ = game_base;
      return true;
    }
    if (!records_) {
      records_ = std::make_unique<Record[]>(kCapacity);
    }
    if (!burst_calls_) {
      burst_calls_ = std::make_unique<BurstCallSlot[]>(kBurstCapacity);
    }
    if (!burst_triggers_) {
      burst_triggers_ =
          std::make_unique<BurstTriggerSlot[]>(kBurstTriggerCapacity);
    }
    if (!drive_commands_) {
      drive_commands_ =
          std::make_unique<DriveCommandSlot[]>(kDriveCommandCapacity);
    }
    if (!scalar_setters_) {
      scalar_setters_ =
          std::make_unique<ScalarSetterSlot[]>(kScalarSetterCapacity);
    }
    if (!vehicle_fields_) {
      vehicle_fields_ =
          std::make_unique<VehicleFieldSlot[]>(kVehicleFieldCapacity);
    }
    if (!vehicle_entities_) {
      vehicle_entities_ =
          std::make_unique<VehicleEntitySlot[]>(kVehicleEntityCapacity);
    }
    if (!call_origins_) {
      call_origins_ =
          std::make_unique<CallOriginSlot[]>(kCallOriginCapacity);
    }
    if (!origin_objects_) {
      origin_objects_ =
          std::make_unique<OriginObjectSlot[]>(kOriginObjectCapacity);
    }
    if (!wide_vehicle_bodies_) {
      wide_vehicle_bodies_ =
          std::make_unique<WideVehicleBodySlot[]>(kWideVehicleBodyCapacity);
    }
    base_ = game_base;
    return true;
  } catch (...) {
    records_.reset();
    histogram_.reset();
    burst_calls_.reset();
    burst_triggers_.reset();
    drive_commands_.reset();
    scalar_setters_.reset();
    vehicle_fields_.reset();
    vehicle_entities_.reset();
    call_origins_.reset();
    origin_objects_.reset();
    wide_vehicle_bodies_.reset();
    base_ = 0;
    return false;
  }
}

void NativeTrace::SetCurrentScript(std::uint32_t source_script,
                                   std::uint32_t source_thread) noexcept {
  tls_source_script = source_script;
  tls_source_thread = source_thread;
}

std::uint32_t NativeTrace::CurrentScript() noexcept { return tls_source_script; }

void NativeTrace::ObserveHistogram(std::uint32_t source,
                                   std::uint32_t handler_rva,
                                   const void* call_context) noexcept {
  if (!histogram_ || source == 0 || handler_rva == 0 || call_context == nullptr) {
    return;
  }
  const auto* frame = static_cast<const Gta6NativeCallCtx*>(call_context);
  if (frame->args == nullptr || frame->result == nullptr || frame->arg_count < 0) {
    return;
  }
  const std::uint64_t key =
      (static_cast<std::uint64_t>(source) << 32) | handler_rva;
  constexpr std::size_t kMask = kHistogramCapacity - 1;
  std::size_t index = static_cast<std::size_t>(key ^ (key >> 33)) & kMask;
  // Discovery is passive diagnostics and must never turn a crowded table into
  // an unbounded pause on the game's interpreter thread. Sixteen steps give a
  // sub-1% load factor ample room while bounding the worst case to a few cache
  // lines. A colliding new pair is dropped and counted; existing pairs remain
  // observable within that short chain.
  constexpr std::size_t kMaxProbeSteps = 16;
  for (std::size_t probe = 0; probe < kMaxProbeSteps; ++probe) {
    HistogramSlot& slot = histogram_[index];
    std::uint64_t known = slot.key.load(std::memory_order_acquire);
    if (known == key) {
      slot.calls.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (known == 0) {
      std::uint64_t expected = 0;
      if (slot.key.compare_exchange_strong(expected, key,
                                           std::memory_order_acq_rel,
                                           std::memory_order_acquire)) {
        const int count = std::min<std::int32_t>(frame->arg_count, 14);
        slot.source_thread = tls_source_thread;
        slot.os_thread = GetCurrentThreadId();
        slot.arg_count = static_cast<std::uint16_t>(count);
        std::memcpy(slot.sample_args, frame->args,
                    static_cast<std::size_t>(count) * sizeof(std::uint64_t));
        CopyResult(frame->result, slot.sample_result);
        slot.calls.store(1, std::memory_order_release);
        return;
      }
      known = expected;
      if (known == key) {
        slot.calls.fetch_add(1, std::memory_order_relaxed);
        return;
      }
    }
    index = (index + 1) & kMask;
  }
  histogram_dropped_.fetch_add(1, std::memory_order_relaxed);
}

void NativeTrace::Histogram(std::vector<NativeHistogramEntry>* out) const {
  if (out == nullptr || !histogram_) {
    return;
  }
  out->clear();
  out->reserve(kHistogramCapacity);
  for (std::size_t i = 0; i < kHistogramCapacity; ++i) {
    const HistogramSlot& slot = histogram_[i];
    const std::uint64_t key = slot.key.load(std::memory_order_acquire);
    if (key == 0) {
      continue;
    }
    NativeHistogramEntry entry;
    entry.source_script = static_cast<std::uint32_t>(key >> 32);
    entry.handler_rva = static_cast<std::uint32_t>(key);
    entry.source_thread = slot.source_thread;
    entry.os_thread = slot.os_thread;
    entry.arg_count = slot.arg_count;
    entry.calls = slot.calls.load(std::memory_order_acquire);
    std::memcpy(entry.sample_args, slot.sample_args, sizeof(entry.sample_args));
    std::memcpy(entry.sample_result, slot.sample_result,
                sizeof(entry.sample_result));
    out->push_back(entry);
  }
  std::sort(out->begin(), out->end(),
            [](const NativeHistogramEntry& a, const NativeHistogramEntry& b) {
              if (a.source_script != b.source_script) {
                return a.source_script < b.source_script;
              }
              if (a.calls != b.calls) {
                return a.calls > b.calls;
              }
              return a.handler_rva < b.handler_rva;
            });
}

void NativeTrace::PublishCall(std::uint64_t qpc, std::uint32_t handler_rva,
                              std::uint32_t source, std::uint16_t kind,
                              const void* call_context) noexcept {
  if (!burst_calls_ || call_context == nullptr) {
    return;
  }
  const auto* frame = static_cast<const Gta6NativeCallCtx*>(call_context);
  if (frame->args == nullptr || frame->result == nullptr || frame->arg_count < 0) {
    return;
  }
  BurstCall event;
  event.qpc = qpc;
  event.handler_rva = handler_rva;
  event.source_script = source;
  event.source_thread = tls_source_thread;
  event.os_thread = GetCurrentThreadId();
  event.kind = kind;
  event.arg_count = static_cast<std::uint16_t>(
      std::min<std::int32_t>(frame->arg_count, 14));
  std::memcpy(event.args, frame->args,
              static_cast<std::size_t>(event.arg_count) * sizeof(std::uint64_t));
  CopyResult(frame->result, event.result);

  const std::uint64_t index =
      burst_call_next_.fetch_add(1, std::memory_order_relaxed);
  event.sequence = index;
  BurstCallSlot& slot = burst_calls_[index & (kBurstCapacity - 1)];
  const std::uint64_t sequence = (index << 1) + 1;
  slot.sequence.store(sequence, std::memory_order_release);
  slot.call = event;
  slot.sequence.store(sequence + 1, std::memory_order_release);
}

void NativeTrace::PublishTrigger(const BurstTrigger& trigger) noexcept {
  if (!burst_triggers_) {
    return;
  }
  const std::uint64_t index =
      burst_trigger_next_.fetch_add(1, std::memory_order_relaxed);
  if (index >= kBurstTriggerCapacity) {
    burst_trigger_dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  BurstTriggerSlot& slot = burst_triggers_[index];
  slot.sequence.store(0, std::memory_order_release);
  slot.trigger = trigger;
  slot.sequence.store(index + 1, std::memory_order_release);
}

void NativeTrace::ObserveDriveCommand(void* target,
                                      const void* command) noexcept {
  if (!drive_commands_ || target == nullptr || command == nullptr) {
    return;
  }
  DriveCommandEvent event;
  event.qpc = static_cast<std::uint64_t>(__rdtsc());
  event.target = reinterpret_cast<std::uint64_t>(target);
  __try {
    std::memcpy(event.bytes, command, sizeof(event.bytes));
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    drive_commands_dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  const std::uint64_t index =
      drive_command_next_.fetch_add(1, std::memory_order_relaxed);
  DriveCommandSlot& slot = drive_commands_[index & (kDriveCommandCapacity - 1)];
  const std::uint64_t sequence = (index << 1) + 1;
  slot.sequence.store(sequence, std::memory_order_release);
  slot.event = event;
  slot.sequence.store(sequence + 1, std::memory_order_release);
  drive_commands_observed_.fetch_add(1, std::memory_order_relaxed);
}

std::size_t NativeTrace::DrainDriveCommands(
    DriveCommandEvent* out, std::size_t capacity) noexcept {
  if (out == nullptr || !drive_commands_ || capacity == 0) {
    return 0;
  }
  std::size_t count = 0;
  const std::uint64_t published =
      drive_command_next_.load(std::memory_order_acquire);
  while (count < capacity && drive_command_read_cursor_ < published) {
    const std::uint64_t index = drive_command_read_cursor_;
    DriveCommandSlot& slot = drive_commands_[index & (kDriveCommandCapacity - 1)];
    const std::uint64_t expected = (index << 1) + 2;
    if (slot.sequence.load(std::memory_order_acquire) != expected) {
      const std::uint64_t available = published > kDriveCommandCapacity
          ? published - kDriveCommandCapacity + 1 : 0;
      if (available > drive_command_read_cursor_) {
        drive_commands_dropped_.fetch_add(
            available - drive_command_read_cursor_, std::memory_order_relaxed);
        drive_command_read_cursor_ = available;
        continue;
      }
      break;
    }
    out[count++] = slot.event;
    ++drive_command_read_cursor_;
  }
  return count;
}

void NativeTrace::ObserveScalarSetter(std::uint32_t handler_rva, void* target,
                                      const float* xmm, float applied_xmm1,
                                      std::uint16_t policy_flags,
                                      std::uint8_t mistake) noexcept {
  if (!scalar_setters_ || target == nullptr || xmm == nullptr) {
    return;
  }
  ScalarSetterEvent event;
  event.qpc = static_cast<std::uint64_t>(__rdtsc());
  event.target = reinterpret_cast<std::uint64_t>(target);
  event.handler_rva = handler_rva;
  event.applied_xmm1 = applied_xmm1;
  event.policy_flags = policy_flags;
  event.mistake = mistake;
  __try {
    for (std::size_t i = 0; i < 6; ++i) {
      const std::uint32_t bits = reinterpret_cast<const std::uint32_t*>(xmm)[i * 4];
      std::memcpy(&event.xmm[i], &bits, sizeof(bits));
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    scalar_setters_dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  const std::uint64_t index =
      scalar_setter_next_.fetch_add(1, std::memory_order_relaxed);
  ScalarSetterSlot& slot = scalar_setters_[index & (kScalarSetterCapacity - 1)];
  const std::uint64_t sequence = (index << 1) + 1;
  slot.sequence.store(sequence, std::memory_order_release);
  slot.event = event;
  slot.sequence.store(sequence + 1, std::memory_order_release);
  scalar_setters_observed_.fetch_add(1, std::memory_order_relaxed);
}

std::size_t NativeTrace::DrainScalarSetters(
    ScalarSetterEvent* out, std::size_t capacity) noexcept {
  if (out == nullptr || !scalar_setters_ || capacity == 0) {
    return 0;
  }
  std::size_t count = 0;
  const std::uint64_t published =
      scalar_setter_next_.load(std::memory_order_acquire);
  while (count < capacity && scalar_setter_read_cursor_ < published) {
    const std::uint64_t index = scalar_setter_read_cursor_;
    ScalarSetterSlot& slot = scalar_setters_[index & (kScalarSetterCapacity - 1)];
    const std::uint64_t expected = (index << 1) + 2;
    if (slot.sequence.load(std::memory_order_acquire) != expected) {
      const std::uint64_t available = published > kScalarSetterCapacity
          ? published - kScalarSetterCapacity + 1 : 0;
      if (available > scalar_setter_read_cursor_) {
        scalar_setters_dropped_.fetch_add(
            available - scalar_setter_read_cursor_, std::memory_order_relaxed);
        scalar_setter_read_cursor_ = available;
        continue;
      }
      break;
    }
    out[count++] = slot.event;
    ++scalar_setter_read_cursor_;
  }
  return count;
}

void NativeTrace::ObserveVehicleFields(void* target,
                                       std::uint64_t qpc) noexcept {
  if (!vehicle_fields_ || target == nullptr) {
    return;
  }
  VehicleFieldSample event;
  event.qpc = qpc;
  event.target = reinterpret_cast<std::uint64_t>(target);
  __try {
    std::memcpy(event.bytes, target, kVehicleFieldPrefixBytes);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    vehicle_fields_dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  const std::uint64_t index =
      vehicle_field_next_.fetch_add(1, std::memory_order_relaxed);
  VehicleFieldSlot& slot = vehicle_fields_[index & (kVehicleFieldCapacity - 1)];
  const std::uint64_t sequence = (index << 1) + 1;
  slot.sequence.store(sequence, std::memory_order_release);
  slot.event = event;
  slot.sequence.store(sequence + 1, std::memory_order_release);
  vehicle_fields_observed_.fetch_add(1, std::memory_order_relaxed);
}

std::size_t NativeTrace::DrainVehicleFields(
    VehicleFieldSample* out, std::size_t capacity) noexcept {
  if (out == nullptr || !vehicle_fields_ || capacity == 0) {
    return 0;
  }
  std::size_t count = 0;
  const std::uint64_t published =
      vehicle_field_next_.load(std::memory_order_acquire);
  while (count < capacity && vehicle_field_read_cursor_ < published) {
    const std::uint64_t index = vehicle_field_read_cursor_;
    VehicleFieldSlot& slot = vehicle_fields_[index & (kVehicleFieldCapacity - 1)];
    const std::uint64_t expected = (index << 1) + 2;
    if (slot.sequence.load(std::memory_order_acquire) != expected) {
      const std::uint64_t available = published > kVehicleFieldCapacity
          ? published - kVehicleFieldCapacity + 1 : 0;
      if (available > vehicle_field_read_cursor_) {
        vehicle_fields_dropped_.fetch_add(
            available - vehicle_field_read_cursor_, std::memory_order_relaxed);
        vehicle_field_read_cursor_ = available;
        continue;
      }
      break;
    }
    out[count++] = slot.event;
    ++vehicle_field_read_cursor_;
  }
  return count;
}

void NativeTrace::ObserveVehicleEntity(void* vehicle, void* task,
                                       std::uint64_t qpc,
                                       std::uint32_t source_rva) noexcept {
  if (!vehicle_entities_ || vehicle == nullptr || task == nullptr) {
    return;
  }
  VehicleEntitySample event;
  event.qpc = qpc;
  event.reserved = source_rva;
  event.vehicle = reinterpret_cast<std::uint64_t>(vehicle);
  event.task = reinterpret_cast<std::uint64_t>(task);
  __try {
    std::memcpy(event.vehicle_bytes, vehicle, kVehicleEntityVehicleBytes);
    std::memcpy(event.task_bytes, task, kVehicleEntityTaskBytes);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    vehicle_entities_dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  std::memcpy(&event.controller, event.task_bytes + 0x20,
              sizeof(event.controller));
  std::memcpy(&event.vehicle_handle, event.vehicle_bytes + 0x9c,
              sizeof(event.vehicle_handle));
  const std::uint64_t index =
      vehicle_entity_next_.fetch_add(1, std::memory_order_relaxed);
  VehicleEntitySlot& slot =
      vehicle_entities_[index & (kVehicleEntityCapacity - 1)];
  const std::uint64_t sequence = (index << 1) + 1;
  slot.sequence.store(sequence, std::memory_order_release);
  slot.event = event;
  slot.sequence.store(sequence + 1, std::memory_order_release);
  vehicle_entities_observed_.fetch_add(1, std::memory_order_relaxed);
}

std::size_t NativeTrace::DrainVehicleEntities(
    VehicleEntitySample* out, std::size_t capacity) noexcept {
  if (out == nullptr || !vehicle_entities_ || capacity == 0) {
    return 0;
  }
  std::size_t count = 0;
  const std::uint64_t published =
      vehicle_entity_next_.load(std::memory_order_acquire);
  while (count < capacity && vehicle_entity_read_cursor_ < published) {
    const std::uint64_t index = vehicle_entity_read_cursor_;
    VehicleEntitySlot& slot =
        vehicle_entities_[index & (kVehicleEntityCapacity - 1)];
    const std::uint64_t expected = (index << 1) + 2;
    if (slot.sequence.load(std::memory_order_acquire) != expected) {
      const std::uint64_t available = published > kVehicleEntityCapacity
          ? published - kVehicleEntityCapacity + 1 : 0;
      if (available > vehicle_entity_read_cursor_) {
        vehicle_entities_dropped_.fetch_add(
            available - vehicle_entity_read_cursor_,
            std::memory_order_relaxed);
        vehicle_entity_read_cursor_ = available;
        continue;
      }
      break;
    }
    out[count++] = slot.event;
    ++vehicle_entity_read_cursor_;
  }
  return count;
}

void NativeTrace::ObserveCallOrigin(
    void* target, std::uint64_t qpc, std::uint64_t return_address,
    const std::uint64_t registers[16]) noexcept {
  if (!call_origins_ || target == nullptr || registers == nullptr) return;
  CallOriginEvent event;
  event.qpc = qpc;
  event.target = reinterpret_cast<std::uint64_t>(target);
  event.return_address = return_address;
  std::memcpy(event.registers, registers, sizeof(event.registers));
  const std::uint64_t index =
      call_origin_next_.fetch_add(1, std::memory_order_relaxed);
  CallOriginSlot& slot = call_origins_[index & (kCallOriginCapacity - 1)];
  const std::uint64_t sequence = (index << 1) + 1;
  slot.sequence.store(sequence, std::memory_order_release);
  slot.event = event;
  slot.sequence.store(sequence + 1, std::memory_order_release);
  call_origins_observed_.fetch_add(1, std::memory_order_relaxed);
}

std::size_t NativeTrace::DrainCallOrigins(
    CallOriginEvent* out, std::size_t capacity) noexcept {
  if (out == nullptr || !call_origins_ || capacity == 0) return 0;
  std::size_t count = 0;
  const std::uint64_t published =
      call_origin_next_.load(std::memory_order_acquire);
  while (count < capacity && call_origin_read_cursor_ < published) {
    const std::uint64_t index = call_origin_read_cursor_;
    CallOriginSlot& slot = call_origins_[index & (kCallOriginCapacity - 1)];
    const std::uint64_t expected = (index << 1) + 2;
    if (slot.sequence.load(std::memory_order_acquire) != expected) {
      const std::uint64_t available = published > kCallOriginCapacity
          ? published - kCallOriginCapacity + 1 : 0;
      if (available > call_origin_read_cursor_) {
        call_origin_read_cursor_ = available;
        continue;
      }
      break;
    }
    out[count++] = slot.event;
    ++call_origin_read_cursor_;
  }
  return count;
}

void NativeTrace::ObserveOriginObject(
    void* target, std::uint64_t qpc, std::uint64_t return_address,
    std::uint32_t register_id, const void* object) noexcept {
  if (!origin_objects_ || target == nullptr || object == nullptr) return;
  OriginObjectSample event;
  event.qpc = qpc;
  event.target = reinterpret_cast<std::uint64_t>(target);
  event.return_address = return_address;
  event.register_id = register_id;
  __try {
    std::memcpy(event.bytes, object, kOriginObjectBytes);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    origin_objects_dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  const std::uint64_t index =
      origin_object_next_.fetch_add(1, std::memory_order_relaxed);
  OriginObjectSlot& slot = origin_objects_[index & (kOriginObjectCapacity - 1)];
  const std::uint64_t sequence = (index << 1) + 1;
  slot.sequence.store(sequence, std::memory_order_release);
  slot.event = event;
  slot.sequence.store(sequence + 1, std::memory_order_release);
  origin_objects_observed_.fetch_add(1, std::memory_order_relaxed);
}

std::size_t NativeTrace::DrainOriginObjects(
    OriginObjectSample* out, std::size_t capacity) noexcept {
  if (out == nullptr || !origin_objects_ || capacity == 0) return 0;
  std::size_t count = 0;
  const std::uint64_t published =
      origin_object_next_.load(std::memory_order_acquire);
  while (count < capacity && origin_object_read_cursor_ < published) {
    const std::uint64_t index = origin_object_read_cursor_;
    OriginObjectSlot& slot =
        origin_objects_[index & (kOriginObjectCapacity - 1)];
    const std::uint64_t expected = (index << 1) + 2;
    if (slot.sequence.load(std::memory_order_acquire) != expected) {
      const std::uint64_t available = published > kOriginObjectCapacity
          ? published - kOriginObjectCapacity + 1 : 0;
      if (available > origin_object_read_cursor_) {
        origin_objects_dropped_.fetch_add(
            available - origin_object_read_cursor_,
            std::memory_order_relaxed);
        origin_object_read_cursor_ = available;
        continue;
      }
      break;
    }
    out[count++] = slot.event;
    ++origin_object_read_cursor_;
  }
  return count;
}

void NativeTrace::ObserveWideVehicleBody(void* target, std::uint64_t qpc,
                                         const void* body) noexcept {
  if (!wide_vehicle_bodies_ || target == nullptr || body == nullptr) return;
  WideVehicleBodySample event;
  event.qpc = qpc;
  event.target = reinterpret_cast<std::uint64_t>(target);
  __try {
    std::memcpy(event.bytes, body, kWideVehicleBodyBytes);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    wide_vehicle_bodies_dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  const std::uint64_t index =
      wide_vehicle_body_next_.fetch_add(1, std::memory_order_relaxed);
  WideVehicleBodySlot& slot =
      wide_vehicle_bodies_[index & (kWideVehicleBodyCapacity - 1)];
  const std::uint64_t sequence = (index << 1) + 1;
  slot.sequence.store(sequence, std::memory_order_release);
  slot.event = event;
  slot.sequence.store(sequence + 1, std::memory_order_release);
  wide_vehicle_bodies_observed_.fetch_add(1, std::memory_order_relaxed);
}

std::size_t NativeTrace::DrainWideVehicleBodies(
    WideVehicleBodySample* out, std::size_t capacity) noexcept {
  if (out == nullptr || !wide_vehicle_bodies_ || capacity == 0) return 0;
  std::size_t count = 0;
  const std::uint64_t published =
      wide_vehicle_body_next_.load(std::memory_order_acquire);
  while (count < capacity && wide_vehicle_body_read_cursor_ < published) {
    const std::uint64_t index = wide_vehicle_body_read_cursor_;
    WideVehicleBodySlot& slot =
        wide_vehicle_bodies_[index & (kWideVehicleBodyCapacity - 1)];
    const std::uint64_t expected = (index << 1) + 2;
    if (slot.sequence.load(std::memory_order_acquire) != expected) {
      const std::uint64_t available = published > kWideVehicleBodyCapacity
          ? published - kWideVehicleBodyCapacity + 1 : 0;
      if (available > wide_vehicle_body_read_cursor_) {
        wide_vehicle_bodies_dropped_.fetch_add(
            available - wide_vehicle_body_read_cursor_,
            std::memory_order_relaxed);
        wide_vehicle_body_read_cursor_ = available;
        continue;
      }
      break;
    }
    out[count++] = slot.event;
    ++wide_vehicle_body_read_cursor_;
  }
  return count;
}

void NativeTrace::ObserveCoordinateJump(std::uint64_t qpc,
                                        std::uint64_t entity,
                                        const void* call_context) noexcept {
  if (entity == 0 || call_context == nullptr) {
    return;
  }
  unsigned spins = 0;
  while (coordinate_lock_.test_and_set(std::memory_order_acquire)) {
    if (++spins >= 4096) return;
    _mm_pause();
  }
  const auto* frame = static_cast<const Gta6NativeCallCtx*>(call_context);
  const std::uint32_t xy = static_cast<std::uint32_t>(frame->result[0]);
  const std::uint32_t x_bits = xy;
  const std::uint32_t y_bits = static_cast<std::uint32_t>(frame->result[0] >> 32);
  const std::uint32_t z_bits = static_cast<std::uint32_t>(frame->result[1]);
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  std::memcpy(&x, &x_bits, sizeof(x));
  std::memcpy(&y, &y_bits, sizeof(y));
  std::memcpy(&z, &z_bits, sizeof(z));

  const std::size_t index = static_cast<std::size_t>(
      (entity ^ (entity >> 17) ^ (entity >> 41)) & 511u);
  CoordinateTrack& track = coordinate_tracks_[index];
  if (track.entity == entity && qpc > track.qpc) {
    const std::uint64_t elapsed = qpc - track.qpc;
    // Fixed diagnostic criteria: more than 5 m in at most 0.2 s at more than
    // 120 m/s. These are anomaly detector thresholds, not game tunables.
    constexpr std::uint64_t kMaxElapsed = 760000000ull;
    constexpr double kTscHz = 3792000000.0;
    if (elapsed >= 1000000ull && elapsed <= kMaxElapsed) {
      const double metres = std::sqrt(
          static_cast<double>(x - track.x) * (x - track.x) +
          static_cast<double>(y - track.y) * (y - track.y) +
          static_cast<double>(z - track.z) * (z - track.z));
      if (metres > 5.0 && metres * kTscHz / static_cast<double>(elapsed) > 120.0) {
        BurstTrigger trigger;
        trigger.qpc = qpc;
        trigger.entity = entity;
        trigger.handler_rva = static_cast<std::uint32_t>(kGetEntityCoords);
        trigger.elapsed_ticks = static_cast<std::uint32_t>(elapsed);
        trigger.metres = static_cast<float>(metres);
        trigger.kind = static_cast<std::uint16_t>(BurstTriggerKind::kCoordinateJump);
        PublishTrigger(trigger);
      }
    }
  }
  track.entity = entity;
  track.qpc = qpc;
  track.x = x;
  track.y = y;
  track.z = z;
  coordinate_lock_.clear(std::memory_order_release);
}

std::size_t NativeTrace::DrainCalls(BurstCall* out,
                                    std::size_t capacity) noexcept {
  if (out == nullptr || capacity == 0 || !burst_calls_) {
    return 0;
  }
  std::size_t count = 0;
  const std::uint64_t published = burst_call_next_.load(std::memory_order_acquire);
  while (count < capacity && call_read_cursor_ < published) {
    const std::uint64_t index = call_read_cursor_;
    BurstCallSlot& slot = burst_calls_[index & (kBurstCapacity - 1)];
    const std::uint64_t expected = (index << 1) + 2;
    if (slot.sequence.load(std::memory_order_acquire) != expected) {
      break;
    }
    out[count++] = slot.call;
    ++call_read_cursor_;
  }
  return count;
}

std::size_t NativeTrace::DrainTriggers(BurstTrigger* out,
                                       std::size_t capacity) noexcept {
  if (out == nullptr || !burst_triggers_) {
    return 0;
  }
  std::size_t count = 0;
  while (count < capacity && trigger_read_cursor_ < kBurstTriggerCapacity) {
    BurstTriggerSlot& slot = burst_triggers_[trigger_read_cursor_];
    if (slot.sequence.load(std::memory_order_acquire) !=
        trigger_read_cursor_ + 1) {
      break;
    }
    out[count++] = slot.trigger;
    ++trigger_read_cursor_;
  }
  return count;
}

bool NativeTrace::Interesting(std::uint32_t source) const noexcept {
  if (source == 0) {
    return false;
  }
  for (const auto& hash : interesting_) {
    const std::uint32_t known = hash.load(std::memory_order_relaxed);
    if (known == source) {
      return true;
    }
    if (known == 0) {
      return false;
    }
  }
  return false;
}

void NativeTrace::ObservePlayer(NativeKind kind, std::uint32_t source,
                                std::uint64_t qpc,
                                const void* call_context) noexcept {
  const auto* frame = static_cast<const Gta6NativeCallCtx*>(call_context);
  if (kind == NativeKind::kGetPlayerPedId) {
    if (source != 0) player_.OnPlayerNamed(frame->result[1]);
    return;
  }
  if (kind != NativeKind::kGetVehiclePedIsUsing &&
      kind != NativeKind::kGetEntityCoords &&
      kind != NativeKind::kGetEntityVelocity) {
    return;
  }
  if (frame->arg_count < 2) return;
  const std::uint64_t entity = frame->args[1];
  // Until the game has said who the player is, only race scripts qualify: they
  // mostly ask about the player. Any script may answer for a known player.
  if (!Interesting(source) && !player_.IsNamedPlayer(entity)) return;
  if (kind == NativeKind::kGetVehiclePedIsUsing) {
    player_.OnVehicleInUse(entity, frame->result[1]);
    return;
  }
  float xy[2] = {};
  std::memcpy(xy, &frame->result[0], sizeof(xy));
  if (kind == NativeKind::kGetEntityCoords) {
    player_.OnPosition(entity, xy[0], xy[1], qpc);
  } else {
    player_.OnVelocity(entity, xy[0], xy[1], qpc);
  }
}

void NativeTrace::Observe(void* call_context, void* handler) noexcept {
  if (base_ == 0 || call_context == nullptr || handler == nullptr) {
    return;
  }
  const std::uint64_t rva = reinterpret_cast<std::uint64_t>(handler) - base_;
  const std::uint32_t source = tls_source_script;
  if (source != 0) {
    ObserveHistogram(source, static_cast<std::uint32_t>(rva), call_context);
  }
  NativeKind kind{};
  switch (rva) {
    case kRubberClear: kind = NativeKind::kRubberClear; break;
    case kRubberSet: kind = NativeKind::kRubberSet; break;
    case kRubberParams: kind = NativeKind::kRubberParams; break;
    case kGlobalRaceMode: kind = NativeKind::kGlobalRaceMode; break;
    case kDriverAbility: kind = NativeKind::kDriverAbility; break;
    case kDriverAggressiveness: kind = NativeKind::kDriverAggressiveness; break;
    case kDriverRacingModifier: kind = NativeKind::kDriverRacingModifier; break;
    case kCollisionAvoidanceRadius: kind = NativeKind::kCollisionAvoidanceRadius; break;
    case kDriveToCoord: kind = NativeKind::kDriveToCoord; break;
    case kTaskDriveToCoord2: kind = NativeKind::kTaskDriveToCoord2; break;
    case kTaskDriveToDestination: kind = NativeKind::kTaskDriveToDestination; break;
    case kTaskDriveToDestination2: kind = NativeKind::kTaskDriveToDestination2; break;
    case kTaskDriveToPoint2: kind = NativeKind::kTaskDriveToPoint2; break;
    case kTaskDriveStraightToPoint: kind = NativeKind::kTaskDriveStraightToPoint; break;
    case kDrivingStyle: kind = NativeKind::kDrivingStyle; break;
    case kDriveTaskCruiseSpeed: kind = NativeKind::kDriveTaskCruiseSpeed; break;
    case kDriveTaskMaxCruiseSpeed: kind = NativeKind::kDriveTaskMaxCruiseSpeed; break;
    case kBlipAddForCoords: kind = NativeKind::kBlipAddForCoords; break;
    case kBlipAddForRadius: kind = NativeKind::kBlipAddForRadius; break;
    case kSetBlipCoords: kind = NativeKind::kSetBlipCoords; break;
    case kRaceFinished: kind = NativeKind::kRaceFinished; break;
    case kRecordRaceResult: kind = NativeKind::kRecordRaceResult; break;
    case kGetEntityCoords: kind = NativeKind::kGetEntityCoords; break;
    case kGetEntityVelocity: kind = NativeKind::kGetEntityVelocity; break;
    case kGetEntityHeading: kind = NativeKind::kGetEntityHeading; break;
    case kGetEntitySpeed: kind = NativeKind::kGetEntitySpeed; break;
    case kGetEntityUpright: kind = NativeKind::kGetEntityUpright; break;
    case kGetVehiclePedIsUsing: kind = NativeKind::kGetVehiclePedIsUsing; break;
    case kGetPlayerPedId: kind = NativeKind::kGetPlayerPedId; break;
    case kHasCollided: kind = NativeKind::kHasCollided; break;
    case kGetCollidingEntity: kind = NativeKind::kGetCollidingEntity; break;
    case kCollisionIntensity: kind = NativeKind::kCollisionIntensity; break;
    case kEngineHealth: kind = NativeKind::kEngineHealth; break;
    case kBodyHealth: kind = NativeKind::kBodyHealth; break;
    case kEstimatedMaxSpeed: kind = NativeKind::kEstimatedMaxSpeed; break;
    case kSteeringAngle: kind = NativeKind::kSteeringAngle; break;
    case kWheelTraction: kind = NativeKind::kWheelTraction; break;
    case kEntityModel: kind = NativeKind::kEntityModel; break;
    default: break;
  }

  const auto* frame = static_cast<const Gta6NativeCallCtx*>(call_context);
  if (frame->args == nullptr || frame->result == nullptr || frame->arg_count < 0) {
    return;
  }
  const std::uint64_t qpc = static_cast<std::uint64_t>(__rdtsc());
  PublishCall(qpc, static_cast<std::uint32_t>(rva), source,
              static_cast<std::uint16_t>(kind), call_context);
  if (rva == kRubberParams) {
    BurstTrigger trigger;
    trigger.qpc = qpc;
    trigger.handler_rva = static_cast<std::uint32_t>(rva);
    trigger.entity = frame->arg_count > 1 ? frame->args[1] : 0;
    trigger.kind = static_cast<std::uint16_t>(BurstTriggerKind::kRubberParams);
    PublishTrigger(trigger);
  } else if (burst_triggers_ && rva == kGetEntityCoords && source != 0 &&
             Interesting(source) && frame->arg_count > 1) {
    ObserveCoordinateJump(qpc, frame->args[1], call_context);
  }
  if (static_cast<std::uint16_t>(kind) == 0) {
    return;
  }
  ObservePlayer(kind, source, qpc, call_context);

  const bool is_signal = IsRaceSignal(kind) || kind == NativeKind::kDriverAbility ||
                         kind == NativeKind::kDriverAggressiveness ||
                         kind == NativeKind::kDriverRacingModifier ||
                         kind == NativeKind::kCollisionAvoidanceRadius ||
                         kind == NativeKind::kTaskDriveToCoord2 ||
                         kind == NativeKind::kTaskDriveToDestination ||
                         kind == NativeKind::kTaskDriveToDestination2 ||
                         kind == NativeKind::kTaskDriveToPoint2 ||
                         kind == NativeKind::kTaskDriveStraightToPoint ||
                         kind == NativeKind::kDriveTaskCruiseSpeed ||
                         kind == NativeKind::kDriveTaskMaxCruiseSpeed;
  const bool is_read = IsEntityRead(kind) || kind == NativeKind::kGetVehiclePedIsUsing;
  if (is_signal) {
    if (source != 0 && !Interesting(source)) {
      for (auto& hash : interesting_) {
        std::uint32_t expected = 0;
        if (hash.compare_exchange_strong(expected, source, std::memory_order_relaxed)) {
          break;
        }
      }
    }
  } else if (!is_read || !Interesting(source)) {
    return;
  }
  if (!records_) return;

  const std::uint64_t index = next_.fetch_add(1, std::memory_order_relaxed);
  observed_.fetch_add(1, std::memory_order_relaxed);
  if (index >= kCapacity) {
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  Record& record = records_[index];
  record.sequence.store(0, std::memory_order_release);
  record.event.qpc = qpc;
  record.event.source_script = source;
  record.event.source_thread = tls_source_thread;
  record.event.os_thread = GetCurrentThreadId();
  record.event.kind = static_cast<std::uint16_t>(kind);
  record.event.arg_count = static_cast<std::uint16_t>(
      std::min<std::int32_t>(frame->arg_count, 6));
  std::memcpy(record.event.args, frame->args,
              record.event.arg_count * sizeof(std::uint64_t));
  CopyResult(frame->result, record.event.result);
  record.sequence.store(index + 1, std::memory_order_release);
}

std::size_t NativeTrace::Drain(NativeEvent* out, std::size_t capacity) noexcept {
  if (out == nullptr || !records_) {
    return 0;
  }
  std::size_t count = 0;
  while (count < capacity && read_cursor_ < kCapacity) {
    Record& record = records_[read_cursor_];
    if (record.sequence.load(std::memory_order_acquire) != read_cursor_ + 1) {
      break;
    }
    out[count++] = record.event;
    ++read_cursor_;
  }
  return count;
}

}  // namespace race_ai::probe
