// Whether a race is matched to the right course by the checkpoints it announces,
// on the course files that ship with the mod (#11).
//
// Build and run from the top of the repository:
//   cd src && for f in corners curvature fast_line json path race_session \
//     racing_line speed_profile track track_learning; do \
//     set -- "$@" core/src/$f.cpp; done
//   g++ -std=c++17 -O1 -Icore/include tests/checkpoint_tests.cpp "$@" \
//     -o /tmp/checkpoint_tests
//   /tmp/checkpoint_tests ../package/race_ai/tracks
#include "race_ai/core/json.hpp"
#include "race_ai/core/path.hpp"
#include "race_ai/core/race_session.hpp"
#include "race_ai/core/track_learning.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace race_ai::core;

int failures = 0;

void Check(bool ok, const std::string& what) {
  if (ok) return;
  ++failures;
  std::printf("FAILED: %s\n", what.c_str());
}

struct Course {
  LearnedTrack track;
  PlannedPath path;
};

std::vector<Course> LoadCourses(const std::filesystem::path& directory) {
  std::vector<Course> courses;
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    std::ifstream input(entry.path(), std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(input)),
                           std::istreambuf_iterator<char>());
    LearnedTrack track = LearnedTrackFromJson(ParseJson(text).value);
    PlannedPath path = BakePath(track.centerline);
    courses.push_back(Course{std::move(track), std::move(path)});
  }
  return courses;
}

const Course& Named(const std::vector<Course>& courses, const char* name) {
  for (const Course& course : courses) {
    if (course.track.centerline.name == name) return course;
  }
  throw std::runtime_error(std::string("no course named ") + name);
}

// A race that announced these, the first two seconds after the start and the
// others as the player reached the one before.
RaceRecord Announced(const std::vector<Vec3>& checkpoints) {
  RaceRecord race;
  race.start_t = 100.0;
  double t = race.start_t + 2.0;
  for (const Vec3& at : checkpoints) {
    race.markers.push_back(RaceMarker{t, RaceMarkerKind::kCheckpoint, at});
    t += 15.0;
  }
  return race;
}

bool Fits(const Course& course, const std::vector<Vec3>& known,
          const RaceRecord& race) {
  const CheckpointRule rule =
      course.track.seeded ? SeededCheckpoints(course.path.centerline().closed)
                          : CheckpointRule{};
  if (!CheckpointsFit(known, course.path, race, rule)) return false;
  for (const RaceMarker& marker : race.markers) {
    if (marker.t >= race.start_t && !MarkerOnPath(course.path, marker.at)) {
      return false;
    }
  }
  return true;
}

bool Fits(const Course& course, const RaceRecord& race) {
  return Fits(course, course.track.checkpoints, race);
}

// The two races of the report.
void TestReported(const std::vector<Course>& courses) {
  const Course& full = Named(courses, "Full Loop");
  const Vec3 first = full.track.checkpoints.front();
  const Vec3 second{-6070.9, 2749.9, 18.0};
  Check(Fits(full, Announced({first, second})), "Full Loop, second checkpoint");
  Check(Fits(full, Announced({first, second, first, second})),
        "Full Loop, second lap");

  const Course& airport = Named(courses, "Airport Run");
  // The game leaves the first one out.
  std::vector<Vec3> run(airport.track.checkpoints.begin() + 1,
                        airport.track.checkpoints.end());
  run[8] = Vec3{-2890.0, -992.7, 4.4};
  Check(Fits(airport, Announced(run)), "Airport Run, tenth checkpoint");
}

// However early the player stopped when a circuit was learned, a whole race there
// is still that circuit.
void TestListsCutShort(const std::vector<Course>& courses) {
  for (const Course& course : courses) {
    if (course.track.seeded || !course.path.centerline().closed) continue;
    const std::vector<Vec3>& all = course.track.checkpoints;
    std::vector<Vec3> laps = all;
    laps.insert(laps.end(), all.begin(), all.end());
    for (std::size_t count = 1; count <= all.size(); ++count) {
      const std::vector<Vec3> known(all.begin(), all.begin() + count);
      const std::string name = course.track.centerline.name + " with " +
                               std::to_string(count) + " known";
      Check(Fits(course, known, Announced(laps)), name);
      if (count < 3) continue;
      // One missed between two known ones is another course.
      std::vector<Vec3> skipped = all;
      skipped.erase(skipped.begin() + 1);
      Check(!Fits(course, known, Announced(skipped)), name + ", one skipped");
    }
  }
}

// Circuits at Gellhorn share road, and put their first checkpoints 8 m apart.
void TestOtherCourses(const std::vector<Course>& courses) {
  const Course& full = Named(courses, "Full Loop");
  for (const char* name : {"Long Loop", "Intermediate Loop", "Basic Loop CCW"}) {
    const std::vector<Vec3>& other = Named(courses, name).track.checkpoints;
    Check(!Fits(full, Announced({other.front()})),
          std::string("Full Loop is not ") + name);
    // Full Loop was left just before, and its checkpoint is still there.
    RaceRecord race = Announced({other.front()});
    race.markers.insert(race.markers.begin(),
                        RaceMarker{race.start_t - 5.0, RaceMarkerKind::kCheckpoint,
                                   full.track.checkpoints.front()});
    Check(!Fits(full, race),
          std::string("Full Loop left for ") + name);
  }
  const std::vector<Vec3>& shorter = Named(courses, "Short Loop").track.checkpoints;
  Check(!Fits(Named(courses, "Long Loop CCW"), Announced({shorter[0], shorter[1]})),
        "Long Loop CCW is not Short Loop");
}

}  // namespace

int main(int argc, char** argv) {
  const std::vector<Course> courses =
      LoadCourses(argc > 1 ? argv[1] : "package/race_ai/tracks");
  TestReported(courses);
  TestListsCutShort(courses);
  TestOtherCourses(courses);
  std::printf(failures == 0 ? "all passed, %d failures\n" : "%d failures\n",
              failures);
  return failures == 0 ? 0 : 1;
}
