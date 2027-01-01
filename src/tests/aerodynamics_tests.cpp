#include "race_ai/core/aerodynamics.hpp"

#include <cmath>
#include <iostream>
#include <vector>

namespace {

int failures = 0;

void Check(bool condition, const char* expression, int line) {
  if (condition) return;
  std::cerr << "line " << line << ": " << expression << '\n';
  ++failures;
}

#define CHECK(expression) Check((expression), #expression, __LINE__)

race_ai::core::VehicleKinematics Car(double x, double y, double speed) {
  return {x, y, 1.0, 0.0, speed};
}

void Close(double actual, double expected, double tolerance = 1e-9) {
  CHECK(std::isfinite(actual));
  CHECK(std::abs(actual - expected) <= tolerance);
}

}  // namespace

int main() {
  using race_ai::core::EvaluateWakes;
  using race_ai::core::WakeFrom;
  using race_ai::core::WakeConfig;

  const auto clear = WakeFrom(Car(0.0, 0.0, 50.0), Car(60.0, 0.0, 50.0));
  CHECK(clear.drag_reduction == 0.0);
  CHECK(clear.downforce_loss == 0.0);

  const auto close = WakeFrom(Car(0.0, 0.0, 50.0), Car(5.0, 0.0, 50.0));
  CHECK(close.drag_reduction > 0.20);
  CHECK(close.drag_reduction <= 0.30);
  CHECK(close.downforce_loss > close.drag_reduction);
  CHECK(close.downforce_loss <= 0.35);

  const auto middle = WakeFrom(Car(0.0, 0.0, 50.0), Car(20.0, 0.0, 50.0));
  CHECK(middle.drag_reduction < close.drag_reduction);
  CHECK(middle.drag_reduction > 0.0);

  const auto offset = WakeFrom(Car(0.0, 0.0, 50.0), Car(5.0, 1.8, 50.0));
  CHECK(offset.drag_reduction < close.drag_reduction);
  CHECK(offset.drag_reduction > 0.0);

  const auto outside = WakeFrom(Car(0.0, 0.0, 50.0), Car(5.0, 2.0, 50.0));
  CHECK(outside.drag_reduction == 0.0);

  const auto slow = WakeFrom(Car(0.0, 0.0, 10.0), Car(5.0, 0.0, 10.0));
  CHECK(slow.drag_reduction == 0.0);
  const auto leader = WakeFrom(Car(5.0, 0.0, 50.0), Car(0.0, 0.0, 50.0));
  CHECK(leader.drag_reduction == 0.0);
  const auto sideways = WakeFrom(Car(0.0, 0.0, 50.0), Car(0.0, 5.0, 50.0));
  CHECK(sideways.drag_reduction == 0.0);

  race_ai::core::VehicleKinematics crossing = Car(0.0, 0.0, 50.0);
  crossing.forward_y = 1.0;
  crossing.forward_x = 0.0;
  CHECK(WakeFrom(crossing, Car(0.0, 5.0, 50.0)).drag_reduction == 0.0);

  WakeConfig no_drag;
  no_drag.max_drag_reduction = 0.0;
  const auto dirty = WakeFrom(Car(0.0, 0.0, 50.0), Car(17.0, 0.0, 50.0), no_drag);
  CHECK(dirty.drag_reduction == 0.0);
  CHECK(dirty.downforce_loss > 0.0);

  const std::vector<race_ai::core::VehicleKinematics> queue = {
      Car(6.0, 0.0, 50.0), Car(0.0, 0.0, 50.0), Car(18.0, 0.0, 50.0),
      Car(20.0, 20.0, 0.0)};
  const auto all = EvaluateWakes(queue);
  CHECK(all.size() == queue.size());
  CHECK(all[0].drag_reduction > 0.0);   // x=6 follows the car at x=18
  CHECK(all[1].drag_reduction > 0.0);   // x=0 follows the car at x=6
  CHECK(all[1].drag_reduction > all[0].drag_reduction);  // closer is stronger
  CHECK(all[2].drag_reduction == 0.0);  // the leading car has nobody ahead
  CHECK(all[3].drag_reduction == 0.0);  // parked

  // The head-to-tail car cancels: swapping them does not create a wake.
  CHECK(WakeFrom(queue[0], queue[1]).drag_reduction == 0.0);
  Close(all[1].drag_reduction,
        WakeFrom(Car(0.0, 0.0, 50.0), Car(6.0, 0.0, 50.0)).drag_reduction);
  Close(all[1].downforce_loss,
        WakeFrom(Car(0.0, 0.0, 50.0), Car(6.0, 0.0, 50.0)).downforce_loss);

  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  return 0;
}
