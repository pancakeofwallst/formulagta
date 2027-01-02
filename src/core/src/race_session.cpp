#include "race_ai/core/race_session.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

namespace race_ai::core {
namespace {

// Cars jumping further than this between two updates were moved by the game.
// The one recorded respawn during a race moved a car 24 m.
constexpr double kJumpM = 40.0;
// The game puts a stuck car back up to 100 m from where it was (Rialto Run,
// 2026-12-24: 49, 78 and 100 m within a second, which looked like a new race).
constexpr double kPutBackM = 150.0;
// Before this, everyone is still that close to the start, so a jump there may
// well be a retry.
constexpr double kPutBackFromSec = 15.0;
// Drivers heard from this recently are still in the race.
constexpr double kStillHereSec = 1.5;
// A driver unseen for this long has to prove it carried on.
constexpr double kGapSec = 2.0;
// Drivers of one new race show up within this time of each other.
constexpr double kStartWindowSec = 3.0;
// A car not heard from since this long before the newest one appeared belongs to
// the race before. The game replaces every car that crosses the finish by a new
// one that rolls on, so those looked new as well, and two of them once spoiled the
// field of a retry (Airport Run, 2026-12-25: they went 1.4 s before it came).
constexpr double kGoneSec = 1.0;
constexpr double kQuietSec = 10.0;
// The first checkpoint can be announced this long before the cars move.
constexpr double kEarlyMarkerSec = 8.0;
constexpr std::size_t kMaximumMarkers = 2000;
constexpr std::size_t kMaximumTraffic = 100000;

constexpr double kGridDistanceM = 20.0;
constexpr double kGridShare = 0.8;
constexpr double kGridAlongM = 250.0;
// A side street the field starts from: how far ahead it meets the course, and how
// far to the side of where a car points.
constexpr double kJoinAheadM = 80.0;
constexpr double kJoinAsideM = 8.0;
// A few opponents are a whole field once no other has appeared for this long.
constexpr double kFieldCompleteSec = 0.5;
// Recorded fields came within 0.25 s, stand-ins after a finish took 0.55 s or more
// (147 recordings, 2026-12-24 and 25).
constexpr double kFieldTogetherSec = 0.4;
constexpr double kMarkerDistanceM = 20.0;
constexpr double kTrafficDistanceM = 6.0;
constexpr double kTrafficHeightM = 4.0;
// Corner grip below this share of tarmac's is a loose road. The game's tyres
// have 0.74 of their grip or less there, and every tarmac course learned so far
// came out at 1.00.
constexpr double kLooseRoadGrip = 0.85;

// The nearest sample of a course. Scans all of them: this runs rarely.
struct Nearest {
  double distance = std::numeric_limits<double>::infinity();
  std::size_t index = 0;
};

template <typename Accept>
Nearest FindNearest(const PlannedPath& path, const Vec3& at, Accept accept) {
  Nearest nearest;
  const std::vector<CenterlineSample>& samples = path.centerline().samples;
  for (std::size_t index = 0; index < samples.size(); ++index) {
    const double distance =
        std::hypot(samples[index].x - at.x, samples[index].y - at.y);
    if (distance < nearest.distance && accept(samples[index])) {
      nearest.distance = distance;
      nearest.index = index;
    }
  }
  return nearest;
}

// Whether a marker is on a circuit after the last checkpoint known there and
// before the first. With one known, that is the whole lap.
bool AfterLastKnown(const PlannedPath& path, const std::vector<Vec3>& known,
                    const Vec3& marker) {
  const std::vector<CenterlineSample>& samples = path.centerline().samples;
  const auto any = [](const CenterlineSample&) { return true; };
  const std::size_t count = samples.size();
  if (count == 0) return false;
  const std::size_t last = FindNearest(path, known.back(), any).index;
  const std::size_t first = FindNearest(path, known.front(), any).index;
  const std::size_t stretch = last == first ? count : (first + count - last) % count;
  for (std::size_t step = 1; step < stretch; ++step) {
    const CenterlineSample& at = samples[(last + step) % count];
    if (std::hypot(at.x - marker.x, at.y - marker.y) <= kMarkerDistanceM) {
      return true;
    }
  }
  return false;
}

}  // namespace

std::vector<Vec3> RaceRecord::Checkpoints() const {
  std::vector<Vec3> result;
  for (const RaceMarker& marker : markers) {
    if (marker.kind == RaceMarkerKind::kCheckpoint) result.push_back(marker.at);
  }
  return result;
}

std::vector<std::uint32_t> RaceRecord::Models() const {
  std::set<std::uint32_t> models;
  for (const RacerSample& car : grid) {
    if (car.model != 0) models.insert(car.model);
  }
  return {models.begin(), models.end()};
}

std::optional<RaceMarker> RaceRecord::EarlyCheckpoint() const {
  std::optional<RaceMarker> early;
  for (const RaceMarker& marker : markers) {
    if (marker.kind == RaceMarkerKind::kCheckpoint && marker.t < start_t) {
      early = marker;
    }
  }
  return early;
}

bool CheckpointsFit(const std::vector<Vec3>& known, const PlannedPath& path,
                    const RaceRecord& race, const CheckpointRule& rule) {
  const std::size_t count = known.size();
  if (count == 0) return true;
  const bool closed = path.centerline().closed;
  const auto same = [&](std::size_t index, const Vec3& at) {
    return std::hypot(known[index].x - at.x, known[index].y - at.y) <=
           rule.same_m;
  };
  const std::optional<RaceMarker> early = race.EarlyCheckpoint();
  // Follows the announcements from one time on. The first must be the course's
  // first, unless it came so late that the real first was clearly missed.
  const auto follows = [&](double from_t, bool may_join_late) {
    std::optional<std::size_t> at;
    for (const RaceMarker& marker : race.markers) {
      if (marker.kind != RaceMarkerKind::kCheckpoint || marker.t < from_t) {
        continue;
      }
      if (at.has_value()) {
        if (same(*at, marker.at)) continue;  // Announced again.
        std::size_t next = *at + 1;
        if (next == count) {
          if (!closed) return false;
          next = 0;
        }
        if (!same(next, marker.at)) {
          // One the list does not have. The next may be another, or the first.
          // Nobody gets to a second one this soon after the start: then it is
          // the race's own first, and the one before was left over from another.
          if (next == 0 && !rule.complete &&
              marker.t > race.start_t + kEarlyMarkerSec &&
              AfterLastKnown(path, known, marker.at)) {
            continue;
          }
          return false;
        }
        at = next;
        continue;
      }
      if (same(0, marker.at)) {
        at = 0;
      } else if (rule.first_optional && count > 1 && same(1, marker.at)) {
        at = 1;
      } else if (may_join_late && marker.t > race.start_t + kEarlyMarkerSec) {
        for (std::size_t index = 1; index < count && !at; ++index) {
          if (same(index, marker.at)) at = index;
        }
      }
      if (!at.has_value()) return false;
    }
    return true;
  };
  if (!early.has_value()) return follows(race.start_t, true);
  if (follows(early->t, false)) return true;
  // Was the early one only left over from an abandoned race? Then this race
  // announces its own first checkpoint soon after the start.
  for (const RaceMarker& marker : race.markers) {
    if (marker.kind != RaceMarkerKind::kCheckpoint || marker.t < race.start_t) {
      continue;
    }
    return marker.t <= race.start_t + kEarlyMarkerSec &&
           follows(race.start_t, false);
  }
  return false;
}

bool StandingStart(const std::vector<Vec3>& known, const RaceRecord& race,
                   const CheckpointRule& rule) {
  if (!race.EarlyCheckpoint().has_value()) return false;
  if (known.empty()) return true;
  for (const RaceMarker& marker : race.markers) {
    if (marker.kind != RaceMarkerKind::kCheckpoint || marker.t < race.start_t) {
      continue;
    }
    if (marker.t > race.start_t + kEarlyMarkerSec) return true;
    const auto first = known.begin();
    const auto last =
        first + std::min<std::size_t>(known.size(), rule.first_optional ? 2 : 1);
    return std::none_of(first, last, [&](const Vec3& at) {
      return std::hypot(at.x - marker.at.x, at.y - marker.at.y) <= rule.same_m;
    });
  }
  return true;
}

std::optional<Vec3> RaceRecord::Finish() const {
  for (auto marker = markers.rbegin(); marker != markers.rend(); ++marker) {
    if (marker->kind == RaceMarkerKind::kFinish) return marker->at;
  }
  return std::nullopt;
}

void RaceSession::AddRacer(const RacerSample& sample) {
  if (sample.driver == 0 || !std::isfinite(sample.t) ||
      !std::isfinite(sample.at.x) || !std::isfinite(sample.at.y) ||
      !std::isfinite(sample.at.z)) {
    return;
  }
  Driver& driver = drivers_[sample.driver];
  const double gap = sample.t - driver.last_t;
  const double moved = std::hypot(sample.at.x - driver.last_at.x,
                                  sample.at.y - driver.last_at.y);
  const bool carried_on =
      gap <= kGapSec ? moved <= kJumpM
                     : moved <= 6.0 + 0.30 * std::max(0.0, driver.speed);
  // A driver not seen before has an infinite gap and an arbitrary position.
  if (driver.last_t < -1.0e8 || !carried_on) {
    driver.fresh = true;
    driver.put_back = active_ && gap <= kGapSec && moved <= kPutBackM &&
                      sample.t - record_.start_t >= kPutBackFromSec;
    driver.fresh_t = sample.t;
    driver.fresh_sec = 0.0;
    driver.first = sample;
    driver.speed = 0.0;
  } else if (gap > 0.02 && gap <= kGapSec) {
    driver.speed = std::min(120.0, moved / gap);
  }
  driver.last_t = sample.t;
  driver.last_at = sample.at;
  latest_t_ = std::max(latest_t_, sample.t);
  record_.last_t = sample.t;
  if (record_.samples.size() < kMaximumSamples) {
    record_.samples.push_back(
        LearnSample{sample.t, sample.driver, static_cast<float>(sample.at.x),
                    static_cast<float>(sample.at.y),
                    static_cast<float>(sample.at.z), sample.physics});
  }
}

void RaceSession::AddMarker(const RaceMarker& marker) {
  recent_markers_.push_back(marker);
  recent_markers_.erase(
      std::remove_if(recent_markers_.begin(), recent_markers_.end(),
                     [&](const RaceMarker& old) {
                       return old.t < marker.t - kEarlyMarkerSec - kStartWindowSec;
                     }),
      recent_markers_.end());
  if (!active_) return;
  // The finish can be announced after the cars have stopped. Hand the race out
  // again, because a point-to-point course is no use without it.
  if (marker.kind == RaceMarkerKind::kFinish && !record_.Finish().has_value()) {
    reported_samples_ = 0;
  }
  if (record_.markers.size() < kMaximumMarkers) {
    record_.markers.push_back(marker);
  }
}

void RaceSession::AddTraffic(const TrafficSample& sample) {
  if (active_ && record_.traffic.size() < kMaximumTraffic) {
    record_.traffic.push_back(sample);
  }
}

RaceSession::Update RaceSession::Poll(double now) {
  Update update;
  // Enough drivers placed afresh at about the same time make a new race.
  int fresh = 0;
  int known = 0;
  int still_known = 0;
  int put_back = 0;
  int here = 0;
  double start = std::numeric_limits<double>::infinity();
  double start_of_all = start;
  double latest_fresh = -start;
  const double looked_sec =
      last_poll_t_ ? std::clamp(now - *last_poll_t_, 0.0, kFieldCompleteSec)
                   : 0.0;
  last_poll_t_ = now;
  double newest = -start;
  for (const auto& entry : drivers_) {
    if (entry.second.fresh) newest = std::max(newest, entry.second.fresh_t);
  }
  const auto gone = [&](const Driver& driver) {
    return driver.last_t < newest - kGoneSec;
  };
  for (auto& entry : drivers_) {
    Driver& driver = entry.second;
    if (driver.last_t >= now - kQuietSec) ++known;
    // The window only runs while we look: a busy computer once held this up for
    // three seconds just as a race began, and the race was missed (Little Cuba
    // Run, 2026-12-25).
    driver.fresh_sec += looked_sec;
    if (driver.fresh && (driver.fresh_sec > kStartWindowSec ||
                         driver.fresh_t < newest - kStartWindowSec)) {
      driver.fresh = false;
    }
    here += driver.last_t >= now - kStillHereSec ? 1 : 0;
    if (gone(driver)) continue;
    if (driver.last_t >= now - kQuietSec) ++still_known;
    if (driver.fresh) {
      start_of_all = std::min(start_of_all, driver.fresh_t);
      latest_fresh = std::max(latest_fresh, driver.fresh_t);
    }
    if (driver.fresh && driver.put_back) {
      ++put_back;
    } else if (driver.fresh) {
      ++fresh;
      start = std::min(start, driver.fresh_t);
    }
  }
  // A retry moves everybody, however near the start they were. After a pile-up
  // somebody is still driving.
  if (put_back > 0 && fresh + put_back >= here) {
    fresh += put_back;
    start = start_of_all;
  }
  if (active_ && fresh > 0 && start >= record_.start_t &&
      start - record_.start_t <= kStartWindowSec) {
    // The rest of a field that appeared in two halves.
    for (auto& entry : drivers_) {
      if (!entry.second.fresh) continue;
      record_.grid.push_back(entry.second.first);
      entry.second.fresh = false;
    }
  } else if ((fresh >= kMinimumDrivers && fresh * 2 >= known) ||
             (fresh >= kSmallField && fresh >= here &&
              now - latest_fresh >= kFieldCompleteSec &&
              (fresh * 2 >= known ||
               // After a finish there can be more cars that just went, stand-ins
               // included, than new ones. A field comes in one go, stand-ins one
               // by one.
               (fresh * 2 >= still_known &&
                latest_fresh - start <= kFieldTogetherSec)))) {
    for (auto& entry : drivers_) {
      if (gone(entry.second)) entry.second.fresh = false;
    }
    RaceRecord next;
    next.start_t = start;
    next.last_t = latest_t_;
    std::vector<LearnSample> old;
    for (const LearnSample& sample : record_.samples) {
      const Driver& driver = drivers_[sample.driver];
      if (driver.fresh && sample.t >= driver.fresh_t) {
        next.samples.push_back(sample);
      } else {
        old.push_back(sample);
      }
    }
    for (auto& entry : drivers_) {
      if (!entry.second.fresh) continue;
      next.grid.push_back(entry.second.first);
      entry.second.fresh = false;
    }
    for (const RaceMarker& marker : recent_markers_) {
      if (marker.t >= start - kEarlyMarkerSec) next.markers.push_back(marker);
    }
    if (active_ && old.size() > reported_samples_) {
      record_.last_t = old.back().t;
      record_.samples = std::move(old);
      update.finished = std::move(record_);
    }
    record_ = std::move(next);
    active_ = true;
    reported_samples_ = 0;
    update.started = true;
    // Drivers of races long gone.
    for (auto entry = drivers_.begin(); entry != drivers_.end();) {
      entry = entry->second.last_t < now - 600.0 ? drivers_.erase(entry)
                                                 : std::next(entry);
    }
    return update;
  }
  if (active_ && record_.samples.size() > reported_samples_ &&
      now - latest_t_ >= kQuietSec) {
    reported_samples_ = record_.samples.size();
    update.finished = record_;
  }
  if (!active_) {
    // A few cars on their own are not a race. Keep only what could still
    // belong to one that is just beginning.
    auto& samples = record_.samples;
    samples.erase(std::remove_if(samples.begin(), samples.end(),
                                 [&](const LearnSample& sample) {
                                   return sample.t < now - kStartWindowSec;
                                 }),
                  samples.end());
  }
  return update;
}

std::optional<double> GridFitM(const PlannedPath& path,
                               const std::vector<RacerSample>& grid) {
  if (grid.empty()) return std::nullopt;
  const Centerline& line = path.centerline();
  int fitting = 0;
  double sum = 0.0;
  for (const RacerSample& car : grid) {
    const Nearest nearest =
        FindNearest(path, car.at, [&](const CenterlineSample& sample) {
          return sample.t_x * car.heading_x + sample.t_y * car.heading_y > 0.5 &&
                 std::abs(sample.z - car.at.z) < 8.0;
        });
    if (nearest.distance > kGridDistanceM) continue;
    const double s = static_cast<double>(nearest.index) * line.ds;
    const double from_start =
        line.closed ? std::abs(WrapSigned(s, line.length)) : s;
    if (from_start > kGridAlongM) continue;
    ++fitting;
    sum += nearest.distance;
  }
  if (fitting < kGridShare * static_cast<double>(grid.size())) {
    return std::nullopt;
  }
  return sum / fitting;
}

std::optional<double> GridLeadsOntoM(const PlannedPath& path,
                                     const std::vector<RacerSample>& grid) {
  if (grid.empty()) return std::nullopt;
  const Centerline& line = path.centerline();
  double sum = 0.0;
  for (const RacerSample& car : grid) {
    double nearest = std::numeric_limits<double>::infinity();
    for (std::size_t index = 0; index < line.samples.size(); ++index) {
      const CenterlineSample& sample = line.samples[index];
      const double s = static_cast<double>(index) * line.ds;
      const double from_start =
          line.closed ? std::abs(WrapSigned(s, line.length)) : s;
      if (from_start > kGridAlongM || std::abs(sample.z - car.at.z) >= 8.0 ||
          sample.t_x * car.heading_x + sample.t_y * car.heading_y <= 0.5) {
        continue;
      }
      const double dx = sample.x - car.at.x;
      const double dy = sample.y - car.at.y;
      const double ahead = dx * car.heading_x + dy * car.heading_y;
      const double aside = std::abs(dy * car.heading_x - dx * car.heading_y);
      if (ahead < 0.0 || ahead > kJoinAheadM || aside > kJoinAsideM) continue;
      nearest = std::min(nearest, std::hypot(dx, dy));
    }
    if (!std::isfinite(nearest)) return std::nullopt;
    sum += nearest;
  }
  return sum / static_cast<double>(grid.size());
}

bool MarkerOnPath(const PlannedPath& path, const Vec3& marker) {
  return FindNearest(path, marker, [](const CenterlineSample&) { return true; })
             .distance <= kMarkerDistanceM;
}

int CountTrafficOnPath(const PlannedPath& path,
                       const std::vector<TrafficSample>& traffic) {
  std::set<std::uint64_t> vehicles;
  for (const TrafficSample& sample : traffic) {
    if (vehicles.count(sample.vehicle) != 0) continue;
    const Nearest nearest =
        FindNearest(path, sample.at, [&](const CenterlineSample& at) {
          return std::abs(at.z - sample.at.z) < kTrafficHeightM;
        });
    if (nearest.distance <= kTrafficDistanceM) vehicles.insert(sample.vehicle);
  }
  return static_cast<int>(vehicles.size());
}

double FieldPaceMps(const std::vector<LearnSample>& samples) {
  constexpr double kSettleSec = 15.0;
  constexpr double kWindowSec = 60.0;
  struct Trace {
    double first_t = 0.0;
    double last_t = 0.0;
    float x = 0.0f;
    float y = 0.0f;
    double travelled = 0.0;
    bool seen = false;
  };
  double start = std::numeric_limits<double>::infinity();
  for (const LearnSample& sample : samples) start = std::min(start, sample.t);
  std::map<std::uint64_t, Trace> traces;
  for (const LearnSample& sample : samples) {
    if (sample.t < start + kSettleSec ||
        sample.t > start + kSettleSec + kWindowSec) {
      continue;
    }
    Trace& trace = traces[sample.driver];
    if (!trace.seen) {
      trace.seen = true;
      trace.first_t = sample.t;
    } else {
      const double moved =
          std::hypot(static_cast<double>(sample.x) - trace.x,
                     static_cast<double>(sample.y) - trace.y);
      if (moved <= kJumpM) trace.travelled += moved;
    }
    trace.last_t = sample.t;
    trace.x = sample.x;
    trace.y = sample.y;
  }
  std::vector<double> speeds;
  for (const auto& entry : traces) {
    const double time = entry.second.last_t - entry.second.first_t;
    if (time >= kWindowSec * 0.9) speeds.push_back(entry.second.travelled / time);
  }
  return speeds.size() >= 3 ? Median(speeds) : 0.0;
}

LearnResult LearnFromRace(const RaceRecord& race, const LearnOptions& options) {
  LearnResult result =
      LearnTrack(race.samples, race.Checkpoints(), race.Finish(), options);
  if (!result.ok) return result;
  result.track.base_pace_mps = FieldPaceMps(race.samples);
  result.track.models = race.Models();
  const PlannedPath line(result.track.centerline);
  result.track.ambient_vehicles = CountTrafficOnPath(line, race.traffic);
  if (result.track.ambient_vehicles > 0) {
    result.track.drive = false;
    result.track.note = "ordinary traffic drives on this course";
  } else if (result.track.grip_scale < kLooseRoadGrip) {
    result.track.drive = false;
    result.track.note = "a loose road, which our drivers do not race on yet";
  }
  return result;
}

}  // namespace race_ai::core
