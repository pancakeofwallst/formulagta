#pragma once

#include "race_ai/core/bike_ride.hpp"
#include "race_ai/core/car_grip.hpp"
#include "race_ai/core/physics_level.hpp"
#include "race_ai/core/driver_policy.hpp"
#include "race_ai/core/json.hpp"
#include "race_ai/core/path.hpp"
#include "race_ai/core/rng.hpp"
#include "race_ai/core/road_objects.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <vector>

namespace race_ai::core {

inline constexpr double kOriginalThrottleGain = 0.16;

struct TrackGuideConfig {
  double lookahead_a_m = 15.0;
  double lookahead_b_m = 13.5;
  double lane_edge_margin_m = 1.2;
  double lane_change_rate_mps = 2.5;
  double maximum_native_target_distance_m = 10.0;
  double native_primary_weight = 0.65;
  double native_lateral_weight = 0.35;
  double lane_blend_start_distance_m = 70.0;
  double lane_blend_distance_m = 90.0;
  double traffic_start_distance_m = 180.0;
  double traffic_lateral_clearance_m = 3.0;
  // Between the middles of two cars, from which a driver no longer brakes for
  // one ahead that he is already beside the path of. 0 uses the clearance above.
  double traffic_brake_clearance_m = 0.0;
  double traffic_lookahead_m = 48.0;
  double traffic_lane_shift_m = 2.4;
  double traffic_min_gap_m = 5.0;
  double traffic_headway_sec = 0.45;
  double traffic_overtake_commit_m = 35.0;
  double following_release_hysteresis_m = 3.0;
  // How hard a driver closes up once there is more than the wanted gap, in m/s
  // of extra target speed per metre. Backing off when too close is separate.
  double following_catch_up_gain = 0.5;
  // Share of the braking the car ahead calls for (its own braking plus what
  // closing on it needs) that the driver applies. 0 brakes only by speed error,
  // as before v0.68.
  double traffic_brake_share = 1.0;
  double speed_decel_rate_mps2 = 8.0;
  double speed_accel_rate_mps2 = 4.0;
  double race_command_start_distance_m = 350.0;
  double race_command_min_speed_mps = 24.0;
  double pace_boost_fraction = 0.5;
  double pace_boost_max_mps = 4.0;
  double pace_boost_clear_radius_m = 45.0;
  double pace_trim_integral_gain = 0.0;
  double pace_trim_max_mps = 10.0;
  double pace_trim_deadband_mps = 1.5;
  double pace_trim_release_rate_mps2 = 25.0;
  double speed_preview_sec = 0.30;
  double preview_skill_floor = 0.35;
  double corner_enter_kappa = 0.010;
  double corner_exit_kappa = 0.006;
  double corner_probe_base_m = 8.0;
  double corner_probe_time_sec = 0.15;
  double pace_skill_loss = 0.06;
  double aggression_risk = 0.03;
  double mistake_rate_max = 0.35;
  double mistake_severity = 1.0;
  double mistake_fast_share = 0.65;
  double mistake_fast_gain = 0.25;
  double mistake_slow_loss = 0.35;
  double maximum_path_distance_m = 22.0;
  // Use the baked racing line, the line the speed profile was computed for, as
  // the driver's home path. Traffic moves become offsets from that line and
  // are measured relative to it. When false, drivers keep the v0.26 fixed
  // centerline lanes.
  bool racing_line_home = false;
  // With racing_line_home, drivers that have another car within the radius use
  // two parallel lanes this far apart, centred on the line where there is room.
  // Zero keeps everyone on the line.
  double company_lane_split_m = 3.2;
  double company_radius_m = 40.0;
  // Share of the measured commanded-lane error added to the steering aim point,
  // and its limit. Zero steers purely at the commanded lane.
  double lane_error_gain = 0.0;
  double lane_error_correction_max_m = 2.5;
  // Share of the steering response the controller leaves out that is allowed
  // for in advance, by aiming wide of the lane through a corner. Without it cars
  // settle up to 4 m inside their lane in long fast corners. Learned courses
  // have their own value: there is no telling what stands beside the road.
  double corner_aim_share = 0.0;
  double learned_corner_aim_share = 0.8;
  // The same in open bends (CornerAimShare); 0 uses the one above everywhere.
  double open_corner_aim_share = 0.0;
  // How far a driver allows for his car being on the game's simplest physics,
  // where it turns harder for the same steering (SimpleYawGain). 0 to 1; 0
  // steers as on full physics, which cuts bends by 0.6 to 1.8 m there.
  double simple_physics_aim = 0.0;
  // Treat the human player's car as traffic, like any other opponent.
  bool see_player = false;
  // Share of the grip-based corner speed plan used instead of the original
  // one: zero keeps the original speeds, one uses the new ones.
  double grip_speed_plan = 0.0;
  // Share of the plan's own deceleration applied to the brakes directly, so
  // the car slows with the plan instead of only after falling behind it.
  double brake_feedforward = 0.0;
  // Look ahead along the plan and brake as hard as it takes to meet it, so a car
  // that arrives faster than usual starts braking sooner. Zero only reacts to
  // the plan's own slope and to being too fast already.
  double brake_to_plan = 0.0;
  // That braking comes in between these two, in m/s2 needed: higher brakes later
  // and harder. For an ordinary car; see car_brake_weight.
  double brake_late_from_mps2 = 8.0;
  double brake_late_full_mps2 = 10.0;
  // Those two follow the braking planned for the course's cars, a practice plan
  // that brakes harder or softer included.
  bool brake_late_by_course = false;
  // The most brake pedal ours use. The wheels start to lock near full pedal,
  // which stops the car no sooner and costs its steering.
  double brake_pedal_most = 1.0;
  // The pedal the early braking may always use, however hard the car corners.
  double brake_pedal_turning = 0.3;
  // Learn how much grip each car model has, and plan its corners with that.
  bool learn_car_grip = false;
  // How far the game's grip figure for a car (car_catalog.json), against that
  // of the cars the course was learned with, sets where its grip starts: the
  // start is (car / course) ^ catalog_grip_weight. 0 starts every car at 1, as
  // before v0.69.
  double catalog_grip_weight = 1.0;
  // Most the learned grip may rise above that start, as a multiple. 0 sets no
  // limit, as before v0.78.
  double car_grip_climb = 0.0;
  // Least of that start a car is trusted with after running wide, as a
  // multiple. 0 sets no limit, as before v1.0.5.
  double car_grip_floor = 0.0;
  // Save the game's own data about each car model, to look for its handling
  // figures. For development only.
  bool record_car_data = false;
  // Share of the pace speed plan used at full skill: a higher speed ceiling,
  // slightly faster corners and harder planned braking. Falls to zero with
  // skill, so weaker drivers keep the original, more cautious plan.
  double pace_speed_plan = 0.0;
  // Share of the cautious speed plan used at skill 0: corners entered well below
  // the grip there is. Falls to zero at full skill.
  double corner_caution = 0.0;
  // Skill sets the pace and nothing else: a slower driver uses less of the
  // cautious plan's gap (corner_caution) but steers, brakes and recovers as well
  // as the best, makes no seeded mistakes, and aggression no longer changes his
  // speed. Off, skill also blunts the controls, as before v0.95.
  bool skill_is_pace = false;
  // The cautious plan as shares of the pace plan's corner speed and braking; see
  // PathBakeOptions. 0 keeps the older one.
  double easy_corner_share = 0.0;
  double easy_brake_share = 0.6;
  // Calm the steering where a crest leaves the car light or in the air: half the
  // usual correction, plus damping of the car's rotation. Speed is not changed.
  // Zero steers there as anywhere else.
  double crest_steering = 0.0;
  // Most steering away from the road's own bend allowed there.
  double crest_steer_spare = 0.2;
  // Calm the steering on fast straights. The controller expects a car to turn
  // about a third as much per unit of steering as it does at speed, so each
  // small correction overshoots and the car swings from side to side (raced
  // v0.80 to v0.84: 2.0-3.0 m/s2, the game's own cars 1.1). Zero turns it off.
  double straight_calm = 0.0;
  // Share of each correction kept there, and damping of the car's rotation.
  double straight_calm_kept = 0.35;
  double straight_calm_damping = 1.0;
  // Share of the cornering grip a fully wet road takes away (raced v0.84, the
  // player's car: 0.17). Corners are planned slower by it, and less braking and
  // throttle is asked while the tyres corner. Braking in a straight line is as
  // strong as in the dry, so it is left alone. Zero drives as in the dry.
  double wet_grip_loss = 0.0;
  // The same on a circuit, where the practised speeds sit closer to the limit;
  // 0 uses wet_grip_loss. Simulated wet races: 0.20 halves the run-offs on seven
  // circuits at the same pace, on open streets it only costs 1%.
  double wet_grip_loss_circuit = 0.0;
  // Most throttle taken away at the tyres' limit on a fully wet road.
  double wet_throttle_cut = 0.5;
  // Give every car a trust of its own for wet roads and let it learn there.
  bool learn_wet_grip = false;
  // Share of wet_throttle_cut that is left while the car holds its lane. Out of
  // 77 wet slides that began within 2 m of the lane, 3 became spins; out of 59
  // that began more than 4 m off it, 18 did.
  double wet_lane_cut = 1.0;
  // Most throttle taken away from a car far off its lane on a wet road.
  double wet_wide_lift = 0.0;
  // Before a crest inside a fast bend, keep the lane at most this far outside the
  // racing line on the bend's outside. Over the crest the tyres go light and the
  // car drifts out 1-3 m; one already 2-4 m outside the line meets the wall.
  // Negative turns it off.
  double crest_lane_hold_m = -1.0;
  // Road support below which a crest counts, at the car's own speed.
  double crest_lane_support = 0.6;
  // How far ahead to look for one, in seconds at the car's speed.
  double crest_lane_ahead_sec = 1.5;
  // Watch races on unknown courses and learn them, and drive the learned ones.
  bool learn_tracks = true;
  bool drive_learned_tracks = true;
  // Throttle added per m/s below the target speed, at full skill. The original
  // 0.16 only reaches full throttle 5.4 m/s below the target. Weaker drivers
  // move back towards the original.
  double throttle_gain = kOriginalThrottleGain;
  // Shape of the pace speed plan. Read once, when the path is baked.
  double pace_top_speed_mps = 75.0;
  double pace_corner_speed_scale = 1.03;
  double pace_brake_decel_mps2 = 17.5;
  // Least share of the plan's braking kept while cornering, 0 to 1. Zero splits
  // the tyres' grip between the two, which this game does not do.
  double pace_trail_brake = 0.0;
  // Learned courses: scales the pace plan by the catalog grip of the cars that
  // race there (see PathBakeOptions). 0 plans every field alike.
  double pace_field_gain = 0.0;
  // Bolder plan for a driver with the road to itself (see PathBakeOptions). It
  // gives way to the pace plan between these distances to the car ahead.
  double pace_clear_gain = 0.0;
  // Share of the weight lost over a crest that the pace plan counts in bends.
  double crest_bend_share = 0.0;
  // Smooths the planned line over this far to each side on straights. Read when
  // the game starts.
  double straight_smooth_m = 0.0;
  // Learned courses: the most turning force the speed floor may ask of an
  // ordinary car (see PathBakeOptions). Read when the game starts.
  double floor_grip_mps2 = 0.0;
  double clear_far_m = 80.0;
  double clear_near_m = 30.0;
  // Learned courses: drive the fastest line stored in the course file, if any.
  bool use_fast_line = false;
  // And take each corner at the pace stored with that line, if any. In company
  // only this share of what lies above the pace plan (see PathBakeOptions).
  bool use_corner_pace = false;
  double corner_pace_company = 0.0;
  // How far the game's braking figure for a car (car_catalog.json) sets how hard
  // it may brake and so how late it starts: the scale is
  // (car / ordinary car) ^ car_brake_weight. 0 brakes every car alike.
  double car_brake_weight = 0.0;
  // The throttle is eased when the car does not turn as asked. In a hard bend that
  // is normal, so it waits for the car to slide: nothing below the first angle
  // between where the car points and where it goes, all of it from the second.
  // Degrees; 0 eases on rotation alone, as before.
  double slide_from_deg = 0.0;
  double slide_full_deg = 12.0;
  // Only wait for the slide with the road to itself (as paceClearGain): in
  // company the cars that wait spin more often.
  bool slide_clear_only = false;
  // Rolling start: keep each car in its grid column until the formation ends,
  // and only then move it to its lane.
  bool hold_grid_columns = false;
  // Front tyres lose grip when they are turned too far. Steering is limited to
  // what follows the turn the car is making plus this much; 0 = no limit.
  double grip_steer_spare = 0.0;
  // The limit comes in between these speeds. Slower cars turn less for the same
  // steering than the limit reckons with, and it held them wide in tight bends.
  double grip_steer_from_mps = 12.0;
  double grip_steer_full_mps = 18.0;
  // Throttle given up, 0 to 1, by a car at that limit that is running wide.
  double wide_lift = 0.0;
  // Slowing for a car ahead that has stopped, spun or lost most of its speed,
  // by how close to it our own way past leads: 0 = only when it is in the way.
  double wreck_caution = 0.0;
  // Sideways room at which such a car no longer matters.
  double wreck_clear_m = 6.0;
  // Room kept to a car alongside, metres between centres, measured on the road
  // where that car is heading and not against our racing line. The line can
  // sweep 14 m across the road into a corner while the car beside us stays in
  // its lane (Basic loop, turn one, v0.81). 0 turns it off.
  double neighbour_clear_m = 0.0;
  // For how far after the start (after the release, at a rolling one), while
  // the pack is still bunched, and from there until nobody is alongside.
  double neighbour_clear_until_m = 400.0;
  // Goes on after that, but only for cars alongside. Heeding cars about to come
  // alongside as well, as at the start, trebled lone spins of cars with someone
  // 8 to 20 m away in a fast corner (simulated, Basic loop, turn one).
  bool neighbour_clear_all_race = false;
  // Room to the inside edge a driver off the racing line keeps on his way to
  // the point he steers at, metres. The aim lies up to 36 m ahead, and where the
  // edge bends more than the line does, the way there cuts across it: on the
  // inside of turn one 56 of 236 cars had under 0.5 m left at a start, and a
  // third of those spun, against 3% of the ones with room (v1.1.5). 0 turns it
  // off.
  double inside_edge_m = 0.0;
  // Leave the cars between him and the edge the room they will need where the
  // road narrows ahead, not only the room they take now. 0 = off, 1 = all of it.
  double leave_room = 0.0;
  // Braking for a car whose way across the road will meet ours, before it is in
  // our lane: 1 = as hard as it takes, 0 = only for cars already in our lane.
  double merge_brake = 0.0;
  // How close the two ways may come (centres), the room to leave behind that car
  // (centres), how far ahead in time to look, and for how long its measured
  // slowing is expected to go on.
  double merge_width_m = 2.2;
  double merge_room_m = 6.2;
  double merge_ahead_sec = 0.9;
  double merge_slowing_sec = 1.5;
  // Steer round ordinary vehicles, moving or standing, and brake where there is
  // no way past. How fast to change lanes for one.
  bool avoid_objects = false;
  // Slow down for a gap that only fits at a lower speed, instead of stopping.
  bool object_ease_off = false;
  // Find a path between vehicles standing on both sides, where no one lane
  // clears them all.
  bool object_thread = false;
  // And between ones that still move, and across an open junction.
  bool object_thread_moving = false;
  // And round ones that drive (ObjectView::thread_driving).
  bool object_thread_driving = false;
  double object_lane_rate_mps = 6.0;
  // How freely to drive past vehicles that stand (ObjectView::pass_ease).
  double object_pass_ease = 0.0;
  // When to look for a path between them (ObjectView::thread_last).
  double object_thread_last = 0.0;
  // How much a path past parked and slow vehicles respects the lane chosen for
  // passing a racer (ObjectView::pass_racer).
  double object_pass_racer = 0.0;
  // Choose the side for passing a racer by the vehicles standing or driving
  // there as well.
  bool pass_sees_objects = false;
  // Seconds of free lane to start such a pass, how far ahead vehicles count
  // during it (ObjectView::pass_look_sec; 0 all), and whether it lasts until he
  // is past instead of for a fixed distance.
  double pass_open_sec = 0.9;
  double object_pass_look_sec = 0.0;
  bool pass_to_the_end = false;
  // Sideways speed of a pass among standing vehicles, m/s. 0: as fast as he
  // dodges them (object_lane_rate_mps).
  double pass_lane_rate_mps = 0.0;
  // A driver held up behind a slower car may pull out to pass when his plan
  // allows this much more than the other's speed, m/s. 0: only while he is
  // closing in on him.
  double pass_from_held_mps = 0.0;
  // How much closer than traffic_min_gap_m and traffic_headway_sec say a
  // driver follows: in full from aggression 0.5 on, not at all at aggression 0
  // or with other vehicles on the move ahead.
  double follow_close = 0.0;
  // Line up for a toll booth or another gap one car wide before getting there,
  // whatever else there is to pass or avoid. Only on courses said to have them
  // (single_file_gaps in LearnedTrack).
  bool narrow_ahead = false;
  // How fast (m/s sideways) a car beside the racing line comes back in before
  // the road there merely gets narrower. 0 leaves it to the edge itself, which
  // is too late at speed (raced on Freeway Run, 2026-12-25).
  double narrowing_return_mps = 0.0;
  // Have the game ask its own driver for the pedals ours is using. It otherwise
  // asks for its own, slower speed, and our cars lose pull when it lifts.
  bool align_game_driver = false;
  // A test: the game keeps driving half the field, so one race compares its
  // drivers with ours.
  bool mixed_grid = false;
  // A test: half of our drivers take the trial line of a course that has one.
  bool trial_lines = false;
  // Practising in the game: our drivers take the course's practice plans in
  // turn, another one each lap.
  bool practice_plans = false;
  // Keep asking the game to simulate every opponent fully, however far it is from
  // the player. It adds no force: the game has the same request in its own race
  // script, and obeys it only where it can.
  bool keep_full_physics = false;
  // Write down the raw data of every racing car's wheels once a second.
  bool record_wheel_data = false;
  // Our drivers change up themselves when the car's automatic gearbox is past
  // its own shift point and does not (GearCaller).
  bool gear_calls = false;
  // A test: only half of them do.
  bool gear_calls_half_test = false;
  // Our drivers hold a gear at full throttle where the box would only go back
  // and forth between two (GearHold). Needs gear_calls.
  bool gear_hold = false;
  // A test: only half of them do.
  bool gear_hold_half_test = false;
  // The Verstappen level's extra speed in percent on courses whose file has no
  // number of its own, and a factor on all of them.
  double speed_help_percent = 0.0;
  double speed_help_scale = 1.0;
  // A test: only half of our drivers' cars get it.
  bool speed_help_half_test = false;
  // Write down every racing car's gearbox, twenty times a second.
  bool record_gearbox = false;
  // Fun mode's own settings (FunModeOptions).
  double fun_most_loss = 0.10;
  double fun_spacing_sec = 0.8;
  double fun_yield_sec = 0.6;
  double fun_close_share = 0.5;
  double fun_close_sec = 1.0;
  double fun_full_from_sec = 3.0;
  double fun_release_sec = 25.0;
  double fun_far_loss = 0.20;
  double fun_far_from_sec = 5.0;
  double fun_far_full_sec = 8.0;
  // Where our drivers do not race: how far the game's own ones are held to the
  // speed at which they can still fall in behind a car ahead, 0 to 1. Only ever
  // lowers the speed the game asks them for (RoadManners).
  double calm_game_drivers = 0.0;
  // A test: hold only half of them, so that one race compares the two.
  bool calm_half_test = false;
  // Plan how fast the game's riders go (BikeRideConfig): Fun mode reaches them and
  // they slow for what stands in their way. Steering, balance and pedals stay the
  // game's either way, and no motorcycle is ever driven as a car.
  bool drive_bikes = false;
  BikeRideConfig bike;
  // Write down everything the game's own code was seen doing: about 1 GB for
  // seven races. Read when the game starts.
  bool engine_logs = false;
  // Records every race in detail for study: tens of megabytes an evening. Off,
  // only a short start-up log, what was learned and the settings are written.
  // Only an explicit true in the file switches it on: a player whose file is
  // missing or damaged must not be recorded. Read when the game starts.
  bool keep_logs = false;
  // A test: how wet to make the road, 0 to 1, or below 0 to leave it alone.
  double wet_road_test = -1.0;
  // Experimental Mode A: convert the planned path and speed into continuous
  // final driver controls instead of relying on the native mission driver's
  // steering and binary pedals. Native vehicle dynamics remain authoritative.
  bool mode_a_control_enabled = false;
};

// Applies recognized camelCase tuning fields from a JSON object over `base`.
// Missing fields retain their base values; out-of-range numbers are clamped.
// Unknown fields are ignored so an experimental config can evolve compatibly.
TrackGuideConfig TrackGuideConfigFromJson(const JsonValue& value,
                                          TrackGuideConfig base = {});

// The most steering that still gains grip for a car turning this fast in the
// direction it is steered, at most `max_steer`. Unlimited up to `from_mps`, in
// force from `full_mps`.
[[nodiscard]] double GripSteerLimit(double speed_mps, double yaw_into_turn_radps,
                                    double spare, double max_steer,
                                    double from_mps = 12.0,
                                    double full_mps = 18.0);

// The speed the game has to ask its own driver for so that it presses the
// pedals ours is pressing, for a car doing `speed_mps`.
[[nodiscard]] double AlignedRequestMps(double speed_mps, double throttle,
                                       double brake);

// Steering lookahead of the continuous (Mode A) controller. The planner and the
// controller share it so the lane offset is evaluated where it is steered at.
[[nodiscard]] double SteeringLookaheadM(double speed_mps);

// Yaw rate per unit of steering the continuous controller assumes.
[[nodiscard]] double AssumedYawGain(double speed_mps);
// How fast the game's cars really turn for that, from raced logs: two to three
// times as much below 30 m/s.
[[nodiscard]] double RacedYawGain(double speed_mps);
// Share of the assumed yaw error it feeds back.
[[nodiscard]] double YawFeedbackGain(double skill);
// Share of its steering a driver of this skill uses.
[[nodiscard]] double SteeringShare(double skill);

// How far to the left of the lane the controller has to aim, `lookahead_m`
// ahead, for the car to follow the lane instead of settling inside it. Zero on
// a straight and negative in a left-hand corner. `tightest`, if given, gets
// the curvature of the tightest stretch of road up to there, 1/m.
// `simple`, 0 to 1, is how far the car is on the simplest physics.
[[nodiscard]] double CornerAimM(const PlannedPath& path, double s,
                                double lookahead_m, double speed_mps,
                                double skill, double* tightest = nullptr,
                                double simple = 0.0);

// Yaw rate per unit of steering on the game's simplest physics, rad/s.
[[nodiscard]] double SimpleYawGain(double speed_mps);

// True when a vehicle that was not updated for a while is still the same car
// continuing the same race: a pause or hitch moves it by at most a fraction of
// a second of travel, while a restart or respawn teleports it.
[[nodiscard]] bool IsContinuousAfterGap(double moved_m, double last_speed_mps);

// True when that jump put the car on the starting grid, which means a new race.
// A car respawned elsewhere on the track is still in the same race.
[[nodiscard]] bool IsRaceRestart(double moved_m, double last_speed_mps,
                                 double s, double track_length_m,
                                 bool closed = true);

// Length to wrap distances along a path by. Distances along a point-to-point
// course never wrap, so for those it is longer than any course.
[[nodiscard]] double WrapLengthM(const PlannedPath& path);

struct TrafficObservation {
  double s = 0.0;
  double center_offset_m = 0.0;
  double speed_mps = 0.0;
  // How hard that car is braking by its own decision (its brake lights);
  // 0 when unknown or not braking.
  double decel_mps2 = 0.0;
  // How fast it moves across the road, positive to the left.
  double lateral_mps = 0.0;
  // How fast it loses speed, as measured. Noisy: about 4 m/s2 either way.
  double slowing_mps2 = 0.0;
  // Our drivers follow the racing line at their offset from it. The game's hold
  // their place on the road.
  bool follows_line = false;
};

struct TrackGuideInput {
  double x = 0.0;
  double y = 0.0;
  double speed_mps = 0.0;
  double dt_sec = 0.0;
  double skill = 1.0;
  double aggression = 0.5;
  bool has_native_targets = false;
  double native_a_x = 0.0;
  double native_a_y = 0.0;
  double native_b_x = 0.0;
  double native_b_y = 0.0;
  const TrafficObservation* traffic = nullptr;
  std::size_t traffic_count = 0;
  // Vehicles near the course that are not racing.
  const RoadObject* objects = nullptr;
  std::size_t object_count = 0;
  // Arc distance ahead at which the caller steers. Zero uses lookahead_a_m.
  double steering_lookahead_m = 0.0;
  // Grip of this car as a multiple of the grip the speeds were planned with.
  double car_grip = 1.0;
  // How wet the road is, 0 to 1.
  double road_wetness = 0.0;
  // The rolling start is still in formation.
  bool in_formation = false;
  // He is slower than his difficulty for the player's sake (FunMode). `skill`
  // has it in already; this keeps his corners out of what is learned of the car.
  bool holding_back = false;
  // Where the car points, or zero when unknown. Only used to tell two passes of
  // the same street apart.
  double heading_x = 0.0;
  double heading_y = 0.0;
  // How thoroughly the game simulates this car right now.
  PhysicsLevel physics = PhysicsLevel::kUnknown;
};

struct TrackGuideOutput {
  bool active = false;
  bool entered_corner = false;
  bool in_corner = false;
  double s = 0.0;
  double lateral_error_m = 0.0;
  double path_distance_m = 0.0;
  double target_speed_mps = 0.0;
  double profile_speed_mps = 0.0;
  double lane_offset_m = 0.0;
  double traffic_speed_cap_mps = 0.0;
  bool native_lateral_used = false;
  bool traffic_following = false;
  bool traffic_overtaking = false;
  // Going round an ordinary vehicle, or braking for one there is no way past.
  bool avoiding_object = false;
  bool object_blocked = false;
  // Which one, as in ObjectPlan, and how far it has moved our lane.
  double object_front_m = 0.0;
  double object_lane_m = 0.0;
  double object_along_mps = 0.0;
  double object_shift_m = 0.0;
  bool full_speed_control = false;
  double pace_boost_fraction = 0.5;
  double pace_boost_max_mps = 4.0;
  double pace_trim_mps = 0.0;
  bool pace_trim_active = false;
  DrivingMistake mistake = DrivingMistake::kNone;
  PlannedPathPoint point_a;
  PlannedPathPoint point_b;
  // Point to steer at: the commanded lane at the caller's steering lookahead,
  // shifted by the bounded lane-error correction.
  PlannedPathPoint steer_point;
  // Signed distance from the commanded lane at the car's own station. Unlike
  // lateral_error_m, which is measured from the racing line, this is the
  // tracking error of the path the driver was actually told to follow.
  double lane_error_m = 0.0;
  // Deceleration the speed plan asks for here, already scaled by
  // brake_feedforward. Zero when traffic rather than the plan sets the speed.
  double planned_decel_mps2 = 0.0;
  // Steady braking that would just meet every planned speed ahead, already
  // scaled by brake_to_plan.
  double needed_decel_mps2 = 0.0;
  // How far this driver has the road to itself, 0 to 1. Zero without a
  // clear-road plan (pace_clear_gain).
  double clear_share = 0.0;
  // How hard the course's cars are expected to brake (PlannedPath).
  double course_brake_scale = 1.0;
  // Braking the car ahead in this lane calls for: its own braking plus what
  // closing on it needs, scaled by traffic_brake_share.
  double traffic_decel_mps2 = 0.0;
  // How far to calm the steering for a crest, already scaled by crest_steering,
  // and the road's bend just ahead for CalmSteer.
  // How far the steering aim was moved to keep off the inside edge, metres.
  double inside_shift_m = 0.0;
  double crest_calm = 0.0;
  double crest_steer_spare = 0.0;
  double road_curvature = 0.0;
  // How far to calm the steering for a fast straight, scaled by straight_calm.
  double straight_calm = 0.0;
  // Share of the dry cornering grip the road still gives.
  double wet_grip = 1.0;
  // Throttle per m/s below the target speed, already adjusted for skill.
  double throttle_gain = kOriginalThrottleGain;
  // What a corner that just ended says about this car's grip.
  GripEvent grip_event = GripEvent::kNone;
};

// Share of the car's weight the road still carries at s, for a car that has come
// along it at this speed: 1 on level road, 0 while it is in the air. Replays the
// road just behind, so that a jump counts until the car lands.
[[nodiscard]] double RoadSupportAt(const PlannedPath& path, double s,
                                   double speed_mps);

// How far to calm the steering at s, from 0 to 1: full when the car is nearly
// weightless now or about to be.
[[nodiscard]] double CrestCalmAt(const PlannedPath& path, double s,
                                 double speed_mps);

// The outside of a fast bend (radius 80-400 m) with a crest in it that leaves
// less than `support` of the car's weight on the road at this speed, within
// `ahead_sec` of s: -1 when the outside is to the right (a left bend), +1 to the
// left, 0 when there is none. Tight corners do not count: drivers brake there.
[[nodiscard]] int CrestBendOutside(const PlannedPath& path, double s,
                                   double speed_mps, double support,
                                   double ahead_sec);

// The steering to use where a car is light. Blends from `steer` to a softer,
// damped version of it, at most `spare` away from following the road's bend.
// `kept` is the share of the correction it keeps, `damping` how strongly it
// works against the car's own rotation.
[[nodiscard]] double CalmSteer(double steer, double calm, double spare,
                               double road_curvature, double speed_mps,
                               double yaw_rate_radps, double kept = 0.5,
                               double damping = 1.0);

// How far to calm the steering for a fast straight at s, from 0 to 1: full from
// 40 m/s with no bend worth braking or turning in for the next half second.
[[nodiscard]] double StraightCalmAt(const PlannedPath& path, double s,
                                    double speed_mps);

// Share of the dry cornering grip left on a road this wet.
[[nodiscard]] double WetGripShare(double wetness, double loss);

// Planned speed on a wet road. Only the part of the speed that cornering grip
// sets is lowered: a straight, and braking along it, keeps the dry plan.
[[nodiscard]] double WetPlanSpeed(double speed_mps, double curvature,
                                  double wet_grip);

// Share of the throttle left on a wet road. `used` is the part of the tyres'
// sideways limit in use; most is taken away at the limit, less of it on the
// lane (lane_share of `cut`). A car more than 4 m off its lane is on soft or
// painted ground and lifts by up to `wide_lift`, unless it is slow and has to
// get away.
[[nodiscard]] double WetThrottleShare(double used, double lane_error_m,
                                      double speed_mps, double cut,
                                      double lane_share, double wide_lift);

// Mode B track guide: selects two points on the driver's own lane of one
// immutable PlannedPath and a speed target. Track-coordinate traffic
// observations may choose a bounded lane or lower speed, but steering points
// are always generated from this path, never another vehicle's coordinates.
// Room a car off its line leaves to the road's edge: the setting's, or the
// course's own if that is wider.
[[nodiscard]] inline double LaneEdgeMargin(const TrackGuideConfig& config,
                                           const PlannedPath& path) {
  return std::max(config.lane_edge_margin_m, path.edge_margin_m());
}

// Share of the steering a car leaves out that its driver allows for by aiming
// wide of the lane, in a bend of this curvature (1/m, either way).
// Raced with 0.7 and 1.3 on eight courses, seven of them side by side (1,495
// passes through bends, 2026-12-25): 1.3 keeps cars on their lane in bends
// tighter than 30 m, where 0.7 lets them cut in by 1 m or more, into walls on
// Beach Blast. In bends wider than 45 m it holds them 0.3-0.8 m outside; 0.7 is
// right there, and 2-3% quicker. From 30 to 45 m 0.7 costs 0.6 m to the inside
// but is 2-3% quicker as well.
[[nodiscard]] inline double CornerAimShare(const TrackGuideConfig& config,
                                           bool learned, double curvature) {
  if (!learned) return std::clamp(config.corner_aim_share, 0.0, 1.0);
  const double tight = std::clamp(config.learned_corner_aim_share, 0.0, 2.0);
  if (!(config.open_corner_aim_share > 0.0)) return tight;
  const double open = std::clamp(config.open_corner_aim_share, 0.0, 2.0);
  constexpr double kOpen = 1.0 / 36.0;
  constexpr double kTight = 1.0 / 24.0;
  const double share =
      std::clamp((std::abs(curvature) - kOpen) / (kTight - kOpen), 0.0, 1.0);
  return open + (tight - open) * share;
}

class TrackGuide {
 public:
  TrackGuide(const PlannedPath* path, const TrackGuideConfig& config,
             std::uint32_t driver_index, std::uint32_t race_seed = 0);

