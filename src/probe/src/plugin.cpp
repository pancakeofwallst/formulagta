#include "inline_detour.hpp"
#include "ingame_menu.hpp"
#include "interpreter_tap.hpp"
#include "hook_sites.hpp"
#include "crash_log.hpp"
#include "problem_report.hpp"
#include "slipstream_switch.hpp"
#include "nitrous_trace.hpp"
#include "race_camera.hpp"

#include "race_ai/probe/build_identity.hpp"
#include "race_ai/probe/native_config_trace.hpp"
#include "race_ai/probe/native_trace.hpp"
#include "race_ai/probe/script_registry.hpp"
#include "race_ai/core/car_grip.hpp"
#include "race_ai/core/config.hpp"
#include "race_ai/core/driver_policy.hpp"
#include "race_ai/core/fun_mode.hpp"
#include "race_ai/core/gearbox.hpp"
#include "race_ai/core/gellhorn_track.hpp"
#include "race_ai/core/live_menu.hpp"
#include "race_ai/core/race_feed.hpp"
#include "race_ai/core/mixed_grid.hpp"
#include "race_ai/core/road_manners.hpp"
#include "race_ai/core/usual_pace.hpp"
#include "race_ai/core/track_guide.hpp"

#include <windows.h>
#include <psapi.h>
#include <intrin.h>

#include <array>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

using race_ai::core::FeedEvent;
using race_ai::core::FeedKind;
using race_ai::probe::InlineDetour;
using race_ai::probe::OriginalEntryState;
using race_ai::probe::InterpreterTap;
using race_ai::probe::ConfigTrace;
using race_ai::probe::ConfigTraceEvent;
using race_ai::probe::ConfigTraceKind;
using race_ai::probe::BurstCall;
using race_ai::probe::BurstTrigger;
using race_ai::probe::BurstTriggerKind;
using race_ai::probe::DriveCommandEvent;
using race_ai::probe::ScalarSetterEvent;
using race_ai::probe::VehicleFieldSample;
using race_ai::probe::VehicleEntitySample;
using race_ai::probe::CallOriginEvent;
using race_ai::probe::OriginObjectSample;
using race_ai::probe::WideVehicleBodySample;
using race_ai::probe::kPolicyAggression;
using race_ai::probe::kPolicyAnticipation;
using race_ai::probe::kPolicyCorner;
using race_ai::probe::kPolicyCornerEntered;
using race_ai::probe::kPolicyMistakeFast;
using race_ai::probe::kPolicyMistakeSlow;
using race_ai::probe::NativeEvent;
using race_ai::probe::NativeKind;
using race_ai::probe::NativeKindName;
using race_ai::probe::NativeTrace;
using race_ai::probe::PeEvidence;
using race_ai::probe::ScriptObservation;
using race_ai::probe::ScriptRegistry;
using race_ai::core::LiveMenuConfig;
using race_ai::core::LiveMenuParseStatus;
namespace hook_sites = race_ai::probe::hook_sites;

constexpr std::uint64_t kVehicleFieldSamplePeriodTicks = 379200000ull;
constexpr std::uint64_t kVehicleFieldTscHz = 3792000000ull;

// Holds one of the locks below, and lets go of it when something throws too:
// the game's threads wait for them, and would for ever.
class SpinHold final {
 public:
  explicit SpinHold(std::atomic_flag& flag) noexcept : flag_(flag) {
    while (flag_.test_and_set(std::memory_order_acquire)) _mm_pause();
  }
  ~SpinHold() { flag_.clear(std::memory_order_release); }
  SpinHold(const SpinHold&) = delete;
  SpinHold& operator=(const SpinHold&) = delete;

 private:
  std::atomic_flag& flag_;
};

class DriverSkillRuntime final {
 public:
  static constexpr std::size_t kSlots = 512;
  static constexpr std::uint64_t kFieldCapturePeriodTicks =
      kVehicleFieldSamplePeriodTicks;

  bool Configure(const race_ai::core::DriverPolicyConfig& config,
                 std::uint32_t race_seed) {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    config_ = config;
    race_seed_ = race_seed;
    if (config_.enabled && !slots_) {
      slots_.reset(new (std::nothrow) Slot[kSlots]);
    }
    const bool ok = !config_.enabled || slots_ != nullptr;
    if (slots_) {
      for (std::size_t i = 0; i < kSlots; ++i) {
        slots_[i].target = 0;
        slots_[i].last_qpc = 0;
        slots_[i].last_capture_qpc = 0;
        slots_[i].policy.reset();
      }
    }
    dropped_ = 0;
    evictions_ = 0;
    enabled_.store(ok && config_.enabled, std::memory_order_release);
    lock_.clear(std::memory_order_release);
    return ok;
  }

  // Hot reload keeps existing per-driver corner history. A changed race seed
  // still resets the slots so deterministic per-race selection stays coherent.
  bool UpdateConfig(const race_ai::core::DriverPolicyConfig& config,
                    std::uint32_t race_seed) {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    bool ok = true;
    bool fresh_slots = false;
    if (config.enabled && !slots_) {
      slots_.reset(new (std::nothrow) Slot[kSlots]);
      fresh_slots = slots_ != nullptr;
    }
    if (!config.enabled || slots_ != nullptr) {
      ok = slots_ != nullptr || !config.enabled;
    } else {
      ok = false;
    }
    if (ok && slots_) {
      if (fresh_slots || race_seed != race_seed_) {
        for (std::size_t i = 0; i < kSlots; ++i) {
          slots_[i].target = 0;
          slots_[i].last_qpc = 0;
          slots_[i].last_capture_qpc = 0;
          slots_[i].policy.reset();
        }
        evictions_ = 0;
      } else {
        for (std::size_t i = 0; i < kSlots; ++i) {
          if (slots_[i].target != 0 && slots_[i].policy) {
            slots_[i].policy->UpdateConfig(config);
          }
        }
      }
    }
    if (ok) {
      config_ = config;
      race_seed_ = race_seed;
    }
    dropped_ = 0;
    enabled_.store(ok && config_.enabled, std::memory_order_release);
    lock_.clear(std::memory_order_release);
    return ok;
  }

  bool enabled() const noexcept {
    return enabled_.load(std::memory_order_acquire);
  }
  void SwitchOff() noexcept {
    enabled_.store(false, std::memory_order_release);
  }

  race_ai::core::DriverPolicyDecision Evaluate(
      std::uint64_t target, float engine_request, std::uint64_t qpc,
      bool* capture_fields = nullptr) noexcept {
    race_ai::core::DriverPolicyDecision result;
    result.engine_request_mps = engine_request;
    result.commanded_mps = engine_request;
    if (capture_fields != nullptr) *capture_fields = false;
    if (!enabled()) return result;
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    if (!slots_) {
      ++dropped_;
      lock_.clear(std::memory_order_release);
      return result;
    }
    const std::uint64_t hash = (target ^ (target >> 33)) * 0xff51afd7ed558ccdull;
    const std::size_t home_index =
        static_cast<std::size_t>(hash) & (kSlots - 1);
    std::size_t index = home_index;
    std::size_t found_index = home_index;
    Slot* found = nullptr;
    for (std::size_t probe = 0; probe < 24; ++probe) {
      Slot& slot = slots_[index];
      if (slot.target == 0 || slot.target == target) {
        found = &slot;
        found_index = index;
        break;
      }
      index = (index + 1) & (kSlots - 1);
    }
    if (found == nullptr) {
      // A long session sees hundreds of transient traffic and race targets.
      // Keep the probe bound, but recycle the least-recently-updated slot in
      // the probe window instead of permanently excluding a live target.
      std::size_t victim_index = home_index;
      std::uint64_t oldest_qpc = UINT64_MAX;
      index = home_index;
      for (std::size_t probe = 0; probe < 24; ++probe) {
        if (slots_[index].last_qpc < oldest_qpc) {
          oldest_qpc = slots_[index].last_qpc;
          victim_index = index;
        }
        index = (index + 1) & (kSlots - 1);
      }
      found = &slots_[victim_index];
      found_index = victim_index;
      found->target = 0;
      found->last_qpc = 0;
      found->policy.reset();
      ++evictions_;
    }
    if (found->target == 0) {
      found->target = target;
      found->policy.emplace(config_, static_cast<std::uint32_t>(found_index),
                            race_seed_);
      found->last_qpc = qpc;
      found->last_capture_qpc = qpc;
      if (capture_fields != nullptr) *capture_fields = true;
      result = found->policy->Evaluate(engine_request, 0.0);
      lock_.clear(std::memory_order_release);
      return result;
    }
    const double dt = found->last_qpc != 0
        ? static_cast<double>(qpc - found->last_qpc) / 3792000000.0 : 0.0;
    if (found->last_qpc != 0 && (!(dt > 0.0) || dt > 0.5)) {
      // A reused target handle after a race gap starts a fresh policy/RNG.
      found->policy.emplace(config_, static_cast<std::uint32_t>(found_index),
                            race_seed_);
      found->last_qpc = qpc;
      found->last_capture_qpc = qpc;
      if (capture_fields != nullptr) *capture_fields = true;
      result = found->policy->Evaluate(engine_request, 0.0);
      lock_.clear(std::memory_order_release);
      return result;
    }
    if (capture_fields != nullptr &&
        (found->last_capture_qpc == 0 ||
         qpc - found->last_capture_qpc >= kFieldCapturePeriodTicks)) {
      found->last_capture_qpc = qpc;
      *capture_fields = true;
    }
    found->last_qpc = qpc;
    result = found->policy->Evaluate(engine_request, dt);
    lock_.clear(std::memory_order_release);
    return result;
  }

  std::uint64_t dropped() const noexcept { return dropped_; }
  std::uint64_t evictions() const noexcept { return evictions_; }

 private:
  struct Slot {
    std::uint64_t target = 0;
    std::uint64_t last_qpc = 0;
    std::uint64_t last_capture_qpc = 0;
    std::optional<race_ai::core::DriverPolicy> policy;
  };

  race_ai::core::DriverPolicyConfig config_{};
  std::uint32_t race_seed_ = 0;
  std::atomic<bool> enabled_{false};
  std::unique_ptr<Slot[]> slots_;
  std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
  std::uint64_t dropped_ = 0;
  std::uint64_t evictions_ = 0;
};

class VehicleEntityCaptureGate final {
 public:
  static constexpr std::size_t kSlots = 256;
  static constexpr std::size_t kProbe = 16;

  bool Due(void* vehicle, std::uint64_t qpc) noexcept {
    const std::uint64_t target = reinterpret_cast<std::uint64_t>(vehicle);
    if (target == 0) return false;
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const std::uint64_t hash = (target ^ (target >> 33)) * 0xff51afd7ed558ccdull;
    const std::size_t home = static_cast<std::size_t>(hash) & (kSlots - 1);
    Slot* found = nullptr;
    std::size_t index = home;
    for (std::size_t probe = 0; probe < kProbe; ++probe) {
      if (slots_[index].vehicle == 0 || slots_[index].vehicle == target) {
        found = &slots_[index];
        break;
      }
      index = (index + 1) & (kSlots - 1);
    }
    if (found == nullptr) {
      std::uint64_t oldest = UINT64_MAX;
      index = home;
      for (std::size_t probe = 0; probe < kProbe; ++probe) {
        if (slots_[index].last_qpc < oldest) {
          oldest = slots_[index].last_qpc;
          found = &slots_[index];
        }
        index = (index + 1) & (kSlots - 1);
      }
      found->vehicle = 0;
      found->last_qpc = 0;
    }
    if (found->vehicle == 0) {
      found->vehicle = target;
      found->last_qpc = qpc;
      lock_.clear(std::memory_order_release);
      return true;
    }
    const bool due = found->last_qpc == 0 ||
        qpc - found->last_qpc >= kVehicleFieldSamplePeriodTicks;
    if (due) found->last_qpc = qpc;
    lock_.clear(std::memory_order_release);
    return due;
  }

 private:
  struct Slot {
    std::uint64_t vehicle = 0;
    std::uint64_t last_qpc = 0;
  };

  std::array<Slot, kSlots> slots_{};
  std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
};

class OriginCaptureGate final {
 public:
  static constexpr std::size_t kSlots = 512;
  static constexpr std::size_t kProbe = 32;
  static constexpr std::size_t kReturnsPerSlot = 4;

  bool ShouldRecord(void* target_ptr, std::uint64_t return_address,
                    std::uint64_t qpc) noexcept {
    const std::uint64_t target = reinterpret_cast<std::uint64_t>(target_ptr);
    if (target == 0 || return_address == 0) return false;
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const std::uint64_t hash = (target ^ (target >> 33)) * 0xff51afd7ed558ccdull;
    const std::size_t home = static_cast<std::size_t>(hash) & (kSlots - 1);
    Slot* found = nullptr;
    std::size_t index = home;
    for (std::size_t probe = 0; probe < kProbe; ++probe) {
      if (slots_[index].target == 0 || slots_[index].target == target) {
        found = &slots_[index];
        break;
      }
      index = (index + 1) & (kSlots - 1);
    }
    if (found == nullptr) {
      std::uint64_t oldest = UINT64_MAX;
      index = home;
      for (std::size_t probe = 0; probe < kProbe; ++probe) {
        if (slots_[index].last_qpc < oldest) {
          oldest = slots_[index].last_qpc;
          found = &slots_[index];
        }
        index = (index + 1) & (kSlots - 1);
      }
      *found = Slot{};
    }
    if (found->target == 0) found->target = target;
    found->last_qpc = qpc;
    for (std::size_t i = 0; i < found->return_count; ++i) {
      if (found->returns[i] == return_address) {
        lock_.clear(std::memory_order_release);
        return false;
      }
    }
    if (found->return_count >= kReturnsPerSlot) {
      lock_.clear(std::memory_order_release);
      return false;
    }
    found->returns[found->return_count++] = return_address;
    lock_.clear(std::memory_order_release);
    return true;
  }

 private:
  struct Slot {
    std::uint64_t target = 0;
    std::uint64_t last_qpc = 0;
    std::uint64_t returns[kReturnsPerSlot] = {};
    std::uint8_t return_count = 0;
  };

  std::array<Slot, kSlots> slots_{};
  std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
};

struct TrackGuideDecision {
  bool active = false;
  bool entered_corner = false;
  bool in_corner = false;
  race_ai::core::DrivingMistake mistake =
      race_ai::core::DrivingMistake::kNone;
  double s = 0.0;
  double lateral_error_m = 0.0;
  double path_distance_m = 0.0;
  double measured_speed_mps = 0.0;
  double target_speed_mps = 0.0;
  double profile_speed_mps = 0.0;
  double lane_offset_m = 0.0;
  double observed_center_offset_m = 0.0;
  double traffic_speed_cap_mps = 120.0;
  double pace_boost_fraction = 0.5;
  double pace_boost_max_mps = 4.0;
  double pace_trim_mps = 0.0;
  bool pace_trim_active = false;
  bool native_lateral_used = false;
  bool traffic_following = false;
  bool traffic_overtaking = false;
  bool avoiding_object = false;
  bool object_blocked = false;
  double object_front_m = 0.0;
  double object_lane_m = 0.0;
  double object_along_mps = 0.0;
  double object_shift_m = 0.0;
  bool full_speed_control = false;
  // The human player's car was within 50 m and counted as traffic.
  bool player_near = false;
  // Fun mode: how far ahead of the player he is, and the lap time he gives away.
  double fun_gap_sec = 0.0;
  double fun_loss = 0.0;
  std::uint8_t variant = 0;
  race_ai::core::PlannedPathPoint point_a;
  race_ai::core::PlannedPathPoint point_b;
  race_ai::core::PlannedPathPoint steer_point;
  double lane_error_m = 0.0;
  double planned_decel_mps2 = 0.0;
  double needed_decel_mps2 = 0.0;
  double traffic_decel_mps2 = 0.0;
  double crest_calm = 0.0;
  double inside_shift_m = 0.0;
  double crest_steer_spare = 0.0;
  double road_curvature = 0.0;
  // Calmer steering on a fast straight, and its settings (TrackGuideConfig).
  double straight_calm = 0.0;
  double straight_calm_kept = 0.35;
  double straight_calm_damping = 1.0;
  // Share of the dry cornering grip left, and the most throttle to take away at
  // the tyres' limit on this road.
  double wet_grip = 1.0;
  double wet_throttle_cut = 0.0;
  double wet_lane_cut = 1.0;
  double wet_wide_lift = 0.0;
  double throttle_gain = race_ai::core::kOriginalThrottleGain;
  // The game's id for the car model, zero if unknown, and its learned grip.
  std::uint32_t model = 0;
  double car_grip = 1.0;
  // How hard this car can brake against an ordinary one.
  double brake_scale = 1.0;
  // Mixed grid: the game keeps this car. It is watched, never touched.
  bool game_driven = false;
  // The game's for good, and not kept as a yardstick: a motorcycle.
  bool left_to_game = false;
  bool two_wheels = false;
  // How fast the game may ask that rider to go, with driveBikes.
  race_ai::core::BikePlan bike;
  // On the course's trial line.
  bool trial_line = false;
  // The practice plan he is on, or -1.
  int plan = -1;
  // Slide angles between which the stability cut comes in, or 0.
  double slide_from_deg = 0.0;
  double slide_full_deg = 12.0;
  // How far that waiting applies now, 0 to 1.
  double slide_share = 1.0;
  // Steering limit near the front tyres' grip peak and the lift for a car that
  // runs wide at it (TrackGuideConfig).
  double grip_steer_spare = 0.0;
  double grip_steer_from_mps = 12.0;
  double grip_steer_full_mps = 18.0;
  double wide_lift = 0.0;
  // When braking early for the plan ahead comes in, and the most pedal
  // (TrackGuideConfig).
  double brake_late_from_mps2 = 8.0;
  double brake_late_full_mps2 = 10.0;
  double brake_pedal_most = 1.0;
  double brake_pedal_turning = 0.3;
  // Have the game ask its own driver for our pedals (TrackGuideConfig).
  bool align_game_driver = false;
  std::uint64_t qpc = 0;
};

struct TrackGuideSnapshot {
  std::uint64_t target = 0;
  std::uint64_t qpc = 0;
  double s = 0.0;
  double lateral_error_m = 0.0;
  double path_distance_m = 0.0;
  double measured_speed_mps = 0.0;
  double target_speed_mps = 0.0;
  double profile_speed_mps = 0.0;
  double lane_offset_m = 0.0;
  double traffic_speed_cap_mps = 120.0;
  double pace_trim_mps = 0.0;
  double point_a_x = 0.0;
  double point_a_y = 0.0;
  double point_b_x = 0.0;
  double point_b_y = 0.0;
  double object_front_m = 0.0;
  double object_lane_m = 0.0;
  double object_along_mps = 0.0;
  double object_shift_m = 0.0;
  double fun_gap_sec = 0.0;
  double fun_loss = 0.0;
  std::uint8_t flags = 0;
  std::uint8_t mistake = 0;
  std::uint8_t variant = 0;
};

struct TrackGuideVariantConfig {
  std::string name;
  race_ai::core::TrackGuideConfig config;
};

// Per-controller Mode B state. The immutable PlannedPath is shared; every
// controller owns its own progress hysteresis, measured speed, and RNG stream.
// Traffic observations may adjust its own lane and speed margin, but never
// become a steering target coordinate.
class TrackGuideRuntime final {
 public:
  static constexpr std::size_t kSlots = 512;
  static constexpr double kMaximumTickTravelM = 12.0;
  // How long after the formation the game may still have the player's car, and
  // how long a car has to stay on the player's to be it at any other time.
  static constexpr double kHandOverSec = 3.0;
  static constexpr double kOnPlayerSec = 1.0;
  // Fun mode leaves the field alone for this long after the formation: it is
  // still in one place, and everybody is fighting for the first corner.
  static constexpr double kFunFromSec = 10.0;
  // Another car's slowing is read from its already smoothed speed.
  static constexpr double kSlowingFilterSec = 0.3;

  bool Configure(const race_ai::core::PlannedPath* path,
                 const race_ai::core::DriverPolicyConfig& policy,
                 std::uint32_t race_seed,
                 const std::vector<TrackGuideVariantConfig>& variants) {
    const SpinHold hold(lock_);
    SetPathLocked(path);
    policy_ = policy;
    variants_ = NormalizeVariants(variants);
    tuning_ = variants_.front().config;
    guide_config_ = GuideConfig(policy, tuning_);
    race_seed_ = race_seed;
    if (policy_.enabled && path_ != nullptr && !slots_) {
      slots_.reset(new (std::nothrow) Slot[kSlots]);
    }
    const bool ok =
        !policy_.enabled || (path_ != nullptr && slots_ != nullptr);
    if (slots_) {
      for (std::size_t index = 0; index < kSlots; ++index) {
        slots_[index] = Slot{};
      }
    }
    dropped_ = 0;
    evictions_ = 0;
    guided_evaluations_ = 0;
    corners_ = 0;
    mistakes_ = 0;
    enabled_.store(ok && policy_.enabled && path_ != nullptr,
                   std::memory_order_release);
    return ok;
  }

  // Moves every driver to another course, or leaves them all to the game. The
  // path must stay valid for as long as the game runs.
  // Returns the course's catalog reference grip, or zero when unknown.
  double SetCourse(const race_ai::core::PlannedPath* path, bool allowed,
                   const std::vector<std::uint32_t>& models = {},
                   bool new_race = false, double formation_sec = 0.0,
                   const race_ai::core::PlannedPath* trial = nullptr,
                   const std::vector<const race_ai::core::PlannedPath*>& plans =
                       {}) {
    const SpinHold hold(lock_);
    if (new_race) {
      const double now_sec = static_cast<double>(GetTickCount64()) * 0.001;
      mixed_grid_.NewRace(now_sec);
      trial_grid_.NewRace(now_sec);
      fun_mode_.NewRace();
      first_plan_ = static_cast<std::size_t>(now_sec);
    }
    if (path != nullptr) {
      trial_path_ = trial;
      plans_ = plans;
    }
    formation_sec_ = formation_sec;
    if (!new_race && slots_) {
      // As ModeAControllerRuntime: the time left in formation counts from now.
      for (std::size_t index = 0; index < kSlots; ++index) {
        slots_[index].formation_elapsed_sec = 0.0;
      }
    }
    double reference = 0.0;
    if (path != nullptr) {
      reference =
          grip_book_.SetCourseReference(path->centerline().id, models);
    }
    if (path != nullptr && path != path_) {
      SetPathLocked(path);
      if (slots_) {
        for (std::size_t index = 0; index < kSlots; ++index) {
          slots_[index] = Slot{};
        }
      }
    }
    allowed_ = allowed;
    return reference;
  }

  bool UpdateConfig(const race_ai::core::DriverPolicyConfig& policy,
                    std::uint32_t race_seed,
                    const std::vector<TrackGuideVariantConfig>& variants) {
    const SpinHold hold(lock_);
    bool ok = true;
    bool fresh_slots = false;
    if (policy.enabled && path_ != nullptr && !slots_) {
      slots_.reset(new (std::nothrow) Slot[kSlots]);
      fresh_slots = slots_ != nullptr;
    }
    if (policy.enabled && path_ == nullptr) ok = false;
    if (policy.enabled && slots_ == nullptr) ok = false;
    std::vector<TrackGuideVariantConfig> next_variants =
        NormalizeVariants(variants);
    const race_ai::core::TrackGuideConfig next_config =
        GuideConfig(policy, next_variants.front().config);
    if (ok && slots_) {
      if (fresh_slots || race_seed != race_seed_) {
        for (std::size_t index = 0; index < kSlots; ++index) {
          slots_[index] = Slot{};
        }
        evictions_ = 0;
        guided_evaluations_ = 0;
        corners_ = 0;
        mistakes_ = 0;
      } else {
        for (std::size_t index = 0; index < kSlots; ++index) {
          if (slots_[index].target != 0 && slots_[index].guide) {
            slots_[index].variant = static_cast<std::uint8_t>(
                slots_[index].variant % next_variants.size());
            const std::size_t variant =
                slots_[index].variant % next_variants.size();
            slots_[index].guide->UpdateConfig(
                GuideConfig(policy, next_variants[variant].config));
          }
        }
      }
    }
    if (ok) {
      policy_ = policy;
      // Moved, because a copy that fails can leave none, and there must be one.
      variants_ = std::move(next_variants);
      tuning_ = variants_.front().config;
      guide_config_ = next_config;
      race_seed_ = race_seed;
    }
    dropped_ = 0;
    enabled_.store(ok && policy_.enabled && path_ != nullptr,
                   std::memory_order_release);
    return ok;
  }

  [[nodiscard]] bool enabled() const noexcept {
    return enabled_.load(std::memory_order_acquire);
  }

  void SwitchOff() noexcept {
    enabled_.store(false, std::memory_order_release);
  }

  // Our drivers race on the present course. Otherwise all of it is the game's.
  [[nodiscard]] bool racing_here() const noexcept {
    return enabled() && allowed_.load(std::memory_order_relaxed);
  }

  bool Evaluate(void* target_ptr, std::uint64_t canonical_vehicle,
                double x, double y,
                bool has_native_targets, double native_a_x,
                double native_a_y, double native_b_x, double native_b_y,
                std::uint64_t qpc, double tsc_hz,
                const race_ai::core::PlayerVehicleState* player,
                std::uint32_t model, TrackGuideDecision* decision,
                bool two_wheels = false, double heading_x = 0.0,
                double heading_y = 0.0,
                race_ai::core::PhysicsLevel physics =
                    race_ai::core::PhysicsLevel::kUnknown) noexcept {
    if (decision != nullptr) *decision = TrackGuideDecision{};
    bool game_driven = false;
    if (!enabled() || target_ptr == nullptr || decision == nullptr ||
        !(tsc_hz > 1.0e6) || !std::isfinite(x) || !std::isfinite(y)) {
      return false;
    }
    const std::uint64_t target = reinterpret_cast<std::uint64_t>(target_ptr);
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    if (!slots_) {
      ++dropped_;
      lock_.clear(std::memory_order_release);
      return false;
    }
    if (!allowed_ || path_ == nullptr || x < minimum_x_ || x > maximum_x_ ||
        y < minimum_y_ || y > maximum_y_) {
      lock_.clear(std::memory_order_release);
      return false;
    }
    const std::uint64_t hash =
        (target ^ (target >> 33)) * 0xff51afd7ed558ccdull;
    const std::size_t home_index =
        static_cast<std::size_t>(hash) & (kSlots - 1);
    std::size_t index = home_index;
    Slot* found = nullptr;
    std::size_t found_index = home_index;
    for (std::size_t probe = 0; probe < 24; ++probe) {
      Slot& slot = slots_[index];
      if (slot.target == 0 || slot.target == target) {
        found = &slot;
        found_index = index;
        break;
      }
      index = (index + 1) & (kSlots - 1);
    }
    if (found == nullptr) {
      std::size_t victim_index = home_index;
      std::uint64_t oldest_qpc = UINT64_MAX;
      index = home_index;
      for (std::size_t probe = 0; probe < 24; ++probe) {
        if (slots_[index].last_qpc < oldest_qpc) {
          oldest_qpc = slots_[index].last_qpc;
          victim_index = index;
        }
        index = (index + 1) & (kSlots - 1);
      }
      found = &slots_[victim_index];
      found_index = victim_index;
      *found = Slot{};
      ++evictions_;
    }

    if (found->target == 0) {
      found->target = target;
      found->variant = static_cast<std::uint8_t>(
          found_index % std::max<std::size_t>(1, variants_.size()));
      const race_ai::core::TrackGuideConfig slot_config = GuideConfig(
          policy_, variants_[found->variant % variants_.size()].config);
      found->guide.emplace(path_, slot_config,
                           static_cast<std::uint32_t>(found_index), race_seed_);
      found->line = path_;
      found->canonical = canonical_vehicle;
      found->last_qpc = qpc;
      found->last_x = x;
      found->last_y = y;
      found->speed_mps = 0.0;
      found->speed_valid = false;
    } else if (qpc > found->last_qpc) {
      const double dt =
          static_cast<double>(qpc - found->last_qpc) / tsc_hz;
      const double moved = std::hypot(x - found->last_x, y - found->last_y);
      const bool new_vehicle = canonical_vehicle != 0 &&
                               found->canonical != 0 &&
                               found->canonical != canonical_vehicle;
      if (canonical_vehicle != 0) found->canonical = canonical_vehicle;
      if (new_vehicle) found->two_wheels = false;
      if (new_vehicle ||
          (dt > 0.5 && !race_ai::core::IsContinuousAfterGap(
                           moved, found->speed_mps))) {
        if (new_vehicle ||
            race_ai::core::IsRaceRestart(
                moved, found->speed_mps, found->last_decision.s,
                race_ai::core::WrapLengthM(*path_),
                path_->centerline().closed)) {
          found->formation_elapsed_sec = 0.0;
          found->on_player = false;
        }
        found->guide->Reset();
        found->speed_mps = 0.0;
        found->speed_valid = false;
        found->lateral_mps = 0.0;
      } else if (dt > 0.5) {
        // A pause or hitch, not a new race. Wall-clock time passed but the car
        // did not travel for it, so keep its progress, lane and last speed
        // instead of measuring one across the gap.
      } else {
        const double raw_speed = moved / dt;
        if (std::isfinite(raw_speed) && raw_speed >= 0.0 &&
            raw_speed <= 100.0) {
          if (!found->speed_valid) {
            found->speed_mps = raw_speed;
            found->speed_valid = true;
            found->slowing_mps2 = 0.0;
          } else {
            const double alpha = 1.0 - std::exp(-dt / 0.12);
            const double change = alpha * (raw_speed - found->speed_mps);
            found->speed_mps += change;
            found->slowing_mps2 += (1.0 - std::exp(-dt / kSlowingFilterSec)) *
                                   (-change / dt - found->slowing_mps2);
          }
        } else if (!(moved <= kMaximumTickTravelM)) {
          // The game moved the car: a respawn, which starts from rest.
          found->speed_mps = 0.0;
          found->speed_valid = false;
          found->slowing_mps2 = 0.0;
        }
        // Otherwise two updates of one frame's travel arrived almost together
        // after a hitch. Keep the last speed: reporting zero would make this
        // car look parked to everyone behind it.
      }
      found->last_qpc = qpc;
      found->last_x = x;
      found->last_y = y;
    }

    const double dt = found->guide->initialized()
                          ? static_cast<double>(qpc - found->last_guide_qpc) /
                                tsc_hz
                          : 0.0;
    race_ai::core::TrackGuideInput input;
    input.x = x;
    input.y = y;
    input.physics = physics;
    if (std::isfinite(heading_x) && std::isfinite(heading_y)) {
      input.heading_x = heading_x;
      input.heading_y = heading_y;
    }
    input.speed_mps = found->speed_valid ? found->speed_mps : 0.0;
    input.dt_sec = dt > 0.0 && dt <= 0.5 ? dt : 0.0;
    found->formation_elapsed_sec += input.dt_sec;
    input.in_formation = found->formation_elapsed_sec < formation_sec_;
    // At a rolling start the game drives the player's car as well, through the
    // same code as an opponent's. That car is the game's, takes no seat on
    // either side and must not avoid itself.
    const bool starting =
        found->formation_elapsed_sec < formation_sec_ + kHandOverSec;
    if (player != nullptr) {
      found->on_player = race_ai::core::IsPlayersCar(*player, x, y);
    } else if (!starting) {
      found->on_player = false;  // Within a start, a gap in the readings.
    }
    found->on_player_sec =
        found->on_player ? found->on_player_sec + input.dt_sec : 0.0;
    // Later on, a car can touch the player's from behind for a moment.
    const bool players_car =
        found->on_player && (starting || found->on_player_sec > kOnPlayerSec);
    const bool mixed = !variants_.empty() && variants_.front().config.mixed_grid;
    const double now_sec = static_cast<double>(GetTickCount64()) * 0.001;
    if (two_wheels) found->two_wheels = true;
    const bool left_to_game = found->two_wheels && !players_car;
    const bool plans_bike =
        left_to_game &&
        variants_[found->variant % variants_.size()].config.drive_bikes;
    if (left_to_game) {
      game_driven = true;
    } else if (players_car) {
      game_driven = true;
      players_vehicle_ = canonical_vehicle;
      if (mixed && starting) mixed_grid_.Release(canonical_vehicle, now_sec);
    } else if (mixed) {
      game_driven = mixed_grid_.GameDrives(canonical_vehicle, model, now_sec);
    }
    // Half of our drivers try the course's other line, when it has one.
    const race_ai::core::PlannedPath* line = path_;
    if (trial_path_ != nullptr) {
      if (game_driven) {
        trial_grid_.Release(canonical_vehicle, now_sec);
      } else if (trial_grid_.GameDrives(canonical_vehicle, model, now_sec)) {
        line = trial_path_;
      }
    }
    // Practising: another plan every lap, and never the same one as the car
    // that started next to him.
    int plan = -1;
    if (!plans_.empty() && !game_driven) {
      if (found->seat < 0) found->seat = next_seat_++;
      plan = static_cast<int>((first_plan_ +
                               static_cast<std::size_t>(found->seat) * 5 +
                               found->laps) %
                              plans_.size());
      line = plans_[static_cast<std::size_t>(plan)];
    }
    if (found->line != line && plan >= 0 && found->guide->UsePlan(line)) {
      found->line = line;
    }
    if (found->line != line) {
      // Only while the field is dealt, in the first moments of a race.
      found->guide.emplace(
          line,
          GuideConfig(policy_,
                      variants_[found->variant % variants_.size()].config),
          static_cast<std::uint32_t>(found_index), race_seed_);
      found->line = line;
      input.dt_sec = 0.0;
    }
    input.aggression = policy_.aggression;
    input.has_native_targets = has_native_targets;
    input.native_a_x = native_a_x;
    input.native_a_y = native_a_y;
    input.native_b_x = native_b_x;
    input.native_b_y = native_b_y;
    const double catalog_weight =
        variants_[found->variant % variants_.size()].config.catalog_grip_weight;
    if (variants_[found->variant % variants_.size()].config.learn_car_grip) {
      grip_book_.SetClimbLimit(
          variants_[found->variant % variants_.size()].config.car_grip_climb);
      grip_book_.SetFloor(
          variants_[found->variant % variants_.size()].config.car_grip_floor);
      input.car_grip =
          grip_book_.Grip(model, path_->centerline().id, catalog_weight);
    }
    input.road_wetness = road_wetness_.load(std::memory_order_relaxed);
    const double dry_grip = input.car_grip;
    if (variants_[found->variant % variants_.size()].config.learn_car_grip &&
        variants_[found->variant % variants_.size()].config.learn_wet_grip &&
        input.road_wetness > 0.0) {
      input.car_grip +=
          std::clamp(input.road_wetness, 0.0, 1.0) *
          (grip_book_.WetGrip(model, path_->centerline().id, dry_grip) -
           dry_grip);
    }
    input.steering_lookahead_m =
        race_ai::core::SteeringLookaheadM(input.speed_mps);
    std::array<race_ai::core::TrafficObservation, 32> traffic{};
    std::size_t traffic_count = 0;
    const std::uint64_t recent_ticks = static_cast<std::uint64_t>(
        std::max(0.25, 0.6) * tsc_hz);
    if (slots_) {
      for (std::size_t other_index = 0; other_index < kSlots;
           ++other_index) {
        const Slot& other = slots_[other_index];
        if (&other == found || other.target == 0 || !other.guide ||
            !other.last_active || other.last_qpc == 0 ||
            qpc < other.last_qpc ||
            qpc - other.last_qpc > recent_ticks ||
            traffic_count >= traffic.size()) {
          continue;
        }
        traffic[traffic_count++] = race_ai::core::TrafficObservation{
            other.last_decision.s, other.last_decision.observed_center_offset_m,
            other.speed_valid ? other.speed_mps
                              : other.last_decision.measured_speed_mps,
            // Our plan says nothing about when the game's driver brakes, so
            // its car has no brake lights here, like the player's.
            other.last_decision.game_driven
                ? 0.0
                : BrakeLights(other.last_decision),
            other.lateral_mps, other.slowing_mps2,
            !other.last_decision.game_driven};
      }
    }
    bool player_near = false;
    if (player != nullptr && traffic_count < traffic.size() &&
        variants_[found->variant % variants_.size()].config.see_player &&
        !players_car &&
        ObservePlayerLocked(*player, qpc, tsc_hz, &traffic[traffic_count])) {
      double gap = traffic[traffic_count].s - found->last_decision.s;
      const double length = race_ai::core::WrapLengthM(*path_);
      gap -= length * std::round(gap / length);
      player_near = std::abs(gap) < 50.0;
      ++traffic_count;
      fun_mode_.SeePlayer(player_s_, static_cast<double>(qpc) / tsc_hz);
    }
    double fun_loss = 0.0;
    if (!players_car && found->last_active) {
      const race_ai::core::TrackGuideConfig& tuning =
          variants_[found->variant % variants_.size()].config;
      race_ai::core::FunModeOptions options;
      options.most_loss = tuning.fun_most_loss;
      options.spacing_sec = tuning.fun_spacing_sec;
      options.yield_sec = tuning.fun_yield_sec;
      options.close_share = tuning.fun_close_share;
      options.close_sec = tuning.fun_close_sec;
      options.full_from_sec = tuning.fun_full_from_sec;
      options.release_sec = tuning.fun_release_sec;
      options.far_loss = tuning.fun_far_loss;
      options.far_from_sec = tuning.fun_far_from_sec;
      options.far_full_sec = tuning.fun_far_full_sec;
      // Only where skill is the pace and nothing else; anywhere else a driver
      // who waits would also handle his car worse.
      fun_loss = fun_mode_.See(
          canonical_vehicle != 0 ? canonical_vehicle : target,
          found->last_decision.s, static_cast<double>(qpc) / tsc_hz,
          found->formation_elapsed_sec < formation_sec_ + kFunFromSec,
          (!game_driven || plans_bike) && tuning.skill_is_pace &&
              race_ai::core::FunModeCounts(policy_),
          options);
    }
    input.skill = race_ai::core::SkillWithLoss(policy_.skill, fun_loss);
    input.holding_back = fun_loss > 0.0;
    input.traffic = traffic.data();
    input.traffic_count = traffic_count;
    std::array<race_ai::core::RoadObject, 256> objects;
    if (sight_.confirmed && !players_car &&
        variants_[found->variant % variants_.size()].config.avoid_objects) {
      input.object_count = road_users_.Objects(
          static_cast<double>(qpc) / tsc_hz, objects.data(), objects.size());
      // A racer is read ahead of its middle, these vehicles at theirs.
      for (std::size_t index = 0; index < input.object_count; ++index) {
        objects[index].s += race_ai::core::kPlayerReadingBehindM;
      }
      input.objects = objects.data();
    }
    const race_ai::core::TrackGuideOutput output = found->guide->Evaluate(input);
    found->last_guide_qpc = qpc;
    if (!output.active) {
      found->last_active = false;
      lock_.clear(std::memory_order_release);
      return false;
    }
    decision->active = true;
    decision->game_driven = game_driven;
    decision->left_to_game = left_to_game;
    decision->two_wheels = found->two_wheels;
    decision->trial_line = trial_path_ != nullptr && line == trial_path_;
    decision->plan = plan;
    {
      const double length = race_ai::core::WrapLengthM(*path_);
      if (found->last_active && found->last_decision.s > 0.75 * length &&
          output.s < 0.25 * length) {
        ++found->laps;
      }
    }
    if (input.dt_sec > 0.0 && found->last_active) {
      // How fast this car crosses the road, for the drivers behind it.
      const double raw = (output.lateral_error_m + line->SampleAt(output.s).n -
                          found->last_decision.observed_center_offset_m) /
                         input.dt_sec;
      const double alpha = 1.0 - std::exp(-input.dt_sec / 0.15);
      if (std::abs(raw) < 40.0) {
        found->lateral_mps += alpha * (raw - found->lateral_mps);
      }
    } else if (!found->last_active) {
      found->lateral_mps = 0.0;
    }
    decision->align_game_driver =
        variants_[found->variant % variants_.size()].config.align_game_driver;
    decision->grip_steer_spare =
        variants_[found->variant % variants_.size()].config.grip_steer_spare;
    decision->grip_steer_from_mps =
        variants_[found->variant % variants_.size()].config.grip_steer_from_mps;
    decision->grip_steer_full_mps =
        variants_[found->variant % variants_.size()].config.grip_steer_full_mps;
    decision->wide_lift =
        variants_[found->variant % variants_.size()].config.wide_lift;
    decision->brake_late_from_mps2 =
        output.course_brake_scale *
        variants_[found->variant % variants_.size()].config.brake_late_from_mps2;
    decision->brake_late_full_mps2 =
        output.course_brake_scale *
        variants_[found->variant % variants_.size()].config.brake_late_full_mps2;
    decision->brake_pedal_most =
        variants_[found->variant % variants_.size()].config.brake_pedal_most;
    decision->brake_pedal_turning =
        variants_[found->variant % variants_.size()].config.brake_pedal_turning;
    decision->slide_from_deg =
        variants_[found->variant % variants_.size()].config.slide_from_deg;
    decision->slide_full_deg =
        variants_[found->variant % variants_.size()].config.slide_full_deg;
    decision->slide_share =
        variants_[found->variant % variants_.size()].config.slide_clear_only
            ? output.clear_share
            : 1.0;
    decision->entered_corner = output.entered_corner;
    decision->in_corner = output.in_corner;
    decision->mistake = output.mistake;
    decision->s = output.s;
    decision->lateral_error_m = output.lateral_error_m;
    decision->path_distance_m = output.path_distance_m;
    decision->measured_speed_mps = input.speed_mps;
    decision->target_speed_mps = output.target_speed_mps;
    decision->profile_speed_mps = output.profile_speed_mps;
    decision->lane_offset_m = output.lane_offset_m;
    decision->observed_center_offset_m =
        output.lateral_error_m + line->SampleAt(output.s).n;
    if (plans_bike) {
      const race_ai::core::TrackGuideConfig& tuning =
          variants_[found->variant % variants_.size()].config;
      race_ai::core::BikeView view;
      view.s = output.s;
      view.speed_mps = input.speed_mps;
      view.offset_m = decision->observed_center_offset_m;
      view.lateral_mps = found->lateral_mps;
      view.wrap_m = race_ai::core::WrapLengthM(*path_);
      view.grip = output.wet_grip;
      decision->bike = race_ai::core::PlanBike(
          tuning.skill_is_pace ? policy_.skill : 1.0, fun_loss, view,
          input.objects, input.object_count, tuning.bike);
    }
    decision->traffic_speed_cap_mps = output.traffic_speed_cap_mps;
    decision->pace_boost_fraction = output.pace_boost_fraction;
    decision->pace_boost_max_mps = output.pace_boost_max_mps;
    decision->pace_trim_mps = output.pace_trim_mps;
    decision->pace_trim_active = output.pace_trim_active;
    decision->native_lateral_used = output.native_lateral_used;
    decision->traffic_following = output.traffic_following;
    decision->traffic_overtaking = output.traffic_overtaking;
    decision->avoiding_object = output.avoiding_object;
    decision->object_blocked = output.object_blocked;
    decision->object_front_m = output.object_front_m;
    decision->object_lane_m = output.object_lane_m;
    decision->object_along_mps = output.object_along_mps;
    decision->object_shift_m = output.object_shift_m;
    if (!game_driven) {
      sight_.avoided += output.avoiding_object ? 1u : 0u;
      sight_.blocked += output.object_blocked ? 1u : 0u;
    }
    decision->full_speed_control = output.full_speed_control;
    decision->player_near = player_near;
    decision->fun_loss = fun_loss;
    decision->fun_gap_sec = fun_mode_.GapSec(
        canonical_vehicle != 0 ? canonical_vehicle : target);
    decision->variant = found->variant;
    decision->point_a = output.point_a;
    decision->point_b = output.point_b;
    decision->steer_point = output.steer_point;
    decision->lane_error_m = output.lane_error_m;
    decision->planned_decel_mps2 = output.planned_decel_mps2;
    decision->needed_decel_mps2 = output.needed_decel_mps2;
    decision->traffic_decel_mps2 = output.traffic_decel_mps2;
    decision->crest_calm = output.crest_calm;
    decision->inside_shift_m = output.inside_shift_m;
    decision->crest_steer_spare = output.crest_steer_spare;
    decision->road_curvature = output.road_curvature;
    decision->straight_calm = output.straight_calm;
    decision->straight_calm_kept =
        variants_[found->variant % variants_.size()].config.straight_calm_kept;
    decision->straight_calm_damping =
        variants_[found->variant % variants_.size()]
            .config.straight_calm_damping;
    decision->wet_grip = output.wet_grip;
    decision->wet_throttle_cut =
        output.wet_grip < 1.0
            ? std::clamp(road_wetness_.load(std::memory_order_relaxed), 0.0,
                         1.0) *
                  variants_[found->variant % variants_.size()]
                      .config.wet_throttle_cut
            : 0.0;
    decision->wet_lane_cut =
        variants_[found->variant % variants_.size()].config.wet_lane_cut;
    decision->wet_wide_lift =
        output.wet_grip < 1.0
            ? std::clamp(road_wetness_.load(std::memory_order_relaxed), 0.0,
                         1.0) *
                  variants_[found->variant % variants_.size()]
                      .config.wet_wide_lift
            : 0.0;
    decision->model = model;
    decision->car_grip = input.car_grip;
    decision->brake_scale = grip_book_.BrakeScale(
        model,
        variants_[found->variant % variants_.size()].config.car_brake_weight);
    if (output.grip_event != race_ai::core::GripEvent::kNone && !game_driven) {
      const double grip =
          output.wet_grip < 1.0
              ? grip_book_.ObserveWet(model, path_->centerline().id,
                                      output.grip_event, dry_grip)
              : grip_book_.Observe(model, path_->centerline().id,
                                   output.grip_event, catalog_weight);
      if (output.grip_event == race_ai::core::GripEvent::kSlid &&
          grip > 0.0 && slide_count_ < slides_.size()) {
        slides_[slide_count_++] = GripSlide{model, output.s, input.speed_mps,
                                            grip};
      }
    }
    decision->throttle_gain = output.throttle_gain;
    decision->qpc = qpc;
    found->last_active = true;
    found->last_activity_qpc = qpc;
    found->last_decision = *decision;
    ++guided_evaluations_;
    if (output.entered_corner) ++corners_;
    if (output.entered_corner &&
        output.mistake != race_ai::core::DrivingMistake::kNone) {
      ++mistakes_;
    }
    lock_.clear(std::memory_order_release);
    return true;
  }

  // What came of reading the game's vehicle list. Racers are in it too, and where
  // they are is known, so they show whether the list says what it should.
  struct Sight {
    std::uint64_t looks = 0;
    std::uint64_t checked = 0;
    std::uint64_t matched = 0;
    // Drivers' decisions that went round an ordinary vehicle, or braked for one
    // there was no way past.
    std::uint64_t avoided = 0;
    std::uint64_t blocked = 0;
    std::size_t on_course = 0;
    // The last checks, 1 = all matched.
    double share = 0.0;
    bool confirmed = false;
    bool refuted = false;
  };

  // Shows the drivers every vehicle there is near the course. Racers and the
  // player's car are left out: they are seen by other means. `racing[i]` says
  // whether that vehicle was one of those.
  void SeeVehicles(const race_ai::core::VehicleReading* vehicles,
                   std::size_t count, std::uint64_t qpc, double tsc_hz,
                   const race_ai::core::PlayerVehicleState* player,
                   bool* racing) noexcept {
    // A racer the game no longer drives is an obstacle like any other.
    constexpr double kStillRacingSec = 1.5;
    constexpr double kPauseSec = 0.5;
    constexpr double kMatchM = 4.0;
    constexpr std::uint64_t kEnoughChecks = 20;
    if (vehicles == nullptr || !(tsc_hz > 1.0e6)) return;
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const double now = static_cast<double>(qpc) / tsc_hz;
    const bool paused = now - last_look_sec_ > kPauseSec;
    last_look_sec_ = now;
    ++sight_.looks;
    const std::uint64_t still =
        static_cast<std::uint64_t>(kStillRacingSec * tsc_hz);
    const std::uint64_t fresh = static_cast<std::uint64_t>(0.1 * tsc_hz);
    std::array<const Slot*, 64> racers{};
    std::size_t racer_count = 0;
    for (std::size_t index = 0; slots_ && index < kSlots; ++index) {
      const Slot& slot = slots_[index];
      if (slot.target != 0 && slot.canonical != 0 &&
          racer_count < racers.size() &&
          (paused || qpc < slot.last_qpc + still)) {
        racers[racer_count++] = &slot;
      }
    }
    for (std::size_t index = 0; index < count; ++index) {
      const race_ai::core::VehicleReading& vehicle = vehicles[index];
      const Slot* racer = nullptr;
      for (std::size_t other = 0; other < racer_count; ++other) {
        if (racers[other]->canonical == vehicle.id) racer = racers[other];
      }
      bool known = racer != nullptr;
      if (racer != nullptr && qpc < racer->last_qpc + fresh) {
        const double age =
            qpc > racer->last_qpc
                ? static_cast<double>(qpc - racer->last_qpc) / tsc_hz
                : 0.0;
        const bool match =
            std::hypot(vehicle.x - racer->last_x, vehicle.y - racer->last_y) <
            kMatchM + racer->speed_mps * (age + 0.05);
        ++sight_.checked;
        sight_.matched += match ? 1u : 0u;
        sight_.share += 0.05 * ((match ? 1.0 : 0.0) - sight_.share);
      }
      if (!known && vehicle.id == players_seen_) {
        // Until it is clearly not where the player is.
        known = player == nullptr ||
                std::hypot(vehicle.x - player->x, vehicle.y - player->y) < 8.0;
      }
      if (!known && player != nullptr &&
          std::hypot(vehicle.x - player->x, vehicle.y - player->y) < 1.5) {
        players_seen_ = vehicle.id;
        known = true;
      }
      if (racing != nullptr) racing[index] = known;
      if (known) {
        road_users_.Forget(vehicle.id);
      } else {
        road_users_.See(vehicle, now);
      }
    }
    if (!sight_.refuted && sight_.checked >= kEnoughChecks) {
      // One wrong place in a hundred can be a moment's lag, not one in five.
      if (sight_.matched * 100u >= sight_.checked * 90u) {
        sight_.confirmed = sight_.share > 0.8;
      } else {
        sight_.confirmed = false;
        sight_.refuted = true;
      }
    }
    sight_.on_course = road_users_.size();
    lock_.clear(std::memory_order_release);
  }

  Sight GetSight() noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const Sight sight = sight_;
    lock_.clear(std::memory_order_release);
    return sight;
  }

  // The vehicle that is where the player is and that no racer has, as last seen
  // on the road, or zero. It may be gone.
  std::uint64_t PlayersVehicleSeen() noexcept {
    const SpinHold hold(lock_);
    return players_seen_;
  }

  // The player's own car as last seen at a rolling start, or zero. It may be gone.
  std::uint64_t PlayersVehicle() noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const std::uint64_t vehicle = players_vehicle_;
    lock_.clear(std::memory_order_release);
    return vehicle;
  }

  struct GripSlide {
    std::uint32_t model = 0;
    double s = 0.0;
    double speed_mps = 0.0;
    double grip = 1.0;
  };

  bool LoadGrip(const std::string& text) {
    const SpinHold hold(lock_);
    // Keeps the catalog and course references; replaces only what was learned.
    race_ai::core::CarGripBook book = grip_book_;
    const bool ok = book.FromJson(text);
    if (ok) grip_book_ = std::move(book);
    return ok;
  }

  // Returns how many models the catalog knows, or -1 if the text is not one.
  int LoadCatalog(const std::string& text) {
    const SpinHold hold(lock_);
    const bool ok = grip_book_.CatalogFromJson(text);
    const int size = ok ? static_cast<int>(grip_book_.catalog_size()) : -1;
    return size;
  }

  // How wet the game says the road is, 0 to 1.
  void SetRoadWetness(double wetness) noexcept {
    road_wetness_.store(std::isfinite(wetness) ? wetness : 0.0,
                        std::memory_order_relaxed);
  }

  // The median catalog grip of these models, or zero when none is known.
  double FieldGrip(const std::vector<std::uint32_t>& models) {
    const SpinHold hold(lock_);
    const double grip = grip_book_.MedianCatalogGrip(models);
    return grip;
  }

  // Copies the learned grip if it changed since `revision`.
  bool GripChanged(std::uint64_t* revision,
                   std::vector<race_ai::core::CarGripBook::Entry>* entries) {
    const SpinHold hold(lock_);
    const bool changed = grip_book_.revision() != *revision;
    if (changed) {
      *revision = grip_book_.revision();
      *entries = grip_book_.entries();
    }
    return changed;
  }

  std::size_t DrainSlides(GripSlide* out, std::size_t capacity) noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const std::size_t count = std::min(capacity, slide_count_);
    std::copy_n(slides_.begin(), count, out);
    slide_count_ = 0;
    lock_.clear(std::memory_order_release);
    return count;
  }

  std::size_t Snapshots(TrackGuideSnapshot* out, std::size_t capacity,
                        std::uint64_t minimum_qpc) {
    if (out == nullptr || capacity == 0) return 0;
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    std::size_t count = 0;
    if (slots_) {
      for (std::size_t index = 0; index < kSlots && count < capacity;
           ++index) {
        const Slot& slot = slots_[index];
        if (slot.target == 0 || !slot.last_active || !slot.guide ||
            slot.last_activity_qpc < minimum_qpc) {
          continue;
        }
        TrackGuideSnapshot& snapshot = out[count++];
        snapshot.target = slot.target;
        snapshot.qpc = slot.last_decision.qpc;
        snapshot.s = slot.last_decision.s;
        snapshot.lateral_error_m = slot.last_decision.lateral_error_m;
        snapshot.path_distance_m = slot.last_decision.path_distance_m;
        snapshot.measured_speed_mps = slot.last_decision.measured_speed_mps;
        snapshot.target_speed_mps = slot.last_decision.target_speed_mps;
        snapshot.profile_speed_mps = slot.last_decision.profile_speed_mps;
        snapshot.lane_offset_m = slot.last_decision.lane_offset_m;
        snapshot.traffic_speed_cap_mps =
            slot.last_decision.traffic_speed_cap_mps;
        snapshot.pace_trim_mps = slot.last_decision.pace_trim_mps;
        snapshot.object_front_m = slot.last_decision.object_front_m;
        snapshot.object_lane_m = slot.last_decision.object_lane_m;
        snapshot.object_along_mps = slot.last_decision.object_along_mps;
        snapshot.object_shift_m = slot.last_decision.object_shift_m;
        snapshot.fun_gap_sec = slot.last_decision.fun_gap_sec;
        snapshot.fun_loss = slot.last_decision.fun_loss;
        snapshot.point_a_x = slot.last_decision.point_a.x;
        snapshot.point_a_y = slot.last_decision.point_a.y;
        snapshot.point_b_x = slot.last_decision.point_b.x;
        snapshot.point_b_y = slot.last_decision.point_b.y;
        snapshot.flags =
            (slot.last_decision.in_corner ? 1u : 0u) |
            (slot.last_decision.entered_corner ? 2u : 0u) |
            (slot.last_decision.native_lateral_used ? 4u : 0u) |
            (slot.last_decision.traffic_following ? 8u : 0u) |
            (slot.last_decision.traffic_overtaking ? 16u : 0u) |
            (slot.last_decision.full_speed_control ? 32u : 0u) |
            (slot.last_decision.player_near ? 64u : 0u) |
            (slot.last_decision.avoiding_object ? 128u : 0u);
        snapshot.mistake = static_cast<std::uint8_t>(slot.last_decision.mistake);
        snapshot.variant = slot.variant;
      }
    }
    lock_.clear(std::memory_order_release);
    return count;
  }

  [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }
  [[nodiscard]] std::uint64_t evictions() const noexcept { return evictions_; }
  [[nodiscard]] std::uint64_t guided_evaluations() const noexcept {
    return guided_evaluations_;
  }
  [[nodiscard]] std::uint64_t corners() const noexcept { return corners_; }
  [[nodiscard]] std::uint64_t mistakes() const noexcept { return mistakes_; }

 private:
  void SetPathLocked(const race_ai::core::PlannedPath* path) {
    // Cars this far from every part of the course are somewhere else.
    constexpr double kMarginM = 300.0;
    path_ = path;
    road_users_.SetPath(path);
    fun_mode_.SetCourse(path);
    player_on_track_ = false;
    minimum_x_ = minimum_y_ = 1.0e12;
    maximum_x_ = maximum_y_ = -1.0e12;
    if (path == nullptr) return;
    for (const auto& sample : path->centerline().samples) {
      minimum_x_ = std::min(minimum_x_, sample.x - kMarginM);
      maximum_x_ = std::max(maximum_x_, sample.x + kMarginM);
      minimum_y_ = std::min(minimum_y_, sample.y - kMarginM);
      maximum_y_ = std::max(maximum_y_, sample.y + kMarginM);
    }
  }

  // Expresses the player's car in track coordinates. Returns false when it is
  // too far from the circuit to matter.
  bool ObservePlayerLocked(const race_ai::core::PlayerVehicleState& reading,
                           std::uint64_t qpc, double tsc_hz,
                           race_ai::core::TrafficObservation* out) noexcept {
    const race_ai::core::PlayerVehicleState player =
        race_ai::core::AtDriversPoint(reading);
    const race_ai::core::Vec2 position{player.x, player.y};
    // Which way they go, if they are moving at all.
    const bool moving = std::hypot(player.velocity_x, player.velocity_y) > 3.0;
    const race_ai::core::Vec2 heading{moving ? player.velocity_x : 0.0,
                                      moving ? player.velocity_y : 0.0};
    const bool jumped =
        std::hypot(player.x - player_x_, player.y - player_y_) > 30.0;
    race_ai::core::PathProjection projection =
        player_on_track_ && !jumped
            ? path_->Project(position, player_s_, 32)
            : path_->ProjectAnywhere(position, heading);
    const double limit = guide_config_.maximum_path_distance_m;
    if (player_on_track_ && !jumped && !(projection.distance_m <= limit)) {
      projection = path_->ProjectAnywhere(position, heading);
    }
    player_x_ = player.x;
    player_y_ = player.y;
    player_on_track_ = std::isfinite(projection.s) &&
                       std::isfinite(projection.e) &&
                       projection.distance_m <= limit;
    if (!player_on_track_) return false;
    player_s_ = projection.s;
    const race_ai::core::PlannedPathSample sample =
        path_->SampleAt(projection.s);
    const auto tangent = path_->TangentAt(projection.s);
    out->s = projection.s;
    out->center_offset_m = projection.e + sample.n;
    out->speed_mps = std::max(0.0, player.velocity_x * tangent.x +
                                       player.velocity_y * tangent.y);
    out->lateral_mps =
        player.velocity_x * sample.n_x + player.velocity_y * sample.n_y;
    // Every driver asks, so this runs many times per reading.
    const double age =
        qpc > player_speed_qpc_
            ? static_cast<double>(qpc - player_speed_qpc_) / tsc_hz
            : 0.0;
    if (player_speed_qpc_ == 0 || age > 0.5) {
      player_slowing_mps2_ = 0.0;
      player_speed_mps_ = out->speed_mps;
      player_speed_qpc_ = qpc;
    } else if (age > 0.03) {
      player_slowing_mps2_ +=
          (1.0 - std::exp(-age / kSlowingFilterSec)) *
          ((player_speed_mps_ - out->speed_mps) / age - player_slowing_mps2_);
      player_speed_mps_ = out->speed_mps;
      player_speed_qpc_ = qpc;
    }
    out->slowing_mps2 = player_slowing_mps2_;
    return true;
  }

  struct Slot {
    std::uint64_t target = 0;
    std::uint64_t canonical = 0;
    std::uint64_t last_qpc = 0;
    std::uint64_t last_guide_qpc = 0;
    std::uint64_t last_activity_qpc = 0;
    double last_x = 0.0;
    double last_y = 0.0;
    double speed_mps = 0.0;
    double slowing_mps2 = 0.0;
    double lateral_mps = 0.0;
    double formation_elapsed_sec = 0.0;
    double on_player_sec = 0.0;
    bool on_player = false;
    bool two_wheels = false;
    std::uint8_t variant = 0;
    bool speed_valid = false;
    bool last_active = false;
    std::optional<race_ai::core::TrackGuide> guide;
    // The line that guide follows.
    const race_ai::core::PlannedPath* line = nullptr;
    // Times he crossed the start line since this slot is his.
    std::uint32_t laps = 0;
    // The order he was dealt his first practice plan in, or -1.
    int seat = -1;
    TrackGuideDecision last_decision;
  };

  // How hard a car is about to brake, from its own decision: what the drivers
  // behind see as brake lights. Measured slowing is far too noisy at the rate
  // positions arrive (simulated: about 13 m/s2 of noise).
  static double BrakeLights(const TrackGuideDecision& decision) noexcept {
    double braking = 0.0;
    if (decision.planned_decel_mps2 > 5.0) {
      braking = std::max(braking, decision.planned_decel_mps2);
    }
    if (decision.needed_decel_mps2 > 8.0) {
      braking = std::max(braking, decision.needed_decel_mps2);
    }
    if (decision.traffic_decel_mps2 > 5.0) {
      braking = std::max(braking, decision.traffic_decel_mps2);
    }
    return braking;
  }

  static race_ai::core::TrackGuideConfig GuideConfig(
      const race_ai::core::DriverPolicyConfig& policy,
      const race_ai::core::TrackGuideConfig& tuning) {
    race_ai::core::TrackGuideConfig config = tuning;
    config.aggression_risk = policy.aggression_risk;
    config.mistake_rate_max = policy.mistake_rate_max;
    config.mistake_severity = policy.mistake_severity;
    config.mistake_fast_share = policy.mistake_fast_share;
    config.mistake_fast_gain = policy.mistake_fast_gain;
    config.mistake_slow_loss = policy.mistake_slow_loss;
    return config;
  }

  static std::vector<TrackGuideVariantConfig> NormalizeVariants(
      const std::vector<TrackGuideVariantConfig>& variants) {
    if (!variants.empty()) return variants;
    return {TrackGuideVariantConfig{"compiled-default",
                                    race_ai::core::TrackGuideConfig{}}};
  }

  const race_ai::core::PlannedPath* path_ = nullptr;
  // Another line on the same centre line, or null.
  const race_ai::core::PlannedPath* trial_path_ = nullptr;
  // The course's practice plans and the first one dealt in this race.
  std::vector<const race_ai::core::PlannedPath*> plans_;
  std::size_t first_plan_ = 0;
  int next_seat_ = 0;
  std::uint64_t players_vehicle_ = 0;
  std::atomic<bool> allowed_{true};
  double minimum_x_ = 0.0;
  double maximum_x_ = 0.0;
  double minimum_y_ = 0.0;
  double maximum_y_ = 0.0;
  // Rolling start of the current race; 0 for a standing one.
  double formation_sec_ = 0.0;
  race_ai::core::DriverPolicyConfig policy_{};
  std::vector<TrackGuideVariantConfig> variants_;
  race_ai::core::TrackGuideConfig tuning_{};
  race_ai::core::TrackGuideConfig guide_config_{};
  std::uint32_t race_seed_ = 0;
  std::unique_ptr<Slot[]> slots_;
  race_ai::core::MixedGrid mixed_grid_;
  // The same split among our own drivers: the trial line is its game's side.
  race_ai::core::MixedGrid trial_grid_;
  race_ai::core::CarGripBook grip_book_;
  std::atomic<double> road_wetness_{0.0};
  race_ai::core::RoadUsers road_users_;
  race_ai::core::FunMode fun_mode_;
  Sight sight_;
  double last_look_sec_ = 0.0;
  // The vehicle the player was last seen in.
  std::uint64_t players_seen_ = 0;
  std::array<GripSlide, 64> slides_{};
  std::size_t slide_count_ = 0;
  std::atomic<bool> enabled_{false};
  std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
  std::uint64_t dropped_ = 0;
  std::uint64_t evictions_ = 0;
  std::uint64_t guided_evaluations_ = 0;
  double player_x_ = 0.0;
  double player_y_ = 0.0;
  double player_s_ = 0.0;
  double player_speed_mps_ = 0.0;
  double player_slowing_mps2_ = 0.0;
  std::uint64_t player_speed_qpc_ = 0;
  bool player_on_track_ = false;
  std::uint64_t corners_ = 0;
  std::uint64_t mistakes_ = 0;
};

struct ModeAControlSnapshot {
  std::uint64_t target = 0;
  std::uint64_t physics = 0;
  std::uint64_t qpc = 0;
  double s = 0.0;
  double lateral_error_m = 0.0;
  double lane_error_m = 0.0;
  double position_z_m = 0.0;
  double pitch_rad = 0.0;
  double speed_mps = 0.0;
  double target_speed_mps = 0.0;
  double command_target_speed_mps = 0.0;
  double steer = 0.0;
  double throttle = 0.0;
  double brake = 0.0;
  double native_steer = 0.0;
  double native_throttle = 0.0;
  double native_brake = 0.0;
  bool formation_active = false;
  double formation_gap_m = 60.0;
  double formation_front_speed_mps = 0.0;
  double raw_throttle_target = 0.0;
  double raw_brake_target = 0.0;
  double yaw_rate_radps = 0.0;
  double yaw_error_radps = 0.0;
  double lateral_rate_mps = 0.0;
  double slide_rad = 0.0;
  double stability_cut = 0.0;
  bool recovery_active = false;
  bool in_corner = false;
  std::uint8_t mistake = 0;
  double needed_decel_mps2 = 0.0;
  double traffic_decel_mps2 = 0.0;
  double crest_calm = 0.0;
  double inside_shift_m = 0.0;
  double straight_calm = 0.0;
  double wet_grip = 1.0;
  double car_grip = 1.0;
  std::uint32_t model = 0;
  bool game_driven = false;
  bool two_wheels = false;
  race_ai::core::BikePlan bike;
  bool trial_line = false;
  // The practice plan he is on, or -1.
  int plan = -1;
  double asked_mps = 0.0;
  std::uint64_t vehicle = 0;
  bool holding_back = false;  // He waits for the player (fun mode).
};

// What one car's pedals were at one of the game's updates.
struct PedalVisit {
  std::uint64_t vehicle = 0;
  std::uint32_t model = 0;
  bool ours = false;
  double speed_mps = 0.0;
  double throttle = 0.0;
  double brake = 0.0;
  double native_throttle = 0.0;
  // What the course says about extra speed for this model (PlannedPath), and
  // how much the car has got, in percent.
  double course_help = -1.0;
  double help_share = 1.0;  // SpeedHelpShare
  double help = 0.0;
};

// Mode A closes the loop inside the native driver boundary. The path/speed
// planner remains the same, but steering and pedals are continuous commands
// derived from the current vehicle pose. Native traction, gears, suspension,
// collisions, and engine output remain entirely in charge of what the car can
// physically do.
class ModeAControllerRuntime final {
 public:
  static constexpr std::size_t kSlots = 96;

  void Configure(const race_ai::core::PlannedPath* path, bool requested,
                 const race_ai::core::DriverPolicyConfig& policy,
                 std::uint32_t race_seed) noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const bool active = requested && policy.enabled;
    const bool reset = active != enabled_.load(std::memory_order_relaxed) ||
                       race_seed != race_seed_ || path != path_ || !active;
    SetPathLocked(path);
    skill_ = policy.skill;
    aggression_ = policy.aggression;
    race_seed_ = race_seed;
    if (reset) ResetSlotsLocked();
    enabled_.store(active, std::memory_order_release);
    lock_.clear(std::memory_order_release);
  }

  // Follows TrackGuideRuntime::SetCourse. With `game_launch` each car stays with
  // the game until it is rolling and `launch_sec` have passed, so that standing
  // starts are the game's own. Otherwise our drivers hold the rolling start.
  void SetCourse(const race_ai::core::CourseChoice& choice) noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const bool moved = choice.path != nullptr && choice.path != path_;
    if (moved) SetPathLocked(choice.path);
    if (moved || choice.under_way) ResetSlotsLocked();
    game_launch_ = choice.game_launch;
    launch_sec_ = choice.launch_sec;
    formation_sec_ = choice.formation_sec;
    formation_mps_ = choice.formation_mps;
    lock_.clear(std::memory_order_release);
  }

  void UpdateConfig(bool requested,
                    const race_ai::core::DriverPolicyConfig& policy,
                    std::uint32_t race_seed) noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const bool active = requested && policy.enabled;
    if ((!active && enabled_.load(std::memory_order_relaxed)) ||
        race_seed != race_seed_) {
      ResetSlotsLocked();
    }
    skill_ = policy.skill;
    aggression_ = policy.aggression;
    race_seed_ = race_seed;
    enabled_.store(active, std::memory_order_release);
    lock_.clear(std::memory_order_release);
  }

  [[nodiscard]] bool enabled() const noexcept {
    return enabled_.load(std::memory_order_acquire);
  }
  void SwitchOff() noexcept {
    enabled_.store(false, std::memory_order_release);
  }

  // Returns true while this car is the game's: still being launched by it, or
  // its own in a mixed grid. Nothing about it may be changed then.
  bool ObservePlan(void* controller_ptr, std::uint64_t canonical_vehicle,
                   double x, double y, double world_z,
                   double forward_x, double forward_y, double forward_z,
                   const TrackGuideDecision& decision,
                   std::uint64_t qpc, double tsc_hz) noexcept {
    if (!enabled() || controller_ptr == nullptr || !decision.active ||
        !(tsc_hz > 1.0e6) || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(world_z) ||
        !std::isfinite(forward_x) || !std::isfinite(forward_y)) {
      return false;
    }
    if (!std::isfinite(forward_z)) forward_z = 0.0;
    const double norm = std::hypot(forward_x, forward_y);
    if (norm < 0.25 || norm > 4.0) return false;
    forward_x /= norm;
    forward_y /= norm;
    const double heading = std::atan2(forward_y, forward_x);
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    if (!enabled()) {
      lock_.clear(std::memory_order_release);
      return false;
    }
    Slot& slot = AcquireLocked(reinterpret_cast<std::uint64_t>(controller_ptr));
    if (slot.target != 0 && slot.canonical != 0 &&
        canonical_vehicle != 0 && slot.canonical != canonical_vehicle) {
      const std::uint64_t keep = slot.target;
      slot = Slot{};
      slot.target = keep;
    }
    std::uint64_t dt_ticks =
        slot.last_qpc != 0 && qpc >= slot.last_qpc ? qpc - slot.last_qpc : 0;
    double dt = static_cast<double>(dt_ticks) / tsc_hz;
    if (slot.has_pose && dt > 0.5) {
      if (race_ai::core::IsRaceRestart(std::hypot(x - slot.x, y - slot.y),
                                       slot.speed_mps, decision.s,
                                       track_length_m_, closed_)) {
        // The game can give a driver and car from an earlier start the same
        // addresses again. Without this they would skip the rolling start.
        const std::uint64_t keep = slot.target;
        slot = Slot{};
        slot.target = keep;
        dt_ticks = 0;
        dt = 0.0;
      } else {
        // A pause or hitch does not begin a new rolling start, and does not
        // use up the one in progress either.
        slot.first_qpc += dt_ticks;
      }
    }
    if (slot.first_qpc == 0) {
      slot.first_qpc = qpc;
    }
    if (dt > 1.0) {
      slot.has_command = false;
    }
    if (slot.has_pose && dt > 0.002 && dt < 0.50) {
      const double step = std::hypot(x - slot.x, y - slot.y);
      if (step > 0.05 && slot.speed_mps > 6.0) {
        double slide = heading - std::atan2(y - slot.y, x - slot.x);
        while (slide > kPi) slide -= 2.0 * kPi;
        while (slide < -kPi) slide += 2.0 * kPi;
        const double alpha =
            slot.has_slide ? 1.0 - std::exp(-dt / 0.08) : 1.0;
        slot.slide_rad += alpha * (slide - slot.slide_rad);
        slot.has_slide = true;
      } else {
        slot.slide_rad = 0.0;
        slot.has_slide = false;
      }
      double dyaw = heading - slot.heading;
      while (dyaw > kPi) dyaw -= 2.0 * kPi;
      while (dyaw < -kPi) dyaw += 2.0 * kPi;
      const double raw_yaw = Clamp(dyaw / dt, -5.0, 5.0);
      if (!slot.has_yaw) {
        slot.yaw_rate = raw_yaw;
        slot.has_yaw = true;
      } else {
        const double alpha = 1.0 - std::exp(-dt / 0.10);
        slot.yaw_rate += alpha * (raw_yaw - slot.yaw_rate);
      }
      const double raw_lateral = Clamp(
          (decision.lane_error_m - slot.previous_lane_error_m) / dt,
          -20.0, 20.0);
      if (!slot.has_lateral_rate) {
        slot.lateral_rate = raw_lateral;
        slot.has_lateral_rate = true;
      } else {
        const double alpha = 1.0 - std::exp(-dt / 0.10);
        slot.lateral_rate += alpha * (raw_lateral - slot.lateral_rate);
      }
    } else if (dt >= 0.50) {
      slot.has_yaw = false;
      slot.yaw_rate = 0.0;
      slot.has_slide = false;
      slot.slide_rad = 0.0;
      slot.has_lateral_rate = false;
      slot.lateral_rate = 0.0;
      slot.has_command = false;
    }
    slot.previous_lane_error_m = decision.lane_error_m;
    slot.canonical = canonical_vehicle;
    slot.x = x;
    slot.y = y;
    slot.position_z_m = world_z;
    slot.forward_x = forward_x;
    slot.forward_y = forward_y;
    slot.forward_z = forward_z;
    slot.pitch_rad = std::atan2(forward_z, std::hypot(forward_x, forward_y));
    slot.heading = heading;
    slot.has_pose = true;
    slot.speed_mps = Clamp(decision.measured_speed_mps, 0.0, 120.0);
    slot.decision = decision;
    slot.last_qpc = qpc;
    if (!game_launch_ ||
        (slot.speed_mps > kLaunchedSpeedMps &&
         static_cast<double>(qpc - slot.first_qpc) / tsc_hz >= launch_sec_)) {
      slot.launched = true;
    }
    const bool launching = !slot.launched || decision.game_driven;
    lock_.clear(std::memory_order_release);
    return launching;
  }

  bool Apply(std::uint32_t site_id, void* physics_ptr, float* xmm,
             const OriginalEntryState* state, std::uint64_t qpc,
             double tsc_hz, std::uint64_t game_base,
             PedalVisit* visit = nullptr) noexcept {
    if (!enabled() || physics_ptr == nullptr || xmm == nullptr ||
        state == nullptr || !(tsc_hz > 1.0e6) ||
        (site_id != 5 && site_id != 9 && site_id != 10 && site_id != 11)) {
      return false;
    }
    std::uint64_t expected_return = 0;
    if (site_id == 5) {
      expected_return = 0x08ED49Cull;
    } else if (site_id == 9) {
      expected_return = 0x08ED4D1ull;
    } else if (site_id == 10) {
      expected_return = 0x08ED4E2ull;
    } else {
      expected_return = 0x08ED4EEull;
    }
    if (game_base == 0 || state->return_address != game_base + expected_return) {
      return false;
    }
    const std::uint64_t physics = reinterpret_cast<std::uint64_t>(physics_ptr);
    // The final wrappers are called from 0x08ED4xx with the original driver
    // context still live in RSI. The context is controller+0x2a0. RCX is a
    // different pointer returned by a vehicle handle lookup, so bind it to
    // the matching plan here rather than trusting [context+0x38].
    const std::uint64_t context = state->rsi;
    const std::uint64_t controller =
        context >= 0x2a0ull ? context - 0x2a0ull : 0;
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    if (controller != 0) {
      for (std::size_t index = 0; index < kSlots; ++index) {
        if (slots_[index].target == controller) {
          slots_[index].physics = physics;
          break;
        }
      }
    }
    Slot* found = nullptr;
    for (std::size_t index = 0; index < kSlots; ++index) {
      Slot& candidate = slots_[index];
      if (candidate.target == 0 || candidate.physics != physics ||
          !candidate.has_pose || !candidate.decision.active ||
          candidate.last_qpc == 0 || qpc < candidate.last_qpc ||
          qpc - candidate.last_qpc > static_cast<std::uint64_t>(tsc_hz * 0.35)) {
        continue;
      }
      found = &candidate;
      break;
    }
    if (found == nullptr) {
      lock_.clear(std::memory_order_release);
      return false;
    }
    // Read-only diagnostic: preserve the value produced by the native driver
    // helper before Mode A replaces it at this wrapper. This makes the next
    // trace able to compare Mode A against the vehicle-aware native baseline.
    if (site_id == 5) {
      found->native_steer = xmm[4];
    } else if (site_id == 9) {
      found->native_throttle = xmm[4];
    } else if (site_id == 10) {
      found->native_brake = xmm[4];
    }
    if (visit != nullptr) {
      visit->vehicle = found->canonical;
      visit->model = found->decision.model;
      visit->speed_mps = found->speed_mps;
      visit->throttle = found->native_throttle;
      visit->brake = found->native_brake;
      visit->native_throttle = found->native_throttle;
    }
    if (!found->launched || found->decision.game_driven) {
      lock_.clear(std::memory_order_release);
      return false;
    }
    if (!found->has_command || found->command_qpc != found->last_qpc) {
      ComputeLocked(found, qpc, tsc_hz);
    }
    bool applied = false;
    if (site_id == 5) {
      xmm[4] = static_cast<float>(found->steer_cmd);
      ++steer_applied_;
      applied = true;
    } else if (site_id == 9) {
      xmm[4] = static_cast<float>(found->throttle_cmd);
      ++throttle_applied_;
      applied = true;
      if (visit != nullptr) {
        visit->ours = true;
        visit->course_help =
            path_ != nullptr ? path_->SpeedHelpFor(found->decision.model) : -1.0;
        visit->help_share = race_ai::core::SpeedHelpShare(
            found->has_yaw
                ? found->yaw_rate * found->speed_mps /
                      std::max(1.0, (kTyreLimitMps2 + kTyreLimitPerV2 *
                                                          found->speed_mps *
                                                          found->speed_mps) *
                                        std::max(0.5, found->decision.car_grip))
                : 0.0,
            found->has_slide ? found->slide_rad : 0.0);
        visit->throttle = found->throttle_cmd;
        visit->brake = found->brake_cmd;
      }
    } else if (site_id == 10) {
      xmm[4] = static_cast<float>(found->brake_cmd);
      ++brake_applied_;
      applied = true;
    } else if (site_id == 11 && state != nullptr) {
      // The native race driver already emits edx=0. Leave the handbrake path
      // untouched unless a later recovery controller explicitly needs it.
      applied = false;
    }
    lock_.clear(std::memory_order_release);
    return applied;
  }

  // The speeds the course's plan allows from here on, every `step_m`. Returns how
  // many there are: none without a course.
  std::size_t PlanAhead(double s, double step_m, double* mps,
                        std::size_t capacity) noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const std::size_t count = path_ != nullptr ? capacity : 0;
    for (std::size_t index = 0; index < count; ++index) {
      mps[index] = path_->PaceVCapAt(s + step_m * static_cast<double>(index));
    }
    lock_.clear(std::memory_order_release);
    return count;
  }

  // The game hands its own driver a speed to reach, and that driver's lift and
  // brake reach the car even though its pedals are replaced: our cars lost 5 to
  // 7 m/s at full throttle whenever it asked for less than they were doing.
  // Returns the speed that makes it press our pedals, or a negative number for a
  // car that is not ours to change. With `compute` the pedals are this update's.
  double RequestedSpeed(std::uint64_t controller, std::uint64_t qpc,
                        double tsc_hz, bool compute) noexcept {
    if (!enabled() || controller == 0 || !(tsc_hz > 1.0e6)) return -1.0;
    double asked = -1.0;
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    for (Slot& slot : slots_) {
      if (slot.target != controller) continue;
      if (!slot.has_pose || !slot.decision.active || !slot.launched ||
          slot.decision.game_driven || !slot.decision.align_game_driver ||
          slot.last_qpc == 0 || qpc < slot.last_qpc ||
          qpc - slot.last_qpc > static_cast<std::uint64_t>(tsc_hz * 0.35)) {
        break;
      }
      if (compute &&
          (!slot.has_command || slot.command_qpc != slot.last_qpc)) {
        ComputeLocked(&slot, qpc, tsc_hz);
      }
      if (!slot.has_command) break;
      asked = race_ai::core::AlignedRequestMps(slot.speed_mps,
                                               slot.throttle_cmd,
                                               slot.brake_cmd);
      slot.asked_mps = asked;
      break;
    }
    lock_.clear(std::memory_order_release);
    return asked;
  }

  // The same at the driver's own input: the speed it is about to turn into
  // pedals, in xmm3 of the performance helper.
  bool ApplyRequest(float* xmm, const OriginalEntryState* state,
                    std::uint64_t qpc, double tsc_hz,
                    std::uint64_t game_base) noexcept {
    if (xmm == nullptr || state == nullptr || game_base == 0 ||
        state->return_address != game_base + 0x08ED441ull ||
        state->rsi < 0x2a0ull || !(xmm[12] >= 0.0f)) {
      return false;
    }
    const double asked =
        RequestedSpeed(state->rsi - 0x2a0ull, qpc, tsc_hz, true);
    if (asked < 0.0) return false;
    xmm[12] = static_cast<float>(asked);
    return true;
  }

  // Cars of earlier races stay in the table until their place is needed. They
  // are left out by time, or they would fill `out` after a few restarts and
  // push the cars of this race out of the log.
  std::size_t Snapshots(ModeAControlSnapshot* out, std::size_t capacity,
                        std::uint64_t minimum_qpc) noexcept {
    if (out == nullptr || capacity == 0) return 0;
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    std::size_t count = 0;
    for (std::size_t index = 0; index < kSlots && count < capacity; ++index) {
      const Slot& slot = slots_[index];
      if (slot.target == 0 || !slot.has_pose || !slot.decision.active ||
          slot.last_qpc < minimum_qpc) {
        continue;
      }
      ModeAControlSnapshot& snapshot = out[count++];
      snapshot.target = slot.target;
      snapshot.physics = slot.physics;
      snapshot.qpc = slot.last_qpc;
      snapshot.s = slot.decision.s;
      snapshot.lateral_error_m = slot.decision.lateral_error_m;
      snapshot.lane_error_m = slot.decision.lane_error_m;
      snapshot.position_z_m = slot.position_z_m;
      snapshot.pitch_rad = slot.pitch_rad;
      snapshot.speed_mps = slot.speed_mps;
      snapshot.target_speed_mps = slot.decision.target_speed_mps;
      snapshot.command_target_speed_mps = slot.command_target_speed_mps;
      snapshot.steer = slot.steer_cmd;
      snapshot.throttle = slot.throttle_cmd;
      snapshot.brake = slot.brake_cmd;
      snapshot.native_steer = slot.native_steer;
      snapshot.native_throttle = slot.native_throttle;
      snapshot.native_brake = slot.native_brake;
      snapshot.formation_active = slot.formation_active;
      snapshot.formation_gap_m = slot.formation_gap_m;
      snapshot.formation_front_speed_mps = slot.formation_front_speed_mps;
      snapshot.raw_throttle_target = slot.raw_throttle_target;
      snapshot.raw_brake_target = slot.raw_brake_target;
      snapshot.yaw_rate_radps = slot.yaw_rate;
      snapshot.yaw_error_radps = slot.yaw_error_radps;
      snapshot.lateral_rate_mps = slot.lateral_rate;
      snapshot.stability_cut = slot.stability_cut;
      snapshot.slide_rad = slot.slide_rad;
      snapshot.recovery_active = slot.recovery_active;
      snapshot.in_corner = slot.decision.in_corner;
      snapshot.mistake = static_cast<std::uint8_t>(slot.decision.mistake);
      snapshot.needed_decel_mps2 = slot.decision.needed_decel_mps2;
      snapshot.traffic_decel_mps2 = slot.decision.traffic_decel_mps2;
      snapshot.crest_calm = slot.decision.crest_calm;
      snapshot.inside_shift_m = slot.decision.inside_shift_m;
      snapshot.straight_calm = slot.decision.straight_calm;
      snapshot.wet_grip = slot.decision.wet_grip;
      snapshot.car_grip = slot.decision.car_grip;
      snapshot.model = slot.decision.model;
      snapshot.game_driven = slot.decision.game_driven;
      snapshot.two_wheels = slot.decision.two_wheels;
      snapshot.bike = slot.decision.bike;
      snapshot.trial_line = slot.decision.trial_line;
      snapshot.plan = slot.decision.plan;
      snapshot.vehicle = slot.canonical;
      snapshot.asked_mps = slot.asked_mps;
      snapshot.holding_back = slot.decision.fun_loss > 0.0;
    }
    lock_.clear(std::memory_order_release);
    return count;
  }

  [[nodiscard]] std::uint64_t steer_applied() const noexcept {
    return steer_applied_;
  }
  [[nodiscard]] std::uint64_t throttle_applied() const noexcept {
    return throttle_applied_;
  }
  [[nodiscard]] std::uint64_t brake_applied() const noexcept {
    return brake_applied_;
  }

 private:
  static constexpr double kPi = 3.14159265358979323846;
  static constexpr double kLaunchedSpeedMps = 5.0;
  static constexpr double kFormationGapGain = 0.38;
  static constexpr double kFormationGapAdjustmentMaxMps = 2.6;
  static constexpr double kCoastDecelMps2 = 5.0;
  static constexpr double kFullBrakeMps2 = 11.0;
  // Sideways load at which the tyres have nothing left for braking.
  static constexpr double kTyreLimitMps2 = 22.0;
  // Tyre grip grows with speed (calibrated on raced cars), in 1/m.
  static constexpr double kTyreLimitPerV2 = 0.0052;
  // Steering a calmed car may use beyond the road's own bend, and the slide from
  // which it is no longer calmed.
  static constexpr double kStraightSteerSpare = 0.15;
  static constexpr double kCalmSlideDeg = 6.0;
  static constexpr double kFormationServiceBrakeMps = 3.2;
  static constexpr double kFormationEmergencyGapM = 3.0;
  // Cars further apart sideways than this are in different lanes and cannot
  // touch, so they do not set each other's formation gap.
  static constexpr double kFormationSameLaneM = 2.5;
  static constexpr double kFormationEmergencyClosingMps = 2.0;
  static constexpr double kFormationThrottleResponseSec = 0.16;
  static constexpr double kFormationBrakeResponseSec = 0.12;

  struct Slot {
    std::uint64_t target = 0;
    std::uint64_t canonical = 0;
    std::uint64_t physics = 0;
    std::uint64_t last_qpc = 0;
    std::uint64_t first_qpc = 0;
    std::uint64_t command_qpc = 0;
    std::uint64_t last_command_qpc = 0;
    double x = 0.0;
    double y = 0.0;
    double forward_x = 1.0;
    double forward_y = 0.0;
    double position_z_m = 0.0;
    double forward_z = 0.0;
    double pitch_rad = 0.0;
    double heading = 0.0;
    double yaw_rate = 0.0;
    double previous_lane_error_m = 0.0;
    double lateral_rate = 0.0;
    double yaw_error_radps = 0.0;
    double stability_cut = 0.0;
    bool recovery_active = false;
    double speed_mps = 0.0;
    double command_target_speed_mps = 0.0;
    double steer_cmd = 0.0;
    double throttle_cmd = 0.0;
    double brake_cmd = 0.0;
    double native_steer = 0.0;
    double native_throttle = 0.0;
    double native_brake = 0.0;
    bool formation_active = false;
    double formation_gap_m = 60.0;
    double formation_front_speed_mps = 0.0;
    double raw_throttle_target = 0.0;
    double raw_brake_target = 0.0;
    double asked_mps = 0.0;
    bool has_pose = false;
    double slide_rad = 0.0;
    bool has_slide = false;
    bool has_yaw = false;
    bool has_lateral_rate = false;
    bool has_command = false;
    // The game has finished launching this car.
    bool launched = false;
    TrackGuideDecision decision;
  };

  static double Clamp(double value, double low, double high) noexcept {
    return value < low ? low : (value > high ? high : value);
  }

  static double Lerp(double a, double b, double t) noexcept {
    return a + (b - a) * t;
  }

  void SetPathLocked(const race_ai::core::PlannedPath* path) noexcept {
    path_ = path;
    track_length_m_ =
        path != nullptr ? race_ai::core::WrapLengthM(*path) : 0.0;
    closed_ = path == nullptr || path->centerline().closed;
  }

  void ResetSlotsLocked() noexcept {
    for (Slot& slot : slots_) slot = Slot{};
  }

  Slot& AcquireLocked(std::uint64_t target) noexcept {
    Slot* empty = nullptr;
    Slot* oldest = &slots_[0];
    for (Slot& slot : slots_) {
      if (slot.target == target) return slot;
      if (slot.target == 0 && empty == nullptr) empty = &slot;
      if (slot.last_qpc < oldest->last_qpc) oldest = &slot;
    }
    Slot& result = empty != nullptr ? *empty : *oldest;
    result = Slot{};
    result.target = target;
    return result;
  }

  void ComputeLocked(Slot* slot, std::uint64_t qpc, double tsc_hz) noexcept {
    const double skill = Clamp(skill_, 0.0, 1.0);
    TrackGuideDecision& decision = slot->decision;
    // The planner already evaluated the commanded lane at the steering
    // lookahead, so steer at that point rather than re-deriving it here.
    double target_x = decision.steer_point.x;
    double target_y = decision.steer_point.y;
    double dx = target_x - slot->x;
    double dy = target_y - slot->y;
    double distance = std::hypot(dx, dy);
    if (!(distance > 1.0) || !std::isfinite(distance)) {
      target_x = decision.point_b.x;
      target_y = decision.point_b.y;
      dx = target_x - slot->x;
      dy = target_y - slot->y;
      distance = std::hypot(dx, dy);
    }
    double heading_error = 0.0;
    if (std::isfinite(distance) && distance > 1.0) {
      heading_error = std::atan2(slot->forward_x * dy - slot->forward_y * dx,
                                 slot->forward_x * dx + slot->forward_y * dy);
    }
    const double curvature =
        2.0 * std::sin(Clamp(heading_error, -1.45, 1.45)) /
        std::max(distance, 4.0);
    const double desired_yaw = slot->speed_mps * curvature;
    // Observed race data gives yaw/steer response rising with speed to about
    // 35 m/s and then becoming grip-limited. Dividing curvature by the native
    // response gain converts desired path curvature into the same normalized
    // steering channel the game uses.
    const double yaw_gain = race_ai::core::AssumedYawGain(slot->speed_mps);
    double steer_target = desired_yaw / yaw_gain;
    const double yaw_error =
        slot->has_yaw ? desired_yaw - slot->yaw_rate : 0.0;
    if (slot->has_yaw && slot->speed_mps > 8.0) {
      const double excess = std::copysign(
          std::max(0.0, std::abs(yaw_error) - 0.06), yaw_error);
      const double feedback_gain = race_ai::core::YawFeedbackGain(skill);
      steer_target += feedback_gain * excess / yaw_gain;
    }
    slot->yaw_error_radps = yaw_error;
    steer_target *= race_ai::core::SteeringShare(skill);
    if (decision.mistake == race_ai::core::DrivingMistake::kTooFastEntry) {
      steer_target *= 0.93;
    }
    if (decision.crest_calm > 0.0) {
      // Light tyres answer late or not at all. Chasing the heading there feeds a
      // swing before take-off and winds on steering that bites on landing.
      steer_target = race_ai::core::CalmSteer(
          steer_target, decision.crest_calm, decision.crest_steer_spare,
          decision.road_curvature, slot->speed_mps,
          slot->has_yaw ? slot->yaw_rate
                        : slot->speed_mps * decision.road_curvature);
    }
    // Not while the car slides: catching that takes full steering.
    if (decision.straight_calm > 0.0 && slot->has_yaw &&
        !(slot->has_slide &&
          std::abs(slot->slide_rad) > kCalmSlideDeg * kPi / 180.0)) {
      steer_target = race_ai::core::CalmSteer(
          steer_target, decision.straight_calm, kStraightSteerSpare,
          decision.road_curvature, slot->speed_mps, slot->yaw_rate,
          decision.straight_calm_kept, decision.straight_calm_damping);
    }
    const double max_steer = Lerp(0.64, 0.80, skill);
    steer_target = Clamp(steer_target, -max_steer, max_steer);
    double wide = 0.0;
    if (decision.grip_steer_spare > 0.0 && slot->has_yaw) {
      const double yaw_into_turn =
          steer_target >= 0.0 ? slot->yaw_rate : -slot->yaw_rate;
      // Steering against the car's rotation catches a slide: no limit there.
      if (yaw_into_turn > -0.10) {
        const double limit = race_ai::core::GripSteerLimit(
            slot->speed_mps, yaw_into_turn, decision.grip_steer_spare,
            max_steer, decision.grip_steer_from_mps,
            decision.grip_steer_full_mps);
        const double asked = std::abs(steer_target);
        if (asked > limit) {
          const double outside_m = steer_target >= 0.0
                                       ? -decision.lane_error_m
                                       : decision.lane_error_m;
          wide = Clamp((asked - limit) / 0.10, 0.0, 1.0) *
                 Clamp((outside_m - 0.5) / 2.0, 0.0, 1.0);
          steer_target = std::copysign(limit, steer_target);
        }
      }
    }
    if (std::abs(steer_target) < 0.006) steer_target = 0.0;

    const std::uint64_t dt_ticks =
        slot->last_command_qpc != 0 && slot->last_command_qpc <= qpc
            ? qpc - slot->last_command_qpc
            : 0;
    const double dt = static_cast<double>(dt_ticks) / tsc_hz;
    if (!slot->has_command || dt <= 0.0 || dt > 0.25) {
      slot->steer_cmd = steer_target;
    } else {
      const double response = Lerp(0.065, 0.24, 1.0 - skill);
      const double alpha = 1.0 - std::exp(-dt / response);
      slot->steer_cmd += alpha * (steer_target - slot->steer_cmd);
    }

    double target_speed = Clamp(decision.target_speed_mps, 0.0, 95.0);
    const double elapsed_sec =
        slot->first_qpc != 0 && qpc >= slot->first_qpc
            ? static_cast<double>(qpc - slot->first_qpc) / tsc_hz
            : 0.0;
    bool formation_active = false;
    double formation_gap = 60.0;
    double formation_front_speed = 0.0;
    if (!game_launch_ && elapsed_sec < formation_sec_) {
      formation_active = true;
      target_speed = std::min(target_speed, formation_mps_);
      if (track_length_m_ > 1.0) {
        for (const Slot& other : slots_) {
          if (&other == slot || other.target == 0 || other.last_qpc == 0 ||
              !other.has_pose || !other.decision.active ||
              qpc < other.last_qpc ||
              qpc - other.last_qpc >
                  static_cast<std::uint64_t>(tsc_hz * 0.25)) {
            continue;
          }
          // Only a car in this car's lane sets the gap. Counting the car beside
          // it in the other lane made two-wide pairs hold each other back
          // (v0.66 race 2, rolling start).
          if (std::abs(other.decision.observed_center_offset_m -
                       slot->decision.observed_center_offset_m) >
              kFormationSameLaneM) {
            continue;
          }
          double gap = other.decision.s - slot->decision.s;
          if (gap > track_length_m_ * 0.5) gap -= track_length_m_;
          if (gap < -track_length_m_ * 0.5) gap += track_length_m_;
          if (gap > 0.8 && gap < formation_gap) {
            formation_gap = gap;
            formation_front_speed = other.speed_mps;
          }
        }
      }
      if (formation_gap < 59.0) {
        const double required_gap = 4.5 + 0.12 * slot->speed_mps;
        const double allowed =
            formation_front_speed +
            Clamp((formation_gap - required_gap) * kFormationGapGain,
                  -kFormationGapAdjustmentMaxMps,
                  kFormationGapAdjustmentMaxMps);
        target_speed = std::min(target_speed, std::max(0.0, allowed));
      }
    }
    slot->formation_active = formation_active;
    slot->formation_gap_m = formation_gap;
    slot->formation_front_speed_mps = formation_front_speed;
    slot->command_target_speed_mps = target_speed;
    const double speed_error = target_speed - slot->speed_mps;
    double throttle_target = 0.0;
    double brake_target = 0.0;
    if (formation_active) {
      if (speed_error > 0.0) {
        throttle_target = Clamp(0.08 + 0.12 * speed_error, 0.0, 0.75);
      }
      double brake_need = 0.0;
      if (speed_error < -kFormationServiceBrakeMps) {
        brake_need = std::max(
            brake_need,
            (-speed_error - kFormationServiceBrakeMps) * 0.04);
      }
      if (formation_gap < 59.0) {
        const double closing =
            slot->speed_mps - formation_front_speed;
        if (formation_gap < kFormationEmergencyGapM &&
            closing > kFormationEmergencyClosingMps) {
          brake_need = std::max(
              brake_need,
              0.06 * (closing - kFormationEmergencyClosingMps) +
                  0.07 * (kFormationEmergencyGapM - formation_gap));
        }
      }
      brake_target = Clamp(brake_need, 0.0, 0.35);
    } else {
      if (speed_error > 0.15) {
        throttle_target = Clamp(0.14 + decision.throttle_gain * speed_error, 0.0, 1.0) *
                          Lerp(0.92, 1.0, skill);
      } else if (speed_error < -0.80) {
        brake_target = Clamp(0.065 * (-speed_error - 0.80), 0.0, 1.0) *
                       Lerp(0.72, 1.0, skill);
      }
      const double full_brake = kFullBrakeMps2 * decision.brake_scale;
      // Brake with the plan instead of waiting to fall behind it. Raced logs
      // give about 5 m/s2 off the throttle plus 11 m/s2 at full brake.
      if (decision.planned_decel_mps2 > kCoastDecelMps2) {
        const double at_plan = Clamp(1.0 - speed_error, 0.0, 1.0);
        const double planned_brake =
            (decision.planned_decel_mps2 - kCoastDecelMps2) / full_brake;
        brake_target =
            Clamp(brake_target + at_plan * planned_brake *
                                     Lerp(0.72, 1.0, skill),
                  0.0, 1.0);
        throttle_target *= 1.0 - at_plan;
      }
      // Brake as hard as it takes to meet the plan ahead, less so while the
      // tyres are busy cornering.
      // It takes over between two marks, so a car with room to spare keeps its
      // foot down.
      const double brake_from =
          decision.brake_late_from_mps2 * decision.brake_scale;
      if (decision.needed_decel_mps2 > brake_from) {
        const double share = Clamp(
            (decision.needed_decel_mps2 - brake_from) /
                std::max(0.1, decision.brake_late_full_mps2 *
                                      decision.brake_scale -
                                  brake_from),
            0.0, 1.0);
        const double load =
            slot->has_yaw ? std::abs(slot->yaw_rate) * slot->speed_mps /
                                (kTyreLimitMps2 * decision.wet_grip *
                                 std::max(1.0, decision.car_grip))
                          : 0.0;
        const double room = std::max(
            decision.brake_pedal_turning,
            std::sqrt(std::max(0.0, 1.0 - load * load)));
        const double needed_brake = std::min(
            room,
            (decision.needed_decel_mps2 - kCoastDecelMps2) / full_brake);
        brake_target =
            std::max(brake_target, Clamp(share * needed_brake *
                                             Lerp(0.72, 1.0, skill),
                                         0.0, 1.0));
        throttle_target *= 1.0 - share;
      }
      // Brake for the car ahead the way the plan's feed-forward brakes for a
      // corner: off the throttle first, then the pedal past coasting.
      if (decision.traffic_decel_mps2 > 0.0) {
        throttle_target *= 1.0 - Clamp(decision.traffic_decel_mps2 /
                                           kCoastDecelMps2,
                                       0.0, 1.0);
        if (decision.traffic_decel_mps2 > kCoastDecelMps2) {
          brake_target = std::max(
              brake_target,
              Clamp((decision.traffic_decel_mps2 - kCoastDecelMps2) /
                        full_brake,
                    0.0, 1.0) *
                  Lerp(0.72, 1.0, skill));
        }
      }
    }
    if ((decision.wet_throttle_cut > 0.0 || decision.wet_wide_lift > 0.0) &&
        !formation_active && slot->has_yaw) {
      const double limit =
          (kTyreLimitMps2 +
           kTyreLimitPerV2 * slot->speed_mps * slot->speed_mps) *
          decision.wet_grip * std::max(0.5, decision.car_grip);
      const double used =
          std::abs(slot->yaw_rate) * slot->speed_mps / std::max(1.0, limit);
      throttle_target *= race_ai::core::WetThrottleShare(
          used, decision.lane_error_m, slot->speed_mps,
          decision.wet_throttle_cut, decision.wet_lane_cut,
          decision.wet_wide_lift);
    }
    const double turn = std::abs(slot->steer_cmd) / 0.80;
    // High-skill drivers keep more throttle through a corner and let the
    // native tire/traction model decide how much drive the car can accept.
    // Lower skill retains the larger self-protective lift.
    const double traction_cut = Lerp(0.08, 0.38, 1.0 - skill) * turn * turn;
    double stability_cut = 0.0;
    double instability = 0.0;
    if (!formation_active) {
      double yaw_risk = 0.0;
      if (slot->has_yaw) {
        const double yaw_excess = std::abs(desired_yaw - slot->yaw_rate);
        const double yaw_threshold = Lerp(0.18, 0.32, skill);
        const double yaw_range = Lerp(0.55, 0.85, skill);
        yaw_risk =
            Clamp((yaw_excess - yaw_threshold) / yaw_range, 0.0, 1.0);
        if (decision.slide_from_deg > 0.0 && slot->has_slide) {
          const double slide = std::abs(slot->slide_rad) * 180.0 / kPi;
          const double sliding =
              Clamp((slide - decision.slide_from_deg) /
                        std::max(0.5, decision.slide_full_deg -
                                          decision.slide_from_deg),
                    0.0, 1.0);
          yaw_risk *= Lerp(1.0, sliding, decision.slide_share);
        }
      }
      // Risk is judged against the lane this driver was told to hold. Measured
      // from the racing line it cut throttle for cars that were on their lane.
      double lateral_risk = 0.0;
      if (slot->has_lateral_rate) {
        const double excursion = Clamp(
            (std::abs(decision.lane_error_m) - 3.0) / 3.0, 0.0, 1.0);
        const double outward_rate = decision.lane_error_m >= 0.0
                                        ? slot->lateral_rate
                                        : -slot->lateral_rate;
        const double outward =
            Clamp((outward_rate - 1.5) / 3.5, 0.0, 1.0);
        lateral_risk = excursion * outward;
      }
      double alignment_risk = 0.0;
      if (slot->speed_mps < 10.0 &&
          std::abs(decision.lane_error_m) > 4.5) {
        alignment_risk =
            Clamp((std::abs(heading_error) - 0.55) / 0.85, 0.0, 1.0);
      }
      instability = std::max({yaw_risk, lateral_risk, alignment_risk,
                              Clamp(decision.wide_lift, 0.0, 1.0) * wide});
      stability_cut =
          Clamp(instability * Lerp(1.15, 1.0, skill), 0.0, 1.0);
    }
    slot->recovery_active = false;
    slot->stability_cut = stability_cut;
    throttle_target *=
        1.0 - Clamp(std::max(traction_cut, stability_cut), 0.0, 0.85);
    const bool stable_for_stall_assist =
        std::abs(slot->yaw_error_radps) < 0.65 &&
        std::abs(decision.lane_error_m) < 6.0 &&
        std::abs(slot->steer_cmd) < 0.75 && stability_cut < 0.35 &&
        !slot->recovery_active;
    if (!formation_active && slot->speed_mps < 0.6 && target_speed > 1.0 &&
        stable_for_stall_assist) {
      throttle_target = std::max(
          throttle_target, static_cast<double>(Lerp(0.78, 1.0, skill)));
      brake_target = 0.0;
    }
    slot->raw_throttle_target = Clamp(throttle_target, 0.0, 1.0);
    brake_target = std::min(brake_target, decision.brake_pedal_most);
    slot->raw_brake_target = Clamp(brake_target, 0.0, 1.0);
    if (!slot->has_command || dt <= 0.0 || dt > 0.25) {
      slot->throttle_cmd = Clamp(throttle_target, 0.0, 1.0);
      slot->brake_cmd = Clamp(brake_target, 0.0, 1.0);
    } else {
      const double throttle_response =
          formation_active ? kFormationThrottleResponseSec : 0.10;
      const double brake_response =
          formation_active ? kFormationBrakeResponseSec : 0.09;
      const double throttle_alpha = 1.0 - std::exp(-dt / throttle_response);
      const double brake_alpha = 1.0 - std::exp(-dt / brake_response);
      slot->throttle_cmd += throttle_alpha *
                            (Clamp(throttle_target, 0.0, 1.0) -
                             slot->throttle_cmd);
      slot->brake_cmd += brake_alpha *
                         (Clamp(brake_target, 0.0, 1.0) -
                          slot->brake_cmd);
    }
    slot->command_qpc = slot->last_qpc;
    slot->last_command_qpc = qpc;
    slot->has_command = true;
  }

  std::array<Slot, kSlots> slots_{};
  const race_ai::core::PlannedPath* path_ = nullptr;
  std::atomic<bool> enabled_{false};
  std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
  double skill_ = 1.0;
  double aggression_ = 0.5;
  double track_length_m_ = 0.0;
  bool closed_ = true;
  bool game_launch_ = false;
  double formation_sec_ = 9.5;
  double formation_mps_ = 22.3;
  double launch_sec_ = 0.0;
  std::uint32_t race_seed_ = 0;
  std::uint64_t steer_applied_ = 0;
  std::uint64_t throttle_applied_ = 0;
  std::uint64_t brake_applied_ = 0;
};

// Carries thinned-out positions from the game's threads to the worker.
class RaceFeed final {
 public:
  static constexpr std::size_t kCapacity = 16384;
  static constexpr std::size_t kGateSlots = 1024;
  static constexpr std::size_t kGateProbe = 16;

  // True at most once per `period` ticks for each vehicle.
  bool Due(std::uint64_t id, std::uint64_t qpc, std::uint64_t period) noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const std::uint64_t hash = (id ^ (id >> 33)) * 0xff51afd7ed558ccdull;
    std::size_t index = static_cast<std::size_t>(hash) & (kGateSlots - 1);
    Gate* found = &gates_[index];
    for (std::size_t probe = 0; probe < kGateProbe; ++probe) {
      Gate& gate = gates_[index];
      if (gate.id == id || gate.id == 0) {
        found = &gate;
        break;
      }
      if (gate.qpc < found->qpc) found = &gate;
      index = (index + 1) & (kGateSlots - 1);
    }
    const bool due = found->id != id || qpc < found->qpc ||
                     qpc - found->qpc >= period;
    if (due) *found = Gate{id, qpc};
    lock_.clear(std::memory_order_release);
    return due;
  }

  void Push(const FeedEvent& event) noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    if (published_ - consumed_ < kCapacity) {
      events_[published_++ & (kCapacity - 1)] = event;
    } else {
      ++dropped_;
    }
    lock_.clear(std::memory_order_release);
  }

  std::size_t Drain(FeedEvent* out, std::size_t capacity) noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    std::size_t count = 0;
    while (consumed_ < published_ && count < capacity) {
      out[count++] = events_[consumed_++ & (kCapacity - 1)];
    }
    lock_.clear(std::memory_order_release);
    return count;
  }

  [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }

 private:
  struct Gate {
    std::uint64_t id = 0;
    std::uint64_t qpc = 0;
  };
  std::array<FeedEvent, kCapacity> events_{};
  std::array<Gate, kGateSlots> gates_{};
  std::uint64_t published_ = 0;
  std::uint64_t consumed_ = 0;
  std::uint64_t dropped_ = 0;
  std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
};

struct ModeACallEvent {
  std::uint64_t qpc = 0;
  std::uint32_t site_id = 0;
  std::uint32_t reserved = 0;
  std::uint64_t arg0 = 0;
  std::uint64_t arg1 = 0;
  std::uint64_t return_address = 0;
  std::uint64_t caller_rsp = 0;
  std::uint64_t registers[8] = {};
  float xmm[24] = {};
  std::uint64_t stack[8] = {};
};

static_assert(sizeof(ModeACallEvent) == 272,
              "Mode A call record must stay fixed-size for binary logs");

class ModeACaptureGate final {
 public:
  static constexpr std::size_t kSlots = 2048;
  static constexpr std::size_t kProbe = 24;

  bool Due(std::uint32_t site_id, std::uint64_t target,
           std::uint64_t qpc, std::uint64_t period_ticks) noexcept {
    const std::uint64_t key =
        target ^ (static_cast<std::uint64_t>(site_id + 1) *
                  0x9e3779b97f4a7c15ull);
    const std::uint64_t hash =
        (key ^ (key >> 33)) * 0xff51afd7ed558ccdull;
    const std::size_t home = static_cast<std::size_t>(hash) & (kSlots - 1);
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    Slot* found = nullptr;
    std::size_t index = home;
    for (std::size_t probe = 0; probe < kProbe; ++probe) {
      if (slots_[index].key == 0 || slots_[index].key == key) {
        found = &slots_[index];
        break;
      }
      index = (index + 1) & (kSlots - 1);
    }
    if (found == nullptr) {
      std::uint64_t oldest = UINT64_MAX;
      index = home;
      for (std::size_t probe = 0; probe < kProbe; ++probe) {
        if (slots_[index].last_qpc < oldest) {
          oldest = slots_[index].last_qpc;
          found = &slots_[index];
        }
        index = (index + 1) & (kSlots - 1);
      }
      *found = Slot{};
    }
    bool due = false;
    if (found->key == 0) {
      found->key = key;
      found->last_qpc = qpc;
      due = true;
    } else if (qpc >= found->last_qpc &&
               qpc - found->last_qpc >= period_ticks) {
      found->last_qpc = qpc;
      due = true;
    }
    lock_.clear(std::memory_order_release);
    return due;
  }

 private:
  struct Slot {
    std::uint64_t key = 0;
    std::uint64_t last_qpc = 0;
  };
  std::array<Slot, kSlots> slots_{};
  std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
};

class ModeARing final {
 public:
  static constexpr std::size_t kCapacity = 65536;

  void Push(const ModeACallEvent& event) noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const std::uint64_t published = published_.load(std::memory_order_relaxed);
    const std::uint64_t consumed = consumed_.load(std::memory_order_relaxed);
    if (published - consumed < kCapacity) {
      events_[published & (kCapacity - 1)] = event;
      published_.store(published + 1, std::memory_order_release);
    } else {
      ++dropped_;
    }
    lock_.clear(std::memory_order_release);
  }

  std::size_t Drain(ModeACallEvent* out, std::size_t capacity) noexcept {
    if (out == nullptr || capacity == 0) return 0;
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const std::uint64_t published = published_.load(std::memory_order_acquire);
    std::uint64_t consumed = consumed_.load(std::memory_order_relaxed);
    std::size_t count = 0;
    while (consumed < published && count < capacity) {
      out[count++] = events_[consumed & (kCapacity - 1)];
      ++consumed;
    }
    consumed_.store(consumed, std::memory_order_release);
    lock_.clear(std::memory_order_release);
    return count;
  }

  [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }
  [[nodiscard]] std::uint64_t published() const noexcept {
    return published_.load(std::memory_order_acquire);
  }

 private:
  std::array<ModeACallEvent, kCapacity> events_{};
  std::atomic<std::uint64_t> published_{0};
  std::atomic<std::uint64_t> consumed_{0};
  std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
  std::uint64_t dropped_ = 0;
};

// The script interpreter. Several mods hook its first bytes and insist on
// finding them as the game has them, so they stay as they are.
constexpr std::uint64_t kScriptTickRva = 0x03DE2550u;
constexpr std::uint8_t kScriptTickPrologue[19] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57,
    0x55, 0x53, 0x48, 0x81, 0xec, 0xd8, 0x04, 0x00, 0x00};
// The game's only way into it is this jump, which our hook takes instead.
constexpr std::uint64_t kScriptTickJumpRva = 0x03DE2540u;
constexpr std::uint8_t kScriptTickJump[5] = {0xe9, 0x0b, 0x00, 0x00, 0x00};
// Right behind the place where the interpreter calls functions of the game for a
// script. The call itself, the 14 bytes before this, is another place that other
// mods hook and want to find untouched.
constexpr std::uint64_t kNativeCallRva = 0x03DE7511u;
constexpr std::uint8_t kNativeCallSequence[14] = {
    0x8b, 0x05, 0x15, 0x16, 0x02, 0x03, 0x49, 0x8b,
    0x44, 0xc5, 0x00, 0x80, 0xb8, 0x08};
// Tequila and Suspect rewrite the load in the running game as mov eax, 0; nop.
// The instruction still fills the same six bytes and the rest is unchanged.
constexpr std::uint8_t kNativeCallSequenceZeroed[14] = {
    0xb8, 0x00, 0x00, 0x00, 0x00, 0x90, 0x49, 0x8b,
    0x44, 0xc5, 0x00, 0x80, 0xb8, 0x08};
constexpr std::uint64_t kConfigConsumerRva = 0x01751B20u;
constexpr std::uint8_t kConfigConsumerPrologue[8] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54};

HMODULE g_module = nullptr;
HANDLE g_worker = nullptr;
std::atomic<bool> g_stop{false};
std::atomic<bool> g_suppress_native_config{false};
// Wanted by the player. Which calls are left out is for SkipCatchUp to say.
std::atomic<bool> g_bypass_native_consumer{false};
std::atomic<bool> g_config_catchup_disabled{false};
std::atomic<float> g_speed_demand_cap{0.0f};
std::atomic<float> g_steer_bias_meters{0.0f};
std::atomic<bool> g_deep_diagnostics{false};
std::atomic<std::uint64_t> g_tsc_hz{3792000000ull};
std::atomic<std::uint64_t> g_scalar_setters_capped{0};
std::atomic<std::uint64_t> g_steer_bias_applied{0};
std::atomic<std::uint64_t> g_track_guidance_applied{0};
std::atomic<std::uint64_t> g_track_speed_capped{0};
std::atomic<std::uint64_t> g_track_speed_commanded{0};
std::atomic<std::uint64_t> g_track_write_failures{0};
DriverSkillRuntime g_driver_skill;

// What the car control sees of the driver: with skillIsPace the slowest driver
// handles his car as well as the best.
race_ai::core::DriverPolicyConfig ControlPolicy(
    race_ai::core::DriverPolicyConfig policy,
    const race_ai::core::TrackGuideConfig& guide) {
  if (guide.skill_is_pace) policy.skill = 1.0;
  return policy;
}
TrackGuideRuntime g_track_guide;
// Cars whose data should be saved. The hook only notes where it is; the worker
// thread copies it.
class CarDataQueue final {
 public:
  struct Car {
    std::uint32_t model = 0;
    std::uint64_t vehicle = 0;
    std::uint64_t world = 0;
    std::uint64_t controller = 0;
  };

  std::atomic<bool> enabled{false};

  // Two cars of each model show which figures belong to the model.
  void Offer(const Car& car) noexcept {
    if (!enabled.load(std::memory_order_relaxed) || car.model == 0) return;
    if (lock_.test_and_set(std::memory_order_acquire)) return;
    int copies = 0;
    for (std::size_t index = 0; index < count_; ++index) {
      if (cars_[index].model == car.model) {
        if (cars_[index].vehicle == car.vehicle) copies = 2;
        ++copies;
      }
    }
    if (copies < 2 && count_ < cars_.size()) cars_[count_++] = car;
    lock_.clear(std::memory_order_release);
  }

  bool Next(Car* car) noexcept {
    while (lock_.test_and_set(std::memory_order_acquire)) _mm_pause();
    const bool found = taken_ < count_;
    if (found) *car = cars_[taken_++];
    lock_.clear(std::memory_order_release);
    return found;
  }

 private:
  std::array<Car, 128> cars_{};
  std::size_t count_ = 0;
  std::size_t taken_ = 0;
  std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
};

ModeAControllerRuntime g_mode_a_control;
// This build keeps its cars' physics records where hook_sites.hpp says.
std::atomic<bool> g_physics_records{false};
std::atomic<bool> g_keep_full_physics{false};
// How far to hold the game's own drivers back behind other cars (RoadManners).
std::atomic<float> g_calm_game_drivers{0.0f};
std::atomic<std::uint64_t> g_game_drivers_watched{0};
std::atomic<std::uint64_t> g_game_drivers_held{0};
race_ai::core::RoadManners g_road_manners;
race_ai::core::UsualPace g_usual_pace;  // Behind the lock below as well.
std::atomic<std::uint64_t> g_game_drivers_eased{0};
std::atomic_flag g_road_manners_lock = ATOMIC_FLAG_INIT;
// With only half of them held, which half. Under the same lock.
std::atomic<bool> g_calm_half_test{false};
// Pace of the game's own drivers in a race we leave to them, 1 for full.
std::atomic<float> g_game_driver_pace{1.0f};
race_ai::core::MixedGrid g_calm_grid;
double g_calm_grid_seen_sec = 0.0;
// Write down everything the game's own code does.
std::atomic<bool> g_engine_logs{false};
std::atomic<std::uint64_t> g_full_physics_asked{0};
// Times the car's record was not found or did not name it as its owner.
std::atomic<std::uint64_t> g_full_physics_refused{0};
// Times the choice was handed back to the game, deep under ground.
std::atomic<std::uint64_t> g_full_physics_let_go{0};
// Show our drivers every vehicle on the road, and write them down.
std::atomic<bool> g_see_vehicles{false};
std::unique_ptr<race_ai::core::PlannedPath> g_gellhorn_path;
RaceFeed g_race_feed;
// A race is on, so other vehicles on its course matter.
std::atomic<bool> g_race_active{false};
// When the game last gave a driver in a race a speed, by the processor's clock.
std::atomic<std::uint64_t> g_last_racer_tsc{0};
VehicleEntityCaptureGate g_vehicle_entity_gate;
OriginCaptureGate g_origin_capture_gate;
VehicleEntityCaptureGate g_vehicle_body_gate;
VehicleEntityCaptureGate g_wide_vehicle_body_gate;
VehicleEntityCaptureGate g_child_object_gate;
ModeACaptureGate g_mode_a_gate;
ModeARing g_mode_a_ring;
std::atomic<bool> g_mode_a_capture{false};
CarDataQueue g_car_data_queue;
std::array<std::atomic<std::uint64_t>, 12> g_mode_a_site_events{};
std::atomic<std::uint64_t> g_game_base{0};
race_ai::core::RaceSetupDesk g_race_setup;
// What the game's own setting for a wet road was before a race set up by the player.
// Only the worker thread uses it.
race_ai::core::BorrowedValue g_setup_road;
IngameMenuRuntime g_ingame_menu;
std::atomic<std::uint64_t> g_driver_policy_modified{0};
std::atomic<std::uint64_t> g_driver_policy_mistakes{0};
ScriptRegistry g_scripts;
InlineDetour g_detour;
InterpreterTap g_native_tap;
NativeTrace g_native_trace;
race_ai::probe::RaceCameraRuntime g_race_camera;
race_ai::probe::NitrousTrace g_nitrous_trace;
ConfigTrace g_config_trace;
InlineDetour g_writer_detour;
InlineDetour g_consumer_detour;
InlineDetour g_drive_command_detour;
InlineDetour g_vehicle_limit_detour;
InlineDetour g_vehicle_scalar_detour;
InlineDetour g_vehicle_entity_detour;
InlineDetour g_vehicle_entity_b_detour;
InlineDetour g_vehicle_entity_c_detour;
std::array<InlineDetour, 11> g_mode_a_detours;
std::array<std::atomic<std::uint64_t>, 3> g_vehicle_entity_hook_hits{};

std::uint32_t ReadU32(const void* address) {
  std::uint32_t value = 0;
  std::memcpy(&value, address, sizeof(value));
  return value;
}

std::uint64_t ReadU64(const void* address) {
  std::uint64_t value = 0;
  std::memcpy(&value, address, sizeof(value));
  return value;
}

void __cdecl ObserveScriptTick(void*, void* vm_context, void*) noexcept {
  if (vm_context == nullptr) {
    return;
  }
  __try {
    const auto* context = static_cast<const std::uint8_t*>(vm_context);
    if (context[0x10] != 1) {
      return;
    }
    const auto* thread = reinterpret_cast<const std::uint8_t*>(ReadU64(context + 0x08));
    if (thread == nullptr) {
      return;
    }
    const std::uint32_t script_hash = ReadU32(thread + 0x2b8);
    const std::uint32_t thread_id = ReadU32(thread + 0x348);
    g_native_trace.SetCurrentScript(script_hash, thread_id);
    g_config_trace.SetCurrentScript(script_hash, thread_id);
    g_scripts.Observe(script_hash, thread_id, thread[0x344]);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    // A malformed transient VM context is ignored without touching the game.
  }
}

// The game puts each checkpoint on the map as the player's next target.
void ObserveRaceMarker(const void* call_context, const void* handler) noexcept {
  const std::uint64_t game_base = g_game_base.load(std::memory_order_acquire);
  if (game_base == 0 || call_context == nullptr ||
      reinterpret_cast<std::uint64_t>(handler) !=
          game_base + hook_sites::kBlipAddForCoordsRva) {
    return;
  }
  __try {
    const auto* frame = static_cast<const std::uint8_t*>(call_context);
    const auto* arguments =
        reinterpret_cast<const std::uint8_t*>(ReadU64(frame));
    if (arguments == nullptr || ReadU32(frame + 0x10) < 3u) return;
    FeedEvent event;
    event.kind = static_cast<std::uint32_t>(FeedKind::kMarker);
    event.detail = ReadU32(arguments);
    if (event.detail != race_ai::core::kCheckpointMarker &&
        event.detail != race_ai::core::kFinishMarker) {
      return;
    }
    std::memcpy(&event.x, arguments + 0x08, sizeof(float));
    std::memcpy(&event.y, arguments + 0x0c, sizeof(float));
    std::memcpy(&event.z, arguments + 0x10, sizeof(float));
    if (!std::isfinite(event.x) || !std::isfinite(event.y) ||
        !std::isfinite(event.z)) {
      return;
    }
    event.qpc = static_cast<std::uint64_t>(__rdtsc());
    g_race_feed.Push(event);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
}

race_ai::probe::StockSlipstream g_stock_slipstream;

// A script switches the game's slipstream: that is what the switch goes back to.
void ObserveSlipstreamCall(const void* call_context,
                           const void* handler) noexcept {
  const std::uint64_t game_base = g_game_base.load(std::memory_order_acquire);
  if (game_base == 0 || call_context == nullptr ||
      reinterpret_cast<std::uint64_t>(handler) !=
          game_base + hook_sites::kSlipstreamNativeRva) {
    return;
  }
  __try {
    const auto* frame = static_cast<const std::uint8_t*>(call_context);
    const auto* arguments =
        reinterpret_cast<const std::uint8_t*>(ReadU64(frame));
    if (arguments == nullptr || ReadU32(frame + 0x10) < 1u) return;
    g_stock_slipstream.ScriptAsked(arguments[0] != 0);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
}

void __cdecl ObserveNativeCall(void* call_context, void* handler) noexcept {
  g_native_trace.Observe(call_context, handler);
  ObserveRaceMarker(call_context, handler);
  ObserveSlipstreamCall(call_context, handler);
  g_nitrous_trace.OnNative(call_context, handler, NativeTrace::CurrentScript());
  g_race_camera.OnNative(call_context, handler, NativeTrace::CurrentScript(),
                         g_native_trace.player());
}

// Racers are the cars the game's race update sets a speed for. Everyone else on
// the road comes through the ordinary traffic update.
std::uint32_t ReadCarModel(std::uint64_t vehicle) noexcept;

// Copies memory the game is using. False when it is not there.
bool CopyLive(std::uint64_t address, void* out, std::size_t bytes) noexcept {
  if (address < 0x10000ull || address >= 0x00007fffffff0000ull) return false;
  __try {
    std::memcpy(out, reinterpret_cast<const void*>(address), bytes);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

// Writes one of the game's own settings.
void SetLive(std::uint64_t address, float value) noexcept {
  if (address < 0x10000ull || address >= 0x00007fffffff0000ull) return;
  __try {
    *reinterpret_cast<volatile float*>(address) = value;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
}

// The same, but only while it still holds `from`: the look and the write are one
// step, so a number somebody else put there in the meantime stays.
bool SwapLive(std::uint64_t address, float from, float to) noexcept {
  if (address < 0x10000ull || address >= 0x00007fffffff0000ull) return false;
  long from_bits = 0;
  long to_bits = 0;
  static_assert(sizeof(long) == sizeof(float));
  std::memcpy(&from_bits, &from, sizeof(from));
  std::memcpy(&to_bits, &to, sizeof(to));
  __try {
    return _InterlockedCompareExchange(reinterpret_cast<volatile long*>(address),
                                       to_bits, from_bits) == from_bits;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

// Makes the road as wet as the player's race setup wants it, or puts the game's own
// setting back. True when it wrote something.
bool SetUpRoad(std::optional<float> wanted) noexcept {
  const std::uint64_t base = g_game_base.load(std::memory_order_acquire);
  if (base == 0) return false;
  const std::uint64_t address = base + hook_sites::kWetnessOverrideRva;
  float now = 0.0f;
  if (!CopyLive(address, &now, sizeof(now))) return false;
  const auto write = g_setup_road.Next(now, wanted);
  if (!write) return false;
  const bool written = SwapLive(address, write->from, write->to);
  g_setup_road.Done(*write, written);
  return written;
}

// One part of a car: which column of the game's table names it, and where in the
// list of stores its own is.
struct CarPart {
  std::uint32_t column = 0;
  std::uint32_t store = 0;
};
constexpr CarPart kPhysicsPart{0x06u, 0x60u};
constexpr CarPart kWheelsPart{0x32u, 0x320u};
// Its gearbox starts 0x10 bytes in.
constexpr CarPart kEnginePart{0x10u, 0x100u};
// The car itself, with the two percentages below in it.
constexpr CarPart kVehiclePart{0x01u, 0x10u};
// How much more speed, in percent, the game gives this car: the first is what
// its scripts asked for, and the second, which counts while the first is 0, is
// what its catch-up writes. That is switched off while ours are driving.
constexpr std::uint64_t kScriptSpeedPercent = 0x460;
constexpr std::uint64_t kCatchUpSpeedPercent = 0x464;

// Where the game keeps that part of this car, or zero.
std::uint64_t FindCarPart(std::uint64_t vehicle, const CarPart& part,
                          std::uint64_t* part_bytes = nullptr) noexcept {
  const std::uint64_t base = g_game_base.load(std::memory_order_acquire);
  if (base == 0 || !g_physics_records.load(std::memory_order_relaxed)) return 0;
  std::uint32_t entity = 0;
  std::uint32_t columns = 0;
  std::uint64_t table = 0;
  std::uint64_t stores = 0;
  if (!CopyLive(vehicle + 0x9c, &entity, sizeof(entity)) ||
      (entity & 0x3e0000u) != 0x40000u ||
      !CopyLive(base + hook_sites::kPartColumnsRva, &columns,
                sizeof(columns)) ||
      !CopyLive(base + hook_sites::kPartTableRva, &table, sizeof(table)) ||
      !CopyLive(base + hook_sites::kPartStoresRva, &stores, sizeof(stores))) {
    return 0;
  }
  const std::uint32_t cell = (entity & 0x1ffffu) * columns + part.column;
  std::uint16_t number = 0xffffu;
  std::uint64_t store[2] = {};  // first item, bytes per item
  if (!CopyLive(table + static_cast<std::uint64_t>(cell) * 2u, &number,
                sizeof(number)) ||
      number == 0xffffu ||
      !CopyLive(stores + part.store, store, sizeof(store)) || store[0] == 0 ||
      store[1] == 0 || store[1] > 0x100000u) {
    return 0;
  }
  if (part_bytes != nullptr) *part_bytes = store[1];
  return store[0] + number * store[1];
}

// The same for the nitrous recording, which looks at parts the mod does not use.
std::uint64_t FindAnyCarPart(std::uint64_t vehicle, std::uint32_t part,
                             std::uint64_t* part_bytes) noexcept {
  return FindCarPart(vehicle, CarPart{part, part * 0x10u}, part_bytes);
}

struct CarPhysics {
  race_ai::core::PhysicsReading reading;
  // The game shortens the distances to two fifths for a car that is neither
  // `active` nor was so in the last second.
  bool active = false;
  std::int32_t idle_ms = 0;
  // The record names this car as its owner, as it should.
  bool owned = false;
};

CarPhysics ReadCarPhysics(std::uint64_t vehicle) noexcept {
  CarPhysics physics;
  const std::uint64_t record = FindCarPart(vehicle, kPhysicsPart);
  std::uint8_t bytes[0x90] = {};
  std::uint32_t now_ms = 0;
  if (record == 0 || !CopyLive(record, bytes, sizeof(bytes)) ||
      !CopyLive(g_game_base.load(std::memory_order_relaxed) +
                    hook_sites::kGameTimeMsRva,
                &now_ms, sizeof(now_ms))) {
    return physics;
  }
  std::uint32_t active_ms = 0;
  std::memcpy(&physics.reading.policy, bytes + 0x10, sizeof(std::uint32_t));
  std::memcpy(&physics.reading.state, bytes + 0x28, sizeof(std::uint32_t));
  std::memcpy(&active_ms, bytes + 0x8c, sizeof(active_ms));
  std::uint64_t owner = 0;
  std::memcpy(&owner, bytes + 0x20, sizeof(owner));
  physics.owned = owner == vehicle;
  physics.active = bytes[0x62] != 0;
  physics.idle_ms = static_cast<std::int32_t>(now_ms - active_ms);
  physics.reading.known = true;
  return physics;
}

// What the game keeps about this car's slipstream, for the on/off test. Its code at
// 0x03D53F00 updates it in the part its function at 0x04DB7A10 finds, which is the
// car's own part 1 (docs/SLIPSTREAM.md). Only ever read.
void ReadSlipstreamState(std::uint64_t vehicle,
                         race_ai::probe::SlipstreamSample* sample) noexcept {
  std::uint64_t part_bytes = 0;
  const std::uint64_t part = FindCarPart(vehicle, kVehiclePart, &part_bytes);
  float state[3] = {};
  if (part == 0 || part_bytes < 0x480u + sizeof(state) ||
      !CopyLive(part + 0x480, state, sizeof(state)) ||
      !CopyLive(part + 0x220, &sample->flags, sizeof(sample->flags))) {
    return;
  }
  sample->wake = state[0];
  sample->other = state[1];
  sample->timer = state[2];
  sample->wake_known = true;
}

// Asks the game to keep simulating this car fully, as its race script does, or
// takes that back. Call it only from the game's own update of the car.
void AskForFullPhysics(std::uint64_t vehicle, bool keep) noexcept {
  const std::uint64_t record = FindCarPart(vehicle, kPhysicsPart);
  std::uint32_t policy = 0;
  std::uint64_t owner = 0;
  if (record == 0 || !CopyLive(record + 0x20, &owner, sizeof(owner)) ||
      owner != vehicle) {
    g_full_physics_refused.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (!CopyLive(record + 0x10, &policy, sizeof(policy)) ||
      (policy & race_ai::core::kKeepFullPhysics) ==
          (keep ? race_ai::core::kKeepFullPhysics : 0u)) {
    return;
  }
  auto* const flags = reinterpret_cast<volatile long*>(record + 0x10);
  __try {
    if (keep) {
      _InterlockedOr(flags, static_cast<long>(race_ai::core::kKeepFullPhysics));
      g_full_physics_asked.fetch_add(1, std::memory_order_relaxed);
    } else {
      _InterlockedAnd(flags,
                      static_cast<long>(~race_ai::core::kKeepFullPhysics));
      g_full_physics_let_go.fetch_add(1, std::memory_order_relaxed);
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
}

std::uint32_t ReadCarModel(std::uint64_t vehicle) noexcept;

// The number of wheels, or zero when it cannot be read.
std::uint32_t ReadWheelCount(std::uint64_t vehicle) noexcept {
  const std::uint64_t part = FindCarPart(vehicle, kWheelsPart);
  std::int32_t count = 0;
  if (part == 0 || !CopyLive(part + 0x94, &count, sizeof(count)) || count < 1 ||
      count > 16) {
    return 0;
  }
  return static_cast<std::uint32_t>(count);
}

// The radius of the wheels the engine drives, or zero.
double ReadDrivenRadius(std::uint64_t vehicle) noexcept {
  const std::uint64_t part = FindCarPart(vehicle, kWheelsPart);
  std::int32_t count = 0;
  std::uint64_t list = 0;
  std::uint64_t wheels[16] = {};
  if (part == 0 || !CopyLive(part + 0x94, &count, sizeof(count)) || count < 1 ||
      count > 16 || !CopyLive(part + 0x98, &list, sizeof(list)) ||
      !CopyLive(list, wheels,
                static_cast<std::size_t>(count) * sizeof(wheels[0]))) {
    return 0.0;
  }
  double sum = 0.0;
  int driven = 0;
  for (std::int32_t index = 0; index < count; ++index) {
    std::uint8_t kind = 0;
    float radius = 0.0f;
    if (CopyLive(wheels[index] + 0x1198, &kind, sizeof(kind)) &&
        (kind & 0x10u) != 0 &&
        CopyLive(wheels[index] + 0x1290, &radius, sizeof(radius)) &&
        radius > 0.1f && radius < 2.0f) {
      sum += radius;
      ++driven;
    }
  }
  return driven == 0 ? 0.0 : sum / driven;
}

// Watches the automatic gearboxes of the racing cars, and lets our drivers
// change up where the box does not (GearCaller).
// The Verstappen level: gives our drivers' cars extra pull and top speed, through
// the setting the game's own catch-up uses, and takes it back as soon as a car
// is not driven by us or the level is left. Never touches anybody else's car.
class SpeedHelp final {
 public:
  std::atomic<bool> on{false};
  std::atomic<bool> half{false};
  std::atomic<float> standard{0.0f};
  std::atomic<float> scale{1.0f};

  void NewRace(double now_sec) {
    Lock lock(lock_);
    sides_.NewRace(now_sec);
  }

  // Call it from the game's own update of the car's pedals. Notes in the visit
  // what the car has got.
  void Visit(PedalVisit* visit, std::uint64_t qpc, double tsc_hz) noexcept {
    if (visit->vehicle == 0) return;
    const bool wanted = on.load(std::memory_order_relaxed) && visit->ours;
    Lock lock(lock_);
    Slot* slot = Find(visit->vehicle);
    if (!wanted && slot == nullptr) return;
    double percent = 0.0;
    bool kept = false;  // on for this car, though it may get nothing in a corner
    if (wanted && (!half.load(std::memory_order_relaxed) ||
                   sides_.GameDrives(visit->vehicle, visit->model,
                                     static_cast<double>(qpc) / tsc_hz))) {
      percent = race_ai::core::SpeedHelpPercent(
          visit->course_help, standard.load(std::memory_order_relaxed),
          scale.load(std::memory_order_relaxed));
      kept = percent > 0.0;
      percent *= visit->help_share;
    }
    if (slot == nullptr) {
      if (percent <= 0.0) return;
      slot = Find(0);
      if (slot == nullptr) return;
      slot->vehicle = visit->vehicle;
    }
    slot->tick = GetTickCount64();
    visit->help = Give(slot, static_cast<float>(percent));
    if (!kept) *slot = Slot{};
  }

  // Call it now and then: cars nobody has driven for two seconds, or all of them
  // with `everyone`, get their own speed back.
  void TidyUp(bool everyone) noexcept {
    Lock lock(lock_);
    const std::uint64_t now = GetTickCount64();
    for (Slot& slot : slots_) {
      if (slot.vehicle == 0 || (!everyone && now - slot.tick < 2000u)) continue;
      Give(&slot, 0.0f);
      slot = Slot{};
    }
  }

  // What the game holds for this car right now, for the log.
  static float Read(std::uint64_t vehicle) noexcept {
    const std::uint64_t part = FindCarPart(vehicle, kVehiclePart);
    float percent = 0.0f;
    if (part == 0 ||
        !CopyLive(part + kCatchUpSpeedPercent, &percent, sizeof(percent))) {
      return -100.0f;
    }
    return percent;
  }

 private:
  struct Slot {
    std::uint64_t vehicle = 0;
    std::uint64_t tick = 0;
    float given = 0.0f;
  };
  class Lock {
   public:
    explicit Lock(std::atomic_flag& flag) noexcept : flag_(flag) {
      while (flag_.test_and_set(std::memory_order_acquire)) _mm_pause();
    }
    ~Lock() { flag_.clear(std::memory_order_release); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;

   private:
    std::atomic_flag& flag_;
  };

  Slot* Find(std::uint64_t vehicle) noexcept {
    for (Slot& slot : slots_) {
      if (slot.vehicle == vehicle) return &slot;
    }
    return nullptr;
  }

  // Returns what the car has now. Only ever replaces nothing or our own number.
  static float Give(Slot* slot, float percent) noexcept {
    const std::uint64_t part = FindCarPart(slot->vehicle, kVehiclePart);
    float now[2] = {};  // the script's, the catch-up's
    static_assert(kCatchUpSpeedPercent == kScriptSpeedPercent + sizeof(float));
    if (part == 0 || !CopyLive(part + kScriptSpeedPercent, now, sizeof(now)) ||
        now[0] != 0.0f || (now[1] != 0.0f && now[1] != slot->given)) {
      return 0.0f;
    }
    // The worker thread gets here too, while the game may hand the car's memory on.
    if (now[1] != percent &&
        !SwapLive(part + kCatchUpSpeedPercent, now[1], percent)) {
      return 0.0f;
    }
    slot->given = percent;
    return percent;
  }

  std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
  std::array<Slot, 64> slots_{};
  race_ai::core::MixedGrid sides_;
};
SpeedHelp g_speed_help;

class GearWatch final {
 public:
  static constexpr std::size_t kPartBytes = 0x300;
  struct Record {
    std::uint64_t qpc = 0;
    std::uint64_t vehicle = 0;
    std::uint32_t model = 0;
    std::uint8_t ours = 0;
    std::uint8_t calls_gears = 0;
    std::uint8_t called = 0;
    std::uint8_t known = 0;
    float speed = 0.0f;
    float throttle = 0.0f;
    float brake = 0.0f;
    float native_throttle = 0.0f;
    float radius = 0.0f;
    float rpm = 0.0f;
    float next_rpm = 0.0f;
    // 1: he may hold gears, 2: he holds off the lower one, 4: the higher one.
    std::uint32_t holding = 0;
    std::uint8_t part[kPartBytes] = {};
  };
  static_assert(sizeof(Record) == 56 + kPartBytes);

  std::atomic<bool> calls{false};
  std::atomic<bool> half{false};
  std::atomic<bool> holds{false};
  std::atomic<bool> holds_half{false};
  std::atomic<bool> record{false};

  void NewRace(double now_sec) {
    Lock lock(lock_);
    sides_.NewRace(now_sec);
  }

  // Call it from the game's own update of the car's pedals.
  void Visit(const PedalVisit& visit, std::uint64_t qpc,
             double tsc_hz) noexcept {
    const bool calling = calls.load(std::memory_order_relaxed);
    const bool recording = record.load(std::memory_order_relaxed);
    if ((!calling && !recording) || visit.vehicle == 0) return;
    const std::uint64_t part = FindCarPart(visit.vehicle, kEnginePart);
    std::uint8_t bytes[race_ai::core::kGearboxBytes] = {};
    std::uint32_t entity = 0;
    if (part == 0 || !CopyLive(part + 0x10, bytes, sizeof(bytes)) ||
        !CopyLive(visit.vehicle + 0x9c, &entity, sizeof(entity))) {
      return;
    }
    const race_ai::core::GearboxReading box = race_ai::core::ReadGearbox(bytes);
    const bool known = box.known && box.owner == visit.vehicle;
    float ratios[2] = {};
    if (known) {
      const std::uint64_t own = box.ratios + 4ull * box.gear;
      CopyLive(own, ratios,
               box.gear + 1 < box.count ? sizeof(ratios) : sizeof(ratios[0]));
    }
    Lock lock(lock_);
    Slot& slot = Find(visit.vehicle, entity);
    const double dt = slot.qpc == 0 || qpc < slot.qpc
                          ? 0.0
                          : static_cast<double>(qpc - slot.qpc) / tsc_hz;
    if (slot.qpc == 0 || dt > 5.0) slot.radius = 0.0;
    if (slot.radius <= 0.0) slot.radius = ReadDrivenRadius(visit.vehicle);
    slot.qpc = qpc;
    race_ai::core::GearCallInput input;
    input.dt_sec = dt;
    input.box = box;
    input.box.known = known;
    // Extra speed is a taller gearing to the engine.
    const double road_mps = visit.speed_mps / (1.0 + visit.help / 100.0);
    input.rpm = race_ai::core::EngineRpm(road_mps, slot.radius,
                                         box.final_ratio * ratios[0]);
    input.next_rpm = race_ai::core::EngineRpm(road_mps, slot.radius,
                                              box.final_ratio * ratios[1]);
    input.throttle = visit.throttle;
    input.brake = visit.brake;
    const bool his_turn =
        calling && visit.ours &&
        (!half.load(std::memory_order_relaxed) ||
         sides_.GameDrives(visit.vehicle, visit.model,
                           static_cast<double>(qpc) / tsc_hz));
    input.holds =
        his_turn && holds.load(std::memory_order_relaxed) &&
        (!holds_half.load(std::memory_order_relaxed) ||
         sides_.GameDrives(visit.vehicle, visit.model,
                           static_cast<double>(qpc) / tsc_hz));
    race_ai::core::GearLimits limits{box.lowest, box.highest};
    if (known) {
      // A limit that is not the one we left there is the game's own.
      if (!slot.held || box.lowest != slot.put.lowest) {
        slot.own.lowest = box.lowest;
      }
      if (!slot.held || box.highest != slot.put.highest) {
        slot.own.highest = box.highest;
      }
      const race_ai::core::GearLimits wanted =
          input.holds ? race_ai::core::GearHold::Limits(input, slot.own)
                      : slot.own;
      if (wanted.lowest != box.lowest) {
        SetGear(part + 0x10 + race_ai::core::kGearboxLowestOffset, box.lowest,
                wanted.lowest);
      }
      if (wanted.highest != box.highest) {
        SetGear(part + 0x10 + race_ai::core::kGearboxHighestOffset,
                box.highest, wanted.highest);
      }
      const bool held = !(wanted == slot.own);
      if (held && !slot.held) ++held_;
      slot.held = held;
      slot.put = wanted;
      limits = wanted;
    }
    bool called = slot.caller.Observe(input) && his_turn;
    if (called) {
      const std::int32_t next = box.gear + 1;
      called = SetGear(part + 0x10 + race_ai::core::kGearboxTargetOffset,
                       box.gear, next);
      if (called) ++called_;
    }
    if (his_turn) {
      const int step = slot.stubborn.Observe(input, called);
      if (step != 0) {
        const std::int32_t next = box.gear + step;
        if (SetGear(part + 0x10 + race_ai::core::kGearboxGearOffset, box.gear,
                    next)) {
          SetGear(part + 0x10 + race_ai::core::kGearboxTargetOffset, box.target,
                  next);
          SetGear(part + 0x10 + race_ai::core::kGearboxTargetOffset, next - step,
                  next);
          ++put_in_;
        }
      }
    }
    slot.called = slot.called || called;
    if (his_turn && known && box.pedal > 0.0 &&
        race_ai::core::HoldsPedal(visit.throttle, visit.brake) &&
        ForgetPedal(part + 0x10 + race_ai::core::kGearboxPedalOffset) &&
        box.wait_after_lift > 0.0) {
      ++waits_ended_;
    }
    if (known) {
      ++read_;
    } else {
      ++unread_;
    }
    if (recording && published_ - consumed_ < kCapacity &&
        (slot.recorded_qpc == 0 || qpc < slot.recorded_qpc ||
         static_cast<double>(qpc - slot.recorded_qpc) >= tsc_hz * 0.045)) {
      Record& out = records_[published_ % kCapacity];
      out.qpc = qpc;
      out.vehicle = visit.vehicle;
      out.model = visit.model;
      out.ours = visit.ours ? 1u : 0u;
      out.calls_gears = his_turn ? 1u : 0u;
      out.called = slot.called ? 1u : 0u;
      out.known = known ? 1u : 0u;
      out.speed = static_cast<float>(visit.speed_mps);
      out.throttle = static_cast<float>(visit.throttle);
      out.brake = static_cast<float>(visit.brake);
      out.native_throttle = static_cast<float>(visit.native_throttle);
      out.radius = static_cast<float>(slot.radius);
      out.rpm = static_cast<float>(input.rpm);
      out.next_rpm = static_cast<float>(input.next_rpm);
      out.holding = (input.holds ? 1u : 0u) |
                    (known && limits.lowest != slot.own.lowest ? 2u : 0u) |
                    (known && limits.highest != slot.own.highest ? 4u : 0u);
      if (CopyLive(part, out.part, sizeof(out.part))) {
        ++published_;
        slot.recorded_qpc = qpc;
        slot.called = false;
      }
    }
  }

  std::size_t Drain(Record* out, std::size_t capacity) noexcept {
    Lock lock(lock_);
    std::size_t count = 0;
    while (consumed_ < published_ && count < capacity) {
      out[count++] = records_[consumed_++ % kCapacity];
    }
    return count;
  }

  struct Totals {
    std::uint64_t read = 0;
    std::uint64_t unread = 0;
    std::uint64_t called = 0;
    std::uint64_t waits_ended = 0;
    std::uint64_t held = 0;
    std::uint64_t put_in = 0;
  };
  Totals totals() noexcept {
    Lock lock(lock_);
    return {read_, unread_, called_, waits_ended_, held_, put_in_};
  }

 private:
  static constexpr std::size_t kCapacity = 1024;
  struct Slot {
    std::uint64_t vehicle = 0;
    std::uint32_t entity = 0;
    std::uint64_t qpc = 0;
    std::uint64_t recorded_qpc = 0;
    double radius = 0.0;
    bool called = false;
    race_ai::core::GearCaller caller;
    race_ai::core::StubbornBox stubborn;
    // The gears the game allows, kept while he holds one, and those we put there.
    race_ai::core::GearLimits own;
    race_ai::core::GearLimits put;
    bool held = false;
  };
  class Lock {
   public:
    explicit Lock(std::atomic_flag& flag) noexcept : flag_(flag) {
      while (flag_.test_and_set(std::memory_order_acquire)) _mm_pause();
    }
    ~Lock() { flag_.clear(std::memory_order_release); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;

   private:
    std::atomic_flag& flag_;
  };

  // The game gives a later car the same address again. Its number tells them
  // apart: the gears one car was allowed must not be put into the next.
  Slot& Find(std::uint64_t vehicle, std::uint32_t entity) noexcept {
    Slot* oldest = &slots_[0];
    for (Slot& slot : slots_) {
      if (slot.vehicle == vehicle) {
        if (slot.entity == entity) return slot;
        oldest = &slot;
        break;
      }
      // One who holds a gear is kept: he has to give it back.
      if (oldest->held ? !slot.held || slot.qpc < oldest->qpc
                       : !slot.held && slot.qpc < oldest->qpc) {
        oldest = &slot;
      }
    }
    *oldest = Slot{};
    oldest->vehicle = vehicle;
    oldest->entity = entity;
    return *oldest;
  }

  // Only if the box still is in the gear it was read in.
  static bool SetGear(std::uint64_t address, std::int32_t from,
                      std::int32_t to) noexcept {
    __try {
      return _InterlockedCompareExchange(
                 reinterpret_cast<volatile long*>(address), to, from) == from;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
      return false;
    }
  }

  static bool ForgetPedal(std::uint64_t address) noexcept {
    __try {
      _InterlockedExchange(reinterpret_cast<volatile long*>(address), 0);
      return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
      return false;
    }
  }

  std::array<Slot, 64> slots_{};
  std::array<Record, kCapacity> records_{};
  std::uint64_t published_ = 0;
  std::uint64_t consumed_ = 0;
  std::uint64_t read_ = 0;
  std::uint64_t unread_ = 0;
  std::uint64_t called_ = 0;
  std::uint64_t waits_ended_ = 0;
  std::uint64_t held_ = 0;
  std::uint64_t put_in_ = 0;
  // Those who call their gears are its game's side.
  race_ai::core::MixedGrid sides_;
  std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
};

GearWatch g_gear_watch;

// The model of an ordinary vehicle. Which register holds the vehicle where the
// game updates ordinary traffic is not known, so each is tried for one.
std::uint32_t FindTrafficModel(const OriginalEntryState& state) noexcept {
  for (const std::uint64_t vehicle :
       {state.rbx, state.rsi, state.rdi, state.r14, state.r13, state.r12,
        state.rbp}) {
    std::uint32_t entity = 0;
    if (vehicle < 0x10000ull || (vehicle & 7u) != 0 ||
        !CopyLive(vehicle + 0x9c, &entity, sizeof(entity)) ||
        (entity & 0x3e0000u) != 0x40000u) {
      continue;
    }
    const std::uint32_t model = ReadCarModel(vehicle);
    if (model != 0) return model;
  }
  return 0;
}

// The head of the game's list of vehicles. They lie side by side, `stride` bytes
// each; the slots say which places are taken.
struct VehicleListHead {
  std::uint64_t first = 0;
  std::uint32_t stride = 0;
  std::uint32_t capacity = 0;
  std::uint64_t used = 0;
  std::uint64_t unknown[2] = {};
  std::uint64_t slots = 0;
  std::uint32_t mask = 0;
  std::uint32_t padding = 0;
};
static_assert(offsetof(VehicleListHead, slots) == 0x28);
static_assert(offsetof(VehicleListHead, mask) == 0x30);

// Reads the game's vehicle list, some twenty times a second in a race, from the
// game's own update of a racer: where that racer is says which vehicles are near.
class VehicleWatch final {
 public:
  static constexpr std::size_t kMostPlaces = 4096;
  static constexpr double kPeriodSec = 0.05;
  static constexpr double kNearM = 450.0;

  void Look(float x, float y, std::uint64_t qpc) noexcept {
    const std::uint64_t base = g_game_base.load(std::memory_order_acquire);
    const double tsc_hz =
        static_cast<double>(g_tsc_hz.load(std::memory_order_relaxed));
    if (base == 0 || !(tsc_hz > 1.0e6) ||
        !g_physics_records.load(std::memory_order_relaxed) ||
        qpc < next_qpc_.load(std::memory_order_relaxed) ||
        busy_.test_and_set(std::memory_order_acquire)) {
      return;
    }
    next_qpc_.store(qpc + static_cast<std::uint64_t>(kPeriodSec * tsc_hz),
                    std::memory_order_relaxed);
    race_ai::core::PlayerVehicleState player;
    const bool player_known = g_native_trace.player().At(qpc, tsc_hz, &player);
    const std::size_t count = Read(
        base, player_known ? player.x : x, player_known ? player.y : y, x, y);
    if (player_known && g_race_camera.tracing()) ShowCamera(player, count);
    std::fill_n(racing_.begin(), count, false);
    g_track_guide.SeeVehicles(vehicles_.data(), count, qpc, tsc_hz,
                              player_known ? &player : nullptr, racing_.data());
    for (std::size_t index = 0; index < count; ++index) {
      if (!racing_[index]) WriteDown(index, qpc, tsc_hz);
    }
    busy_.clear(std::memory_order_release);
  }

  // Vehicles found the last time, and looks at a list that made no sense.
  [[nodiscard]] std::uint32_t found() const noexcept { return found_; }
  [[nodiscard]] std::uint32_t failed() const noexcept { return failed_; }

 private:
  std::size_t Read(std::uint64_t base, double x, double y, double x2,
                   double y2) noexcept {
    std::uint64_t list = 0;
    VehicleListHead head;
    if (!CopyLive(base + hook_sites::kVehicleListRva, &list, sizeof(list)) ||
        !CopyLive(list, &head, sizeof(head)) ||
        head.stride < race_ai::core::kVehicleBytes || head.stride > 0x4000u ||
        head.capacity == 0 || head.capacity > kMostPlaces || head.mask == 0 ||
        !CopyLive(head.slots, slots_.data(),
                  head.capacity * sizeof(slots_[0]))) {
      ++failed_;
      return 0;
    }
    std::size_t count = 0;
    for (std::uint32_t place = 0;
         place < head.capacity && count < vehicles_.size(); ++place) {
      if ((slots_[place] & head.mask) != head.mask) continue;
      const std::uint64_t address =
          head.first + static_cast<std::uint64_t>(place) * head.stride;
      std::uint8_t bytes[race_ai::core::kVehicleBytes];
      race_ai::core::VehicleReading vehicle;
      if (!CopyLive(address, bytes, sizeof(bytes)) ||
          !race_ai::core::ReadVehicle(bytes, &vehicle) ||
          (std::hypot(vehicle.x - x, vehicle.y - y) > kNearM &&
           std::hypot(vehicle.x - x2, vehicle.y - y2) > kNearM)) {
        continue;
      }
      vehicle.id = address;
      std::uint64_t record = 0;
      std::memcpy(&record, bytes + 0x20, sizeof(record));
      float corners[8] = {};
      if (CopyLive(record + race_ai::core::kVehicleSizeOffset, corners,
                   sizeof(corners))) {
        race_ai::core::ReadVehicleSize(corners, &vehicle);
      }
      CopyLive(record + 0x60, &vehicle.model, sizeof(vehicle.model));
      std::memcpy(&numbers_[count], bytes + 0x9c, sizeof(numbers_[0]));
      places_[count] = place;
      vehicles_[count++] = vehicle;
    }
    found_ = static_cast<std::uint32_t>(count);
    return count;
  }

  // The discovery log for the camera wants to know which car is the player's.
  void ShowCamera(const race_ai::core::PlayerVehicleState& player,
                  std::size_t count) noexcept {
    const race_ai::core::VehicleReading* players = nullptr;
    double nearest = 3.0;
    for (std::size_t index = 0; index < count; ++index) {
      const double away = std::hypot(vehicles_[index].x - player.x,
                                     vehicles_[index].y - player.y);
      if (away < nearest) {
        nearest = away;
        players = &vehicles_[index];
      }
    }
    if (players != nullptr) g_race_camera.SeePlayersCar(*players);
  }

  // Which cars stand or drive where, for comparing one race with the next.
  void WriteDown(std::size_t index, std::uint64_t qpc, double tsc_hz) noexcept {
    const race_ai::core::VehicleReading& vehicle = vehicles_[index];
    Written& last = written_[places_[index]];
    const bool same = last.number == numbers_[index];
    if (same && (std::hypot(vehicle.x - last.x, vehicle.y - last.y) < 1.0 ||
                 qpc < last.qpc + static_cast<std::uint64_t>(tsc_hz))) {
      return;
    }
    last = Written{numbers_[index], static_cast<float>(vehicle.x),
                   static_cast<float>(vehicle.y), qpc};
    FeedEvent event;
    event.qpc = qpc;
    event.id = vehicle.id;
    event.world = numbers_[index];
    event.kind = static_cast<std::uint32_t>(FeedKind::kVehicle);
    event.detail = vehicle.model;
    event.x = static_cast<float>(vehicle.x);
    event.y = static_cast<float>(vehicle.y);
    event.z = static_cast<float>(vehicle.z);
    event.heading_x = static_cast<float>(vehicle.heading_x);
    event.heading_y = static_cast<float>(vehicle.heading_y);
    g_race_feed.Push(event);
  }

  struct Written {
    std::uint32_t number = 0;
    float x = 0.0f;
    float y = 0.0f;
    std::uint64_t qpc = 0;
  };

  std::atomic<std::uint64_t> next_qpc_{0};
  std::atomic_flag busy_ = ATOMIC_FLAG_INIT;
  std::atomic<std::uint32_t> found_{0};
  std::atomic<std::uint32_t> failed_{0};
  std::array<std::uint32_t, kMostPlaces> slots_{};
  std::array<Written, kMostPlaces> written_{};
  std::array<race_ai::core::VehicleReading, 512> vehicles_{};
  std::array<std::uint32_t, 512> numbers_{};
  std::array<std::uint32_t, 512> places_{};
  std::array<bool, 512> racing_{};
};

VehicleWatch g_vehicle_watch;

constexpr std::uint64_t kPlayerOnRoad = 1;

// A racer, as the game asked for his speed.
struct RacerSeen {
  bool opponent = false;
  double x = 0.0;
  double y = 0.0;
  double now_sec = 0.0;
};

// The most this difficulty lets a driver of the game do where he is, or a
// negative number.
double EasedSpeed(const OriginalEntryState* state, const RacerSeen& seen,
                  double pace) noexcept {
  const std::uint32_t model = ReadCarModel(state->rbx);
  while (g_road_manners_lock.test_and_set(std::memory_order_acquire)) {
    _mm_pause();
  }
  const double limit = g_usual_pace.See(
      state->rdi, model, seen.x, seen.y, seen.now_sec, pace);
  g_road_manners_lock.clear(std::memory_order_release);
  return limit;
}

// The usual speeds of the game's drivers, kept from one session to the next.
// Used from the worker thread only; the drivers wait for a few places at a time.
class UsualPaceFile {
 public:
  using Place = race_ai::core::UsualPace::Place;

  explicit UsualPaceFile(std::filesystem::path path) : path_(std::move(path)) {
    std::ifstream file(path_, std::ios::binary);
    char head[sizeof(kHead)] = {};
    if (!file.read(head, sizeof(head)) ||
        std::memcmp(head, kHead, sizeof(kHead)) != 0) {
      return;
    }
    Place place;
    while (file.read(reinterpret_cast<char*>(&place), sizeof(place))) {
      Lock();
      g_usual_pace.Put(place);
      places_ = g_usual_pace.places();
      Unlock();
    }
  }

  // Writes the file when something was learned. False when that failed.
  bool Save() {
    Lock();
    const std::uint64_t changes = g_usual_pace.changes();
    places_ = g_usual_pace.places();
    Unlock();
    if (changes == saved_) return true;
    std::filesystem::path partial = path_;
    partial += L".tmp";
    std::ofstream file(partial, std::ios::binary | std::ios::trunc);
    file.write(kHead, sizeof(kHead));
    std::array<Place, 256> some;
    std::size_t next = 0;
    while (next < race_ai::core::UsualPace::kPlaces) {
      Lock();
      const std::size_t count =
          g_usual_pace.Copy(&next, some.data(), some.size());
      Unlock();
      file.write(reinterpret_cast<const char*>(some.data()),
                 static_cast<std::streamsize>(count * sizeof(Place)));
    }
    file.close();
    if (!file || MoveFileExW(partial.c_str(), path_.c_str(),
                             MOVEFILE_REPLACE_EXISTING) == FALSE) {
      return false;
    }
    saved_ = changes;
    return true;
  }

  [[nodiscard]] std::size_t places() const noexcept { return places_; }

 private:
  static constexpr char kHead[8] = {'U', 'S', 'P', 'A', 'C', 'E', '0', '1'};

  static void Lock() noexcept {
    while (g_road_manners_lock.test_and_set(std::memory_order_acquire)) {
      _mm_pause();
    }
  }
  static void Unlock() noexcept {
    g_road_manners_lock.clear(std::memory_order_release);
  }

  std::filesystem::path path_;
  std::uint64_t saved_ = 0;
  std::size_t places_ = 0;
};

// Shows this racer or ordinary vehicle to the game's drivers. For a racer it
// returns the most the game may ask it to do, or a negative number when nobody
// is in its way. `seen` tells whether this is a driver racing the player.
double WatchRoad(const OriginalEntryState* state, std::uint64_t qpc,
                 RacerSeen* seen) noexcept {
  const std::uint64_t game_base = g_game_base.load(std::memory_order_acquire);
  const double tsc_hz =
      static_cast<double>(g_tsc_hz.load(std::memory_order_relaxed));
  if (state == nullptr || game_base == 0 || !(tsc_hz > 1.0e6)) return -1.0;
  const bool racer =
      state->return_address == game_base + hook_sites::kRaceSpeedReturnRva;
  if (!racer && (state->return_address !=
                     game_base + hook_sites::kTrafficSpeedReturnRva ||
                 !g_race_active.load(std::memory_order_relaxed))) {
    return -1.0;
  }
  const std::uint64_t world = racer ? state->rdi : state->r15;
  float at[3] = {};
  if (world < 0x10000ull || !CopyLive(world + 0x1650, at, sizeof(at)) ||
      !std::isfinite(at[0]) || !std::isfinite(at[1]) || !std::isfinite(at[2]) ||
      std::abs(at[0]) + std::abs(at[1]) < 1.0f) {
    return -1.0;
  }
  const double now = static_cast<double>(qpc) / tsc_hz;
  race_ai::core::PlayerVehicleState player;
  const bool player_known =
      racer && g_native_trace.player().At(qpc, tsc_hz, &player);
  const bool players_car =
      player_known && race_ai::core::IsPlayersCar(player, at[0], at[1]);
  double limit = -1.0;
  while (g_road_manners_lock.test_and_set(std::memory_order_acquire)) {
    _mm_pause();
  }
  if (!players_car) g_road_manners.See(world, at[0], at[1], at[2], now);
  if (player_known) {
    // The player's height is not read. It is on the same road as this car.
    const race_ai::core::PlayerVehicleState front =
        race_ai::core::AtDriversPoint(player);
    if (std::hypot(front.x - at[0], front.y - at[1]) < 150.0) {
      g_road_manners.SeeMoving(kPlayerOnRoad, front.x, front.y, at[2],
                               front.velocity_x, front.velocity_y, now);
    }
  }
  bool held = racer && !players_car &&
              !race_ai::core::IsDerbyArena(at[0], at[1]);
  *seen = {held, at[0], at[1], now};
  if (held && g_calm_half_test.load(std::memory_order_relaxed)) {
    if (now - g_calm_grid_seen_sec > race_ai::core::MixedGrid::kGoneSec) {
      g_calm_grid.NewRace(now);
    }
    g_calm_grid_seen_sec = now;
    held = !g_calm_grid.GameDrives(world, ReadCarModel(state->rbx), now);
  }
  if (held) limit = g_road_manners.SpeedLimitMps(world, now);
  g_road_manners_lock.clear(std::memory_order_release);
  return limit;
}

void ObserveRaceFeed(void* target, const OriginalEntryState* state,
                     std::uint64_t qpc) noexcept {
  const std::uint64_t game_base = g_game_base.load(std::memory_order_acquire);
  if (target == nullptr || state == nullptr || game_base == 0) return;
  const std::uint64_t tsc_hz = g_tsc_hz.load(std::memory_order_relaxed);
  FeedEvent event;
  std::uint64_t period = 0;
  if (state->return_address == game_base + hook_sites::kRaceSpeedReturnRva) {
    g_last_racer_tsc.store(qpc, std::memory_order_relaxed);
    event.kind = static_cast<std::uint32_t>(FeedKind::kRacer);
    event.world = state->rdi;
    event.detail = ReadCarModel(state->rbx);
    period = tsc_hz / 10;
  } else if (state->return_address ==
                 game_base + hook_sites::kTrafficSpeedReturnRva &&
             g_race_active.load(std::memory_order_relaxed)) {
    event.kind = static_cast<std::uint32_t>(FeedKind::kTraffic);
    event.world = state->r15;
    period = tsc_hz / 5;
  } else {
    return;
  }
  if (event.world < 0x10000ull || event.world >= 0x00007fffffffffffull) return;
  event.id = event.kind == static_cast<std::uint32_t>(FeedKind::kRacer)
                 ? reinterpret_cast<std::uint64_t>(target)
                 : event.world;
  if (!g_race_feed.Due(event.id, qpc, period)) return;
  if (event.kind == static_cast<std::uint32_t>(FeedKind::kRacer)) {
    g_nitrous_trace.SeeRacer(state->rbx);
  }
  __try {
    const auto* world = reinterpret_cast<const std::uint8_t*>(event.world);
    std::memcpy(&event.x, world + 0x1650, sizeof(float));
    std::memcpy(&event.y, world + 0x1654, sizeof(float));
    std::memcpy(&event.z, world + 0x1658, sizeof(float));
    std::memcpy(&event.heading_x, world + 0x1660, sizeof(float));
    std::memcpy(&event.heading_y, world + 0x1664, sizeof(float));
    std::memcpy(&event.heading_z, world + 0x1668, sizeof(float));
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return;
  }
  const float heading = std::hypot(event.heading_x, event.heading_y);
  if (!std::isfinite(event.x) || !std::isfinite(event.y) ||
      !std::isfinite(event.z) || !(heading > 0.25f) || !(heading < 4.0f) ||
      std::abs(event.x) + std::abs(event.y) < 1.0f) {
    return;
  }
  if (event.kind == static_cast<std::uint32_t>(FeedKind::kRacer)) {
    event.physics =
        race_ai::core::PackPhysics(ReadCarPhysics(state->rbx).reading);
  }
  if (event.kind == static_cast<std::uint32_t>(FeedKind::kTraffic)) {
    event.detail = FindTrafficModel(*state);
  }
  event.qpc = qpc;
  g_race_feed.Push(event);
}

void __cdecl ObserveConfigWriter(void*, void* target, void* config) noexcept {
  g_config_trace.ObserveWriter(
      target, config,
      g_suppress_native_config.load(std::memory_order_acquire));
}

// Whether to leave out this call of the function that gives the cars their
// catch-up. Only what it does for a race is unwanted, so at any other time the
// game gets to run it. It must not run once in between either: what it gives a
// car stays with the car. So it is not enough to wait for the first driver to
// move off. The settings that the scripts make for a race are there before.
bool SkipCatchUp() noexcept {
  constexpr std::uint64_t kStillRacingSec = 5;
  if (!g_bypass_native_consumer.load(std::memory_order_acquire)) return false;
  // Also when they cannot be read.
  if (g_config_trace.settings() != 0) return true;
  const std::uint64_t last = g_last_racer_tsc.load(std::memory_order_relaxed);
  return last != 0 &&
         static_cast<std::uint64_t>(__rdtsc()) <
             last + kStillRacingSec * g_tsc_hz.load(std::memory_order_relaxed);
}

void __cdecl ObserveConfigConsumer(void*, void*, void*) noexcept {
  // The gateway asks for this after the callback, so it counts for this call.
  const bool skip = SkipCatchUp();
  g_consumer_detour.SetBypassOriginal(skip);
  g_config_trace.ObserveConsumer(skip);
}

void __cdecl ObserveDriveCommand(void*, void* target, void* command) noexcept {
  g_native_trace.ObserveDriveCommand(target, command);
}

void CaptureVehicleMissionEntity(void* task, void* vehicle,
                                 std::size_t hook_index,
                                 std::uint32_t source_rva) noexcept {
  if (task == nullptr || vehicle == nullptr) return;
  g_vehicle_entity_hook_hits[hook_index].fetch_add(
      1, std::memory_order_relaxed);
  const std::uint64_t qpc = static_cast<std::uint64_t>(__rdtsc());
  if (g_vehicle_entity_gate.Due(vehicle, qpc)) {
    g_native_trace.ObserveVehicleEntity(vehicle, task, qpc, source_rva);
  }
}

void __cdecl ObserveVehicleMissionUpdate(void*, void* task,
                                         void* vehicle) noexcept {
  CaptureVehicleMissionEntity(task, vehicle, 0,
                              static_cast<std::uint32_t>(
                                  hook_sites::kVehicleMissionUpdateRva));
}

void __cdecl ObserveVehicleMissionUpdateB(void*, void* task,
                                          void* vehicle) noexcept {
  CaptureVehicleMissionEntity(task, vehicle, 1,
                              static_cast<std::uint32_t>(
                                  hook_sites::kVehicleMissionUpdateBRva));
}

void __cdecl ObserveVehicleMissionUpdateC(void*, void* task,
                                          void* vehicle) noexcept {
  CaptureVehicleMissionEntity(task, vehicle, 2,
                              static_cast<std::uint32_t>(
                                  hook_sites::kVehicleMissionUpdateCRva));
}

void __cdecl ObserveScalarRegular(void*, void*, void*) noexcept {}

void CaptureSetterOrigin(void* target, const OriginalEntryState* state,
                         std::uint64_t qpc) noexcept {
  if (target == nullptr || state == nullptr || state->return_address == 0) {
    return;
  }
  if (g_origin_capture_gate.ShouldRecord(target, state->return_address, qpc)) {
    const std::uint64_t registers[16] = {
        state->rax, state->rbx, state->rcx, state->rdx,
        state->rsi, state->rdi, state->rbp, state->rsp,
        state->r8, state->r9, state->r10, state->r11,
        state->r12, state->r13, state->r14, state->r15};
    g_native_trace.ObserveCallOrigin(target, qpc, state->return_address,
                                     registers);

    std::uint64_t captured[16] = {};
    for (std::uint32_t id = 0; id < 16; ++id) {
      if (id == 7) continue;  // saved RSP is a stack pointer, not an object.
      const std::uint64_t pointer = registers[id];
      if (pointer < 0x10000ull || pointer >= 0x00007fffffffffffull) continue;
      if (pointer > UINT64_MAX - 0x2000ull) continue;
      // Do not mistake a caller stack address for a game object.
      const std::uint64_t stack_low = state->rsp > 0x10000ull ? state->rsp - 0x10000ull : 0;
      if (pointer >= stack_low && pointer <= state->rsp + 0x10000ull) continue;
      bool duplicate = false;
      for (std::uint32_t prior = 0; prior < id; ++prior) {
        if (captured[prior] == pointer) {
          duplicate = true;
          break;
        }
      }
      if (duplicate) continue;
      captured[id] = pointer;
      MEMORY_BASIC_INFORMATION info{};
      if (VirtualQuery(reinterpret_cast<const void*>(pointer), &info,
                       sizeof(info)) == 0 || info.State != MEM_COMMIT) {
        continue;
      }
      const DWORD protection = info.Protect & 0xffu;
      if (protection != PAGE_READONLY && protection != PAGE_READWRITE &&
          protection != PAGE_WRITECOPY) {
        continue;
      }
      const std::uint64_t region_start =
          reinterpret_cast<std::uint64_t>(info.BaseAddress);
      if (pointer < region_start ||
          pointer - region_start + 0x2000ull > info.RegionSize) {
        continue;
      }
      g_native_trace.ObserveOriginObject(
          target, qpc, state->return_address, id,
          reinterpret_cast<const void*>(pointer));
    }
  }

  // v0.20 showed that RDI at the steady race caller is route/task state (its
  // moving position is +0x1650, while +0x1660/+0x1664 are a unit forward
  // vector). RBX at that same call is passed with the AI task into the speed
  // helpers and is the likely vehicle physics body. Capture RBX, RSI, and RDI
  // at 10 Hz so the bounded actuator fields can be ranked directly.
  const std::uint64_t game_base = g_game_base.load(std::memory_order_acquire);
  const auto capture_body = [target, state, qpc](std::uint64_t body_pointer,
                                                 std::uint32_t body_register) noexcept {
    if (body_pointer < 0x10000ull ||
        body_pointer >= 0x00007fffffffffffull ||
        !g_vehicle_body_gate.Due(reinterpret_cast<void*>(body_pointer), qpc)) {
      return;
    }
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(reinterpret_cast<const void*>(body_pointer), &info,
                     sizeof(info)) != 0 && info.State == MEM_COMMIT &&
        (info.Protect & 0xffu) == PAGE_READWRITE &&
        body_pointer >= reinterpret_cast<std::uint64_t>(info.BaseAddress) &&
        body_pointer - reinterpret_cast<std::uint64_t>(info.BaseAddress) +
            0x2000ull <= info.RegionSize) {
      g_native_trace.ObserveOriginObject(
          target, qpc, state->return_address, body_register,
          reinterpret_cast<const void*>(body_pointer));
    }
  };
  if (game_base != 0 && state->return_address == game_base + 0x01806D77ull) {
    // Keep RDI as the world-motion anchor. The root RBX object is composite
    // transform/part state; capture its primary per-vehicle children instead.
    capture_body(state->rdi, 5);
    static constexpr std::uint64_t kChildOffsets[] = {
        0x10, 0x20, 0x28, 0x38, 0x80, 0xf0};
    if (state->rbx >= 0x10000ull && state->rbx < 0x00007fffffffffffull) {
      for (std::uint32_t slot = 0;
           slot < sizeof(kChildOffsets) / sizeof(kChildOffsets[0]); ++slot) {
        std::uint64_t child = 0;
        __try {
          std::memcpy(&child,
                      reinterpret_cast<const void*>(state->rbx +
                                                    kChildOffsets[slot]),
                      sizeof(child));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
          continue;
        }
        if (child < 0x10000ull || child >= 0x00007fffffffffffull ||
            !g_child_object_gate.Due(reinterpret_cast<void*>(child), qpc)) {
          continue;
        }
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<const void*>(child), &info,
                         sizeof(info)) == 0 || info.State != MEM_COMMIT ||
            (info.Protect & 0xffu) != PAGE_READWRITE ||
            child < reinterpret_cast<std::uint64_t>(info.BaseAddress) ||
            child - reinterpret_cast<std::uint64_t>(info.BaseAddress) +
                0x2000ull > info.RegionSize) {
          continue;
        }
        g_native_trace.ObserveOriginObject(
            target, qpc, state->return_address, 100u + slot,
            reinterpret_cast<const void*>(child));
      }
    }
  } else if (game_base != 0 &&
             state->return_address == game_base + 0x02F2683ull) {
    capture_body(state->rsi, 4);
  }
}

void ApplySteeringBiasProbe(void* controller,
                            const OriginalEntryState* state) noexcept {
  const float bias = g_steer_bias_meters.load(std::memory_order_acquire);
  const std::uint64_t game_base = g_game_base.load(std::memory_order_acquire);
  if (controller == nullptr || state == nullptr || game_base == 0 ||
      state->return_address != game_base + 0x01806D77ull ||
      std::abs(bias) < 1e-6f || std::abs(bias) > 2.0f || state->rdi == 0) {
    return;
  }
  __try {
    const auto* world = reinterpret_cast<const std::uint8_t*>(state->rdi);
    float forward_x = 0.0f;
    float forward_y = 0.0f;
    std::memcpy(&forward_x, world + 0x1660, sizeof(forward_x));
    std::memcpy(&forward_y, world + 0x1664, sizeof(forward_y));
    const float norm = std::sqrt(forward_x * forward_x + forward_y * forward_y);
    if (!std::isfinite(norm) || norm < 0.5f || norm > 2.0f) return;
    const float left_x = -forward_y / norm;
    const float left_y = forward_x / norm;
    auto* points = reinterpret_cast<float*>(
        static_cast<std::uint8_t*>(controller) + 0x210);
    bool modified = false;
    for (const std::size_t word_offset : {std::size_t{0}, std::size_t{0x2c0 - 0x210}}) {
      float* point = points + word_offset / sizeof(float);
      if (!std::isfinite(point[0]) || !std::isfinite(point[1]) ||
          std::abs(point[0]) < 100.0f || std::abs(point[1]) < 100.0f) {
        continue;
      }
      point[0] += bias * left_x;
      point[1] += bias * left_y;
      modified = true;
    }
    if (modified) {
      g_steer_bias_applied.fetch_add(1, std::memory_order_relaxed);
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    // A malformed/transient task is ignored; normal AI remains untouched.
  }
}

bool ApplyTrackGuidePoints(void* controller,
                           const TrackGuideDecision& decision) noexcept {
  if (controller == nullptr || !decision.active ||
      !std::isfinite(decision.point_a.x) ||
      !std::isfinite(decision.point_a.y) ||
      !std::isfinite(decision.point_a.z) ||
      !std::isfinite(decision.point_b.x) ||
      !std::isfinite(decision.point_b.y) ||
      !std::isfinite(decision.point_b.z)) {
    return false;
  }
  __try {
    float* point_a = reinterpret_cast<float*>(
        static_cast<std::uint8_t*>(controller) + 0x210);
    float* point_b = reinterpret_cast<float*>(
        static_cast<std::uint8_t*>(controller) + 0x2c0);
    // The racing controller initializes both slots before the steady race
    // callsite. Refuse an unexpected/uninitialized target layout so a layout
    // mismatch falls back to native guidance instead of writing elsewhere.
    if (!std::isfinite(point_a[0]) || !std::isfinite(point_a[1]) ||
        !std::isfinite(point_a[2]) || !std::isfinite(point_b[0]) ||
        !std::isfinite(point_b[1]) || !std::isfinite(point_b[2]) ||
        std::abs(point_a[0]) < 100.0f || std::abs(point_a[1]) < 100.0f ||
        std::abs(point_b[0]) < 100.0f || std::abs(point_b[1]) < 100.0f) {
      return false;
    }
    point_a[0] = static_cast<float>(decision.point_a.x);
    point_a[1] = static_cast<float>(decision.point_a.y);
    point_a[2] = static_cast<float>(decision.point_a.z);
    point_b[0] = static_cast<float>(decision.point_b.x);
    point_b[1] = static_cast<float>(decision.point_b.y);
    point_b[2] = static_cast<float>(decision.point_b.z);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

void ObserveModeAMotion(const OriginalEntryState* state,
                        std::uint64_t qpc) noexcept;

// The game's id for this vehicle's model, the same one its scripts use, or zero.
// It sits in the record all cars of one model share.
std::uint32_t ReadCarModel(std::uint64_t vehicle) noexcept {
  if (vehicle < 0x10000ull || vehicle >= 0x00007fffffffffffull) return 0;
  __try {
    std::uint64_t record = 0;
    std::memcpy(&record, reinterpret_cast<const void*>(vehicle + 0x20),
                sizeof(record));
    if (record < 0x10000ull || record >= 0x00007fffffffffffull) return 0;
    std::uint32_t model = 0;
    std::memcpy(&model, reinterpret_cast<const void*>(record + 0x60),
                sizeof(model));
    return model;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return 0;
  }
}

void __cdecl ObserveVehicleLimit(void*, void* target, void*,
                                 const float* xmm,
                                 const OriginalEntryState* original_state) noexcept {
  float applied = xmm[4];
  std::uint16_t flags = 0;
  std::uint8_t mistake = 0;
  const float cap = g_speed_demand_cap.load(std::memory_order_acquire);
  if (cap > 0.0f && std::isfinite(applied) && applied > cap) {
    applied = cap;
    g_scalar_setters_capped.fetch_add(1, std::memory_order_relaxed);
  }
  const std::uint64_t qpc = static_cast<std::uint64_t>(__rdtsc());
  ObserveModeAMotion(original_state, qpc);
  ObserveRaceFeed(target, original_state, qpc);
  bool capture_fields = false;
  if (g_deep_diagnostics.load(std::memory_order_relaxed)) {
    CaptureSetterOrigin(target, original_state, qpc);
  }
  ApplySteeringBiasProbe(target, original_state);

  const double calm = g_calm_game_drivers.load(std::memory_order_relaxed);
  bool left_to_game = !g_track_guide.racing_here();
  race_ai::core::BikePlan bike;
  RacerSeen seen;
  double road_limit = WatchRoad(original_state, qpc, &seen);
  if (!(calm > 0.0)) road_limit = -1.0;

  bool track_guided = false;
  if (g_track_guide.enabled() && std::isfinite(applied) &&
      original_state != nullptr && original_state->rdi != 0 &&
      original_state->return_address ==
          g_game_base.load(std::memory_order_acquire) + 0x01806D77ull) {
    double world_x = 0.0;
    double world_y = 0.0;
    double world_z = 0.0;
    double forward_x = 0.0;
    double forward_y = 0.0;
    double forward_z = 0.0;
    std::uint32_t car_model = 0;
    bool world_valid = false;
    bool native_targets_valid = false;
    double native_a_x = 0.0;
    double native_a_y = 0.0;
    double native_b_x = 0.0;
    double native_b_y = 0.0;
    __try {
      const auto* world = reinterpret_cast<const std::uint8_t*>(
          original_state->rdi);
      float x = 0.0f;
      float y = 0.0f;
      float z = 0.0f;
      float fx = 0.0f;
      float fy = 0.0f;
      float fz = 0.0f;
      std::memcpy(&x, world + 0x1650, sizeof(x));
      std::memcpy(&y, world + 0x1654, sizeof(y));
      std::memcpy(&z, world + 0x1658, sizeof(z));
      std::memcpy(&fx, world + 0x1660, sizeof(fx));
      std::memcpy(&fy, world + 0x1664, sizeof(fy));
      std::memcpy(&fz, world + 0x1668, sizeof(fz));
      world_x = x;
      world_y = y;
      world_z = z;
      forward_x = fx;
      forward_y = fy;
      forward_z = fz;
      world_valid = std::isfinite(world_x) && std::isfinite(world_y) &&
                    std::isfinite(world_z) && std::isfinite(forward_z);
      const auto* native = static_cast<const std::uint8_t*>(target);
      float ax = 0.0f;
      float ay = 0.0f;
      float bx = 0.0f;
      float by = 0.0f;
      std::memcpy(&ax, native + 0x210, sizeof(ax));
      std::memcpy(&ay, native + 0x214, sizeof(ay));
      std::memcpy(&bx, native + 0x2c0, sizeof(bx));
      std::memcpy(&by, native + 0x2c4, sizeof(by));
      native_targets_valid =
          std::isfinite(ax) && std::isfinite(ay) && std::isfinite(bx) &&
          std::isfinite(by) && std::abs(ax) >= 100.0f &&
          std::abs(ay) >= 100.0f && std::abs(bx) >= 100.0f &&
          std::abs(by) >= 100.0f;
      native_a_x = ax;
      native_a_y = ay;
      native_b_x = bx;
      native_b_y = by;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
      world_valid = false;
      native_targets_valid = false;
    }
    car_model = ReadCarModel(original_state->rbx);
    if (world_valid) {
      g_car_data_queue.Offer(CarDataQueue::Car{
          car_model, original_state->rbx, original_state->rdi,
          reinterpret_cast<std::uint64_t>(target)});
    }
    if (world_valid && g_see_vehicles.load(std::memory_order_relaxed)) {
      g_vehicle_watch.Look(static_cast<float>(world_x),
                           static_cast<float>(world_y), qpc);
    }
    TrackGuideDecision track_decision;
    race_ai::core::PlayerVehicleState player;
    const bool player_known = g_native_trace.player().At(
        qpc, static_cast<double>(g_tsc_hz.load(std::memory_order_relaxed)),
        &player);
    if (world_valid && g_keep_full_physics.load(std::memory_order_relaxed) &&
        !(player_known &&
          race_ai::core::IsPlayersCar(player, world_x, world_y))) {
      AskForFullPhysics(original_state->rbx,
                        race_ai::core::MayKeepFullPhysics(world_z));
    }
    if (world_valid &&
        g_track_guide.Evaluate(
            target, original_state->rbx, world_x, world_y,
            native_targets_valid, native_a_x,
            native_a_y, native_b_x, native_b_y, qpc,
            static_cast<double>(g_tsc_hz.load(std::memory_order_relaxed)),
            player_known ? &player : nullptr, car_model, &track_decision,
            race_ai::core::IsMotorcycle(ReadWheelCount(original_state->rbx),
                                        car_model),
            forward_x, forward_y,
            g_physics_records.load(std::memory_order_relaxed)
                ? ReadCarPhysics(original_state->rbx).reading.level()
                : race_ai::core::PhysicsLevel::kUnknown)) {
      left_to_game = left_to_game || track_decision.left_to_game;
      bike = track_decision.bike;
      const bool launching = g_mode_a_control.ObservePlan(
          target, original_state->rbx, world_x, world_y, world_z, forward_x,
          forward_y, forward_z, track_decision, qpc,
          static_cast<double>(g_tsc_hz.load(std::memory_order_relaxed)));
      if (launching) {
        // Still the game's car.
      } else if (ApplyTrackGuidePoints(target, track_decision)) {
        track_guided = true;
        flags |= race_ai::probe::kPolicyTrackGuided;
        g_track_guidance_applied.fetch_add(1, std::memory_order_relaxed);
        if (track_decision.in_corner) {
          flags |= race_ai::probe::kPolicyTrackCorner;
        }
        mistake = static_cast<std::uint8_t>(track_decision.mistake);
        if (track_decision.mistake ==
            race_ai::core::DrivingMistake::kTooFastEntry) {
          flags |= race_ai::probe::kPolicyTrackFastMistake;
        } else if (track_decision.mistake ==
                   race_ai::core::DrivingMistake::kTooSlowExitCompromise) {
          flags |= race_ai::probe::kPolicyTrackSlowMistake;
        }
        if (track_decision.entered_corner &&
            track_decision.mistake !=
                race_ai::core::DrivingMistake::kNone) {
          g_driver_policy_mistakes.fetch_add(1,
                                             std::memory_order_relaxed);
        }
        float guided_speed =
            static_cast<float>(track_decision.target_speed_mps);
        if (cap > 0.0f && guided_speed > cap) {
          guided_speed = cap;
        }
        if (guided_speed < applied - 1e-4f) {
          applied = guided_speed;
          flags |= race_ai::probe::kPolicyTrackSpeedCapped;
          g_track_speed_capped.fetch_add(1, std::memory_order_relaxed);
        } else if (track_decision.full_speed_control) {
          const float difference = guided_speed - applied;
          const float max_boost =
              static_cast<float>(track_decision.pace_boost_max_mps);
          float boost = track_decision.pace_trim_active
                            ? std::min(
                                  difference,
                                  std::min(max_boost,
                                           static_cast<float>(
                                               track_decision.pace_trim_mps)))
                            : std::min(
                                  difference * static_cast<float>(
                                                   track_decision.pace_boost_fraction),
                                  max_boost);
          boost = std::max(0.0f, boost);
          if (cap > 0.0f && applied + boost > cap) {
            boost = std::max(0.0f, cap - applied);
          }
          if (boost > 1e-4f) {
            applied += boost;
            flags |= race_ai::probe::kPolicyTrackSpeedCommanded;
            g_track_speed_commanded.fetch_add(1, std::memory_order_relaxed);
          }
        }
        if (track_decision.align_game_driver) {
          const double asked = g_mode_a_control.RequestedSpeed(
              reinterpret_cast<std::uint64_t>(target), qpc,
              static_cast<double>(g_tsc_hz.load(std::memory_order_relaxed)),
              false);
          if (asked >= 0.0) {
            applied = static_cast<float>(asked);
            if (cap > 0.0f && applied > cap) applied = cap;
            flags |= race_ai::probe::kPolicyTrackSpeedCommanded;
            g_track_speed_commanded.fetch_add(1, std::memory_order_relaxed);
          }
        }
      } else {
        g_track_write_failures.fetch_add(1, std::memory_order_relaxed);
      }
    }
  }

  // The game's own drivers do not see who is in front of them. Where ours do not
  // race, they are asked for no more than lets them fall in behind.
  if (road_limit >= 0.0 && left_to_game && !track_guided &&
      std::isfinite(applied)) {
    g_game_drivers_watched.fetch_add(1, std::memory_order_relaxed);
    if (applied > road_limit) {
      applied = static_cast<float>(applied + calm * (road_limit - applied));
      g_game_drivers_held.fetch_add(1, std::memory_order_relaxed);
    }
  }
  // Difficulty reaches them too, with or without a car ahead: a share of the
  // speed they usually do at this place.
  if (seen.opponent && left_to_game && !track_guided) {
    double pace = g_game_driver_pace.load(std::memory_order_relaxed);
    if (bike.active) pace = std::min(pace, bike.share);
    const double eased = EasedSpeed(original_state, seen, pace);
    if (eased >= 0.0 && std::isfinite(applied) && applied > eased) {
      applied = static_cast<float>(eased);
      g_game_drivers_eased.fetch_add(1, std::memory_order_relaxed);
    }
  }
  if (bike.active && !track_guided && std::isfinite(applied)) {
    applied = static_cast<float>(race_ai::core::HeldForWreck(applied, bike));
  }

  // Cars we are not guiding otherwise keep the speed the game gave them: ordinary
  // traffic, and races on courses we do not know. The old speed model only still runs to
  // pick samples for deep diagnostics.
  if (!track_guided && g_driver_skill.enabled() && std::isfinite(applied) &&
      g_deep_diagnostics.load(std::memory_order_relaxed)) {
    const auto decision = g_driver_skill.Evaluate(
        reinterpret_cast<std::uint64_t>(target), applied, qpc,
        &capture_fields);
    if (decision.anticipation_mps > 1e-6) flags |= kPolicyAnticipation;
    if (std::abs(decision.aggression_bias_mps) > 1e-6) flags |= kPolicyAggression;
    if (decision.corner_active) flags |= kPolicyCorner;
    if (decision.entered_corner) flags |= kPolicyCornerEntered;
    mistake = static_cast<std::uint8_t>(decision.mistake);
    if (mistake == 1) flags |= kPolicyMistakeFast;
    if (mistake == 2) flags |= kPolicyMistakeSlow;
  }
  if (capture_fields && g_deep_diagnostics.load(std::memory_order_relaxed)) {
    g_native_trace.ObserveVehicleFields(target, qpc);
  }
  g_native_trace.ObserveScalarSetter(
      static_cast<std::uint32_t>(hook_sites::kVehicleLimitSetterRva), target,
      xmm, applied, flags, mistake);
  if (applied != xmm[4]) const_cast<float*>(xmm)[4] = applied;
}

void __cdecl ObserveVehicleScalar(void*, void* target, void*,
                                  const float* xmm,
                                  const OriginalEntryState*) noexcept {
  g_native_trace.ObserveScalarSetter(
      static_cast<std::uint32_t>(hook_sites::kVehicleScalarSetterRva), target,
      xmm, xmm[4]);
}

void __cdecl ObserveModeACall(void* site, void* arg0, void* arg1,
                              const float* xmm,
                              const OriginalEntryState* state) noexcept {
  if (site == nullptr || state == nullptr || xmm == nullptr) return;
  const std::uint64_t game_base =
      g_game_base.load(std::memory_order_acquire);
  if (game_base == 0) return;
  const std::uint64_t rva =
      reinterpret_cast<std::uint64_t>(site) - game_base;
  std::uint32_t site_id = 0;
  if (rva == hook_sites::kRaceUpdateModeARva) {
    site_id = 0;
  } else if (rva == hook_sites::kRacePhase1ModeARva) {
    site_id = 1;
  } else if (rva == hook_sites::kRacePhase0ModeARva) {
    site_id = 2;
  } else if (rva == hook_sites::kForceHelperModeARva) {
    site_id = 3;
  } else if (rva == hook_sites::kSpeedApplyModeARva) {
    site_id = 4;
  } else if (rva == hook_sites::kSpeedCommitModeARva) {
    site_id = 5;
  } else if (rva == hook_sites::kControlCoreModeARva) {
    site_id = 6;
  } else if (rva == hook_sites::kControllerUpdateModeARva) {
    site_id = 8;
  } else if (rva == hook_sites::kDriveOutputAModeARva) {
    site_id = 9;
  } else if (rva == hook_sites::kDriveOutputBModeARva) {
    site_id = 10;
  } else if (rva == hook_sites::kDriveOutputFlagModeARva) {
    site_id = 11;
  } else {
    return;
  }
  const std::uint64_t qpc = static_cast<std::uint64_t>(__rdtsc());
  const double tsc_hz =
      static_cast<double>(g_tsc_hz.load(std::memory_order_relaxed));
  const std::uint64_t period = static_cast<std::uint64_t>(tsc_hz * 0.05);
  const std::uint64_t key =
      arg0 != nullptr ? reinterpret_cast<std::uint64_t>(arg0)
                      : reinterpret_cast<std::uint64_t>(arg1);
  if (g_mode_a_capture.load(std::memory_order_acquire) &&
      g_mode_a_gate.Due(site_id, key, qpc, period)) {
    ModeACallEvent event;
    event.qpc = qpc;
    event.site_id = site_id;
    event.arg0 = reinterpret_cast<std::uint64_t>(arg0);
    event.arg1 = reinterpret_cast<std::uint64_t>(arg1);
    event.return_address = state->return_address;
    event.caller_rsp = state->rsp;
    event.registers[0] = state->rax;
    event.registers[1] = state->rbx;
    event.registers[2] = state->rcx;
    event.registers[3] = state->rdx;
    event.registers[4] = state->rsi;
    event.registers[5] = state->rdi;
    event.registers[6] = state->r8;
    event.registers[7] = state->r9;
    for (std::size_t index = 0; index < 24; ++index) {
      event.xmm[index] = xmm[index];
    }
    __try {
      const auto* stack = reinterpret_cast<const std::uint8_t*>(state->rsp);
      for (std::size_t index = 0; index < 8; ++index) {
        std::memcpy(&event.stack[index], stack + 0x20 + index * 8,
                    sizeof(std::uint64_t));
      }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
      for (std::uint64_t& value : event.stack) value = 0;
    }
    g_mode_a_ring.Push(event);
    g_mode_a_site_events[site_id].fetch_add(1, std::memory_order_relaxed);
  }
  if (g_mode_a_control.enabled() && site_id == 4) {
    g_mode_a_control.ApplyRequest(const_cast<float*>(xmm), state, qpc, tsc_hz,
                                  game_base);
  } else if (g_mode_a_control.enabled()) {
    PedalVisit visit;
    g_mode_a_control.Apply(site_id, arg0, const_cast<float*>(xmm), state, qpc,
                           tsc_hz, game_base, site_id == 9 ? &visit : nullptr);
    if (site_id == 9) {
      g_speed_help.Visit(&visit, qpc, tsc_hz);
      g_gear_watch.Visit(visit, qpc, tsc_hz);
    }
  }
}

// The hooked control functions usually receive a vehicle or task pointer rather
// than the world-motion anchor. Record the anchor alongside its vehicle at the
// same sampling rate so each call-site capture can be aligned to measured yaw
// and acceleration without guessing which pointer owns the motion data.
void ObserveModeAMotion(const OriginalEntryState* state,
                        std::uint64_t qpc) noexcept {
  if (state == nullptr || state->rbx == 0 || state->rdi == 0 ||
      !g_mode_a_capture.load(std::memory_order_acquire)) {
    return;
  }
  const std::uint64_t game_base =
      g_game_base.load(std::memory_order_acquire);
  if (game_base == 0 ||
      state->return_address != game_base + 0x01806D77ull) {
    return;
  }
  const double tsc_hz =
      static_cast<double>(g_tsc_hz.load(std::memory_order_relaxed));
  const std::uint64_t period =
      static_cast<std::uint64_t>(tsc_hz * 0.05);
  if (!g_mode_a_gate.Due(7, state->rbx, qpc, period)) return;

  float values[6] = {};
  __try {
    const auto* world =
        reinterpret_cast<const std::uint8_t*>(state->rdi);
    std::memcpy(&values[0], world + 0x1650, sizeof(float));
    std::memcpy(&values[1], world + 0x1654, sizeof(float));
    std::memcpy(&values[2], world + 0x1658, sizeof(float));
    std::memcpy(&values[3], world + 0x1660, sizeof(float));
    std::memcpy(&values[4], world + 0x1664, sizeof(float));
    std::memcpy(&values[5], world + 0x1668, sizeof(float));
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return;
  }
  bool finite = true;
  for (float value : values) {
    finite = finite && std::isfinite(value);
  }
  const float heading_norm = std::sqrt(values[3] * values[3] +
                                       values[4] * values[4]);
  if (!finite || heading_norm < 0.25f || heading_norm > 4.0f) return;

  ModeACallEvent event;
  event.qpc = qpc;
  event.site_id = 7;
  event.arg0 = state->rbx;
  event.arg1 = state->rdi;
  event.return_address = state->return_address;
  event.caller_rsp = state->rsp;
  event.registers[0] = state->rax;
  event.registers[1] = state->rbx;
  event.registers[2] = state->rcx;
  event.registers[3] = state->rdx;
  event.registers[4] = state->rsi;
  event.registers[5] = state->rdi;
  event.registers[6] = state->r8;
  event.registers[7] = state->r9;
  for (std::size_t index = 0; index < 6; ++index) {
    event.xmm[index] = values[index];
  }
  g_mode_a_ring.Push(event);
  g_mode_a_site_events[7].fetch_add(1, std::memory_order_relaxed);
}

std::wstring ModuleDirectory() {
  std::array<wchar_t, 32768> path{};
  const DWORD size = GetModuleFileNameW(g_module, path.data(),
                                        static_cast<DWORD>(path.size()));
  if (size == 0 || size >= path.size()) {
    return L".";
  }
  std::wstring result(path.data(), size);
  const std::size_t slash = result.find_last_of(L"\\/");
  return slash == std::wstring::npos ? L"." : result.substr(0, slash);
}

// Length of the start-up log when races are not recorded (keepLogs).
constexpr int kShortLogLines = 2000;

class LogFile final {
 public:
  bool Open(const std::wstring& path) {
    handle_ = CreateFileW(path.c_str(), GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    return handle_ != INVALID_HANDLE_VALUE;
  }

  // Goes on with a file that was closed.
  bool Continue(const wchar_t* path) {
    handle_ = CreateFileW(path, FILE_APPEND_DATA,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                          OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    return handle_ != INVALID_HANDLE_VALUE;
  }

  ~LogFile() {
    if (handle_ != INVALID_HANDLE_VALUE) {
      if (unflushed_ != 0) {
        FlushFileBuffers(handle_);
      }
      CloseHandle(handle_);
    }
  }

  // Writes no more than this many further lines; below 0 as many as come.
  void EndAfter(int lines) { left_ = lines; }
  // Leaves it to Windows when lines reach the disk. They are safe from a crash
  // of the game either way.
  void Unhurried() { unhurried_ = true; }
  void Close() {
    if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    handle_ = INVALID_HANDLE_VALUE;
    unflushed_ = 0;
  }
  [[nodiscard]] std::uint64_t written_bytes() const noexcept { return bytes_; }

  void Line(const char* text) {
    if (handle_ == INVALID_HANDLE_VALUE || left_ == 0) {
      return;
    }
    if (left_ > 0) --left_;
    SYSTEMTIME now{};
    GetSystemTime(&now);
    char prefix[48];
    std::snprintf(prefix, sizeof(prefix), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ ",
                  now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
                  now.wSecond, now.wMilliseconds);
    DWORD written = 0;
    WriteFile(handle_, prefix, static_cast<DWORD>(std::strlen(prefix)), &written,
              nullptr);
    WriteFile(handle_, text, static_cast<DWORD>(std::strlen(text)), &written,
              nullptr);
    WriteFile(handle_, "\r\n", 2, &written, nullptr);
    bytes_ += std::strlen(prefix) + std::strlen(text) + 2u;
    if (unhurried_) return;
    // Native reads can arrive at several thousand per second during a race.
    // Flushing every line made the writer fall behind the ring. Flush markers
    // and heartbeats immediately, and native traffic in bounded batches.
    ++unflushed_;
    if ((std::strncmp(text, "native kind=", 12) != 0 &&
         std::strncmp(text, "burst_call ", 11) != 0 &&
         std::strncmp(text, "drive_cmd ", 10) != 0 &&
         std::strncmp(text, "float_setter ", 13) != 0) ||
        unflushed_ >= 4096) {
      FlushFileBuffers(handle_);
      unflushed_ = 0;
    }
  }

 private:
  HANDLE handle_ = INVALID_HANDLE_VALUE;
  std::size_t unflushed_ = 0;
  int left_ = -1;  // Lines still to be written, or as many as come.
  bool unhurried_ = false;
  std::uint64_t bytes_ = 0;
};

// Reads the running game's memory without being able to disturb it.
std::size_t CopyGameMemory(std::uint64_t address, void* out,
                           std::size_t bytes) noexcept {
  if (address < 0x10000ull || address >= 0x00007fffffff0000ull) return 0;
  MEMORY_BASIC_INFORMATION info{};
  if (VirtualQuery(reinterpret_cast<const void*>(address), &info,
                   sizeof(info)) == 0 ||
      info.State != MEM_COMMIT ||
      (info.Protect != PAGE_READWRITE && info.Protect != PAGE_READONLY)) {
    return 0;
  }
  const std::uint64_t end =
      reinterpret_cast<std::uint64_t>(info.BaseAddress) + info.RegionSize;
  bytes = static_cast<std::size_t>(
      std::min<std::uint64_t>(bytes, end - address));
  SIZE_T copied = 0;
  if (!ReadProcessMemory(GetCurrentProcess(),
                         reinterpret_cast<const void*>(address), out, bytes,
                         &copied)) {
    return 0;
  }
  return copied;
}

class BinaryLogFile final {
 public:
  bool Open(const std::wstring& path) {
    handle_ = CreateFileW(path.c_str(), GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    return handle_ != INVALID_HANDLE_VALUE;
  }

  bool Write(const void* data, std::size_t bytes) {
    if (handle_ == INVALID_HANDLE_VALUE || data == nullptr || bytes == 0) {
      return false;
    }
    const auto* cursor = static_cast<const std::uint8_t*>(data);
    while (bytes != 0) {
      const DWORD chunk = static_cast<DWORD>(
          std::min<std::size_t>(bytes, 1024u * 1024u));
      DWORD written = 0;
      if (!WriteFile(handle_, cursor, chunk, &written, nullptr) ||
          written != chunk) {
        failed_ = true;
        return false;
      }
      cursor += chunk;
      bytes -= chunk;
      written_bytes_ += chunk;
    }
    return true;
  }

  bool Flush() {
    if (handle_ == INVALID_HANDLE_VALUE || failed_) {
      return !failed_;
    }
    return FlushFileBuffers(handle_) != FALSE;
  }

  std::uint64_t written_bytes() const noexcept { return written_bytes_; }
  bool failed() const noexcept { return failed_; }

  void Close() {
    if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    handle_ = INVALID_HANDLE_VALUE;
  }

  ~BinaryLogFile() {
    if (handle_ != INVALID_HANDLE_VALUE) {
      if (!failed_ && written_bytes_ != 0) {
        FlushFileBuffers(handle_);
      }
      CloseHandle(handle_);
    }
  }

 private:
  HANDLE handle_ = INVALID_HANDLE_VALUE;
  std::uint64_t written_bytes_ = 0;
  bool failed_ = false;
};

// What is recorded of the races while the player's switch for a problem report
// is on: the same three files as for our own tests, in a folder of their own.
struct ReportRecording {
  LogFile guide;
  LogFile control;
  BinaryLogFile cars;

  bool Open(const std::filesystem::path& folder, std::uint64_t tsc_hz) {
    const auto header = race_ai::core::RecordingHeader(tsc_hz);
    if (!guide.Open((folder / L"track_guide.log").wstring()) ||
        !control.Open((folder / L"mode_a_control.log").wstring()) ||
        !cars.Open((folder / L"track_recording.bin").wstring()) ||
        !cars.Write(header.data(), header.size())) {
      return false;
    }
    guide.Unhurried();
    control.Unhurried();
    return true;
  }
  [[nodiscard]] std::uint64_t bytes() const noexcept {
    return guide.written_bytes() + control.written_bytes() +
           cars.written_bytes();
  }
};

// The time as it stands in the name of a report.
std::string ReportStamp() {
  SYSTEMTIME now{};
  GetSystemTime(&now);
  char text[40];
  std::snprintf(text, sizeof(text), "%04u-%02u-%02u-%02u%02u%02u", now.wYear,
                now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
  return text;
}

struct Weather {
  float rain = 0.0f;
  float road = 0.0f;
  float puddles = 0.0f;
};

Weather ReadWeather() noexcept {
  Weather weather;
  const std::uint64_t base = g_game_base.load(std::memory_order_acquire);
  if (base == 0) return weather;
  CopyLive(base + hook_sites::kRainLevelRva, &weather.rain, sizeof(float));
  CopyLive(base + hook_sites::kRoadWetnessRva, &weather.road, sizeof(float));
  CopyLive(base + hook_sites::kPuddlesRva, &weather.puddles, sizeof(float));
  return weather;
}

// Once a second, the raw data of a racing car's wheels, and of the car itself. The
// game's single figure for a car's grip leaves the weather out; what a tyre holds
// is in here, and the ground it stands on at the start of it.
class WheelDataFile final {
 public:
  static constexpr std::size_t kWheels = 4;
  static constexpr std::uint32_t kWheelFrom = 0u;
  static constexpr std::uint32_t kWheelBytes = 0x13e0u;
  // The car's object, its record of simulation, and that of its wheels.
  static constexpr std::uint32_t kCarBytes = 0x1400u;
  static constexpr std::uint32_t kPhysicsBytes = 0x100u;
  static constexpr std::uint32_t kWheelsBytes = 0x300u;

  bool Open(const std::wstring& path, std::uint64_t ticks_per_sec) {
    if (!file_.Open(path)) return false;
    struct {
      char magic[8] = {'R', 'A', 'I', 'W', 'H', 'L', '0', '2'};
      std::uint32_t record_bytes = sizeof(Record);
      std::uint32_t wheel_from = kWheelFrom;
      std::uint32_t wheel_bytes = kWheelBytes;
      std::uint32_t wheels = kWheels;
      std::uint64_t ticks_per_sec = 0;
    } header;
    static_assert(sizeof(header) == 32);
    header.ticks_per_sec = ticks_per_sec;
    return file_.Write(&header, sizeof(header));
  }

  void Save(std::uint64_t vehicle, bool players, const Weather& weather,
            std::uint64_t qpc) {
    const std::uint64_t part = FindCarPart(vehicle, kWheelsPart);
    std::uint64_t wheels[kWheels] = {};
    std::uint64_t list = 0;
    std::int32_t count = 0;
    if (part == 0 || !CopyLive(part + 0x94, &count, sizeof(count)) ||
        count < 1 || count > 16 || !CopyLive(part + 0x98, &list, sizeof(list))) {
      return;
    }
    record_ = Record{};
    const std::size_t taken =
        std::min<std::size_t>(kWheels, static_cast<std::size_t>(count));
    if (!CopyLive(list, wheels, taken * sizeof(std::uint64_t))) return;
    for (std::size_t index = 0; index < taken; ++index) {
      if (!CopyLive(wheels[index] + kWheelFrom, record_.wheel[index],
                    kWheelBytes)) {
        return;
      }
    }
    record_.qpc = qpc;
    record_.vehicle = vehicle;
    record_.model = ReadCarModel(vehicle);
    CopyLive(vehicle + 0x9c, &record_.entity, sizeof(record_.entity));
    record_.wheels = static_cast<std::uint32_t>(count);
    record_.players = players ? 1u : 0u;
    record_.physics =
        race_ai::core::PackPhysics(ReadCarPhysics(vehicle).reading);
    record_.weather = weather;
    CopyLive(vehicle, record_.car, kCarBytes);
    if (const std::uint64_t physics = FindCarPart(vehicle, kPhysicsPart)) {
      CopyLive(physics, record_.simulation, kPhysicsBytes);
    }
    CopyLive(part, record_.axles, kWheelsBytes);
    file_.Write(&record_, sizeof(record_));
  }

 private:
  struct Record {
    std::uint64_t qpc = 0;
    std::uint64_t vehicle = 0;
    std::uint32_t model = 0;
    std::uint32_t entity = 0;
    std::uint32_t wheels = 0;
    std::uint32_t players = 0;
    std::uint64_t physics = 0;
    Weather weather;
    std::uint32_t reserved[3] = {};
    std::uint8_t wheel[kWheels][kWheelBytes] = {};
    std::uint8_t car[kCarBytes] = {};
    std::uint8_t simulation[kPhysicsBytes] = {};
    std::uint8_t axles[kWheelsBytes] = {};
  };
  static_assert(sizeof(Record) == 64 + kWheels * kWheelBytes + kCarBytes +
                                      kPhysicsBytes + kWheelsBytes);

  BinaryLogFile file_;
  Record record_;
};

// Saves what the game knows about a car: the objects it is built from, and
// everything those point at. Somewhere in there are the handling figures the
// rental screen shows.
class CarDataFile final {
 public:
  static constexpr std::uint64_t kMaximumBytes = 96ull * 1024 * 1024;

  explicit CarDataFile(const std::wstring& path) {
    if (file_.Open(path)) file_.Write("RAICAR01", 8);
  }

  // Returns the number of memory blocks written.
  std::size_t Save(const CarDataQueue::Car& car) {
    struct Root {
      std::uint32_t id;
      std::uint64_t address;
      std::size_t bytes;
    };
    const auto pointer = [](std::uint64_t address) {
      std::uint64_t value = 0;
      return CopyGameMemory(address, &value, sizeof(value)) == sizeof(value)
                 ? value
                 : 0;
    };
    const Root roots[] = {
        {1, pointer(car.vehicle + 0x20), 0x2000},
        {2, pointer(car.vehicle + 0x80), 0x2000},
        {3, car.vehicle, 0x4000},
        {4, car.world, 0x8000},
        {5, car.controller, 0x1000},
    };
    std::size_t blocks = 0;
    std::vector<std::uint8_t> root_bytes;
    std::vector<std::uint8_t> bytes(kBlockBytes);
    for (const Root& root : roots) {
      root_bytes.assign(root.bytes, 0);
      const std::size_t size =
          CopyGameMemory(root.address, root_bytes.data(), root.bytes);
      if (size == 0 || !Write(car.model, root.id, root.address, 0xFFFFFFFFu,
                              root_bytes.data(), size)) {
        continue;
      }
      ++blocks;
      for (std::size_t offset = 0; offset + 8 <= size; offset += 8) {
        std::uint64_t value = 0;
        std::memcpy(&value, root_bytes.data() + offset, sizeof(value));
        if (value < 0x10000ull || value >= 0x00007fffffff0000ull ||
            (value & 7u) != 0) {
          continue;
        }
        // The link is worth saving even if the block already was.
        const bool known = !seen_.insert(value).second;
        const std::size_t copied =
            known ? 0 : CopyGameMemory(value, bytes.data(), kBlockBytes);
        if (!known && copied == 0) continue;
        if (Write(car.model, root.id, value,
                  static_cast<std::uint32_t>(offset), bytes.data(), copied)) {
          ++blocks;
        }
      }
    }
    file_.Flush();
    return blocks;
  }

 private:
  static constexpr std::size_t kBlockBytes = 0x400;

  bool Write(std::uint32_t model, std::uint32_t root, std::uint64_t address,
             std::uint32_t parent_offset, const void* data, std::size_t size) {
    if (file_.written_bytes() + size + 32 > kMaximumBytes) return false;
    struct Header {
      std::uint32_t magic;
      std::uint32_t model;
      std::uint32_t root;
      std::uint32_t parent_offset;
      std::uint64_t address;
      std::uint32_t size;
      std::uint32_t reserved;
    } header{0x44524143u, model, root, parent_offset, address,
             static_cast<std::uint32_t>(size), 0u};
    return file_.Write(&header, sizeof(header)) &&
           (size == 0 || file_.Write(data, size));
  }

  BinaryLogFile file_;
  std::unordered_set<std::uint64_t> seen_;
};

#pragma pack(push, 1)
struct VehicleFieldFileHeader {
  char magic[8];
  std::uint32_t version;
  std::uint32_t record_size;
  std::uint32_t prefix_size;
  std::uint32_t sample_period_ticks;
  std::uint64_t tsc_hz;
};

struct VehicleEntityFileHeader {
  char magic[8];
  std::uint32_t version;
  std::uint32_t record_size;
  std::uint32_t vehicle_bytes;
  std::uint32_t task_bytes;
  std::uint32_t sample_period_ticks;
  std::uint32_t reserved;
  std::uint64_t tsc_hz;
};

struct OriginObjectFileHeader {
  char magic[8];
  std::uint32_t version;
  std::uint32_t record_size;
  std::uint32_t object_bytes;
  std::uint32_t reserved;
  std::uint64_t tsc_hz;
};

struct ModeAFileHeader {
  char magic[8];
  std::uint32_t version;
  std::uint32_t record_size;
  std::uint32_t capacity;
  std::uint32_t reserved;
  std::uint64_t tsc_hz;
};
#pragma pack(pop)

static_assert(sizeof(VehicleFieldFileHeader) == 32,
              "vehicle field file header must stay fixed-size");
static_assert(sizeof(VehicleFieldSample) == 2064,
              "vehicle field snapshot must stay fixed-size");
static_assert(sizeof(VehicleEntityFileHeader) == 40,
              "vehicle entity file header must stay fixed-size");
static_assert(sizeof(VehicleEntitySample) == 10280,
              "vehicle entity snapshot must stay fixed-size");
static_assert(sizeof(OriginObjectFileHeader) == 32,
              "origin object file header must stay fixed-size");
static_assert(sizeof(ModeAFileHeader) == 32,
              "Mode A file header must stay fixed-size");
static_assert(sizeof(OriginObjectSample) == 8224,
              "origin object snapshot must stay fixed-size");
static_assert(sizeof(WideVehicleBodySample) == 65552,
              "wide vehicle body snapshot must stay fixed-size");

VehicleFieldFileHeader MakeVehicleFieldHeader() {
  VehicleFieldFileHeader header{};
  std::memcpy(header.magic, "RAIVF001", sizeof(header.magic));
  header.version = 1;
  header.record_size = sizeof(VehicleFieldSample);
  header.prefix_size = race_ai::probe::NativeTrace::kVehicleFieldPrefixBytes;
  header.sample_period_ticks =
      static_cast<std::uint32_t>(kVehicleFieldSamplePeriodTicks);
  header.tsc_hz = kVehicleFieldTscHz;
  return header;
}

VehicleEntityFileHeader MakeVehicleEntityHeader() {
  VehicleEntityFileHeader header{};
  std::memcpy(header.magic, "RAIVE001", sizeof(header.magic));
  header.version = 1;
  header.record_size = sizeof(VehicleEntitySample);
  header.vehicle_bytes =
      race_ai::probe::NativeTrace::kVehicleEntityVehicleBytes;
  header.task_bytes = race_ai::probe::NativeTrace::kVehicleEntityTaskBytes;
  header.sample_period_ticks =
      static_cast<std::uint32_t>(kVehicleFieldSamplePeriodTicks);
  header.tsc_hz = kVehicleFieldTscHz;
  return header;
}

OriginObjectFileHeader MakeOriginObjectHeader() {
  OriginObjectFileHeader header{};
  std::memcpy(header.magic, "RAIOBJ01", sizeof(header.magic));
  header.version = 1;
  header.record_size = sizeof(OriginObjectSample);
  header.object_bytes = race_ai::probe::NativeTrace::kOriginObjectBytes;
  header.tsc_hz = kVehicleFieldTscHz;
  return header;
}

OriginObjectFileHeader MakeWideVehicleBodyHeader() {
  OriginObjectFileHeader header{};
  std::memcpy(header.magic, "RAIWIDE1", sizeof(header.magic));
  header.version = 1;
  header.record_size = sizeof(WideVehicleBodySample);
  header.object_bytes = race_ai::probe::NativeTrace::kWideVehicleBodyBytes;
  header.tsc_hz = kVehicleFieldTscHz;
  return header;
}

ModeAFileHeader MakeModeAHeader() {
  ModeAFileHeader header{};
  std::memcpy(header.magic, "RAMODEA1", sizeof(header.magic));
  header.version = 1;
  header.record_size = sizeof(ModeACallEvent);
  header.capacity = static_cast<std::uint32_t>(ModeARing::kCapacity);
  header.tsc_hz = kVehicleFieldTscHz;
  return header;
}

class BurstLogger final {
 public:
  explicit BurstLogger(LogFile* log) : log_(log) {}

  void Poll(NativeTrace* trace) {
    std::array<BurstCall, 512> calls{};
    for (;;) {
      const std::size_t count = trace->DrainCalls(calls.data(), calls.size());
      if (count == 0) {
        break;
      }
      for (std::size_t i = 0; i < count; ++i) {
        recent_.push_back({calls[i], false});
        ++captured_calls_;
      }
    }

    std::array<BurstTrigger, 64> triggers{};
    for (;;) {
      const std::size_t count =
          trace->DrainTriggers(triggers.data(), triggers.size());
      if (count == 0) {
        break;
      }
      for (std::size_t i = 0; i < count; ++i) {
        AddTrigger(triggers[i]);
      }
    }

    for (PendingCall& pending : recent_) {
      if (pending.written) {
        continue;
      }
      bool selected = false;
      for (const BurstRange& range : ranges_) {
        if (pending.call.qpc >= range.start && pending.call.qpc <= range.end) {
          selected = true;
          break;
        }
      }
      if (selected) {
        WriteCall(pending.call);
        pending.written = true;
        ++written_calls_;
      }
    }

    const std::uint64_t now = static_cast<std::uint64_t>(__rdtsc());
    constexpr std::uint64_t kTscHz = 3792000000ull;
    while (!ranges_.empty() &&
           now > ranges_.front().end + kTscHz / 8) {
      ranges_.pop_front();
    }
    while (!recent_.empty() &&
           now > recent_.front().call.qpc + 2 * kTscHz) {
      if (!recent_.front().written) {
        ++expired_unmatched_calls_;
      }
      recent_.pop_front();
    }
  }

  void Finish(NativeTrace* trace) {
    Poll(trace);
    if (log_ == nullptr) {
      return;
    }
    char line[256];
    std::snprintf(
        line, sizeof(line),
        "burst_stop captured_calls=%llu written_calls=%llu triggers=%llu "
        "expired_unmatched=%llu trigger_dropped=%llu",
        static_cast<unsigned long long>(captured_calls_),
        static_cast<unsigned long long>(written_calls_),
        static_cast<unsigned long long>(triggers_),
        static_cast<unsigned long long>(expired_unmatched_calls_),
        static_cast<unsigned long long>(trace->burst_trigger_dropped()));
    log_->Line(line);
  }

 private:
  struct BurstRange {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
  };

  struct PendingCall {
    BurstCall call{};
    bool written = false;
  };

  void AddTrigger(const BurstTrigger& trigger) {
    ++triggers_;
    constexpr std::uint64_t kTscHz = 3792000000ull;
    std::uint64_t before = 0;
    std::uint64_t after = 0;
    const char* name = "unknown";
    if (trigger.kind == static_cast<std::uint16_t>(
                           BurstTriggerKind::kCoordinateJump)) {
      before = kTscHz * 4 / 10;
      after = kTscHz * 12 / 10;
      name = "coordinate_jump";
    } else {
      before = kTscHz / 10;
      after = kTscHz / 10;
      name = "rubber_params";
    }
    char line[256];
    std::snprintf(
        line, sizeof(line),
        "burst_trigger kind=%s qpc=%llu entity=0x%llX handler=0x%08X "
        "metres=%.4f elapsed_ticks=%u",
        name, static_cast<unsigned long long>(trigger.qpc),
        static_cast<unsigned long long>(trigger.entity), trigger.handler_rva,
        trigger.metres, trigger.elapsed_ticks);
    if (log_ != nullptr) {
      log_->Line(line);
    }

    BurstRange range{trigger.qpc > before ? trigger.qpc - before : 0,
                     trigger.qpc + after};
    for (BurstRange& existing : ranges_) {
      if (range.start <= existing.end && range.end >= existing.start) {
        existing.start = std::min(existing.start, range.start);
        existing.end = std::max(existing.end, range.end);
        return;
      }
    }
    ranges_.push_back(range);
  }

  void WriteCall(const BurstCall& call) noexcept {
    if (log_ == nullptr) {
      return;
    }
    char line[1024];
    int used = std::snprintf(
        line, sizeof(line),
        "burst_call seq=%llu qpc=%llu handler=0x%08X label=%s src=0x%08X "
        "sthr=%u osthr=%u argc=%u",
        static_cast<unsigned long long>(call.sequence),
        static_cast<unsigned long long>(call.qpc), call.handler_rva,
        call.kind == 0
            ? "unknown"
            : race_ai::probe::NativeKindName(
                  static_cast<NativeKind>(call.kind)),
        call.source_script, call.source_thread, call.os_thread,
        call.arg_count);
    if (used < 0 || static_cast<std::size_t>(used) >= sizeof(line)) {
      return;
    }
    for (unsigned i = 0; i < call.arg_count; ++i) {
      const int added = std::snprintf(
          line + used, sizeof(line) - static_cast<std::size_t>(used),
          " a%u=0x%llX", i, static_cast<unsigned long long>(call.args[i]));
      if (added < 0 || static_cast<std::size_t>(used + added) >= sizeof(line)) {
        break;
      }
      used += added;
    }
    for (unsigned i = 0; i < 4 && static_cast<std::size_t>(used) < sizeof(line);
         ++i) {
      const int added = std::snprintf(
          line + used, sizeof(line) - static_cast<std::size_t>(used),
          " r%u=0x%llX", i, static_cast<unsigned long long>(call.result[i]));
      if (added < 0 || static_cast<std::size_t>(used + added) >= sizeof(line)) {
        break;
      }
      used += added;
    }
    log_->Line(line);
  }

  LogFile* log_ = nullptr;
  std::deque<PendingCall> recent_;
  std::deque<BurstRange> ranges_;
  std::uint64_t captured_calls_ = 0;
  std::uint64_t written_calls_ = 0;
  std::uint64_t triggers_ = 0;
  std::uint64_t expired_unmatched_calls_ = 0;
};

std::uint64_t CalibrateTscHz() {
  LARGE_INTEGER frequency{};
  LARGE_INTEGER start{};
  LARGE_INTEGER end{};
  QueryPerformanceFrequency(&frequency);
  const std::uint64_t tsc_start = __rdtsc();
  QueryPerformanceCounter(&start);
  Sleep(50);
  QueryPerformanceCounter(&end);
  const std::uint64_t tsc_end = __rdtsc();
  const std::uint64_t elapsed = static_cast<std::uint64_t>(end.QuadPart - start.QuadPart);
  return elapsed == 0 ? 0 : (tsc_end - tsc_start) *
      static_cast<std::uint64_t>(frequency.QuadPart) / elapsed;
}

std::uint64_t UnixTimeMillis() {
  FILETIME file_time{};
  GetSystemTimePreciseAsFileTime(&file_time);
  ULARGE_INTEGER value{};
  value.LowPart = file_time.dwLowDateTime;
  value.HighPart = file_time.dwHighDateTime;
  constexpr std::uint64_t kUnixEpochInFileTime = 116444736000000000ull;
  return value.QuadPart < kUnixEpochInFileTime
             ? 0
             : (value.QuadPart - kUnixEpochInFileTime) / 10000ull;
}

bool ReadProcessBlock(std::uint64_t address, void* out, std::size_t size) {
  SIZE_T read = 0;
  return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
                           out, size, &read) != FALSE && read == size;
}

struct CodeFingerprint {
  std::uint64_t rva;
  const std::uint8_t* bytes;
  std::size_t size;
  // A known launcher-written form of the same bytes, if there is one.
  const std::uint8_t* alternate = nullptr;
  std::size_t alternate_size = 0;
};

constexpr std::uint8_t kGetGameTimer[] = {
    0x56, 0x48, 0x83, 0xec, 0x20, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xce, 0x78, 0x14};
constexpr std::uint8_t kRubberBandingSet[] = {
    0x56, 0x57, 0x48, 0x83, 0xec, 0x28, 0x83, 0x79, 0x10,
    0x00, 0x48, 0x89, 0xce, 0x78, 0x2e};
constexpr std::uint8_t kDriverAbility[] = {
    0x56, 0x48, 0x83, 0xec, 0x40, 0xc5, 0xf8, 0x29, 0x74, 0x24,
    0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xce, 0x78, 0x5b};
constexpr std::uint8_t kDriveToCoord[] = {
    0x56, 0x57, 0x48, 0x83, 0xec, 0x78, 0x83, 0x79, 0x10,
    0x00, 0x48, 0x89, 0xcf, 0x78, 0x7c};

constexpr CodeFingerprint kFingerprints[] = {
    {kScriptTickRva, kScriptTickPrologue, sizeof(kScriptTickPrologue)},
    {0x03e85810u, kGetGameTimer, sizeof(kGetGameTimer)},
    {0x04a8c870u, kRubberBandingSet, sizeof(kRubberBandingSet)},
    {0x04bd6770u, kDriverAbility, sizeof(kDriverAbility)},
    {0x044c9120u, kDriveToCoord, sizeof(kDriveToCoord)},
    {kNativeCallRva, kNativeCallSequence, sizeof(kNativeCallSequence),
     kNativeCallSequenceZeroed, sizeof(kNativeCallSequenceZeroed)},
    {hook_sites::kDriveCommandRva, hook_sites::kDriveCommandPrologue,
     sizeof(hook_sites::kDriveCommandPrologue)},
    {hook_sites::kVehicleLimitSetterRva,
     hook_sites::kVehicleLimitSetterPrologue,
     sizeof(hook_sites::kVehicleLimitSetterPrologue)},
    {hook_sites::kVehicleScalarSetterRva,
     hook_sites::kVehicleScalarSetterPrologue,
     sizeof(hook_sites::kVehicleScalarSetterPrologue)},
};

// Another mod may have hooked some of these before us: then a jump stands there.
// Anything else means another build, or one that is not all in memory yet.
constexpr std::size_t kMostHookedFingerprints = 3;

// `hooked`, if given, gets those places, for the log.
bool MatchesBuildFingerprints(std::uint64_t base, std::string* hooked = nullptr) {
  std::uint8_t bytes[32] = {};
  std::size_t jumps = 0;
  for (const CodeFingerprint& fingerprint : kFingerprints) {
    const std::uint64_t address = base + fingerprint.rva;
    if (!ReadProcessBlock(address, bytes, sizeof(bytes))) return false;
    if (std::memcmp(bytes, fingerprint.bytes, fingerprint.size) == 0) continue;
    if (fingerprint.alternate != nullptr &&
        fingerprint.alternate_size == fingerprint.size &&
        std::memcmp(bytes, fingerprint.alternate, fingerprint.size) == 0) {
      continue;
    }
    if (++jumps > kMostHookedFingerprints ||
        !InlineDetour::IsJump(address, bytes, sizeof(bytes))) {
      return false;
    }
    if (hooked == nullptr) continue;
    char place[24];
    std::snprintf(place, sizeof(place), " 0x%llX",
                  static_cast<unsigned long long>(fingerprint.rva));
    *hooked += place;
  }
  return true;
}

bool ReadLivePe(std::uint64_t base, PeEvidence* evidence) {
  std::uint8_t dos[0x40];
  if (!ReadProcessBlock(base, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') {
    return false;
  }
  std::uint32_t pe_offset = 0;
  std::memcpy(&pe_offset, dos + 0x3c, 4);
  std::uint8_t nt[24];
  if (!ReadProcessBlock(base + pe_offset, nt, sizeof(nt)) ||
      nt[0] != 'P' || nt[1] != 'E' || nt[2] != 0 || nt[3] != 0) {
    return false;
  }
  const std::uint64_t optional = base + pe_offset + 24;
  // As far as the debug directory, the seventh of those behind the first 112 bytes.
  std::uint8_t fields[112 + 7 * 8];
  if (!ReadProcessBlock(optional, fields, sizeof(fields))) {
    return false;
  }
  if (fields[0] != 0x0b || fields[1] != 0x02) {
    return false;
  }
  PeEvidence result;
  std::memcpy(&result.image_size, fields + 56, 4);
  std::uint32_t directories = 0;
  std::uint32_t debug_rva = 0;
  std::uint32_t debug_size = 0;
  std::memcpy(&directories, fields + 108, 4);
  if (directories > 6) {
    std::memcpy(&debug_rva, fields + 112 + 6 * 8, 4);
    std::memcpy(&debug_size, fields + 112 + 6 * 8 + 4, 4);
  }
  for (std::uint32_t offset = 0; debug_rva != 0 && offset + 28 <= debug_size &&
                                offset < 28 * 16;
       offset += 28) {
    std::uint8_t entry[28];
    if (!ReadProcessBlock(base + debug_rva + offset, entry, sizeof(entry))) {
      break;
    }
    std::uint32_t type = 0;
    std::uint32_t cv_rva = 0;
    std::memcpy(&type, entry + 12, 4);
    std::memcpy(&cv_rva, entry + 20, 4);
    if (type != 2 || cv_rva == 0) {
      continue;
    }
    std::uint8_t cv[24];
    if (!ReadProcessBlock(base + cv_rva, cv, sizeof(cv)) || cv[0] != 'R' ||
        cv[1] != 'S' || cv[2] != 'D' || cv[3] != 'S') {
      continue;
    }
    result.has_code_view = true;
    std::memcpy(result.code_view_guid, cv + 4, 16);
    std::memcpy(&result.code_view_age, cv + 20, 4);
    break;
  }
  *evidence = result;
  return true;
}

// `mismatch` tells what is wrong with something as big as the game that is not the
// build this mod is made for. A good start has such images too, for a moment.
std::uint64_t FindGameImage(PeEvidence* found_evidence, LogFile* log,
                            std::size_t* candidate_count,
                            const char** mismatch) {
  std::vector<std::uint64_t> candidates;
  std::array<HMODULE, 2048> modules{};
  DWORD needed = 0;
  if (EnumProcessModules(GetCurrentProcess(), modules.data(),
                         static_cast<DWORD>(modules.size() * sizeof(HMODULE)),
                         &needed) != FALSE) {
    const std::size_t count = std::min<std::size_t>(
        modules.size(), needed / sizeof(HMODULE));
    for (std::size_t i = 0; i < count; ++i) {
      candidates.push_back(reinterpret_cast<std::uint64_t>(modules[i]));
    }
  }
  SYSTEM_INFO system{};
  GetNativeSystemInfo(&system);
  const std::uint64_t maximum =
      reinterpret_cast<std::uint64_t>(system.lpMaximumApplicationAddress);
  std::uint64_t address = 0x10000;
  while (address < maximum) {
    MEMORY_BASIC_INFORMATION memory{};
    if (VirtualQuery(reinterpret_cast<const void*>(address), &memory,
                     sizeof(memory)) == 0) {
      break;
    }
    const std::uint64_t region =
        reinterpret_cast<std::uint64_t>(memory.BaseAddress);
    if (memory.State == MEM_COMMIT && region % 0x10000 == 0 &&
        (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0) {
      candidates.push_back(region);
    }
    const std::uint64_t next = region + std::max<SIZE_T>(memory.RegionSize, 0x1000);
    if (next <= address) {
      break;
    }
    address = next;
  }
  for (std::uint64_t base : candidates) {
    PeEvidence evidence;
    if (ReadLivePe(base, &evidence)) {
      ++*candidate_count;
      const bool as_big = evidence.image_size >= 0x0a000000u &&
                          evidence.image_size <= 0x0c000000u;
      if (as_big && log != nullptr) {
        char guid[33] = {};
        for (int i = 0; i < 16; ++i) {
          std::snprintf(guid + 2 * i, 3, "%02x", evidence.code_view_guid[i]);
        }
        char line[256];
        std::snprintf(line, sizeof(line),
                      "pe_candidate base=0x%llX image_size=0x%X codeview=%s age=%u "
                      "guid=%s",
                      static_cast<unsigned long long>(base), evidence.image_size,
                      evidence.has_code_view ? "present" : "missing",
                      evidence.code_view_age, guid);
        log->Line(line);
      }
      // Some launchers leave no readable record. Then the code alone decides.
      const bool code_view_ok = !evidence.has_code_view ||
                                race_ai::probe::IsExpectedBuild(evidence);
      if (code_view_ok && MatchesBuildFingerprints(base)) {
        *found_evidence = evidence;
        return base;
      }
      if (as_big) *mismatch = code_view_ok ? "code" : "codeview";
    }
  }
  return 0;
}

bool FileExists(const std::wstring& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool StopRequested(const std::wstring& stop_path) {
  if (g_stop.load(std::memory_order_relaxed)) {
    return true;
  }
  if (FileExists(stop_path)) {
    DeleteFileW(stop_path.c_str());
    return true;
  }
  return false;
}

void LogSnapshot(LogFile* log) {
  std::array<ScriptObservation, ScriptRegistry::kCapacity> drained{};
  const std::size_t count = g_scripts.Drain(&drained);
  char line[192];
  if (count == 0) {
    std::snprintf(line, sizeof(line), "heartbeat script_ticks=%llu active_hashes=0",
                  static_cast<unsigned long long>(g_scripts.total_ticks()));
    log->Line(line);
    return;
  }
  for (std::size_t i = 0; i < count; ++i) {
    const ScriptObservation& item = drained[i];
    std::snprintf(line, sizeof(line),
                  "script_tick hash=0x%08X thread=%u calls=%llu total=%llu",
                  item.script_hash, item.thread_id,
                  static_cast<unsigned long long>(item.calls),
                  static_cast<unsigned long long>(g_scripts.total_ticks()));
    log->Line(line);
  }
}

void DrainNative(LogFile* log) {
  std::array<NativeEvent, 128> events{};
  for (;;) {
    const std::size_t count = g_native_trace.Drain(events.data(), events.size());
    if (count == 0) break;
    if (!g_engine_logs.load(std::memory_order_relaxed)) continue;
    for (std::size_t i = 0; i < count; ++i) {
      const NativeEvent& event = events[i];
      const auto kind = static_cast<NativeKind>(event.kind);
      char line[640];
      std::snprintf(
          line, sizeof(line),
          "native kind=%s src=0x%08X sthr=%u osthr=%u qpc=%llu argc=%u "
          "a0=0x%llX a1=0x%llX a2=0x%llX a3=0x%llX a4=0x%llX a5=0x%llX "
          "r0=0x%llX r1=0x%llX r2=0x%llX r3=0x%llX",
          NativeKindName(kind), event.source_script, event.source_thread,
          event.os_thread, static_cast<unsigned long long>(event.qpc),
          event.arg_count, static_cast<unsigned long long>(event.args[0]),
          static_cast<unsigned long long>(event.args[1]),
          static_cast<unsigned long long>(event.args[2]),
          static_cast<unsigned long long>(event.args[3]),
          static_cast<unsigned long long>(event.args[4]),
          static_cast<unsigned long long>(event.args[5]),
          static_cast<unsigned long long>(event.result[0]),
          static_cast<unsigned long long>(event.result[1]),
          static_cast<unsigned long long>(event.result[2]),
          static_cast<unsigned long long>(event.result[3]));
      log->Line(line);
    }
  }
}

void DrainDriveCommands(LogFile* log) {
  std::array<DriveCommandEvent, 128> events{};
  for (;;) {
    const std::size_t count =
        g_native_trace.DrainDriveCommands(events.data(), events.size());
    if (count == 0) {
      break;
    }
    static constexpr char kHex[] = "0123456789abcdef";
    for (std::size_t i = 0; i < count; ++i) {
      char bytes[65];
      for (std::size_t j = 0; j < sizeof(events[i].bytes); ++j) {
        bytes[j * 2] = kHex[events[i].bytes[j] >> 4];
        bytes[j * 2 + 1] = kHex[events[i].bytes[j] & 0x0f];
      }
      bytes[sizeof(bytes) - 1] = '\0';
      char line[192];
      std::snprintf(
          line, sizeof(line), "drive_cmd qpc=%llu target=0x%llX bytes=%s",
          static_cast<unsigned long long>(events[i].qpc),
          static_cast<unsigned long long>(events[i].target), bytes);
      log->Line(line);
    }
  }
}

void DrainScalarSetters(LogFile* log) {
  std::array<ScalarSetterEvent, 128> events{};
  for (;;) {
    const std::size_t count =
        g_native_trace.DrainScalarSetters(events.data(), events.size());
    if (count == 0) break;
    if (!g_engine_logs.load(std::memory_order_relaxed)) continue;
    for (std::size_t i = 0; i < count; ++i) {
      std::uint32_t bits[6] = {};
      std::memcpy(bits, events[i].xmm, sizeof(bits));
      std::uint32_t applied_bits = 0;
      std::memcpy(&applied_bits, &events[i].applied_xmm1,
                  sizeof(applied_bits));
      char line[320];
      std::snprintf(
          line, sizeof(line),
          "float_setter qpc=%llu handler=0x%08X target=0x%llX "
          "xmm0=%08X xmm1=%08X xmm2=%08X xmm3=%08X xmm4=%08X xmm5=%08X "
          "applied_xmm1=%08X policy_flags=%04X mistake=%u",
          static_cast<unsigned long long>(events[i].qpc),
          events[i].handler_rva,
          static_cast<unsigned long long>(events[i].target), bits[0], bits[1],
          bits[2], bits[3], bits[4], bits[5], applied_bits,
          events[i].policy_flags, events[i].mistake);
      log->Line(line);
    }
  }
}

void DrainVehicleFields(BinaryLogFile* log) {
  if (log == nullptr) {
    return;
  }
  std::array<VehicleFieldSample, 8> samples{};
  for (;;) {
    const std::size_t count =
        g_native_trace.DrainVehicleFields(samples.data(), samples.size());
    if (count == 0) {
      break;
    }
    log->Write(samples.data(), count * sizeof(VehicleFieldSample));
  }
}

void DrainVehicleEntities(BinaryLogFile* log) {
  if (log == nullptr) {
    return;
  }
  std::array<VehicleEntitySample, 1> samples{};
  for (;;) {
    const std::size_t count =
        g_native_trace.DrainVehicleEntities(samples.data(), samples.size());
    if (count == 0) {
      break;
    }
    log->Write(samples.data(), count * sizeof(VehicleEntitySample));
  }
}

void DrainCallOrigins(LogFile* log) {
  if (log == nullptr) return;
  std::array<CallOriginEvent, 16> events{};
  for (;;) {
    const std::size_t count =
        g_native_trace.DrainCallOrigins(events.data(), events.size());
    if (count == 0) break;
    for (std::size_t i = 0; i < count; ++i) {
      const CallOriginEvent& event = events[i];
      char line[800];
      std::snprintf(
          line, sizeof(line),
          "call_origin qpc=%llu target=0x%llX return=0x%llX "
          "rax=0x%llX rbx=0x%llX rcx=0x%llX rdx=0x%llX "
          "rsi=0x%llX rdi=0x%llX rbp=0x%llX rsp=0x%llX "
          "r8=0x%llX r9=0x%llX r10=0x%llX r11=0x%llX "
          "r12=0x%llX r13=0x%llX r14=0x%llX r15=0x%llX",
          static_cast<unsigned long long>(event.qpc),
          static_cast<unsigned long long>(event.target),
          static_cast<unsigned long long>(event.return_address),
          static_cast<unsigned long long>(event.registers[0]),
          static_cast<unsigned long long>(event.registers[1]),
          static_cast<unsigned long long>(event.registers[2]),
          static_cast<unsigned long long>(event.registers[3]),
          static_cast<unsigned long long>(event.registers[4]),
          static_cast<unsigned long long>(event.registers[5]),
          static_cast<unsigned long long>(event.registers[6]),
          static_cast<unsigned long long>(event.registers[7]),
          static_cast<unsigned long long>(event.registers[8]),
          static_cast<unsigned long long>(event.registers[9]),
          static_cast<unsigned long long>(event.registers[10]),
          static_cast<unsigned long long>(event.registers[11]),
          static_cast<unsigned long long>(event.registers[12]),
          static_cast<unsigned long long>(event.registers[13]),
          static_cast<unsigned long long>(event.registers[14]),
          static_cast<unsigned long long>(event.registers[15]));
      log->Line(line);
    }
  }
}

void DrainOriginObjects(BinaryLogFile* log) {
  if (log == nullptr) return;
  std::array<OriginObjectSample, 1> samples{};
  for (;;) {
    const std::size_t count =
        g_native_trace.DrainOriginObjects(samples.data(), samples.size());
    if (count == 0) break;
    log->Write(samples.data(), count * sizeof(OriginObjectSample));
  }
}

void DrainWideVehicleBodies(BinaryLogFile* log) {
  if (log == nullptr) return;
  std::array<WideVehicleBodySample, 1> samples{};
  for (;;) {
    const std::size_t count =
        g_native_trace.DrainWideVehicleBodies(samples.data(), samples.size());
    if (count == 0) break;
    log->Write(samples.data(), count * sizeof(WideVehicleBodySample));
  }
}

void DrainModeACalls(BinaryLogFile* log) {
  if (log == nullptr) return;
  std::array<ModeACallEvent, 128> events{};
  for (;;) {
    const std::size_t count =
        g_mode_a_ring.Drain(events.data(), events.size());
    if (count == 0) break;
    log->Write(events.data(), count * sizeof(ModeACallEvent));
  }
}

void DrainConfigTrace(LogFile* log) {
  std::array<ConfigTraceEvent, 64> events{};
  for (;;) {
    const std::size_t count = g_config_trace.Drain(events.data(), events.size());
    if (count == 0) {
      break;
    }
    for (std::size_t i = 0; i < count; ++i) {
      const ConfigTraceEvent& event = events[i];
      if (event.kind == static_cast<std::uint16_t>(ConfigTraceKind::kWriter)) {
        char bytes[0x60 * 2 + 1];
        static constexpr char kHex[] = "0123456789abcdef";
        for (std::size_t byte = 0; byte < sizeof(event.config); ++byte) {
          bytes[byte * 2] = kHex[event.config[byte] >> 4];
          bytes[byte * 2 + 1] = kHex[event.config[byte] & 0x0f];
        }
        bytes[sizeof(bytes) - 1] = '\0';
        const char* control =
            (event.reserved & race_ai::probe::kWriterSuppressed) != 0
                ? " control=zero"
                : "";
        char line[544];
        std::snprintf(
            line, sizeof(line),
            "config kind=writer src=0x%08X sthr=%u osthr=%u tsc=%llu "
            "target=0x%llX input=0x%llX bytes=%s%s",
            event.source_script, event.source_thread, event.os_thread,
            static_cast<unsigned long long>(event.tsc),
            static_cast<unsigned long long>(event.target),
            static_cast<unsigned long long>(event.config_pointer), bytes,
            control);
        log->Line(line);
      } else {
        const char* control =
            (event.reserved & race_ai::probe::kConsumerBypassed) != 0
                ? " control=bypass"
                : "";
        char line[256];
        std::snprintf(
            line, sizeof(line),
            "config kind=consumer call=%llu osthr=%u tsc=%llu count=%u "
            "table_hash=0x%016llX%s",
            static_cast<unsigned long long>(event.consumer_calls),
            event.os_thread, static_cast<unsigned long long>(event.tsc),
            event.table_count,
            static_cast<unsigned long long>(event.table_hash), control);
        log->Line(line);
      }
    }
  }
}

void WriteNativeHistogram(const std::wstring& data_directory, LogFile* log) {
  std::vector<race_ai::probe::NativeHistogramEntry> entries;
  g_native_trace.Histogram(&entries);
  LogFile output;
  if (!output.Open(data_directory + L"\\native_histogram.tsv")) {
    log->Line("native_histogram_failed reason=open");
    return;
  }
  output.Line("source\trva\tcalls\targc\tsthr\tosthr\ta0\ta1\ta2\ta3\ta4\ta5\ta6\ta7\ta8\ta9\ta10\ta11\ta12\ta13\tr0\tr1\tr2\tr3");
  for (const auto& entry : entries) {
    char line[1024];
    std::snprintf(
        line, sizeof(line),
        "0x%08X\t0x%08X\t%llu\t%u\t%u\t%u"
        "\t0x%llX\t0x%llX\t0x%llX\t0x%llX\t0x%llX\t0x%llX\t0x%llX"
        "\t0x%llX\t0x%llX\t0x%llX\t0x%llX\t0x%llX\t0x%llX\t0x%llX"
        "\t0x%llX\t0x%llX\t0x%llX\t0x%llX",
        entry.source_script, entry.handler_rva,
        static_cast<unsigned long long>(entry.calls), entry.arg_count,
        entry.source_thread, entry.os_thread,
        static_cast<unsigned long long>(entry.sample_args[0]),
        static_cast<unsigned long long>(entry.sample_args[1]),
        static_cast<unsigned long long>(entry.sample_args[2]),
        static_cast<unsigned long long>(entry.sample_args[3]),
        static_cast<unsigned long long>(entry.sample_args[4]),
        static_cast<unsigned long long>(entry.sample_args[5]),
        static_cast<unsigned long long>(entry.sample_args[6]),
        static_cast<unsigned long long>(entry.sample_args[7]),
        static_cast<unsigned long long>(entry.sample_args[8]),
        static_cast<unsigned long long>(entry.sample_args[9]),
        static_cast<unsigned long long>(entry.sample_args[10]),
        static_cast<unsigned long long>(entry.sample_args[11]),
        static_cast<unsigned long long>(entry.sample_args[12]),
        static_cast<unsigned long long>(entry.sample_args[13]),
        static_cast<unsigned long long>(entry.sample_result[0]),
        static_cast<unsigned long long>(entry.sample_result[1]),
        static_cast<unsigned long long>(entry.sample_result[2]),
        static_cast<unsigned long long>(entry.sample_result[3]));
    output.Line(line);
  }
  char summary[192];
  std::snprintf(summary, sizeof(summary),
                "native_histogram entries=%zu dropped=%llu",
                entries.size(),
                static_cast<unsigned long long>(
                    g_native_trace.histogram_dropped()));
  log->Line(summary);
}

enum class BoundedReadResult {
  kOk,
  kMissing,
  kError,
};

BoundedReadResult ReadBoundedFile(const std::wstring& path,
                                  std::size_t max_bytes, std::string* out) {
  if (out == nullptr) return BoundedReadResult::kError;
  out->clear();
  HANDLE file = CreateFileW(
      path.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
      return BoundedReadResult::kMissing;
    }
    return BoundedReadResult::kError;
  }
  LARGE_INTEGER size{};
  if (GetFileSizeEx(file, &size) == FALSE || size.QuadPart < 0 ||
      static_cast<unsigned long long>(size.QuadPart) > max_bytes) {
    CloseHandle(file);
    return BoundedReadResult::kError;
  }
  out->resize(static_cast<std::size_t>(size.QuadPart));
  std::size_t total = 0;
  while (total < out->size()) {
    const std::size_t remaining = out->size() - total;
    const DWORD want = static_cast<DWORD>(
        std::min<std::size_t>(remaining, 1024u * 1024u));
    DWORD read = 0;
    if (ReadFile(file, out->data() + total, want, &read, nullptr) == FALSE ||
        read == 0) {
      CloseHandle(file);
      out->clear();
      return BoundedReadResult::kError;
    }
    total += read;
  }
  CloseHandle(file);
  return BoundedReadResult::kOk;
}

std::uint64_t Fnv1a64(std::string_view text) {
  std::uint64_t hash = 1469598103934665603ull;
  for (const unsigned char ch : text) {
    hash ^= ch;
    hash *= 1099511628211ull;
  }
  return hash;
}

// Everybody in the race at this moment, for the slipstream's on/off test.
void WriteSlipstreamSamples(const race_ai::core::SlipstreamBlocks::Block& block,
                            std::uint64_t now, std::uint64_t tsc_hz,
                            race_ai::probe::SlipstreamTestFile* file) {
  const double hz = static_cast<double>(tsc_hz);
  const auto place = [&](std::uint64_t vehicle,
                         race_ai::probe::SlipstreamSample* car) {
    std::uint8_t bytes[race_ai::core::kVehicleBytes];
    race_ai::core::VehicleReading reading;
    if (!CopyLive(vehicle, bytes, sizeof(bytes)) ||
        !race_ai::core::ReadVehicle(bytes, &reading)) {
      return false;
    }
    car->at_sec = static_cast<double>(__rdtsc()) / hz;
    car->vehicle = vehicle;
    car->model = ReadCarModel(vehicle);
    car->x = reading.x;
    car->y = reading.y;
    car->heading_x = reading.heading_x;
    car->heading_y = reading.heading_y;
    car->physics_level =
        static_cast<int>(ReadCarPhysics(vehicle).reading.level());
    ReadSlipstreamState(vehicle, car);
    return true;
  };
  std::array<ModeAControlSnapshot, 64> cars{};
  const std::size_t count = g_mode_a_control.Snapshots(
      cars.data(), cars.size(), now > tsc_hz / 4u ? now - tsc_hz / 4u : 0);
  const std::uint64_t players = g_track_guide.PlayersVehicleSeen();
  for (std::size_t index = 0; index < count; ++index) {
    const ModeAControlSnapshot& own = cars[index];
    race_ai::probe::SlipstreamSample car;
    if (own.vehicle == 0 || own.vehicle == players || !place(own.vehicle, &car)) {
      continue;
    }
    car.speed_at_sec = static_cast<double>(own.qpc) / hz;
    car.speed_mps = own.speed_mps;
    // The game drives some of them in a mixed grid.
    car.throttle = own.game_driven ? own.native_throttle : own.throttle;
    car.brake = own.game_driven ? own.native_brake : own.brake;
    car.corner = own.in_corner;
    file->Row(block, g_stock_slipstream.now(), car);
  }
  race_ai::core::PlayerVehicleState player;
  race_ai::probe::SlipstreamSample car;
  // Still the same car only while it is where the player is.
  if (players == 0 || !g_native_trace.player().At(now, hz, &player) ||
      !place(players, &car) ||
      std::hypot(car.x - player.x, car.y - player.y) > 4.0) {
    return;
  }
  car.player = true;
  car.speed_at_sec = static_cast<double>(now) / hz;
  car.speed_mps = std::hypot(player.velocity_x, player.velocity_y);
  // His pedals are not read, but the gearbox takes note of the throttle.
  const std::uint64_t part = FindCarPart(players, kEnginePart);
  std::uint8_t bytes[race_ai::core::kGearboxBytes] = {};
  if (part != 0 && CopyLive(part + 0x10, bytes, sizeof(bytes))) {
    const race_ai::core::GearboxReading box = race_ai::core::ReadGearbox(bytes);
    if (box.known && box.owner == players) car.throttle = box.pedal;
  }
  file->Row(block, g_stock_slipstream.now(), car);
}

// Everybody in the race at this moment, for the nitrous recording. Only reads.
void WriteNitrousSamples(std::uint64_t now, std::uint64_t tsc_hz,
                         race_ai::probe::NitrousShadow* shadow) {
  const double hz = static_cast<double>(tsc_hz);
  std::array<std::uint64_t, 64> racers{};
  std::array<race_ai::probe::NitrousSample, 65> cars{};
  std::array<race_ai::core::NitrousCar, 65> places{};
  std::size_t count = 0;
  const auto add = [&](std::uint64_t vehicle) {
    std::uint8_t bytes[race_ai::core::kVehicleBytes];
    race_ai::core::VehicleReading reading;
    if (!CopyLive(vehicle, bytes, sizeof(bytes)) ||
        !race_ai::core::ReadVehicle(bytes, &reading)) {
      return false;
    }
    race_ai::probe::NitrousSample& car = cars[count];
    car = race_ai::probe::NitrousSample{};
    car.at_sec = static_cast<double>(__rdtsc()) / hz;
    car.vehicle = vehicle;
    car.model = ReadCarModel(vehicle);
    car.x = reading.x;
    car.y = reading.y;
    car.heading_x = reading.heading_x;
    car.heading_y = reading.heading_y;
    // Nobody's own pedal is read, but the gearbox takes note of the throttle.
    std::uint8_t engine[race_ai::core::kGearboxBytes] = {};
    const std::uint64_t part = FindCarPart(vehicle, kEnginePart);
    if (part != 0 && CopyLive(part + 0x10, engine, sizeof(engine))) {
      const race_ai::core::GearboxReading box =
          race_ai::core::ReadGearbox(engine);
      if (box.known && box.owner == vehicle) car.throttle = box.pedal;
    }
    places[count++] = {reading.x, reading.y, reading.heading_x,
                       reading.heading_y};
    return true;
  };
  // The player's car first: he may also be on the list, from before the start.
  race_ai::core::PlayerVehicleState player;
  const std::uint64_t players = g_track_guide.PlayersVehicleSeen();
  if (players != 0 && g_native_trace.player().At(now, hz, &player) &&
      add(players)) {
    if (std::hypot(cars[0].x - player.x, cars[0].y - player.y) > 4.0) {
      count = 0;  // Another car by now.
    } else {
      cars[0].player = true;
      cars[0].speed_at_sec = static_cast<double>(now) / hz;
      cars[0].speed_mps = std::hypot(player.velocity_x, player.velocity_y);
    }
  }
  const std::size_t seen = g_nitrous_trace.Racers(racers.data(), racers.size());
  for (std::size_t index = 0; index < seen; ++index) {
    if (racers[index] != players) add(racers[index]);
  }
  std::array<ModeAControlSnapshot, 64> driven{};
  const std::size_t driven_count = g_mode_a_control.Snapshots(
      driven.data(), driven.size(), now > tsc_hz / 4u ? now - tsc_hz / 4u : 0);
  for (std::size_t index = 0; index < count; ++index) {
    race_ai::probe::NitrousSample& car = cars[index];
    for (std::size_t at = 0; at < driven_count && !car.player; ++at) {
      const ModeAControlSnapshot& own = driven[at];
      if (own.vehicle != car.vehicle) continue;
      car.ours = !own.game_driven;
      car.speed_at_sec = static_cast<double>(own.qpc) / hz;
      car.speed_mps = own.speed_mps;
      car.throttle = own.game_driven ? own.native_throttle : own.throttle;
      car.brake = own.game_driven ? own.native_brake : own.brake;
      if (!car.ours || own.two_wheels) break;
      constexpr double kStepM = 10.0;
      std::array<double, 80> plan{};
      const std::size_t planned = g_mode_a_control.PlanAhead(
          own.s, kStepM, plan.data(), plan.size());
      race_ai::core::NitrousView view;
      view.speed_mps = own.speed_mps;
      view.throttle = own.throttle;
      view.brake = own.brake;
      view.corner = own.in_corner;
      view.sideways = std::abs(own.yaw_rate_radps) * own.speed_mps /
                      (9.0 * std::max(0.5, own.car_grip));
      view.slide_rad = own.slide_rad;
      view.wet_grip = own.wet_grip;
      view.gap_ahead_m =
          race_ai::core::GapAheadM(places.data(), count, index);
      view.held_up = own.traffic_decel_mps2 > 0.0 || own.formation_active;
      view.holding_back = own.holding_back;
      view.recovering = own.recovery_active || own.mistake != 0;
      view.room_sec = race_ai::core::NitrousRoomSec(
          plan.data(), planned, kStepM, own.speed_mps,
          1.0 + race_ai::core::NitrousRules{}.extra_mps2);
      car.would = shadow->Would(car.vehicle, view, car.at_sec);
      break;
    }
    g_nitrous_trace.Car(car);
  }
  g_nitrous_trace.Poll();
}

// What the settings screen shows: its own choices, else what the files say.
void SyncMenuSnapshot(const std::optional<LiveMenuConfig>& overlay,
                      const race_ai::core::DriverPolicyConfig& config,
                      bool native_catchup_disabled) {
  if (overlay) {
    g_ingame_menu.SetSnapshot(*overlay);
    return;
  }
  LiveMenuConfig snapshot;
  snapshot.enabled = config.enabled;
  snapshot.skill = config.skill;
  snapshot.extra_speed = config.extra_speed;
  snapshot.fun_mode = config.fun_mode;
  snapshot.aggression = config.aggression;
  snapshot.native_catchup_disabled = native_catchup_disabled;
  g_ingame_menu.SetSnapshot(snapshot);
}

bool LoadRuntimePolicyConfig(const std::wstring& path,
                             race_ai::core::DriverPolicyConfig* policy,
                             std::uint32_t* seed,
                             bool* disable_native_catchup) {
  if (policy == nullptr || seed == nullptr || disable_native_catchup == nullptr) {
    return false;
  }
  std::string text;
  if (ReadBoundedFile(path, 4u * 1024u * 1024u, &text) !=
      BoundedReadResult::kOk) {
    return false;
  }
  try {
    const auto parsed = race_ai::core::ParseJson(text);
    if (!parsed.ok) return false;
    const auto settings = race_ai::core::DriverSettingsFromJson(parsed.value);
    if (!settings) return false;
    *policy = settings->policy;
    *seed = settings->seed;
    *disable_native_catchup = settings->native_catchup_disabled;
    return true;
  } catch (...) {
    return false;
  }
}

enum class TrackGuideConfigRead {
  kMissing,
  kInvalid,
  kOk,
};

TrackGuideConfigRead LoadRuntimeTrackGuideConfig(
    const std::wstring& path, race_ai::core::TrackGuideConfig* base,
    std::vector<TrackGuideVariantConfig>* variants) {
  if (base == nullptr || variants == nullptr) {
    return TrackGuideConfigRead::kInvalid;
  }
  std::string text;
  const BoundedReadResult read =
      ReadBoundedFile(path, 256u * 1024u, &text);
  if (read == BoundedReadResult::kMissing) {
    return TrackGuideConfigRead::kMissing;
  }
  if (read != BoundedReadResult::kOk) {
    return TrackGuideConfigRead::kInvalid;
  }
  try {
    const auto parsed = race_ai::core::ParseJson(text);
    if (!parsed.ok || !parsed.value.IsObject()) {
      return TrackGuideConfigRead::kInvalid;
    }
    *base = race_ai::core::TrackGuideConfigFromJson(parsed.value);
    variants->clear();
    if (const auto* entries = parsed.value.Find("variants");
        entries != nullptr && entries->IsArray()) {
      std::size_t index = 0;
      for (const auto& entry : entries->AsArray()) {
        if (!entry.IsObject()) continue;
        TrackGuideVariantConfig variant;
        const auto* name = entry.Find("name");
        variant.name = name != nullptr && name->IsString()
                           ? name->AsString()
                           : ("variant_" + std::to_string(index));
        variant.config =
            race_ai::core::TrackGuideConfigFromJson(entry, *base);
        variants->push_back(std::move(variant));
        ++index;
      }
    }
    if (variants->empty()) {
      TrackGuideVariantConfig variant;
      const auto* profile = parsed.value.Find("profile");
      variant.name = profile != nullptr && profile->IsString()
                         ? profile->AsString()
                         : "default";
      variant.config = *base;
      variants->push_back(std::move(variant));
    }
    return TrackGuideConfigRead::kOk;
  } catch (...) {
    return TrackGuideConfigRead::kInvalid;
  }
}

// For the log: what stood where a hook went in.
const char* Found(const InlineDetour& detour) {
  return detour.before_a_jump() ? "another_mods_jump" : "matched";
}

DWORD RunWorker() {
  Sleep(250);  // Let DllMain return before touching files or loader state.
  const std::wstring module_directory = ModuleDirectory();
  const std::wstring data_directory = module_directory + L"\\race_ai";
  CreateDirectoryW(data_directory.c_str(), nullptr);
  // The game crashed, or was closed while recording for a report: that is
  // packed now.
  race_ai::report::Unfinished report_left =
      race_ai::report::KeepUnfinished(data_directory);
  LogFile log;
  if (!log.Open(data_directory + L"\\probe.log")) {
    CloseHandle(g_worker);
    g_worker = nullptr;
    return 1;
  }
  const bool crash_log_ok = race_ai::crash::Install(data_directory, g_module,
                                                    RACE_AI_PROBE_VERSION);
  const std::wstring track_guide_path =
      data_directory + L"\\track_guide.json";
  bool keep_logs = false;
  {
    // What the game's own code does is written down only when asked for.
    race_ai::core::TrackGuideConfig asked{};
    std::vector<TrackGuideVariantConfig> unused;
    const bool logs =
        FileExists(data_directory + L"\\diagnostics.flag") ||
        (LoadRuntimeTrackGuideConfig(track_guide_path, &asked, &unused) ==
             TrackGuideConfigRead::kOk &&
         asked.engine_logs);
    g_engine_logs.store(logs, std::memory_order_relaxed);
    keep_logs = asked.keep_logs || logs;
    // Enough to see whether the mod started, and what went wrong if not.
    if (!keep_logs) log.EndAfter(kShortLogLines);
    log.Line(logs ? "engine_logs enabled=true" : "engine_logs enabled=false");
    log.Line(keep_logs ? "race_logs enabled=true" : "race_logs enabled=false");
    log.Line(crash_log_ok ? "crash_log enabled=true" : "crash_log enabled=false");
    if (!report_left.crash.empty()) log.Line("crash_last_time=true");
    if (report_left.other) log.Line("crash_last_time=elsewhere kept=true");
  }
  const bool engine_logs = g_engine_logs.load(std::memory_order_relaxed);
  LogFile config_log;
  const bool config_log_ok =
      keep_logs && config_log.Open(data_directory + L"\\config_trace.log");
  LogFile burst_log;
  const bool burst_log_ok = engine_logs && burst_log.Open(data_directory + L"\\burst_trace.log");
  BurstLogger burst_logger(burst_log_ok ? &burst_log : nullptr);
  log.Line(burst_log_ok ? "burst_log_open=true" : "burst_log_open=false");
  LogFile command_log;
  const bool command_log_ok =
      engine_logs && command_log.Open(data_directory + L"\\drive_commands.log");
  log.Line(command_log_ok ? "drive_command_log_open=true"
                          : "drive_command_log_open=false");
  LogFile scalar_log;
  const bool scalar_log_ok =
      engine_logs && scalar_log.Open(data_directory + L"\\scalar_setters.log");
  log.Line(scalar_log_ok ? "scalar_setter_log_open=true"
                         : "scalar_setter_log_open=false");
  LogFile track_guide_log;
  const bool track_guide_log_ok =
      keep_logs && track_guide_log.Open(data_directory + L"\\track_guide.log");
  log.Line(track_guide_log_ok ? "track_guide_log_open=true sample_hz=4"
                              : "track_guide_log_open=false");
  LogFile mode_a_control_log;
  const bool mode_a_control_log_ok =
      keep_logs && mode_a_control_log.Open(data_directory + L"\\mode_a_control.log");
  log.Line(mode_a_control_log_ok
               ? "mode_a_control_log_open=true sample_hz=4"
               : "mode_a_control_log_open=false");

  race_ai::core::RaceDirectorOptions director_options;
  director_options.directory = std::filesystem::path(data_directory) / L"tracks";
  try {
    // The pace speed plan is part of the path, so its settings are needed here.
    race_ai::core::TrackGuideConfig bake_config{};
    std::vector<TrackGuideVariantConfig> bake_variants;
    if (LoadRuntimeTrackGuideConfig(track_guide_path, &bake_config,
                                    &bake_variants) !=
        TrackGuideConfigRead::kOk) {
      bake_config = race_ai::core::TrackGuideConfig{};
    }
    race_ai::core::GellhornPathOptions path_options;
    path_options.pace_top_speed_mps = bake_config.pace_top_speed_mps;
    path_options.pace_corner_speed_scale = bake_config.pace_corner_speed_scale;
    path_options.pace_brake_decel_mps2 = bake_config.pace_brake_decel_mps2;
    path_options.pace_trail_brake_floor = bake_config.pace_trail_brake;
    path_options.pace_field_gain = bake_config.pace_field_gain;
    path_options.pace_clear_gain = bake_config.pace_clear_gain;
    path_options.easy_corner_share = bake_config.easy_corner_share;
    path_options.easy_brake_share = bake_config.easy_brake_share;
    path_options.crest_bend_share = bake_config.crest_bend_share;
    path_options.straight_smooth_m = bake_config.straight_smooth_m;
    path_options.speed_floor_grip_mps2 = bake_config.floor_grip_mps2;
    path_options.use_fast_line = bake_config.use_fast_line;
    path_options.use_corner_pace = bake_config.use_corner_pace;
    path_options.corner_pace_company = bake_config.corner_pace_company;
    auto baked = std::make_unique<race_ai::core::PlannedPath>(
        race_ai::core::BakeGellhornPath(path_options));
    double minimum_cap = 1.0e9;
    double maximum_cap = 0.0;
    for (const auto& sample : baked->centerline().samples) {
      const double cap = baked->VCapAt(sample.s);
      minimum_cap = std::min(minimum_cap, cap);
      maximum_cap = std::max(maximum_cap, cap);
    }
    char bake_line[320];
    std::snprintf(
        bake_line, sizeof(bake_line),
        "track_controller_baked path=%s samples=%zu length_m=%.3f "
        "spacing_m=%.5f speed_cap_min_mps=%.3f speed_cap_max_mps=%.3f",
        baked->centerline().id.c_str(), baked->centerline().samples.size(),
        baked->centerline().length, baked->centerline().ds, minimum_cap,
        maximum_cap);
    log.Line(bake_line);
    g_gellhorn_path = std::move(baked);
    director_options.bake = path_options;
  } catch (const std::exception& error) {
    const std::string bake_error =
        std::string("track_controller_bake_failed reason=") + error.what();
    log.Line(bake_error.c_str());
    g_gellhorn_path.reset();
  }
  BinaryLogFile vehicle_field_log;
  bool vehicle_field_log_ok =
      engine_logs && vehicle_field_log.Open(data_directory + L"\\vehicle_fields.bin");
  if (vehicle_field_log_ok) {
    const VehicleFieldFileHeader header = MakeVehicleFieldHeader();
    vehicle_field_log_ok =
        vehicle_field_log.Write(&header, sizeof(header));
  }
  log.Line(vehicle_field_log_ok
               ? "vehicle_field_log_open=true format=RAIVF001 record_bytes=2064 prefix_bytes=2048 sample_hz=10"
               : "vehicle_field_log_open=false");
  BinaryLogFile vehicle_entity_log;
  bool vehicle_entity_log_ok =
      engine_logs && vehicle_entity_log.Open(data_directory + L"\\vehicle_entities.bin");
  if (vehicle_entity_log_ok) {
    const VehicleEntityFileHeader header = MakeVehicleEntityHeader();
    vehicle_entity_log_ok =
        vehicle_entity_log.Write(&header, sizeof(header));
  }
  log.Line(vehicle_entity_log_ok
               ? "vehicle_entity_log_open=true format=RAIVE001 record_bytes=10280 vehicle_bytes=8192 task_bytes=2048 sample_hz=10"
               : "vehicle_entity_log_open=false");
  LogFile call_origin_log;
  const bool call_origin_log_ok =
      engine_logs && call_origin_log.Open(data_directory + L"\\call_origins.log");
  log.Line(call_origin_log_ok ? "call_origin_log_open=true"
                             : "call_origin_log_open=false");
  BinaryLogFile origin_object_log;
  bool origin_object_log_ok =
      engine_logs && origin_object_log.Open(data_directory + L"\\call_origin_objects.bin");
  if (origin_object_log_ok) {
    const OriginObjectFileHeader header = MakeOriginObjectHeader();
    origin_object_log_ok =
        origin_object_log.Write(&header, sizeof(header));
  }
  log.Line(origin_object_log_ok
               ? "origin_object_log_open=true format=RAIOBJ01 record_bytes=8224 object_bytes=8192"
               : "origin_object_log_open=false");
  BinaryLogFile wide_vehicle_body_log;
  bool wide_vehicle_body_log_ok =
      engine_logs && wide_vehicle_body_log.Open(data_directory + L"\\wide_vehicle_body.bin");
  if (wide_vehicle_body_log_ok) {
    const OriginObjectFileHeader header = MakeWideVehicleBodyHeader();
    wide_vehicle_body_log_ok =
        wide_vehicle_body_log.Write(&header, sizeof(header));
  }
  log.Line(wide_vehicle_body_log_ok
               ? "wide_vehicle_body_log_open=true format=RAIWIDE1 record_bytes=65552 object_bytes=65536"
               : "wide_vehicle_body_log_open=false");
  BinaryLogFile mode_a_log;
  bool mode_a_log_ok =
      engine_logs && mode_a_log.Open(data_directory + L"\\mode_a_calls.bin");
  if (mode_a_log_ok) {
    const ModeAFileHeader header = MakeModeAHeader();
    mode_a_log_ok = mode_a_log.Write(&header, sizeof(header));
  }
  log.Line(mode_a_log_ok
               ? "mode_a_log_open=true format=RAMODEA1 record_bytes=272 "
                 "sites=12 sample_hz=20"
               : "mode_a_log_open=false");
  const std::wstring stop_path = data_directory + L"\\stop.flag";
  const std::wstring suppress_path = data_directory + L"\\zero_catchup.flag";
  const std::wstring bypass_path = data_directory + L"\\bypass_consumer.flag";
  const std::wstring cap_path = data_directory + L"\\speed_demand_cap.txt";
  const std::wstring bias_path = data_directory + L"\\steer_bias.txt";
  const std::wstring mode_a_path = data_directory + L"\\mode_a_probe.flag";
  // Development only: the slipstream's on/off test, whatever the menu says.
  const std::wstring slipstream_test_path =
      data_directory + L"\\slipstream_test.flag";
  // Development only too, and not together with that test.
  const std::wstring nitrous_trace_path =
      data_directory + L"\\nitrous_trace.flag";
  const std::wstring camera_trace_path = data_directory + L"\\camera_trace.flag";
  std::unique_ptr<LogFile> camera_log;  // Only once that file is there.
  log.Line("probe_start version=" RACE_AI_PROBE_VERSION
           " mode=mapping-bursts-command-scalar-trace-and-opt-in-control");
  char capacity_line[224];
  std::snprintf(capacity_line, sizeof(capacity_line),
                "native_capacity records=%zu config_records=%zu drive_commands=%zu "
                "vehicle_fields=%zu vehicle_entities=%zu call_origins=%zu "
                "origin_objects=%zu",
                NativeTrace::kCapacity, ConfigTrace::kCapacity,
                NativeTrace::kDriveCommandCapacity,
                NativeTrace::kVehicleFieldCapacity,
                NativeTrace::kVehicleEntityCapacity,
                NativeTrace::kCallOriginCapacity,
                NativeTrace::kOriginObjectCapacity);
  if (engine_logs) log.Line(capacity_line);
  log.Line("worldsmith by worldsmithh: its public work showed how to reach the game's own functions");
  const std::wstring policy_path = data_directory + L"\\race_ai.json";
  const std::wstring menu_storage_path = data_directory + L"\\live_controls.json";
  g_ingame_menu.SetStoragePath(menu_storage_path);
  log.Line(g_race_setup.Load(std::filesystem::path(data_directory) /
                             L"race_setup.json") ==
                   race_ai::core::RaceSetupDesk::LoadResult::kInvalid
               ? "race_setup invalid using=as_in_the_game"
               : "race_setup on=false");
  g_ingame_menu.SetRaceSetup(&g_race_setup);
  race_ai::core::DriverPolicyConfig base_policy_config{};
  std::uint32_t base_policy_seed = 0;
  bool base_catchup_disabled = true;
  bool base_policy_loaded = LoadRuntimePolicyConfig(
      policy_path, &base_policy_config, &base_policy_seed, &base_catchup_disabled);

  std::optional<LiveMenuConfig> menu_overlay;
  std::uint64_t menu_last_hash = 0;
  bool menu_file_seen = false;
  bool menu_read_error_logged = false;
  if (!menu_storage_path.empty()) {
    log.Line("live_menu_storage file=race_ai\\live_controls.json");
    std::string menu_text;
    const BoundedReadResult initial_read =
        ReadBoundedFile(menu_storage_path, 65536u, &menu_text);
    if (initial_read == BoundedReadResult::kOk) {
      menu_file_seen = true;
      menu_last_hash = Fnv1a64(menu_text);
      const auto parsed = race_ai::core::ParseLiveMenuStorage(menu_text);
      if (parsed.status == LiveMenuParseStatus::kOk) {
        menu_overlay = parsed.config;
        char line[256];
        std::snprintf(line, sizeof(line),
                      "live_menu_loaded enabled=%s skill=%.4f aggression=%.4f "
                      "native_catchup_disabled=%s",
                      parsed.config.enabled ? "true" : "false",
                      parsed.config.skill, parsed.config.aggression,
                      parsed.config.native_catchup_disabled ? "true" : "false");
        log.Line(line);
      } else if (parsed.status == LiveMenuParseStatus::kInvalid) {
        const std::string error_line =
            "live_menu_invalid keeping_config error=" + parsed.error;
        log.Line(error_line.c_str());
      } else {
        log.Line("live_menu_missing key=live_controls using_race_ai_json=true");
      }
    }
  } else {
    log.Line("live_menu_storage path=none");
  }

  race_ai::core::DriverPolicyConfig policy_config = base_policy_config;
  race_ai::core::TrackGuideConfig base_track_config{};
  std::vector<TrackGuideVariantConfig> base_track_variants = {
      TrackGuideVariantConfig{"compiled-default",
                              race_ai::core::TrackGuideConfig{}}};
  const TrackGuideConfigRead initial_track_config =
      LoadRuntimeTrackGuideConfig(track_guide_path, &base_track_config,
                                  &base_track_variants);
  if (initial_track_config == TrackGuideConfigRead::kMissing) {
    log.Line("track_guide_config missing using_compiled_defaults=true");
  } else if (initial_track_config == TrackGuideConfigRead::kInvalid) {
    log.Line("track_guide_config invalid using_compiled_defaults=true");
  } else {
    log.Line("track_guide_config loaded source=track_guide.json");
  }
  race_ai::core::TrackGuideConfig track_config = base_track_config;
  std::vector<TrackGuideVariantConfig> track_variants = base_track_variants;
  std::uint32_t policy_seed = base_policy_seed;
  bool policy_catchup_disabled = base_catchup_disabled;
  if (menu_overlay) {
    race_ai::core::ApplyLiveMenuConfig(*menu_overlay, &policy_config,
                                       &policy_catchup_disabled);
  }
  if (race_ai::core::FunModeCounts(policy_config)) {
    policy_catchup_disabled = true;
  }
  bool policy_loaded = base_policy_loaded || menu_overlay.has_value();
  const bool policy_storage_ok =
      policy_loaded && g_driver_skill.Configure(policy_config, policy_seed);
  const bool track_guide_storage_ok = g_track_guide.Configure(
      g_gellhorn_path.get(), policy_config, policy_seed, track_variants);
  g_mode_a_control.Configure(g_gellhorn_path.get(),
                            track_config.mode_a_control_enabled,
                            ControlPolicy(policy_config, track_config),
                            policy_seed);
  {
    char track_line[256];
    std::snprintf(
        track_line, sizeof(track_line),
        "track_controller configured=%s enabled=%s storage=%s path=%s "
        "lane_hold=%.1f traffic_start=%.1f boost_radius=%.1f",
        g_gellhorn_path ? "gellhorn" : "none",
        g_track_guide.enabled() ? "true" : "false",
        track_guide_storage_ok ? "true" : "false",
        g_gellhorn_path ? g_gellhorn_path->centerline().id.c_str() : "none",
        track_config.lane_blend_start_distance_m,
        track_config.traffic_start_distance_m,
        track_config.pace_boost_clear_radius_m);
    log.Line(track_line);
    char mode_a_line[1536];
    std::snprintf(
        mode_a_line, sizeof(mode_a_line),
        "mode_a_control enabled=%s requested=%s skill=%.4f aggression=%.4f "
        "racing_line_home=%s lane_error_gain=%.2f company_split=%.1f "
        "see_player=%s grip_speed_plan=%.2f brake_feedforward=%.2f "
        "traffic_headway=%.2f catch_up_gain=%.2f throttle_gain=%.2f "
        "pace_speed_plan=%.2f pace_top=%.1f pace_corner=%.3f pace_brake=%.1f "
        "pace_field_gain=%.2f pace_clear_gain=%.2f fast_line=%s "
        "mixed_grid=%s slide_from=%.1f slide_full=%.1f "
        "corner_caution=%.2f crest_steering=%.2f crest_spare=%.3f "
        "crest_lane_hold=%.2f crest_lane_support=%.2f crest_lane_ahead=%.2f "
        "corner_pace=%s corner_pace_company=%.2f car_brakes=%.2f "
        "grip_climb=%.2f slide_clear_only=%s hold_columns=%s "
        "grip_steer_spare=%.3f grip_steer_from=%.1f grip_steer_full=%.1f "
        "wide_lift=%.2f wreck_caution=%.2f "
        "wreck_clear=%.1f align_game_driver=%s "
        "neighbour_clear=%.1f neighbour_until=%.0f neighbour_all_race=%s "
        "merge_brake=%.2f merge_width=%.1f merge_room=%.1f merge_ahead=%.2f "
        "merge_slowing=%.2f",
        g_mode_a_control.enabled() ? "true" : "false",
        track_config.mode_a_control_enabled ? "true" : "false",
        policy_config.skill, policy_config.aggression,
        track_config.racing_line_home ? "true" : "false",
        track_config.lane_error_gain, track_config.company_lane_split_m,
        track_config.see_player ? "true" : "false",
        track_config.grip_speed_plan, track_config.brake_feedforward,
        track_config.traffic_headway_sec,
        track_config.following_catch_up_gain, track_config.throttle_gain,
        track_config.pace_speed_plan, track_config.pace_top_speed_mps,
        track_config.pace_corner_speed_scale,
        track_config.pace_brake_decel_mps2, track_config.pace_field_gain,
        track_config.pace_clear_gain, track_config.use_fast_line ? "true" : "false",
        track_config.mixed_grid ? "true" : "false",
        track_config.slide_from_deg, track_config.slide_full_deg,
        track_config.corner_caution,
        track_config.crest_steering, track_config.crest_steer_spare,
        track_config.crest_lane_hold_m, track_config.crest_lane_support,
        track_config.crest_lane_ahead_sec,
        track_config.use_corner_pace ? "true" : "false",
        track_config.corner_pace_company, track_config.car_brake_weight,
        track_config.car_grip_climb,
        track_config.slide_clear_only ? "true" : "false",
        track_config.hold_grid_columns ? "true" : "false",
        track_config.grip_steer_spare, track_config.grip_steer_from_mps,
        track_config.grip_steer_full_mps, track_config.wide_lift,
        track_config.wreck_caution, track_config.wreck_clear_m,
        track_config.align_game_driver ? "true" : "false",
        track_config.neighbour_clear_m, track_config.neighbour_clear_until_m,
        track_config.neighbour_clear_all_race ? "true" : "false",
        track_config.merge_brake, track_config.merge_width_m,
        track_config.merge_room_m, track_config.merge_ahead_sec,
        track_config.merge_slowing_sec);
    log.Line(mode_a_line);
    char test_line[768];
    std::snprintf(test_line, sizeof(test_line),
                  "tests trial_lines=%s practice_plans=%s keep_full_physics=%s wheel_data=%s "
                  "wet_road=%.2f straight_calm=%.2f/%.2f/%.2f "
                  "wet_grip_loss=%.2f/%.2f wet_throttle_cut=%.2f "
                  "learn_wet_grip=%s wet_lane_cut=%.2f wet_wide_lift=%.2f "
                  "straight_smooth_m=%.1f calm_game_drivers=%.2f "
                  "calm_half=%s drive_bikes=%s avoid_objects=%s "
                  "floor_grip=%.1f gear_calls=%s gear_calls_half=%s "
                  "gear_hold=%s gear_hold_half=%s "
                  "gearbox_data=%s",
                  track_config.trial_lines ? "true" : "false",
                  track_config.practice_plans ? "true" : "false",
                  track_config.keep_full_physics ? "true" : "false",
                  track_config.record_wheel_data ? "true" : "false",
                  track_config.wet_road_test, track_config.straight_calm,
                  track_config.straight_calm_kept,
                  track_config.straight_calm_damping,
                  track_config.wet_grip_loss,
                  track_config.wet_grip_loss_circuit,
                  track_config.wet_throttle_cut,
                  track_config.learn_wet_grip ? "true" : "false",
                  track_config.wet_lane_cut, track_config.wet_wide_lift,
                  track_config.straight_smooth_m,
                  track_config.calm_game_drivers,
                  track_config.calm_half_test ? "true" : "false",
                  track_config.drive_bikes ? "true" : "false",
                  track_config.avoid_objects ? "true" : "false",
                  track_config.floor_grip_mps2,
                  track_config.gear_calls ? "true" : "false",
                  track_config.gear_calls_half_test ? "true" : "false",
                  track_config.gear_hold ? "true" : "false",
                  track_config.gear_hold_half_test ? "true" : "false",
                  track_config.record_gearbox ? "true" : "false");
    log.Line(test_line);
    char variant_line[256];
    std::snprintf(variant_line, sizeof(variant_line),
                  "track_guide_variants count=%zu first=%s",
                  track_variants.size(),
                  track_variants.empty() ? "none"
                                         : track_variants.front().name.c_str());
    log.Line(variant_line);
    for (std::size_t index = 0; index < track_variants.size(); ++index) {
      char named_line[192];
      std::snprintf(named_line, sizeof(named_line),
                    "track_guide_variant index=%zu name=%s", index,
                    track_variants[index].name.c_str());
      log.Line(named_line);
    }
  }
  if (policy_loaded) {
    g_config_catchup_disabled.store(policy_catchup_disabled,
                                    std::memory_order_release);
    // As the files have it, not as fun mode wants it: the screen saves what it
    // is given here.
    SyncMenuSnapshot(menu_overlay, policy_config, base_catchup_disabled);
  }
  LiveMenuConfig menu_defaults;
  if (base_policy_loaded) {
    menu_defaults.enabled = base_policy_config.enabled;
    menu_defaults.skill = base_policy_config.skill;
    menu_defaults.extra_speed = base_policy_config.extra_speed;
    menu_defaults.fun_mode = base_policy_config.fun_mode;
    menu_defaults.aggression = base_policy_config.aggression;
    menu_defaults.native_catchup_disabled = base_catchup_disabled;
  }
  g_ingame_menu.SetDefaults(menu_defaults);
  WIN32_FILE_ATTRIBUTE_DATA policy_file_info{};
  FILETIME policy_last_write{};
  DWORD policy_last_size = 0;
  if (GetFileAttributesExW(policy_path.c_str(), GetFileExInfoStandard,
                           &policy_file_info) != FALSE) {
    policy_last_write = policy_file_info.ftLastWriteTime;
    policy_last_size = policy_file_info.nFileSizeLow;
  }
  WIN32_FILE_ATTRIBUTE_DATA track_guide_file_info{};
  FILETIME track_guide_last_write{};
  DWORD track_guide_last_size = 0;
  bool track_guide_file_seen = false;
  if (GetFileAttributesExW(track_guide_path.c_str(), GetFileExInfoStandard,
                           &track_guide_file_info) != FALSE) {
    track_guide_last_write = track_guide_file_info.ftLastWriteTime;
    track_guide_last_size = track_guide_file_info.nFileSizeLow;
    track_guide_file_seen = true;
  }
  ULONGLONG next_policy_poll = 0;
  {
    char policy_line[384];
    if (!policy_loaded) {
      std::snprintf(policy_line, sizeof(policy_line),
                    "driver_policy loaded=false enabled=false");
    } else {
      std::snprintf(policy_line, sizeof(policy_line),
                    "driver_policy loaded=true storage=%s enabled=%s skill=%.4f "
                    "aggression=%.4f seed=%u base_loaded=%s overlay=%s",
                    policy_storage_ok ? "true" : "false",
                    g_driver_skill.enabled() ? "true" : "false",
                    policy_config.skill, policy_config.aggression, policy_seed,
                    base_policy_loaded ? "true" : "false",
                    menu_overlay.has_value() ? "true" : "false");
    }
    log.Line(policy_line);
  }
  const std::uint64_t tsc_hz = CalibrateTscHz();
  g_tsc_hz.store(tsc_hz, std::memory_order_release);
  const std::uint64_t tsc_reference = __rdtsc();
  const std::uint64_t unix_reference_ms = UnixTimeMillis();
  char clock_line[160];
  std::snprintf(clock_line, sizeof(clock_line),
                "clock tsc_hz=%llu tsc=%llu unix_ms=%llu",
                static_cast<unsigned long long>(tsc_hz),
                static_cast<unsigned long long>(tsc_reference),
                static_cast<unsigned long long>(unix_reference_ms));
  log.Line(clock_line);

  // The game's grip figure for each car model. Loaded before any course is
  // chosen, since choosing one sets its reference from the catalog.
  {
    std::string text;
    ReadBoundedFile(data_directory + L"\\car_catalog.json",
                    4u * 1024u * 1024u, &text);
    const int models = text.empty() ? 0 : g_track_guide.LoadCatalog(text);
    char catalog_line[160];
    std::snprintf(catalog_line, sizeof(catalog_line),
                  "car_catalog loaded=%s models=%d weight=%.2f",
                  text.empty() ? "none" : (models >= 0 ? "true" : "failed"),
                  models < 0 ? 0 : models, track_config.catalog_grip_weight);
    log.Line(catalog_line);
  }

  // Paths handed to the hooks must outlive them, so this is never freed.
  director_options.learn = track_config.learn_tracks;
  director_options.drive_learned = track_config.drive_learned_tracks;
  director_options.mixed_grid = track_config.mixed_grid;
  director_options.trial_lines = track_config.trial_lines;
  director_options.practice_plans = track_config.practice_plans;
  director_options.field_grip = [](const std::vector<std::uint32_t>& models) {
    return g_track_guide.FieldGrip(models);
  };
  auto* const director = new race_ai::core::RaceDirector(
      director_options, g_gellhorn_path.get(),
      [&log](const std::string& line) { log.Line(line.c_str()); },
      [&log](const race_ai::core::CourseChoice& choice) {
        const double reference =
            g_track_guide.SetCourse(choice.path, choice.drive, choice.models,
                                    !choice.under_way,
                                    choice.game_launch ? 0.0
                                                       : choice.formation_sec,
                                    choice.trial, choice.plans);
        g_mode_a_control.SetCourse(choice);
        if (choice.path != nullptr && !choice.under_way) {
          const double now_sec =
              static_cast<double>(__rdtsc()) /
              static_cast<double>(g_tsc_hz.load(std::memory_order_relaxed));
          g_gear_watch.NewRace(now_sec);
          g_speed_help.NewRace(now_sec);
        }
        char reference_line[128];
        std::snprintf(reference_line, sizeof(reference_line),
                      "car_catalog_reference grip=%.3f models=%zu", reference,
                      choice.models.size());
        log.Line(reference_line);
      },
      race_ai::core::GellhornCheckpoints());
  {
    const int loaded = director->Load();
    char director_line[160];
    std::snprintf(director_line, sizeof(director_line),
                  "course_library loaded=%d learn=%s drive_learned=%s", loaded,
                  director_options.learn ? "true" : "false",
                  director_options.drive_learned ? "true" : "false");
    log.Line(director_line);
  }
  // Starting the game again must not lose the last session's races.
  if (keep_logs) {
    MoveFileExW((data_directory + L"\\track_recording.bin").c_str(),
                (data_directory + L"\\track_recording_previous.bin").c_str(),
                MOVEFILE_REPLACE_EXISTING);
  }
  BinaryLogFile recording_log;
  bool recording_ok =
      keep_logs && recording_log.Open(data_directory + L"\\track_recording.bin");
  if (recording_ok) {
    const auto header = race_ai::core::RecordingHeader(tsc_hz);
    recording_ok = recording_log.Write(header.data(), header.size());
  }
  log.Line(recording_ok
               ? "track_recording_open=true format=RAITRK01 record_bytes=64"
               : "track_recording_open=false");
  std::unique_ptr<WheelDataFile> wheel_data;
  BinaryLogFile gearbox_log;
  bool gearbox_log_ok = false;
  std::vector<GearWatch::Record> gear_records(256);
  GearWatch::Totals gears_told;
  ULONGLONG next_conditions = 0;
  Weather last_weather;
  bool weather_logged = false;
  bool road_made_wet = false;
  bool setup_road_lost = false;
  std::uint64_t full_physics_logged = 0;
  std::uint64_t game_drivers_held_logged = 0;
  std::uint64_t sight_logged = 0;
  std::uint64_t calm_sides_logged = 0;
  std::uint64_t players_vehicle = 0;
  std::uint32_t players_entity = 0;
  UsualPaceFile usual_pace_file(data_directory + L"\\usual_pace.bin");
  ULONGLONG next_pace_save = GetTickCount64() + 20000u;
  const std::filesystem::path grip_path =
      std::filesystem::path(data_directory) / L"car_grip.json";
  std::uint64_t grip_revision = 0;
  ULONGLONG next_grip_save = 0;
  std::vector<race_ai::core::CarGripBook::Entry> grip_entries;
  {
    std::string text;
    ReadBoundedFile(grip_path.wstring(), 4u * 1024u * 1024u, &text);
    const bool loaded = !text.empty() && g_track_guide.LoadGrip(text);
    // Only changes from here on need saving.
    g_track_guide.GripChanged(&grip_revision, &grip_entries);
    char grip_line[160];
    std::snprintf(grip_line, sizeof(grip_line),
                  "car_grip learn=%s loaded=%s entries=%zu brake_to_plan=%.2f "
                  "record_car_data=%s",
                  track_config.learn_car_grip ? "true" : "false",
                  loaded ? "true" : (text.empty() ? "none" : "failed"),
                  grip_entries.size(), track_config.brake_to_plan,
                  track_config.record_car_data ? "true" : "false");
    log.Line(grip_line);
  }
  std::unique_ptr<CarDataFile> car_data;
  std::unique_ptr<ReportRecording> report;
  race_ai::report::Packer report_packer;
  bool report_full = false;
  if (report_left.any) {
    report_packer.Start(data_directory, RACE_AI_PROBE_VERSION, ReportStamp());
  }
  std::vector<FeedEvent> feed(RaceFeed::kCapacity);
  race_ai::core::RaceFeedReader feed_reader(director, tsc_hz);
  std::uint32_t feed_settings = ~0u;
  double feed_settings_skill = -1.0;
  bool feed_settings_extra = false;

  std::uint64_t game_base = 0;
  PeEvidence evidence;
  bool hook_attempted = false;
  bool hook_ok = false;
  bool native_attempted = false;
  bool native_ok = false;
  bool config_attempted = false;
  bool config_writer_ok = false;
  int catchup_skip_logged = -1;
  bool config_consumer_ok = false;
  bool drive_command_attempted = false;
  bool drive_command_ok = false;
  bool scalar_setters_attempted = false;
  bool vehicle_limit_ok = false;
  bool vehicle_scalar_ok = false;
  bool vehicle_entity_attempted = false;
  bool vehicle_entity_ok = false;
  bool mode_a_attempted = false;
  bool mode_a_requested_last = false;
  std::size_t mode_a_hooks_ok = 0;
  race_ai::core::SlipstreamBlocks slipstream_blocks(
      static_cast<std::uint32_t>(__rdtsc() >> 8));
  race_ai::probe::SlipstreamTestFile slipstream_test;
  std::uint32_t slipstream_block = ~0u;
  int slipstream_told = 0;
  bool slipstream_said = false;
  race_ai::probe::NitrousShadow nitrous_shadow;
  std::string nitrous_settings;
  bool nitrous_failed = false;
  bool nitrous_excluded = false;
  float active_speed_cap = 0.0f;
  float active_steer_bias = 0.0f;
  ULONGLONG next_snapshot = GetTickCount64();
  ULONGLONG next_track_snapshot = GetTickCount64();
  ULONGLONG next_scan = 0;
  // Since when no scan has found the game, but something as big. Launchers have
  // such copies while they start it, so the player is told only after a while.
  constexpr ULONGLONG kTellOffAfterMs = 30000;
  ULONGLONG mismatch_since = 0;
  bool told_off = false;
  ULONGLONG next_overlay_attempt = 0;
  std::string last_overlay_error;
  bool overlay_script_running_logged = false;
  bool overlay_lost_logged = false;
  bool overlay_open_last = false;
  std::uint32_t key_hook_lost_last = 0;
  while (!StopRequested(stop_path)) {
    race_ai::crash::StayFirst();
    const bool deep_requested =
        FileExists(data_directory + L"\\diagnostics.flag");
    if (g_deep_diagnostics.exchange(deep_requested,
                                    std::memory_order_acq_rel) !=
        deep_requested) {
      log.Line(deep_requested
                   ? "deep_diagnostics enabled capture=legacy"
                   : "deep_diagnostics disabled");
    }
    const bool suppress_requested = FileExists(suppress_path);
    const bool suppress_changed =
        g_suppress_native_config.exchange(suppress_requested,
                                          std::memory_order_acq_rel) !=
        suppress_requested;
    if (suppress_changed) {
      log.Line(suppress_requested
                   ? "catchup_control enabled mode=zero-source-future-writes"
                   : "catchup_control disabled mode=original-source-future-writes");
    }
    const bool bypass_requested = FileExists(bypass_path) ||
        g_config_catchup_disabled.load(std::memory_order_acquire);
    const bool bypass_changed =
        g_bypass_native_consumer.exchange(bypass_requested,
                                          std::memory_order_acq_rel) !=
        bypass_requested;
    if (bypass_changed) {
      log.Line(bypass_requested
                   ? "catchup_control bypass=enabled mode=skip-in-races"
                   : "catchup_control bypass=disabled mode=run-config-consumer");
    }
    const bool mode_a_capture_requested = FileExists(mode_a_path);
    const bool mode_a_hooks_requested =
        mode_a_capture_requested || g_mode_a_control.enabled();
    mode_a_requested_last = mode_a_hooks_requested;
    if (g_mode_a_capture.exchange(mode_a_capture_requested,
                                  std::memory_order_acq_rel) !=
        mode_a_capture_requested) {
      log.Line(mode_a_capture_requested
                   ? "mode_a_capture enabled sample_hz=20 passive=true"
                   : "mode_a_capture disabled");
    }
    float requested_speed_cap = 0.0f;
    if (FileExists(cap_path)) {
      HANDLE cap_file = CreateFileW(cap_path.c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (cap_file != INVALID_HANDLE_VALUE) {
        char buffer[64] = {};
        DWORD read = 0;
        if (ReadFile(cap_file, buffer, sizeof(buffer) - 1, &read, nullptr) != FALSE) {
          buffer[read] = '\0';
          char* end = nullptr;
          const float parsed = std::strtof(buffer, &end);
          if (end != buffer && std::isfinite(parsed) && parsed > 0.0f &&
              parsed <= 256.0f) {
            requested_speed_cap = parsed;
          }
        }
        CloseHandle(cap_file);
      }
    }
    if (requested_speed_cap != active_speed_cap) {
      active_speed_cap = requested_speed_cap;
      g_speed_demand_cap.store(active_speed_cap, std::memory_order_release);
      char cap_line[128];
      if (active_speed_cap > 0.0f) {
        std::snprintf(cap_line, sizeof(cap_line),
                      "speed_demand_control enabled cap_mps=%.4f",
                      active_speed_cap);
      } else {
        std::snprintf(cap_line, sizeof(cap_line),
                      "speed_demand_control disabled");
      }
      log.Line(cap_line);
    }
    float requested_steer_bias = 0.0f;
    if (FileExists(bias_path)) {
      HANDLE bias_file = CreateFileW(bias_path.c_str(), GENERIC_READ,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (bias_file != INVALID_HANDLE_VALUE) {
        char buffer[64] = {};
        DWORD read = 0;
        if (ReadFile(bias_file, buffer, sizeof(buffer) - 1, &read, nullptr) != FALSE) {
          buffer[read] = '\0';
          char* end = nullptr;
          const float parsed = std::strtof(buffer, &end);
          if (end != buffer && std::isfinite(parsed) &&
              std::abs(parsed) <= 2.0f) {
            requested_steer_bias = parsed;
          }
        }
        CloseHandle(bias_file);
      }
    }
    if (requested_steer_bias != active_steer_bias) {
      active_steer_bias = requested_steer_bias;
      g_steer_bias_meters.store(active_steer_bias, std::memory_order_release);
      char bias_line[128];
      if (std::abs(active_steer_bias) > 1e-6f) {
        std::snprintf(bias_line, sizeof(bias_line),
                      "steering_bias_control enabled metres=%.4f",
                      active_steer_bias);
      } else {
        std::snprintf(bias_line, sizeof(bias_line),
                      "steering_bias_control disabled");
      }
      log.Line(bias_line);
    }
    const ULONGLONG loop_now = GetTickCount64();
    if (!g_ingame_menu.started() && loop_now >= next_overlay_attempt) {
      next_overlay_attempt = loop_now + 5000;
      std::string overlay_error;
      if (!g_ingame_menu.Start(g_module, &overlay_error) &&
          overlay_error != last_overlay_error) {
        last_overlay_error = overlay_error;
        const std::string line = "settings_screen_failed reason=" + overlay_error;
        log.Line(line.c_str());
      }
    }
    if (race_ai::report::Result packed; report_packer.Finished(&packed)) {
      char packed_line[160];
      std::snprintf(packed_line, sizeof(packed_line),
                    "report_packed made=%s bytes=%llu name=%s",
                    packed.made ? "true" : "false",
                    static_cast<unsigned long long>(packed.bytes),
                    packed.name.c_str());
      log.Line(packed_line);
      if (!report_left.crash.empty()) {
        if (!FileExists(data_directory + L"\\" +
                        IngameMenuRuntime::kDoNotAsk)) {
          g_ingame_menu.AskAboutCrash(
              report_left.crash,
              packed.made ? std::filesystem::path(data_directory) / L"reports" /
                                packed.name
                          : std::filesystem::path());
        }
        report_left.crash.clear();
      } else if (!g_ingame_menu.report_wanted()) {
        g_ingame_menu.SetReportStatus(
            packed.made ? (report_full ? "Full. " : "") + ("Saved in race_ai\\reports: " + packed.name)
                        : "Could not save the report. Is the disk full?",
            !packed.made);
      }
    }
    if (report != nullptr &&
        (report->bytes() > race_ai::report::kMostRecorded ||
         report->cars.failed())) {
      report_full = true;
      g_ingame_menu.EndReport();
    }
    if (g_ingame_menu.report_wanted() != (report != nullptr) &&
        !report_packer.busy()) {
      if (report != nullptr) {
        char report_line[96];
        std::snprintf(report_line, sizeof(report_line),
                      "report_recording on=false bytes=%llu",
                      static_cast<unsigned long long>(report->bytes()));
        log.Line(report_line);
        if (!keep_logs) log.EndAfter(kShortLogLines);
        report.reset();
        report_packer.Start(data_directory, RACE_AI_PROBE_VERSION,
                            ReportStamp());
      } else {
        report = std::make_unique<ReportRecording>();
        report_full = false;
        if (race_ai::report::Prepare(data_directory) &&
            report->Open(race_ai::report::RecordingFolder(data_directory),
                         tsc_hz)) {
          log.EndAfter(-1);
          log.Line(("report_recording on=true version=" RACE_AI_PROBE_VERSION
                    " course=" + director->status()).c_str());
          // So that the recording begins with the settings.
          feed_settings = ~0u;
          g_ingame_menu.SetReportStatus(
              "Recording. Switch it off again to get the file.", false);
        } else {
          report.reset();
          g_ingame_menu.EndReport();
          g_ingame_menu.SetReportStatus(
              "Could not write into the mod's folder, so nothing is recorded.",
              true);
        }
      }
    }
    if (g_ingame_menu.started()) {
      if (!overlay_script_running_logged && g_ingame_menu.ready()) {
        overlay_script_running_logged = true;
        const std::string line =
            std::string("settings_screen_ready key=F12 hook=") +
            (g_ingame_menu.hook_installed() ? "true" : "false");
        log.Line(line.c_str());
      }
      if (!overlay_lost_logged && g_ingame_menu.failed()) {
        overlay_lost_logged = true;
        log.Line("settings_screen_lost reason=exception");
      }
      const bool overlay_open = g_ingame_menu.open();
      if (overlay_open != overlay_open_last) {
        overlay_open_last = overlay_open;
        log.Line(overlay_open ? "live_menu_overlay_open=true"
                              : "live_menu_overlay_open=false");
      }
      if (const std::uint32_t lost = g_ingame_menu.hook_lost();
          lost != key_hook_lost_last) {
        key_hook_lost_last = lost;
        log.Line(("settings_key_hook put_in_again=" + std::to_string(lost))
                     .c_str());
      }
    }
    if (game_base == 0 && loop_now >= next_scan) {
      std::size_t candidate_count = 0;
      log.Line("scan_begin");
      const char* mismatch = nullptr;
      game_base = FindGameImage(&evidence, &log, &candidate_count, &mismatch);
      char scan_line[128];
      std::snprintf(scan_line, sizeof(scan_line),
                    "scan_complete pe_candidates=%zu build_match=%s",
                    candidate_count, game_base != 0 ? "true" : "false");
      log.Line(scan_line);
      next_scan = GetTickCount64() + 2000;
      if (game_base != 0 || mismatch == nullptr) {
        mismatch_since = 0;
      } else if (mismatch_since == 0) {
        mismatch_since = GetTickCount64();
      }
      const bool off = mismatch_since != 0 &&
                       GetTickCount64() - mismatch_since >= kTellOffAfterMs;
      if (off != told_off) {
        told_off = off;
        g_ingame_menu.SetOff(off);
        char told_line[96];
        std::snprintf(told_line, sizeof(told_line),
                      "game_not_recognised told=%s mismatch=%s",
                      off ? "true" : "false",
                      mismatch != nullptr ? mismatch : "none");
        log.Line(told_line);
      }
      if (game_base != 0) {
        g_game_base.store(game_base, std::memory_order_release);
        race_ai::crash::SetGameKnown(true);
        std::uint8_t lookup[sizeof(hook_sites::kPhysicsPartLookup)] = {};
        const bool physics_records =
            ReadProcessBlock(game_base + hook_sites::kPhysicsPartLookupRva,
                             lookup, sizeof(lookup)) &&
            std::memcmp(lookup, hook_sites::kPhysicsPartLookup,
                        sizeof(lookup)) == 0;
        g_physics_records.store(physics_records, std::memory_order_release);
        std::string camera_error;
        log.Line(g_race_camera.Bind(game_base, &camera_error)
                     ? "race_camera_known=true"
                     : ("race_camera_known=false reason=" + camera_error).c_str());
        log.Line(g_nitrous_trace.Bind(game_base, &FindAnyCarPart)
                     ? "nitrous_part_known=true"
                     : "nitrous_part_known=false");
        log.Line(physics_records ? "physics_records=true"
                                 : "physics_records=false");
        char line[192];
        std::snprintf(line, sizeof(line),
                      "build_identified name=1.0.2.1 base=0x%llX image_size=0x%X codeview_age=%u",
                      static_cast<unsigned long long>(game_base), evidence.image_size,
                      evidence.code_view_age);
        log.Line(line);
      }
    }
    // The hooks are only prepared here. Their jumps are written further down,
    // all of them while the threads stand still once.
    std::vector<race_ai::probe::WaitingHook> waiting_hooks;
    const auto after_prepare = [&](bool prepared,
                                   race_ai::probe::PreparedHook* hook,
                                   std::string failed, const char* line) {
      if (prepared) {
        race_ai::probe::WaitingHook waiting;
        waiting.hook = hook;
        waiting.went_in = line;
        waiting.failed = std::move(failed);
        waiting_hooks.push_back(std::move(waiting));
      } else {
        log.Line(line);
      }
    };
    if (game_base != 0 && !hook_attempted) {
      hook_attempted = true;
      std::string hooked;
      MatchesBuildFingerprints(game_base, &hooked);
      if (!hooked.empty()) {
        log.Line(("hooked_by_another_mod_before_us rva=" + hooked.substr(1)).c_str());
      }
      void* site = reinterpret_cast<void*>(game_base + kScriptTickJumpRva);
      const bool as_in_the_game =
          std::memcmp(site, kScriptTickJump, sizeof(kScriptTickJump)) == 0;
      std::string error;
      hook_ok = g_detour.Prepare(site, kScriptTickJump, sizeof(kScriptTickJump),
                                 sizeof(kScriptTickJump), &ObserveScriptTick,
                                 nullptr,
                                 &error);
      char line[256];
      if (hook_ok) {
        std::snprintf(line, sizeof(line),
                      "hook_installed rva=0x%llX bytes=5 expected=%s",
                      static_cast<unsigned long long>(kScriptTickJumpRva),
                      as_in_the_game ? "matched" : "another_mods_jump");
      } else {
        std::snprintf(line, sizeof(line), "hook_failed reason=%s", error.c_str());
      }
      after_prepare(hook_ok, &g_detour, "hook_failed", line);

    }
    if (game_base != 0 && !native_attempted) {
      native_attempted = true;
      std::string error;
      const NativeTrace::Keep keep{keep_logs, engine_logs};
      if (!g_native_trace.Configure(game_base, keep)) {
        error = "native trace storage allocation failed";
      } else {
        const std::uint64_t site_address = game_base + kNativeCallRva;
        native_ok = g_native_tap.Prepare(site_address, kNativeCallSequence,
                                         sizeof(kNativeCallSequence), &ObserveNativeCall,
                                         &error);
      }
      char line[256];
      if (native_ok) {
        std::snprintf(line, sizeof(line),
                      "native_hook_installed rva=0x%llX bytes=6 expected=matched",
                      static_cast<unsigned long long>(kNativeCallRva));
      } else {
        std::snprintf(line, sizeof(line), "native_hook_failed reason=%s", error.c_str());
      }
      after_prepare(native_ok, &g_native_tap, "native_hook_failed", line);
    }
    if (game_base != 0 && !config_attempted) {
      config_attempted = true;
      log.Line(config_log_ok ? "config_log_open=true"
                             : "config_log_open=false");
      if (!g_config_trace.Configure(game_base, config_log_ok)) {
        log.Line("config_trace_failed reason=storage_allocation");
      } else {
        char memory_line[96];
        std::snprintf(memory_line, sizeof(memory_line),
                      "diagnostic_memory mb=%.1f",
                      static_cast<double>(g_native_trace.storage_bytes() +
                                          g_config_trace.storage_bytes()) /
                          1048576.0);
        log.Line(memory_line);
        std::string writer_error;
        config_writer_ok = g_writer_detour.Prepare(
            reinterpret_cast<void*>(game_base + hook_sites::kConfigWriterRva),
            hook_sites::kConfigWriterPrologue,
            sizeof(hook_sites::kConfigWriterPrologue),
            hook_sites::kConfigWriterPatchSize, &ObserveConfigWriter, nullptr,
            &writer_error);
        char line[320];
        if (config_writer_ok) {
          std::snprintf(
              line, sizeof(line),
              "config_writer_hook_installed rva=0x%llX bytes=%zu expected=%s",
              static_cast<unsigned long long>(hook_sites::kConfigWriterRva),
              sizeof(hook_sites::kConfigWriterPrologue),
              Found(g_writer_detour));
        } else {
          std::snprintf(line, sizeof(line),
                        "config_writer_hook_failed reason=%s",
                        writer_error.c_str());
        }
        after_prepare(config_writer_ok, &g_writer_detour,
                      "config_writer_hook_failed", line);

        std::string consumer_error;
        config_consumer_ok = g_consumer_detour.Prepare(
            reinterpret_cast<void*>(game_base + kConfigConsumerRva),
            kConfigConsumerPrologue, sizeof(kConfigConsumerPrologue),
            sizeof(kConfigConsumerPrologue), &ObserveConfigConsumer, nullptr,
            &consumer_error);
        if (config_consumer_ok) {
          std::snprintf(
              line, sizeof(line),
              "config_consumer_hook_installed rva=0x%llX bytes=8 expected=%s",
              static_cast<unsigned long long>(kConfigConsumerRva),
              Found(g_consumer_detour));
        } else {
          std::snprintf(line, sizeof(line),
                        "config_consumer_hook_failed reason=%s",
                        consumer_error.c_str());
        }
        after_prepare(config_consumer_ok, &g_consumer_detour,
                      "config_consumer_hook_failed", line);
      }
    }
    if (game_base != 0 && !drive_command_attempted) {
      drive_command_attempted = true;
      std::string error;
      drive_command_ok = g_drive_command_detour.Prepare(
          reinterpret_cast<void*>(game_base + hook_sites::kDriveCommandRva),
          hook_sites::kDriveCommandPrologue,
          sizeof(hook_sites::kDriveCommandPrologue),
          sizeof(hook_sites::kDriveCommandPrologue),
          &ObserveDriveCommand, nullptr,
          &error);
      char line[320];
      if (drive_command_ok) {
        std::snprintf(
            line, sizeof(line),
            "drive_command_hook_installed rva=0x%llX bytes=%zu expected=%s",
            static_cast<unsigned long long>(hook_sites::kDriveCommandRva),
            sizeof(hook_sites::kDriveCommandPrologue),
            Found(g_drive_command_detour));
      } else {
        std::snprintf(line, sizeof(line),
                      "drive_command_hook_failed reason=%s", error.c_str());
      }
      after_prepare(drive_command_ok, &g_drive_command_detour,
                    "drive_command_hook_failed", line);
    }
    if (game_base != 0 && !scalar_setters_attempted) {
      scalar_setters_attempted = true;
      std::string limit_error;
      vehicle_limit_ok = g_vehicle_limit_detour.Prepare(
          reinterpret_cast<void*>(game_base + hook_sites::kVehicleLimitSetterRva),
          hook_sites::kVehicleLimitSetterPrologue,
          sizeof(hook_sites::kVehicleLimitSetterPrologue),
          sizeof(hook_sites::kVehicleLimitSetterPrologue), &ObserveScalarRegular,
          &ObserveVehicleLimit, &limit_error);
      char line[320];
      if (vehicle_limit_ok) {
        std::snprintf(
            line, sizeof(line),
            "vehicle_limit_hook_installed rva=0x%llX bytes=%zu expected=%s",
            static_cast<unsigned long long>(hook_sites::kVehicleLimitSetterRva),
            sizeof(hook_sites::kVehicleLimitSetterPrologue),
            Found(g_vehicle_limit_detour));
      } else {
        std::snprintf(line, sizeof(line), "vehicle_limit_hook_failed reason=%s",
                      limit_error.c_str());
      }
      after_prepare(vehicle_limit_ok, &g_vehicle_limit_detour,
                    "vehicle_limit_hook_failed", line);

      std::string scalar_error;
      vehicle_scalar_ok = g_vehicle_scalar_detour.Prepare(
          reinterpret_cast<void*>(game_base + hook_sites::kVehicleScalarSetterRva),
          hook_sites::kVehicleScalarSetterPrologue,
          sizeof(hook_sites::kVehicleScalarSetterPrologue),
          sizeof(hook_sites::kVehicleScalarSetterPrologue), &ObserveScalarRegular,
          &ObserveVehicleScalar, &scalar_error);
      if (vehicle_scalar_ok) {
        std::snprintf(
            line, sizeof(line),
            "vehicle_scalar_hook_installed rva=0x%llX bytes=%zu expected=%s",
            static_cast<unsigned long long>(hook_sites::kVehicleScalarSetterRva),
            sizeof(hook_sites::kVehicleScalarSetterPrologue),
            Found(g_vehicle_scalar_detour));
      } else {
        std::snprintf(line, sizeof(line), "vehicle_scalar_hook_failed reason=%s",
                      scalar_error.c_str());
      }
      after_prepare(vehicle_scalar_ok, &g_vehicle_scalar_detour,
                    "vehicle_scalar_hook_failed", line);
    }
    if (game_base != 0 && !vehicle_entity_attempted) {
      vehicle_entity_attempted = true;
      std::string error;
      vehicle_entity_ok = g_vehicle_entity_detour.Prepare(
          reinterpret_cast<void*>(game_base + hook_sites::kVehicleMissionUpdateRva),
          hook_sites::kVehicleMissionUpdatePrologue,
          sizeof(hook_sites::kVehicleMissionUpdatePrologue),
          sizeof(hook_sites::kVehicleMissionUpdatePrologue),
          &ObserveVehicleMissionUpdate, nullptr, &error);
      char line[320];
      if (vehicle_entity_ok) {
        std::snprintf(
            line, sizeof(line),
            "vehicle_entity_hook_installed rva=0x%llX bytes=%zu expected=%s",
            static_cast<unsigned long long>(
                hook_sites::kVehicleMissionUpdateRva),
            sizeof(hook_sites::kVehicleMissionUpdatePrologue),
            Found(g_vehicle_entity_detour));
      } else {
        std::snprintf(line, sizeof(line), "vehicle_entity_hook_failed reason=%s",
                      error.c_str());
      }
      after_prepare(vehicle_entity_ok, &g_vehicle_entity_detour,
                    "vehicle_entity_hook_failed", line);

      std::string error_b;
      const bool ok_b = g_vehicle_entity_b_detour.Prepare(
          reinterpret_cast<void*>(
              game_base + hook_sites::kVehicleMissionUpdateBRva),
          hook_sites::kVehicleMissionUpdateBPrologue,
          sizeof(hook_sites::kVehicleMissionUpdateBPrologue),
          sizeof(hook_sites::kVehicleMissionUpdateBPrologue),
          &ObserveVehicleMissionUpdateB, nullptr, &error_b);
      if (ok_b) {
        std::snprintf(
            line, sizeof(line),
            "vehicle_entity_b_hook_installed rva=0x%llX bytes=%zu expected=%s",
            static_cast<unsigned long long>(
                hook_sites::kVehicleMissionUpdateBRva),
            sizeof(hook_sites::kVehicleMissionUpdateBPrologue),
            Found(g_vehicle_entity_b_detour));
      } else {
        std::snprintf(line, sizeof(line), "vehicle_entity_b_hook_failed reason=%s",
                      error_b.c_str());
      }
      after_prepare(ok_b, &g_vehicle_entity_b_detour,
                    "vehicle_entity_b_hook_failed", line);

      std::string error_c;
      const bool ok_c = g_vehicle_entity_c_detour.Prepare(
          reinterpret_cast<void*>(
              game_base + hook_sites::kVehicleMissionUpdateCRva),
          hook_sites::kVehicleMissionUpdateCPrologue,
          sizeof(hook_sites::kVehicleMissionUpdateCPrologue),
          sizeof(hook_sites::kVehicleMissionUpdateCPrologue),
          &ObserveVehicleMissionUpdateC, nullptr, &error_c);
      if (ok_c) {
        std::snprintf(
            line, sizeof(line),
            "vehicle_entity_c_hook_installed rva=0x%llX bytes=%zu expected=%s",
            static_cast<unsigned long long>(
                hook_sites::kVehicleMissionUpdateCRva),
            sizeof(hook_sites::kVehicleMissionUpdateCPrologue),
            Found(g_vehicle_entity_c_detour));
      } else {
        std::snprintf(line, sizeof(line), "vehicle_entity_c_hook_failed reason=%s",
                      error_c.c_str());
      }
      after_prepare(ok_c, &g_vehicle_entity_c_detour,
                    "vehicle_entity_c_hook_failed", line);
    }
    if (game_base != 0 && mode_a_hooks_requested && !mode_a_attempted) {
      mode_a_attempted = true;
      struct ModeAHookSpec {
        std::uint64_t rva;
        const std::uint8_t* prologue;
        std::size_t bytes;
      };
      const std::array<ModeAHookSpec, 11> specs = {{
          {hook_sites::kRaceUpdateModeARva,
           hook_sites::kRaceUpdateModeAPrologue,
           sizeof(hook_sites::kRaceUpdateModeAPrologue)},
          {hook_sites::kRacePhase1ModeARva,
           hook_sites::kRacePhase1ModeAPrologue,
           sizeof(hook_sites::kRacePhase1ModeAPrologue)},
          {hook_sites::kRacePhase0ModeARva,
           hook_sites::kRacePhase0ModeAPrologue,
           sizeof(hook_sites::kRacePhase0ModeAPrologue)},
          {hook_sites::kForceHelperModeARva,
           hook_sites::kForceHelperModeAPrologue,
           sizeof(hook_sites::kForceHelperModeAPrologue)},
          {hook_sites::kSpeedApplyModeARva,
           hook_sites::kSpeedApplyModeAPrologue,
           sizeof(hook_sites::kSpeedApplyModeAPrologue)},
          {hook_sites::kSpeedCommitModeARva,
           hook_sites::kSpeedCommitModeAPrologue,
           sizeof(hook_sites::kSpeedCommitModeAPrologue)},
          {hook_sites::kControlCoreModeARva,
           hook_sites::kControlCoreModeAPrologue,
           sizeof(hook_sites::kControlCoreModeAPrologue)},
          {hook_sites::kControllerUpdateModeARva,
           hook_sites::kControllerUpdateModeAPrologue,
           sizeof(hook_sites::kControllerUpdateModeAPrologue)},
          {hook_sites::kDriveOutputAModeARva,
           hook_sites::kDriveOutputAModeAPrologue,
           sizeof(hook_sites::kDriveOutputAModeAPrologue)},
          {hook_sites::kDriveOutputBModeARva,
           hook_sites::kDriveOutputBModeAPrologue,
           sizeof(hook_sites::kDriveOutputBModeAPrologue)},
          {hook_sites::kDriveOutputFlagModeARva,
           hook_sites::kDriveOutputFlagModeAPrologue,
           sizeof(hook_sites::kDriveOutputFlagModeAPrologue)},
      }};
      for (std::size_t index = 0; index < specs.size(); ++index) {
        std::string error;
        const bool prepared = g_mode_a_detours[index].Prepare(
            reinterpret_cast<void*>(game_base + specs[index].rva),
            specs[index].prologue, specs[index].bytes, specs[index].bytes,
            &ObserveScalarRegular, &ObserveModeACall, &error);
        char line[360];
        if (prepared) {
          std::snprintf(
              line, sizeof(line),
              "mode_a_hook_installed site=%zu rva=0x%llX bytes=%zu "
              "expected=%s",
              index, static_cast<unsigned long long>(specs[index].rva),
              specs[index].bytes,
              Found(g_mode_a_detours[index]));
        } else {
          std::snprintf(
              line, sizeof(line),
              "mode_a_hook_failed site=%zu rva=0x%llX reason=%s", index,
              static_cast<unsigned long long>(specs[index].rva),
              error.c_str());
        }
        after_prepare(prepared, &g_mode_a_detours[index],
                      "mode_a_hook_failed site=" + std::to_string(index), line);
      }
    }
    if (!waiting_hooks.empty()) {
      char line[64];
      std::snprintf(line, sizeof(line), "hooks_prepared count=%zu",
                    waiting_hooks.size());
      log.Line(line);
      race_ai::probe::WriteTogether(&waiting_hooks);
      for (const race_ai::probe::WaitingHook& waiting : waiting_hooks) {
        std::string said = waiting.error.empty()
                               ? waiting.went_in
                               : waiting.failed + " reason=" + waiting.error;
        if (waiting.tries > 1) said += " tries=" + std::to_string(waiting.tries);
        log.Line(said.c_str());
      }
      hook_ok = g_detour.installed();
      native_ok = g_native_tap.installed();
      config_writer_ok = g_writer_detour.installed();
      config_consumer_ok = g_consumer_detour.installed();
      drive_command_ok = g_drive_command_detour.installed();
      vehicle_limit_ok = g_vehicle_limit_detour.installed();
      vehicle_scalar_ok = g_vehicle_scalar_detour.installed();
      vehicle_entity_ok = g_vehicle_entity_detour.installed();
      mode_a_hooks_ok = 0;
      for (const InlineDetour& detour : g_mode_a_detours) {
        if (detour.installed()) ++mode_a_hooks_ok;
      }
    }
    if (const std::uint64_t catchup_calls = g_config_trace.consumer_calls();
        catchup_calls != 0) {
      // From the first call on, and then at each change.
      const int skipping = g_consumer_detour.bypass_original() ? 1 : 0;
      if (skipping != catchup_skip_logged) {
        catchup_skip_logged = skipping;
        char skip_line[160];
        std::snprintf(
            skip_line, sizeof(skip_line),
            "catchup_skip on=%s settings=%d calls=%llu skipped=%llu",
            skipping != 0 ? "true" : "false", g_config_trace.settings(),
            static_cast<unsigned long long>(catchup_calls),
            static_cast<unsigned long long>(
                g_config_trace.bypassed_consumers()));
        log.Line(skip_line);
      }
    }
    const ULONGLONG now = GetTickCount64();
    if (now >= next_policy_poll) {
      next_policy_poll = now + 250;
      bool base_changed = false;
      bool menu_changed = false;
      bool track_config_changed = false;
      WIN32_FILE_ATTRIBUTE_DATA current{};
      if (GetFileAttributesExW(policy_path.c_str(), GetFileExInfoStandard,
                               &current) != FALSE) {
        const bool changed =
            current.ftLastWriteTime.dwLowDateTime != policy_last_write.dwLowDateTime ||
            current.ftLastWriteTime.dwHighDateTime != policy_last_write.dwHighDateTime ||
            current.nFileSizeLow != policy_last_size;
        if (changed) {
          race_ai::core::DriverPolicyConfig candidate{};
          std::uint32_t candidate_seed = 0;
          bool candidate_disable = true;
          if (LoadRuntimePolicyConfig(policy_path, &candidate,
                                      &candidate_seed, &candidate_disable)) {
            base_policy_config = candidate;
            base_policy_seed = candidate_seed;
            base_catchup_disabled = candidate_disable;
            base_policy_loaded = true;
            base_changed = true;
          } else {
            log.Line("driver_policy_reload_failed keeping_last_good");
          }
          policy_last_write = current.ftLastWriteTime;
          policy_last_size = current.nFileSizeLow;
        }
      }

      WIN32_FILE_ATTRIBUTE_DATA guide_current{};
      if (GetFileAttributesExW(track_guide_path.c_str(), GetFileExInfoStandard,
                               &guide_current) != FALSE) {
        const bool changed =
            !track_guide_file_seen ||
            guide_current.ftLastWriteTime.dwLowDateTime !=
                track_guide_last_write.dwLowDateTime ||
            guide_current.ftLastWriteTime.dwHighDateTime !=
                track_guide_last_write.dwHighDateTime ||
            guide_current.nFileSizeLow != track_guide_last_size;
        if (changed) {
          race_ai::core::TrackGuideConfig candidate_base{};
          std::vector<TrackGuideVariantConfig> candidate_variants = {
              TrackGuideVariantConfig{"compiled-default",
                                      race_ai::core::TrackGuideConfig{}}};
          if (LoadRuntimeTrackGuideConfig(track_guide_path, &candidate_base,
                                          &candidate_variants) ==
              TrackGuideConfigRead::kOk) {
            base_track_config = candidate_base;
            base_track_variants = candidate_variants;
            track_variants = candidate_variants;
            track_config = candidate_variants.front().config;
            track_config_changed = true;
            char guide_line[448];
            std::snprintf(
                guide_line, sizeof(guide_line),
                "track_guide_config_reloaded source=track_guide.json variants=%zu "
                "lane_hold=%.1f traffic_start=%.1f min_gap=%.2f "
                "headway=%.2f boost_radius=%.1f boost_max=%.2f "
                "throttle_gain=%.2f pace_speed_plan=%.2f",
                track_variants.size(),
                track_config.lane_blend_start_distance_m,
                track_config.traffic_start_distance_m,
                track_config.traffic_min_gap_m,
                track_config.traffic_headway_sec,
                track_config.pace_boost_clear_radius_m,
                track_config.pace_boost_max_mps, track_config.throttle_gain,
                track_config.pace_speed_plan);
            log.Line(guide_line);
            for (std::size_t index = 0; index < track_variants.size(); ++index) {
              char named_line[192];
              std::snprintf(named_line, sizeof(named_line),
                            "track_guide_variant index=%zu name=%s", index,
                            track_variants[index].name.c_str());
              log.Line(named_line);
            }
          } else {
            log.Line("track_guide_config_reload_failed keeping_last_good");
          }
          track_guide_last_write = guide_current.ftLastWriteTime;
          track_guide_last_size = guide_current.nFileSizeLow;
          track_guide_file_seen = true;
        }
      } else if (track_guide_file_seen) {
        track_guide_file_seen = false;
        track_guide_last_write = FILETIME{};
        track_guide_last_size = 0;
        base_track_config = race_ai::core::TrackGuideConfig{};
        base_track_variants = {TrackGuideVariantConfig{
            "compiled-default", race_ai::core::TrackGuideConfig{}}};
        track_variants = base_track_variants;
        track_config = base_track_config;
        track_config_changed = true;
        log.Line("track_guide_config_cleared using_compiled_defaults=true");
      }

      if (!menu_storage_path.empty()) {
        std::string menu_text;
        const BoundedReadResult read =
            ReadBoundedFile(menu_storage_path, 65536u, &menu_text);
        if (read == BoundedReadResult::kOk) {
          menu_read_error_logged = false;
          const std::uint64_t hash = Fnv1a64(menu_text);
          if (!menu_file_seen || hash != menu_last_hash) {
            const auto parsed =
                race_ai::core::ParseLiveMenuStorage(menu_text);
            if (parsed.status == LiveMenuParseStatus::kOk) {
              menu_overlay = parsed.config;
              menu_changed = true;
              char line[256];
              std::snprintf(
                  line, sizeof(line),
                  "live_menu_applied enabled=%s skill=%.4f aggression=%.4f "
                  "native_catchup_disabled=%s verstappen=%s fun_mode=%s",
                  parsed.config.enabled ? "true" : "false",
                  parsed.config.skill, parsed.config.aggression,
                  parsed.config.native_catchup_disabled ? "true" : "false",
                  parsed.config.extra_speed ? "true" : "false",
                  parsed.config.fun_mode ? "true" : "false");
              log.Line(line);
            } else if (parsed.status == LiveMenuParseStatus::kMissing) {
              if (menu_overlay.has_value()) {
                menu_overlay.reset();
                menu_changed = true;
              }
              log.Line("live_menu_cleared reason=missing_key");
            } else {
              const std::string error_line =
                  "live_menu_invalid keeping_last_good error=" + parsed.error;
              log.Line(error_line.c_str());
            }
            menu_last_hash = hash;
            menu_file_seen = true;
          }
        } else if (read == BoundedReadResult::kMissing) {
          menu_read_error_logged = false;
          if (menu_file_seen || menu_overlay.has_value()) {
            const bool had_overlay = menu_overlay.has_value();
            menu_file_seen = false;
            menu_last_hash = 0;
            if (had_overlay) {
              menu_overlay.reset();
              menu_changed = true;
              log.Line("live_menu_cleared reason=file_removed");
            }
          }
        } else if (!menu_read_error_logged) {
          menu_read_error_logged = true;
          log.Line("live_menu_read_failed keeping_last_good");
        }
      }

      if (track_config_changed) {
        director->SetModes(track_config.learn_tracks,
                           track_config.drive_learned_tracks);
      }
      if (base_changed || menu_changed || track_config_changed) {
        race_ai::core::DriverPolicyConfig candidate = base_policy_config;
        bool candidate_disable = base_catchup_disabled;
        if (menu_overlay) {
          race_ai::core::ApplyLiveMenuConfig(*menu_overlay, &candidate,
                                             &candidate_disable);
        }
        if (race_ai::core::FunModeCounts(candidate)) candidate_disable = true;
        const bool has_policy =
            base_policy_loaded || menu_overlay.has_value();
        const bool driver_update_ok =
            has_policy &&
            g_driver_skill.UpdateConfig(candidate, base_policy_seed);
        const bool track_update_ok =
            driver_update_ok &&
            g_track_guide.UpdateConfig(candidate, base_policy_seed,
                                       track_variants);
        if (driver_update_ok) {
          g_mode_a_control.UpdateConfig(
              track_config.mode_a_control_enabled,
              ControlPolicy(candidate, track_config), base_policy_seed);
          policy_config = candidate;
          policy_seed = base_policy_seed;
          policy_catchup_disabled = candidate_disable;
          policy_loaded = true;
          g_config_catchup_disabled.store(candidate_disable,
                                          std::memory_order_release);
          SyncMenuSnapshot(menu_overlay, policy_config, base_catchup_disabled);
          const bool policy_source_changed = base_changed || menu_changed;
          const char* source = !policy_source_changed
                                   ? "track_guide.json"
                                   : (base_changed && menu_changed
                                          ? "race_ai_json+ingame_overlay"
                                          : (menu_changed
                                                 ? "ingame_overlay"
                                                 : "race_ai_json"));
          char reload_line[384];
          std::snprintf(
              reload_line, sizeof(reload_line),
              "driver_policy_reloaded enabled=%s skill=%.4f aggression=%.4f "
              "native_catchup_disabled=%s seed=%u source=%s overlay=%s",
              policy_config.enabled ? "true" : "false", policy_config.skill,
              policy_config.aggression,
              candidate_disable ? "true" : "false", policy_seed, source,
              menu_overlay.has_value() ? "true" : "false");
          log.Line(reload_line);
          {
            char control_reload[192];
            std::snprintf(
                control_reload, sizeof(control_reload),
                "mode_a_control_reloaded enabled=%s requested=%s skill=%.4f",
                g_mode_a_control.enabled() ? "true" : "false",
                track_config.mode_a_control_enabled ? "true" : "false",
                candidate.skill);
            log.Line(control_reload);
          }
          if (!track_update_ok) {
            log.Line("track_controller_reload_failed keeping_scalar_fallback");
          }
        } else if (has_policy) {
          log.Line("driver_policy_reload_failed keeping_last_good");
        }
      }
    }
    if (GetTickCount64() >= next_pace_save) {
      next_pace_save = GetTickCount64() + 20000u;
      if (!usual_pace_file.Save()) log.Line("usual_pace_save_failed");
    }
    if (GetTickCount64() >= next_grip_save) {
      next_grip_save = GetTickCount64() + 5000u;
      if (g_track_guide.GripChanged(&grip_revision, &grip_entries)) {
        const std::string text =
            race_ai::core::CarGripBook::ToJson(grip_entries);
        std::filesystem::path partial = grip_path;
        partial += L".tmp";
        std::ofstream file(partial, std::ios::binary | std::ios::trunc);
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        file.close();
        if (!file ||
            MoveFileExW(partial.c_str(), grip_path.c_str(),
                        MOVEFILE_REPLACE_EXISTING) == FALSE) {
          log.Line("car_grip_save_failed");
        }
      }
    }
    g_car_data_queue.enabled.store(track_config.record_car_data,
                                   std::memory_order_relaxed);
    g_keep_full_physics.store(track_config.keep_full_physics,
                              std::memory_order_relaxed);
    g_speed_help.half.store(track_config.speed_help_half_test,
                            std::memory_order_relaxed);
    g_speed_help.standard.store(
        static_cast<float>(track_config.speed_help_percent),
        std::memory_order_relaxed);
    g_speed_help.scale.store(static_cast<float>(track_config.speed_help_scale),
                             std::memory_order_relaxed);
    // With catch-up on, the game writes that setting itself.
    g_speed_help.on.store(
        policy_loaded && policy_config.enabled &&
            race_ai::core::ExtraSpeedCounts(policy_config.skill,
                                            policy_config.extra_speed) &&
            g_config_catchup_disabled.load(std::memory_order_acquire),
        std::memory_order_relaxed);
    g_speed_help.TidyUp(false);
    g_gear_watch.half.store(track_config.gear_calls_half_test,
                            std::memory_order_relaxed);
    g_gear_watch.holds.store(track_config.gear_hold,
                             std::memory_order_relaxed);
    g_gear_watch.holds_half.store(track_config.gear_hold_half_test,
                                  std::memory_order_relaxed);
    g_gear_watch.calls.store(track_config.gear_calls,
                             std::memory_order_relaxed);
    if (keep_logs && track_config.record_gearbox && !gearbox_log_ok) {
      struct {
        char magic[8] = {'R', 'A', 'I', 'G', 'B', 'X', '0', '1'};
        std::uint32_t record_bytes = sizeof(GearWatch::Record);
        std::uint32_t part_bytes = GearWatch::kPartBytes;
        std::uint64_t ticks_per_sec = 0;
      } header;
      header.ticks_per_sec = tsc_hz;
      gearbox_log_ok =
          gearbox_log.Open(data_directory + L"\\gearbox_data.bin") &&
          gearbox_log.Write(&header, sizeof(header));
      log.Line(gearbox_log_ok ? "gearbox_data_open=true format=RAIGBX01"
                              : "gearbox_data_open=false");
    }
    g_gear_watch.record.store(track_config.record_gearbox && gearbox_log_ok,
                              std::memory_order_relaxed);
    if (gearbox_log_ok) {
      const std::size_t gears =
          g_gear_watch.Drain(gear_records.data(), gear_records.size());
      if (gears != 0) {
        gearbox_log.Write(gear_records.data(),
                          gears * sizeof(GearWatch::Record));
      }
    }
    g_calm_game_drivers.store(
        policy_loaded && policy_config.enabled
            ? static_cast<float>(track_config.calm_game_drivers)
            : 0.0f,
        std::memory_order_relaxed);
    g_calm_half_test.store(track_config.calm_half_test,
                           std::memory_order_relaxed);
    g_game_driver_pace.store(
        track_config.skill_is_pace && policy_config.enabled
            ? static_cast<float>(
                  1.0 - race_ai::core::LapLossForSkill(policy_config.skill))
            : 1.0f,
        std::memory_order_relaxed);
    g_see_vehicles.store(track_config.avoid_objects, std::memory_order_relaxed);
    if (track_config.wet_road_test >= 0.0 || road_made_wet) {
      road_made_wet = track_config.wet_road_test >= 0.0;
      const float wetness =
          road_made_wet ? static_cast<float>(track_config.wet_road_test)
                        : -0.01f;
      if (game_base != 0) {
        SetLive(game_base + hook_sites::kWetnessOverrideRva, wetness);
      }
    }
    if (CarDataQueue::Car car; g_car_data_queue.Next(&car) && keep_logs) {
      if (!car_data) {
        car_data = std::make_unique<CarDataFile>(data_directory +
                                                 L"\\car_data.bin");
      }
      const std::size_t blocks = car_data->Save(car);
      char car_line[160];
      std::snprintf(car_line, sizeof(car_line),
                    "car_data_saved model=%08X vehicle=0x%llX blocks=%zu",
                    car.model, static_cast<unsigned long long>(car.vehicle),
                    blocks);
      log.Line(car_line);
    }
    {
      const std::uint64_t poll_qpc = static_cast<std::uint64_t>(__rdtsc());
      const double hz = static_cast<double>(tsc_hz);
      std::size_t count = g_race_feed.Drain(feed.data(), feed.size() - 3);
      const std::uint32_t settings =
          (policy_loaded && policy_config.enabled
               ? race_ai::core::kFeedControllerOn
               : 0u) |
          (policy_catchup_disabled ? race_ai::core::kFeedCatchUpOff : 0u) |
          (race_ai::core::FunModeCounts(policy_config)
               ? race_ai::core::kFeedFunMode
               : 0u);
      const bool extra_speed = race_ai::core::ExtraSpeedCounts(
          policy_config.skill, policy_config.extra_speed);
      if (settings != feed_settings || extra_speed != feed_settings_extra ||
          policy_config.skill != feed_settings_skill) {
        feed_settings = settings;
        feed_settings_skill = policy_config.skill;
        feed_settings_extra = extra_speed;
        FeedEvent& event = feed[count++];
        event = FeedEvent{};
        event.qpc = poll_qpc;
        event.kind = static_cast<std::uint32_t>(FeedKind::kSettings);
        event.detail = settings;
        event.x = static_cast<float>(policy_config.skill);
        event.y = extra_speed ? 1.0f : 0.0f;
      }
      const TrackGuideRuntime::Sight sight = g_track_guide.GetSight();
      director->SetSeesTraffic(track_config.avoid_objects && !sight.refuted &&
                               g_vehicle_watch.failed() < 20u);
      for (std::size_t index = 0; index < count; ++index) {
        feed_reader.Apply(feed[index]);
      }
      director->Poll(static_cast<double>(poll_qpc) / hz);
      g_race_active.store(feed_reader.RacingWithin(poll_qpc, 5u),
                          std::memory_order_relaxed);
      {
        // Only while a race is on: the switch is for everything that drives.
        using race_ai::core::SlipstreamWish;
        const bool racing = g_race_active.load(std::memory_order_relaxed);
        const bool nitrous_trace = FileExists(nitrous_trace_path);
        g_nitrous_trace.Watch(nitrous_trace);
        const bool asked = racing && FileExists(slipstream_test_path);
        const bool testing = race_ai::core::SlipstreamTestMayRun(
            asked, nitrous_trace, false);
        if (asked && !testing && !nitrous_excluded) {
          nitrous_excluded = true;
          log.Line("slipstream_test_open=false reason=nitrous_trace.flag");
        }
        SlipstreamWish wish =
            racing && menu_overlay &&
                    menu_overlay->slipstream == race_ai::core::Slipstream::kGame
                ? SlipstreamWish::kHoldOn
                : SlipstreamWish::kLeaveAlone;
        race_ai::core::SlipstreamBlocks::Block block;
        if (testing) {
          block = slipstream_blocks.At(static_cast<double>(poll_qpc) / hz);
          wish = block.on ? SlipstreamWish::kHoldOn : SlipstreamWish::kHoldOff;
        } else {
          slipstream_blocks.NewRace();
        }
        const bool as_wished = g_stock_slipstream.Hold(
            game_base == 0 ? 0
                           : game_base + hook_sites::kStockSlipstreamEnabledRva,
            wish);
        const int told = testing ? 2
                         : wish == SlipstreamWish::kHoldOn ? (as_wished ? 1 : 3)
                                                           : 0;
        // The short log of a player has room for the first time only.
        const bool tell = told != slipstream_told &&
                          (keep_logs || (told != 0 && !slipstream_said));
        slipstream_told = told;
        if (tell) {
          slipstream_said = true;
          char slipstream_line[160];
          std::snprintf(slipstream_line, sizeof(slipstream_line),
                        "slipstream mode=%s byte=%d held=%d overruled=%u "
                        "script_calls=%u",
                        told == 0   ? "untouched"
                        : told == 1 ? "game"
                        : told == 2 ? "test"
                                    : "failed",
                        g_stock_slipstream.now(),
                        g_stock_slipstream.holding() ? 1 : 0,
                        g_stock_slipstream.overruled(),
                        g_stock_slipstream.script_calls());
          log.Line(slipstream_line);
        }
        if (!testing) {
          slipstream_test.Close();  // A file for every race.
          slipstream_block = ~0u;
        } else {
          if (slipstream_block == ~0u) {
            const std::filesystem::path path =
                std::filesystem::path(data_directory) /
                ("slipstream_test_" + ReportStamp() + ".csv");
            log.Line(slipstream_test.Open(path.wstring(), RACE_AI_PROBE_VERSION)
                         ? "slipstream_test_open=true"
                         : "slipstream_test_open=false");
          }
          if (block.number != slipstream_block) {
            slipstream_block = block.number;
            char settings_text[200];
            std::snprintf(
                settings_text, sizeof(settings_text),
                "drivers=%d skill=%.2f verstappen=%d fun=%d catchup_off=%d "
                "overruled=%u script_calls=%u",
                policy_config.enabled ? 1 : 0, policy_config.skill,
                policy_config.extra_speed ? 1 : 0,
                race_ai::core::FunModeCounts(policy_config) ? 1 : 0,
                policy_catchup_disabled ? 1 : 0, g_stock_slipstream.overruled(),
                g_stock_slipstream.script_calls());
            slipstream_test.Block(block, settings_text);
          }
          WriteSlipstreamSamples(block, poll_qpc, tsc_hz, &slipstream_test);
        }
        if (!racing || !nitrous_trace) {
          g_nitrous_trace.End();  // A file for every race.
          nitrous_failed = false;
        } else if (!g_nitrous_trace.recording() && !nitrous_failed) {
          const std::filesystem::path path =
              std::filesystem::path(data_directory) /
              ("nitrous_trace_" + ReportStamp() + ".csv");
          nitrous_failed = !g_nitrous_trace.Begin(
              path.wstring(), RACE_AI_PROBE_VERSION, hz);
          log.Line(nitrous_failed ? "nitrous_trace_open=false"
                                  : "nitrous_trace_open=true");
          nitrous_shadow.NewRace();
          nitrous_settings.clear();
        }
        if (g_nitrous_trace.recording()) {
          char settings_text[200];
          std::snprintf(settings_text, sizeof(settings_text),
                        "drivers=%d skill=%.2f verstappen=%d fun=%d "
                        "catchup_off=%d slipstream=%d",
                        policy_config.enabled ? 1 : 0, policy_config.skill,
                        policy_config.extra_speed ? 1 : 0,
                        race_ai::core::FunModeCounts(policy_config) ? 1 : 0,
                        policy_catchup_disabled ? 1 : 0,
                        g_stock_slipstream.now());
          if (nitrous_settings != settings_text) {
            nitrous_settings = settings_text;
            g_nitrous_trace.Settings(static_cast<double>(poll_qpc) / hz,
                                     settings_text);
          }
          WriteNitrousSamples(poll_qpc, tsc_hz, &nitrous_shadow);
        }
      }
      if (feed_reader.RacingWithin(poll_qpc, 1u)) g_race_camera.SeeRace();
      // Our own test setting for the road comes first.
      if (track_config.wet_road_test < 0.0) {
        g_race_setup.Poll(feed_reader.RacingWithin(poll_qpc, 5u),
                          director->latest_race(),
                          static_cast<double>(GetTickCount64()) / 1000.0);
        const std::optional<float> wanted = g_race_setup.RoadWanted();
        if (SetUpRoad(wanted)) {
          char setup_line[96];
          std::snprintf(setup_line, sizeof(setup_line),
                        "race_setup road=%s wetness=%.2f",
                        wanted ? "set" : "as_in_the_game",
                        wanted ? static_cast<double>(*wanted) : -1.0);
          log.Line(setup_line);
        }
        if (g_setup_road.lost() != setup_road_lost) {
          setup_road_lost = g_setup_road.lost();
          if (setup_road_lost) log.Line("race_setup road=taken_by_the_game");
        }
      } else if (g_setup_road.held()) {
        SetUpRoad(std::nullopt);
      }
      race_ai::core::PlayerVehicleState player;
      if (feed_reader.RacingWithin(poll_qpc, 1u) &&
          g_native_trace.player().At(poll_qpc, hz, &player)) {
        FeedEvent& event = feed[count++];
        event = FeedEvent{};
        event.qpc = poll_qpc;
        event.kind = static_cast<std::uint32_t>(FeedKind::kPlayer);
        event.x = static_cast<float>(player.x);
        event.y = static_cast<float>(player.y);
        event.heading_x = static_cast<float>(player.velocity_x);
        event.heading_y = static_cast<float>(player.velocity_y);
      }
      if (feed_reader.RacingWithin(poll_qpc, 1u) &&
          GetTickCount64() >= next_conditions) {
        next_conditions = GetTickCount64() + 1000u;
        const Weather weather = ReadWeather();
        FeedEvent& event = feed[count++];
        event = FeedEvent{};
        event.qpc = poll_qpc;
        event.kind = static_cast<std::uint32_t>(FeedKind::kWeather);
        event.x = weather.rain;
        event.y = weather.road;
        event.z = weather.puddles;
        g_track_guide.SetRoadWetness(weather.road);
        if (!weather_logged || std::abs(weather.rain - last_weather.rain) > 0.05f ||
            std::abs(weather.road - last_weather.road) > 0.05f) {
          weather_logged = true;
          last_weather = weather;
          char weather_line[128];
          std::snprintf(weather_line, sizeof(weather_line),
                        "weather rain=%.3f road=%.3f puddles=%.3f",
                        weather.rain, weather.road, weather.puddles);
          log.Line(weather_line);
        }
        if (track_config.calm_half_test &&
            track_config.calm_game_drivers > 0.0) {
          const std::vector<race_ai::core::MixedGrid::Seat> seats = [] {
            const SpinHold hold(g_road_manners_lock);
            return g_calm_grid.seats();
          }();
          std::uint64_t sides = seats.size();
          for (const auto& seat : seats) {
            sides = (sides ^ seat.vehicle ^ (seat.game ? 1u : 0u)) *
                    0x100000001b3ull;
          }
          if (sides != calm_sides_logged) {
            calm_sides_logged = sides;
            for (const auto& seat : seats) {
              char seat_line[128];
              std::snprintf(seat_line, sizeof(seat_line),
                            "calm_test world=%llu model=%08X calm=%d",
                            static_cast<unsigned long long>(seat.vehicle),
                            seat.model, seat.game ? 0 : 1);
              log.Line(seat_line);
            }
          }
        }
        if (track_config.avoid_objects && sight.looks != sight_logged) {
          sight_logged = sight.looks;
          char sight_line[256];
          std::snprintf(
              sight_line, sizeof(sight_line),
              "vehicles_seen found=%u on_course=%zu racers_checked=%llu "
              "matched=%llu confirmed=%d refuted=%d failed=%u avoiding=%llu "
              "blocked=%llu",
              g_vehicle_watch.found(), sight.on_course,
              static_cast<unsigned long long>(sight.checked),
              static_cast<unsigned long long>(sight.matched),
              sight.confirmed ? 1 : 0, sight.refuted ? 1 : 0,
              g_vehicle_watch.failed(),
              static_cast<unsigned long long>(sight.avoided),
              static_cast<unsigned long long>(sight.blocked));
          log.Line(sight_line);
        }
        const std::uint64_t held =
            g_game_drivers_held.load(std::memory_order_relaxed) +
            g_game_drivers_eased.load(std::memory_order_relaxed);
        if (held != game_drivers_held_logged) {
          game_drivers_held_logged = held;
          char held_line[160];
          std::snprintf(held_line, sizeof(held_line),
                        "game_drivers held=%llu of=%llu eased=%llu pace=%.3f "
                        "places=%zu",
                        static_cast<unsigned long long>(
                            g_game_drivers_held.load(std::memory_order_relaxed)),
                        static_cast<unsigned long long>(
                            g_game_drivers_watched.load(
                                std::memory_order_relaxed)),
                        static_cast<unsigned long long>(
                            g_game_drivers_eased.load(
                                std::memory_order_relaxed)),
                        g_game_driver_pace.load(std::memory_order_relaxed),
                        usual_pace_file.places());
          log.Line(held_line);
        }
        const std::uint64_t asked =
            g_full_physics_asked.load(std::memory_order_relaxed);
        const std::uint64_t refused =
            g_full_physics_refused.load(std::memory_order_relaxed);
        if (asked + (refused != 0 ? 1u : 0u) != full_physics_logged) {
          full_physics_logged = asked + (refused != 0 ? 1u : 0u);
          char asked_line[128];
          std::snprintf(asked_line, sizeof(asked_line),
                        "full_physics_asked times=%llu refused=%llu let_go=%llu",
                        static_cast<unsigned long long>(asked),
                        static_cast<unsigned long long>(refused),
                        static_cast<unsigned long long>(
                            g_full_physics_let_go.load(
                                std::memory_order_relaxed)));
          log.Line(asked_line);
        }
        const GearWatch::Totals gears = g_gear_watch.totals();
        if (gears.called != gears_told.called ||
            gears.put_in != gears_told.put_in ||
            (gears_told.read == 0 && gears.read != 0) ||
            (gears_told.unread == 0 && gears.unread != 0) ||
            gears.waits_ended / 256 != gears_told.waits_ended / 256) {
          gears_told = gears;
          char gear_line[160];
          std::snprintf(gear_line, sizeof(gear_line),
                        "gearboxes read=%llu unread=%llu called=%llu "
                        "waits_ended=%llu held=%llu put_in=%llu",
                        static_cast<unsigned long long>(gears.read),
                        static_cast<unsigned long long>(gears.unread),
                        static_cast<unsigned long long>(gears.called),
                        static_cast<unsigned long long>(gears.waits_ended),
                        static_cast<unsigned long long>(gears.held),
                        static_cast<unsigned long long>(gears.put_in));
          log.Line(gear_line);
        }
        if (keep_logs && track_config.record_wheel_data && !wheel_data) {
          wheel_data = std::make_unique<WheelDataFile>();
          log.Line(wheel_data->Open(data_directory + L"\\wheel_data.bin",
                                    tsc_hz)
                       ? "wheel_data_open=true format=RAIWHL02"
                       : "wheel_data_open=false");
        }
        if (keep_logs && track_config.record_wheel_data) {
          std::array<ModeAControlSnapshot, 64> cars{};
          const std::size_t cars_seen =
              g_mode_a_control.Snapshots(
                  cars.data(), cars.size(),
                  poll_qpc > tsc_hz ? poll_qpc - tsc_hz : 0);
          const std::uint64_t players = g_track_guide.PlayersVehicle();
          for (std::size_t index = 0; index < cars_seen; ++index) {
            if (cars[index].vehicle != 0 && cars[index].vehicle != players &&
                poll_qpc < cars[index].qpc + tsc_hz) {
              wheel_data->Save(cars[index].vehicle, false, weather, poll_qpc);
            }
          }
          // After the start nothing says that the player's car is still there,
          // except that its memory still holds the same car.
          std::uint32_t entity = 0;
          if (players != 0 &&
              CopyLive(players + 0x9c, &entity, sizeof(entity))) {
            if (players != players_vehicle) {
              players_vehicle = players;
              players_entity = entity;
            }
            if (entity == players_entity) {
              wheel_data->Save(players, true, weather, poll_qpc);
            }
          }
        }
      }
      if (recording_ok && count != 0) {
        recording_ok =
            recording_log.Write(feed.data(), count * sizeof(FeedEvent));
      }
      if (report != nullptr && count != 0) {
        report->cars.Write(feed.data(), count * sizeof(FeedEvent));
      }
      g_ingame_menu.SetCourseStatus(director->status());
      race_ai::crash::SetRace(director->status());
    }
    {
      g_race_camera.Want(menu_overlay ? menu_overlay->race_camera
                                      : race_ai::core::RaceCamera::kGame);
      g_ingame_menu.SetCameraWorks(native_ok && g_race_camera.works());
      g_ingame_menu.SetNitrousWorks(race_ai::probe::kNitrousTriggerKnown);
      const bool trace = FileExists(camera_trace_path);
      if (trace && camera_log == nullptr) {
        camera_log = std::make_unique<LogFile>();
        const bool opened =
            camera_log->Open(data_directory + L"\\camera_trace.log");
        camera_log->Unhurried();
        camera_log->EndAfter(200000);
        log.Line(opened ? "camera_trace_open=true" : "camera_trace_open=false");
      }
      g_race_camera.Trace(trace);
      std::string line;
      if (camera_log != nullptr) {
        while (g_race_camera.NextTraceLine(&line)) camera_log->Line(line.c_str());
      }
      while (g_race_camera.News(&line)) log.Line(line.c_str());
    }
    if (keep_logs && hook_ok && now >= next_snapshot) {
      LogSnapshot(&log);
      next_snapshot = now + 250;
    }
    if (native_ok) {
      DrainNative(&log);
    }
    burst_logger.Poll(&g_native_trace);
    if (config_log_ok &&
        (g_writer_detour.installed() || g_consumer_detour.installed())) {
      DrainConfigTrace(&config_log);
    }
    if (command_log_ok && g_native_trace.drive_commands_observed() != 0) {
      DrainDriveCommands(&command_log);
    }
    if (scalar_log_ok && g_native_trace.scalar_setters_observed() != 0) {
      DrainScalarSetters(&scalar_log);
    }
    if (vehicle_field_log_ok &&
        g_native_trace.vehicle_fields_observed() != 0) {
      DrainVehicleFields(&vehicle_field_log);
    }
    if (vehicle_entity_log_ok &&
        g_native_trace.vehicle_entities_observed() != 0) {
      DrainVehicleEntities(&vehicle_entity_log);
    }
    if (call_origin_log_ok && g_native_trace.call_origins_observed() != 0) {
      DrainCallOrigins(&call_origin_log);
    }
    if (origin_object_log_ok &&
        g_native_trace.origin_objects_observed() != 0) {
      DrainOriginObjects(&origin_object_log);
    }
    if (wide_vehicle_body_log_ok &&
        g_native_trace.wide_vehicle_bodies_observed() != 0) {
      DrainWideVehicleBodies(&wide_vehicle_body_log);
    }
    if (mode_a_log_ok) {
      DrainModeACalls(&mode_a_log);
    }
    if (loop_now >= next_track_snapshot) {
      next_track_snapshot = loop_now + 250;
      if (track_guide_log_ok || report != nullptr) {
        std::array<TrackGuideSnapshot, 64> snapshots{};
        const std::uint64_t now_tsc = static_cast<std::uint64_t>(__rdtsc());
        const std::uint64_t window_ticks = tsc_hz * 3u / 4u;
        const std::uint64_t minimum_qpc =
            now_tsc > window_ticks ? now_tsc - window_ticks : 0;
        const std::size_t count = g_track_guide.Snapshots(
            snapshots.data(), snapshots.size(), minimum_qpc);
        for (std::size_t index = 0; index < count; ++index) {
          const TrackGuideSnapshot& snapshot = snapshots[index];
          char line[640];
          std::snprintf(
              line, sizeof(line),
              "track_guide_snapshot qpc=%llu target=0x%llX s=%.3f e=%.3f "
              "path_distance=%.3f speed=%.3f target_speed=%.3f "
              "profile_speed=%.3f lane=%.3f traffic_cap=%.3f "
              "native_lane=%u full_speed=%u trim=%.3f variant=%u "
              "point_a=%.2f,%.2f point_b=%.2f,%.2f "
              "flags=%u mistake=%u",
              static_cast<unsigned long long>(snapshot.qpc),
              static_cast<unsigned long long>(snapshot.target), snapshot.s,
              snapshot.lateral_error_m, snapshot.path_distance_m,
              snapshot.measured_speed_mps, snapshot.target_speed_mps,
              snapshot.profile_speed_mps, snapshot.lane_offset_m,
              snapshot.traffic_speed_cap_mps,
              (snapshot.flags & 4u) != 0 ? 1u : 0u,
              (snapshot.flags & 32u) != 0 ? 1u : 0u, snapshot.pace_trim_mps,
              snapshot.variant,
              snapshot.point_a_x,
              snapshot.point_a_y, snapshot.point_b_x, snapshot.point_b_y,
              snapshot.flags, snapshot.mistake);
          // What it is steering round: how far ahead, in which lane, how fast.
          if ((snapshot.flags & 128u) != 0) {
            const std::size_t used = std::strlen(line);
            std::snprintf(line + used, sizeof(line) - used,
                          " object=%.1f,%.2f,%.1f shift=%.2f",
                          snapshot.object_front_m, snapshot.object_lane_m,
                          snapshot.object_along_mps, snapshot.object_shift_m);
          }
          if (snapshot.fun_loss > 0.0) {
            const std::size_t used = std::strlen(line);
            std::snprintf(line + used, sizeof(line) - used,
                          " fun_gap=%.2f fun_loss=%.4f", snapshot.fun_gap_sec,
                          snapshot.fun_loss);
          }
          if (track_guide_log_ok) track_guide_log.Line(line);
          if (report != nullptr) report->guide.Line(line);
        }
      }
      if (mode_a_control_log_ok || report != nullptr) {
        std::array<TrackGuideRuntime::GripSlide, 64> slides{};
        const std::size_t slide_count =
            g_track_guide.DrainSlides(slides.data(), slides.size());
        for (std::size_t index = 0; index < slide_count; ++index) {
          char slide_line[160];
          std::snprintf(slide_line, sizeof(slide_line),
                        "car_grip_slide model=%08X s=%.1f speed=%.2f grip=%.4f",
                        slides[index].model, slides[index].s,
                        slides[index].speed_mps, slides[index].grip);
          if (mode_a_control_log_ok) mode_a_control_log.Line(slide_line);
          if (report != nullptr) report->control.Line(slide_line);
        }
        std::array<ModeAControlSnapshot, 64> snapshots{};
        const std::uint64_t now_tsc = static_cast<std::uint64_t>(__rdtsc());
        const std::uint64_t window_ticks = tsc_hz * 3u / 4u;
        const std::size_t count = g_mode_a_control.Snapshots(
            snapshots.data(), snapshots.size(),
            now_tsc > window_ticks ? now_tsc - window_ticks : 0);
        for (std::size_t index = 0; index < count; ++index) {
          const ModeAControlSnapshot& snapshot = snapshots[index];
          if (snapshot.qpc == 0 || now_tsc < snapshot.qpc ||
              now_tsc - snapshot.qpc > window_ticks) {
            continue;
          }
          const CarPhysics physics = ReadCarPhysics(snapshot.vehicle);
          char line_name[16];
          if (snapshot.plan >= 0) {
            std::snprintf(line_name, sizeof(line_name), "plan%d",
                          snapshot.plan);
          } else {
            std::snprintf(line_name, sizeof(line_name), "%s",
                          snapshot.trial_line ? "trial" : "main");
          }
          char line[1152];
          std::snprintf(
              line, sizeof(line),
              "mode_a_control_snapshot qpc=%llu target=0x%llX physics=0x%llX "
              "s=%.3f e=%.3f z=%.3f pitch=%.4f "
              "speed=%.3f target_speed=%.3f cmd_target=%.3f "
              "steer=%.4f "
              "throttle=%.4f brake=%.4f corner=%u mistake=%u "
              "formation=%u gap=%.2f front_speed=%.2f "
              "raw_throttle=%.4f raw_brake=%.4f "
              "yaw_rate=%.4f yaw_error=%.4f lateral_rate=%.3f stability=%.4f "
              "recovery=%u "
              "native_steer=%.4f native_throttle=%.4f native_brake=%.4f "
              "lane_error=%.3f needed_decel=%.2f model=%08X grip=%.4f "
              "crest=%.2f traffic_decel=%.2f slide=%.1f asked=%.2f driver=%s "
              "line=%s physics=%u policy=0x%X active=%u idle_ms=%d "
              "record_owned=%u calm=%.2f wet_grip=%.3f help=%.1f inside=%.2f",
              static_cast<unsigned long long>(snapshot.qpc),
              static_cast<unsigned long long>(snapshot.target),
              static_cast<unsigned long long>(snapshot.physics), snapshot.s,
              snapshot.lateral_error_m, snapshot.position_z_m,
              snapshot.pitch_rad, snapshot.speed_mps,
              snapshot.target_speed_mps, snapshot.command_target_speed_mps,
              snapshot.steer, snapshot.throttle,
              snapshot.brake, snapshot.in_corner ? 1u : 0u,
              static_cast<unsigned int>(snapshot.mistake),
              static_cast<unsigned int>(snapshot.formation_active ? 1u : 0u),
              snapshot.formation_gap_m, snapshot.formation_front_speed_mps,
              snapshot.raw_throttle_target, snapshot.raw_brake_target,
              snapshot.yaw_rate_radps, snapshot.yaw_error_radps,
              snapshot.lateral_rate_mps, snapshot.stability_cut,
              static_cast<unsigned int>(snapshot.recovery_active ? 1u : 0u),
              snapshot.native_steer, snapshot.native_throttle,
              snapshot.native_brake, snapshot.lane_error_m,
              snapshot.needed_decel_mps2, snapshot.model, snapshot.car_grip,
              snapshot.crest_calm, snapshot.traffic_decel_mps2,
              snapshot.slide_rad * 57.29578, snapshot.asked_mps,
              snapshot.game_driven ? "game" : "ours",
              line_name,
              static_cast<unsigned int>(physics.reading.level()),
              physics.reading.policy, physics.active ? 1u : 0u,
              physics.idle_ms, physics.owned ? 1u : 0u, snapshot.straight_calm,
              snapshot.wet_grip, SpeedHelp::Read(snapshot.vehicle),
              snapshot.inside_shift_m);
          if (snapshot.two_wheels) {
            const std::size_t used = std::strlen(line);
            std::snprintf(line + used, sizeof(line) - used,
                          " bike=%s bike_share=%.3f bike_cap=%.1f",
                          snapshot.bike.active ? "planned" : "game",
                          snapshot.bike.share, snapshot.bike.cap_mps);
          }
          if (mode_a_control_log_ok) mode_a_control_log.Line(line);
          if (report != nullptr) report->control.Line(line);
        }
      }
    }
    Sleep(100);
  }

  g_speed_help.on.store(false, std::memory_order_relaxed);
  g_speed_help.TidyUp(true);
  g_stock_slipstream.GiveBack();
  g_nitrous_trace.Watch(false);
  g_nitrous_trace.End();
  // Needs the hook behind the scripts' calls, so before that is taken out.
  g_race_camera.SwitchOff();
  if (!g_race_camera.WaitUntilBack(2500)) log.Line("race_camera_back=false");
  SetUpRoad(std::nullopt);
  bool restored = true;
  std::string restore_error;
  g_mode_a_capture.store(false, std::memory_order_release);
  for (std::size_t index = 0; index < g_mode_a_detours.size(); ++index) {
    if (!g_mode_a_detours[index].installed()) continue;
    std::string error;
    if (!g_mode_a_detours[index].Restore(&error)) {
      restored = false;
      if (!restore_error.empty()) restore_error += "; ";
      restore_error += error;
    }
  }
  if (g_vehicle_entity_detour.installed()) {
    std::string error;
    if (!g_vehicle_entity_detour.Restore(&error)) {
      restored = false;
      if (!restore_error.empty()) restore_error += "; ";
      restore_error += error;
    }
  }
  if (g_vehicle_entity_b_detour.installed()) {
    std::string error;
    if (!g_vehicle_entity_b_detour.Restore(&error)) {
      restored = false;
      if (!restore_error.empty()) restore_error += "; ";
      restore_error += error;
    }
  }
  if (g_vehicle_entity_c_detour.installed()) {
    std::string error;
    if (!g_vehicle_entity_c_detour.Restore(&error)) {
      restored = false;
      if (!restore_error.empty()) restore_error += "; ";
      restore_error += error;
    }
  }
  if (g_vehicle_scalar_detour.installed()) {
    std::string error;
    if (!g_vehicle_scalar_detour.Restore(&error)) {
      restored = false;
      if (!restore_error.empty()) restore_error += "; ";
      restore_error += error;
    }
  }
  if (g_vehicle_limit_detour.installed()) {
    std::string error;
    if (!g_vehicle_limit_detour.Restore(&error)) {
      restored = false;
      if (!restore_error.empty()) restore_error += "; ";
      restore_error += error;
    }
  }
  if (g_drive_command_detour.installed()) {
    std::string error;
    if (!g_drive_command_detour.Restore(&error)) {
      restored = false;
      if (!restore_error.empty()) restore_error += "; ";
      restore_error += error;
    }
  }
  if (g_consumer_detour.installed()) {
    std::string error;
    if (!g_consumer_detour.Restore(&error)) {
      restored = false;
      if (!restore_error.empty()) restore_error += "; ";
      restore_error += error;
    }
  }
  if (g_writer_detour.installed()) {
    std::string error;
    if (!g_writer_detour.Restore(&error)) {
      restored = false;
      if (!restore_error.empty()) restore_error += "; ";
      restore_error += error;
    }
  }
  if (g_native_tap.installed()) {
    std::string error;
    if (!g_native_tap.Restore(&error)) {
      restored = false;
      if (!restore_error.empty()) restore_error += "; ";
      restore_error += error;
    }
  }
  if (g_detour.installed()) {
    std::string script_restore_error;
    const bool script_restored = g_detour.Restore(&script_restore_error);
    if (!script_restored) {
      restored = false;
      if (!restore_error.empty()) {
        restore_error += "; ";
      }
      restore_error += script_restore_error;
    }
  }
  if (g_ingame_menu.started()) {
    g_ingame_menu.Stop();
    log.Line("settings_screen_stopped");
  }
  // Restoration has joined both producers. Drain the tail they placed in the
  // ring before writing the final watermark.
  DrainNative(&log);
  burst_logger.Finish(&g_native_trace);
  if (mode_a_log_ok) {
    DrainModeACalls(&mode_a_log);
    const bool flushed = mode_a_log.Flush();
    char mode_a_stop[640];
    std::snprintf(
        mode_a_stop, sizeof(mode_a_stop),
        "mode_a_stop enabled=%s hooks_ok=%zu published=%llu dropped=%llu "
        "bytes=%llu site_counts=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
        "%llu,%llu,%llu,%llu "
        "write_failed=%s flushed=%s restored=%s",
        mode_a_requested_last ? "true" : "false", mode_a_hooks_ok,
        static_cast<unsigned long long>(g_mode_a_ring.published()),
        static_cast<unsigned long long>(g_mode_a_ring.dropped()),
        static_cast<unsigned long long>(mode_a_log.written_bytes()),
        static_cast<unsigned long long>(
            g_mode_a_site_events[0].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_mode_a_site_events[1].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_mode_a_site_events[2].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_mode_a_site_events[3].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_mode_a_site_events[4].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_mode_a_site_events[5].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_mode_a_site_events[6].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_mode_a_site_events[7].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_mode_a_site_events[8].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_mode_a_site_events[9].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_mode_a_site_events[10].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_mode_a_site_events[11].load(std::memory_order_relaxed)),
        mode_a_log.failed() ? "true" : "false", flushed ? "true" : "false",
        restored ? "true" : "false");
    log.Line(mode_a_stop);
  }
  if (mode_a_control_log_ok) {
    char control_stop[384];
    std::snprintf(
        control_stop, sizeof(control_stop),
        "mode_a_control_stop enabled=%s steer_applied=%llu "
        "throttle_applied=%llu brake_applied=%llu restored=%s",
        g_mode_a_control.enabled() ? "true" : "false",
        static_cast<unsigned long long>(g_mode_a_control.steer_applied()),
        static_cast<unsigned long long>(g_mode_a_control.throttle_applied()),
        static_cast<unsigned long long>(g_mode_a_control.brake_applied()),
        restored ? "true" : "false");
    mode_a_control_log.Line(control_stop);
    log.Line(control_stop);
  }
  if (command_log_ok) {
    DrainDriveCommands(&command_log);
    char command_stop[256];
    std::snprintf(
        command_stop, sizeof(command_stop),
        "drive_command_stop hook=%s observed=%llu dropped=%llu in_flight=%u restored=%s",
        drive_command_ok ? "true" : "false",
        static_cast<unsigned long long>(
            g_native_trace.drive_commands_observed()),
        static_cast<unsigned long long>(
            g_native_trace.drive_commands_dropped()),
        g_drive_command_detour.in_flight(), restored ? "true" : "false");
    command_log.Line(command_stop);
    if (restored) command_log.Line("shutdown_clean=true");
    log.Line(command_stop);
  }
  if (scalar_log_ok) {
    DrainScalarSetters(&scalar_log);
    char scalar_stop[512];
    std::snprintf(
        scalar_stop, sizeof(scalar_stop),
        "scalar_setter_stop limit_hook=%s scalar_hook=%s observed=%llu "
        "dropped=%llu speed_capped=%llu steer_bias_applied=%llu "
        "policy_modified=%llu policy_mistakes=%llu "
        "policy_dropped=%llu policy_evictions=%llu limit_in_flight=%u "
        "scalar_in_flight=%u restored=%s",
        vehicle_limit_ok ? "true" : "false",
        vehicle_scalar_ok ? "true" : "false",
        static_cast<unsigned long long>(
            g_native_trace.scalar_setters_observed()),
        static_cast<unsigned long long>(
            g_native_trace.scalar_setters_dropped()),
        static_cast<unsigned long long>(
            g_scalar_setters_capped.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_steer_bias_applied.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_driver_policy_modified.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_driver_policy_mistakes.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(g_driver_skill.dropped()),
        static_cast<unsigned long long>(g_driver_skill.evictions()),
        g_vehicle_limit_detour.in_flight(),
        g_vehicle_scalar_detour.in_flight(), restored ? "true" : "false");
    scalar_log.Line(scalar_stop);
    if (restored) scalar_log.Line("shutdown_clean=true");
    log.Line(scalar_stop);
  }
  if (track_guide_log_ok) {
    char track_stop[512];
    std::snprintf(
        track_stop, sizeof(track_stop),
        "track_controller_stop enabled=%s guidance_applied=%llu "
        "speed_capped=%llu speed_commanded=%llu write_failures=%llu "
        "evaluations=%llu corners=%llu "
        "mistakes=%llu dropped=%llu evictions=%llu restored=%s",
        g_track_guide.enabled() ? "true" : "false",
        static_cast<unsigned long long>(
            g_track_guidance_applied.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_track_speed_capped.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_track_speed_commanded.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_track_write_failures.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(g_track_guide.guided_evaluations()),
        static_cast<unsigned long long>(g_track_guide.corners()),
        static_cast<unsigned long long>(g_track_guide.mistakes()),
        static_cast<unsigned long long>(g_track_guide.dropped()),
        static_cast<unsigned long long>(g_track_guide.evictions()),
        restored ? "true" : "false");
    track_guide_log.Line(track_stop);
    if (restored) track_guide_log.Line("shutdown_clean=true");
    log.Line(track_stop);
  }
  if (vehicle_field_log_ok) {
    DrainVehicleFields(&vehicle_field_log);
    const bool flushed = vehicle_field_log.Flush();
    char vehicle_field_stop[384];
    std::snprintf(
        vehicle_field_stop, sizeof(vehicle_field_stop),
        "vehicle_field_stop observed=%llu dropped=%llu bytes=%llu "
        "write_failed=%s flushed=%s restored=%s",
        static_cast<unsigned long long>(
            g_native_trace.vehicle_fields_observed()),
        static_cast<unsigned long long>(
            g_native_trace.vehicle_fields_dropped()),
        static_cast<unsigned long long>(vehicle_field_log.written_bytes()),
        vehicle_field_log.failed() ? "true" : "false",
        flushed ? "true" : "false", restored ? "true" : "false");
    log.Line(vehicle_field_stop);
  }
  if (vehicle_entity_log_ok) {
    DrainVehicleEntities(&vehicle_entity_log);
    const bool flushed = vehicle_entity_log.Flush();
    char vehicle_entity_stop[512];
    std::snprintf(
        vehicle_entity_stop, sizeof(vehicle_entity_stop),
        "vehicle_entity_stop observed=%llu dropped=%llu bytes=%llu "
        "hook_a=%llu hook_b=%llu hook_c=%llu "
        "write_failed=%s flushed=%s restored=%s",
        static_cast<unsigned long long>(
            g_native_trace.vehicle_entities_observed()),
        static_cast<unsigned long long>(
            g_native_trace.vehicle_entities_dropped()),
        static_cast<unsigned long long>(vehicle_entity_log.written_bytes()),
        static_cast<unsigned long long>(
            g_vehicle_entity_hook_hits[0].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_vehicle_entity_hook_hits[1].load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_vehicle_entity_hook_hits[2].load(std::memory_order_relaxed)),
        vehicle_entity_log.failed() ? "true" : "false",
        flushed ? "true" : "false", restored ? "true" : "false");
    log.Line(vehicle_entity_stop);
  }
  if (call_origin_log_ok) {
    DrainCallOrigins(&call_origin_log);
    char origin_stop[320];
    std::snprintf(origin_stop, sizeof(origin_stop),
                  "call_origin_stop observed=%llu objects_observed=%llu "
                  "objects_dropped=%llu restored=%s",
                  static_cast<unsigned long long>(
                      g_native_trace.call_origins_observed()),
                  static_cast<unsigned long long>(
                      g_native_trace.origin_objects_observed()),
                  static_cast<unsigned long long>(
                      g_native_trace.origin_objects_dropped()),
                  restored ? "true" : "false");
    call_origin_log.Line(origin_stop);
    log.Line(origin_stop);
  }
  if (origin_object_log_ok) {
    DrainOriginObjects(&origin_object_log);
    const bool flushed = origin_object_log.Flush();
    char origin_object_stop[384];
    std::snprintf(
        origin_object_stop, sizeof(origin_object_stop),
        "origin_object_stop observed=%llu dropped=%llu bytes=%llu "
        "write_failed=%s flushed=%s restored=%s",
        static_cast<unsigned long long>(
            g_native_trace.origin_objects_observed()),
        static_cast<unsigned long long>(
            g_native_trace.origin_objects_dropped()),
        static_cast<unsigned long long>(origin_object_log.written_bytes()),
        origin_object_log.failed() ? "true" : "false",
        flushed ? "true" : "false", restored ? "true" : "false");
    log.Line(origin_object_stop);
  }
  if (wide_vehicle_body_log_ok) {
    DrainWideVehicleBodies(&wide_vehicle_body_log);
    const bool flushed = wide_vehicle_body_log.Flush();
    char wide_stop[384];
    std::snprintf(
        wide_stop, sizeof(wide_stop),
        "wide_vehicle_body_stop observed=%llu dropped=%llu bytes=%llu "
        "write_failed=%s flushed=%s restored=%s",
        static_cast<unsigned long long>(
            g_native_trace.wide_vehicle_bodies_observed()),
        static_cast<unsigned long long>(
            g_native_trace.wide_vehicle_bodies_dropped()),
        static_cast<unsigned long long>(wide_vehicle_body_log.written_bytes()),
        wide_vehicle_body_log.failed() ? "true" : "false",
        flushed ? "true" : "false", restored ? "true" : "false");
    log.Line(wide_stop);
  }
  if (keep_logs) WriteNativeHistogram(data_directory, &log);
  if (config_log_ok) {
    DrainConfigTrace(&config_log);
    char config_stop[384];
    std::snprintf(
        config_stop, sizeof(config_stop),
        "config_trace_stop writer_hook=%s consumer_hook=%s "
        "writer_in_flight=%u consumer_in_flight=%u writers=%llu "
        "suppressed_writers=%llu consumer_calls=%llu bypassed_consumers=%llu "
        "sampled=%llu dropped=%llu restored=%s",
        config_writer_ok ? "true" : "false",
        config_consumer_ok ? "true" : "false",
        g_writer_detour.in_flight(), g_consumer_detour.in_flight(),
        static_cast<unsigned long long>(g_config_trace.writers()),
        static_cast<unsigned long long>(g_config_trace.suppressed_writers()),
        static_cast<unsigned long long>(g_config_trace.consumer_calls()),
        static_cast<unsigned long long>(g_config_trace.bypassed_consumers()),
        static_cast<unsigned long long>(g_config_trace.observed()),
        static_cast<unsigned long long>(g_config_trace.dropped()),
        restored ? "true" : "false");
    config_log.Line(config_stop);
    if (restored) {
      config_log.Line("shutdown_clean=true");
    }
    log.Line(config_stop);
  }
  char final_line[384];
  std::snprintf(final_line, sizeof(final_line),
                "probe_stop hook_installed=%s restored=%s in_flight=%u total_script_ticks=%llu "
                "native_hook=%s native_in_flight=%u native_observed=%llu native_dropped=%llu "
                "histogram_dropped=%llu",
                hook_ok ? "true" : "false", restored ? "true" : "false",
                g_detour.in_flight(),
                static_cast<unsigned long long>(g_scripts.total_ticks()),
                native_ok ? "true" : "false", g_native_tap.in_flight(),
                static_cast<unsigned long long>(g_native_trace.observed()),
                static_cast<unsigned long long>(g_native_trace.dropped()),
                static_cast<unsigned long long>(
                    g_native_trace.histogram_dropped()));
  log.Line(final_line);
  if (!restored) {
    log.Line(("restore_error=" + restore_error).c_str());
  } else {
    log.Line("shutdown_clean=true");
  }
  race_ai::crash::Uninstall();
  CloseHandle(g_worker);
  g_worker = nullptr;
  return restored ? 0 : 2;
}

// The worker thread cannot go on. The hooks stay in the game's code, and what
// they read is global or never freed, so all there is to do is to have them
// leave everything to the game, as with the drivers switched off, and to say
// so. There may be no memory left: nothing here asks for any.
void GiveUp(const char* reason) noexcept {
  g_track_guide.SwitchOff();
  g_mode_a_control.SwitchOff();
  g_driver_skill.SwitchOff();
  g_race_camera.SwitchOff();  // The hook stays, and gives the view back.
  g_nitrous_trace.Watch(false);
  g_speed_help.on.store(false, std::memory_order_relaxed);
  g_stock_slipstream.GiveBack();
  g_config_catchup_disabled.store(false, std::memory_order_release);
  g_bypass_native_consumer.store(false, std::memory_order_release);
  g_consumer_detour.SetBypassOriginal(false);
  g_suppress_native_config.store(false, std::memory_order_release);
  g_speed_demand_cap.store(0.0f, std::memory_order_release);
  g_steer_bias_meters.store(0.0f, std::memory_order_release);
  g_calm_game_drivers.store(0.0f, std::memory_order_relaxed);
  g_game_driver_pace.store(1.0f, std::memory_order_relaxed);
  g_race_active.store(false, std::memory_order_relaxed);
  SetUpRoad(std::nullopt);
  g_mode_a_capture.store(false, std::memory_order_release);
  g_deep_diagnostics.store(false, std::memory_order_release);

  // Beside the DLL, as ModuleDirectory has it.
  static wchar_t path[32768 + 32];
  const DWORD size = GetModuleFileNameW(g_module, path, 32768);
  std::size_t end = size < 32768 ? size : 0;
  while (end != 0 && path[end - 1] != L'\\' && path[end - 1] != L'/') --end;
  std::wcscpy(path + end, L"race_ai\\probe.log");
  LogFile log;
  char line[256];
  std::snprintf(line, sizeof(line),
                "worker_failed reason=%s driving=game until=restart", reason);
  if (log.Continue(path)) log.Line(line);

  // With our jumps still in the game this DLL must not go away.
  HMODULE kept = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                         GET_MODULE_HANDLE_EX_FLAG_PIN,
                     reinterpret_cast<const wchar_t*>(&g_module), &kept);
  // Nobody would act on what is set there.
  g_ingame_menu.Stop();
  // Whoever was still giving a car speed has finished by now.
  Sleep(100);
  g_speed_help.TidyUp(true);
  log.Line("worker_stopped hooks=idle");
  CloseHandle(g_worker);
  g_worker = nullptr;
}

// What gets out of a thread ends the game. Only C++ exceptions are caught here;
// a crash goes on to the crash log.
DWORD WINAPI WorkerMain(void*) {
  try {
    return RunWorker();
  } catch (const std::filesystem::filesystem_error&) {
    GiveUp("file system");  // Its own text names the player's folders.
  } catch (const std::exception& error) {
    GiveUp(error.what());
  } catch (...) {
    GiveUp("unknown");
  }
  return 3;
}

}  // namespace

extern "C" __declspec(dllexport) void __cdecl RaceAI_Stop(void) {
  g_stop.store(true, std::memory_order_release);
}

extern "C" __declspec(dllexport) const char* __cdecl RaceAI_ProbeVersion(void) {
  return RACE_AI_PROBE_VERSION;
}

BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID process_ends) {
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(module);
    g_module = module;
    // The hooks lead into this module, so it stays until the game ends, whoever
    // calls FreeLibrary. Before the worker, which could be cut off just as well.
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(module), &pinned);
    g_worker = CreateThread(nullptr, 0, &WorkerMain, nullptr, 0, nullptr);
  } else if (reason == DLL_PROCESS_DETACH && process_ends != nullptr) {
    race_ai::crash::AtExit();
  }
  return TRUE;
}