  void Reset();
  void UpdateConfig(const TrackGuideConfig& config);
  // Goes on by another plan for the same road without forgetting anything. A
  // path along another road is refused.
  bool UsePlan(const PlannedPath* path);
  [[nodiscard]] TrackGuideOutput Evaluate(const TrackGuideInput& input);

  [[nodiscard]] bool initialized() const { return initialized_; }
  [[nodiscard]] std::uint64_t corners_seen() const { return corners_seen_; }
  [[nodiscard]] std::uint64_t mistakes_started() const {
    return mistakes_started_;
  }

 private:
  void EnterCorner(double skill);

  const PlannedPath* path_ = nullptr;
  TrackGuideConfig config_{};
  SeededRng rng_;
  std::uint32_t lane_variation_ = 0;
  std::vector<TrafficObservation> traffic_scratch_;
  bool initialized_ = false;
  bool in_corner_ = false;
  bool lane_initialized_ = false;
  double last_s_ = 0.0;
  double lane_offset_m_ = 0.0;
  // How much of the clear-road plan is in use, 0 to 1.
  double clear_share_ = 0.0;
  double initial_center_offset_m_ = 0.0;
  double home_center_offset_m_ = 0.0;
  double lane_progress_m_ = 0.0;
  // Progress at which the formation ended, with hold_grid_columns.
  double lane_hold_progress_m_ = 0.0;
  // Clear of the pack after the start: the neighbours' guard is over.
  bool start_guard_over_ = false;
  double last_written_center_offset_m_ = 0.0;
  double output_speed_mps_ = 0.0;
  double overtake_target_center_m_ = 0.0;
  double overtake_start_progress_m_ = 0.0;
  bool has_last_written_lane_ = false;
  bool output_speed_initialized_ = false;
  bool overtake_committed_ = false;
  bool following_latched_ = false;
  bool object_passing_ = false;
  double held_at_mps_ = 1.0e9;  // the speed the car ahead held him to, last time
  bool in_company_ = false;
  // The lane taken for an ordinary vehicle, and the time spent stuck behind one.
  bool object_lane_chosen_ = false;
  double object_lane_m_ = 0.0;
  double object_wait_sec_ = 0.0;
  // How far we are off our lane because of it.
  double object_shift_m_ = 0.0;
  double simple_physics_ = 0.0;
  // How far the car stays from the lane asked for once that stands still.
  double object_steady_sec_ = 0.0;
  double object_lag_m_ = 0.0;
  ThreadPath object_thread_;
  // Which way the car goes, from the way it points: in a tight bend its middle
  // runs a few degrees further in. Measured over each metre driven.
  Vec2 course_from_{};
  double course_heading_ = 0.0;
  double course_angle_ = 0.0;
  bool course_known_ = false;
  // How fast the car turns, rad/s, from where it points.
  double last_heading_ = 0.0;
  double turn_rate_ = 0.0;
  bool heading_known_ = false;
  double held_up_sec_ = 0.0;
  bool race_pace_active_ = false;
  double pace_trim_mps_ = 0.0;
  GripWatch grip_watch_;
  double corner_elapsed_sec_ = 0.0;
  DrivingMistake active_mistake_ = DrivingMistake::kNone;
  std::uint64_t corners_seen_ = 0;
  std::uint64_t mistakes_started_ = 0;
};

}  // namespace race_ai::core
