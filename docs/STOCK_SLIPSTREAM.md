# Stock slipstream investigation

This branch enables a slipstream mechanism already present in GTA VI, rather than
reimplementing one. This file records where the mechanism was found in game build 1.0.2.1,
what its code appears to do, what was observed in two CNF races, and what remains unknown.

The reverse engineering was done against the local `game_scarlett_master.exe` with image
base `0x140000000`. RVAs below are offsets in that build, not symbols published by
Rockstar. The raw captures are kept outside Git because they total about 330 MB; their
locations are listed under [Raw evidence](#raw-evidence).

## What the branch changes

The script native `SET_ENABLE_VEHICLE_SLIPSTREAMING` (`0x20D901CF8C0E1B09`) has a stub at
RVA `0x04A8F420`. It calls the handler at `0x04AA2630`, which does only this:

```asm
mov byte ptr [rip + ...], cl
ret
```

The destination is image RVA `0x0A4B9C38`. The supported-build check and normal hook
installation used by the mod still gate access to it. While the plugin runs it records the
original byte, sets it to `1`, checks it with a read, and sets it again if the game clears
it. A normal plugin shutdown restores the captured byte. There is no menu switch yet.

The probe records the change once:

```text
stock_slipstream enabled=true rva=0xA4B9C38 original=0
```

In the tested build the original value was `0`. It can be set to `1` at any point while
the game is running; it is not necessary to set it from a script call site. A forced
process termination does not run the clean-shutdown restoration, but the modified value
belongs to that process and disappears when it ends.

The branch adds no replacement wake model and does not change engine power, the authored
drag coefficients, tyres or downforce. It does not explicitly add dirty air.

## What the recovered game code does

The global at `0x0A4B9C38` has three surviving code readers, in addition to the native's
writer:

| Game RVA | What was recovered |
| --- | --- |
| `0x005CA17D` | A branch in helper `0x05CA140`. With the switch and entity conditions satisfied, the helper multiplies a positive input by `1.5`. |
| `0x03D53E70` | A short state update which adds or subtracts a value and touches bit 21 in state flags. It is called from the effect-slot updater around `0x03951FF0`. |
| `0x03D53F3B` | The main wake-state updater `0x03D53F00`, called from the vehicle update at `0x03C9ADC1`. |

The updater at `0x03D53F00` receives a `CVehicleECS_C01` component. Getter `0x04DB7A10`
returns this physics-and-deformation component. While the switch is on and the updater's
following conditions hold, it:

- adds elapsed time to `C01 + 0x480`, with a ceiling of `0.2`;
- sets state bits in `C01 + 0x220`, including `0x00200000` (bit 21);
- adds elapsed time to `C01 + 0x488`, with a ceiling of ten seconds, and sets bit 27
  (`0x02000000`) when that timer reaches the ceiling;
- subtracts elapsed time from `+0x480` when the following condition is lost;
- also keeps a value at `+0x484`, updated by the short path at `0x03D53E70`.

This is a ramp-and-release wake state inside a vehicle physics component. It is more
structured than an unconditional speed multiplier, but the trace does not prove which
downstream consumer turns it into vehicle force.

### The raw `1.5` is not a 50 percent boost

An early reading of the `1.5` constant at RVA `0x06159CC0` was misleading. The state fed
to helper `0x05CA140` is bounded by the producer at `0.2`, so the helper's output is at
most `0.3`. The clearest consumer, around `0x03D05810`, then computes:

```text
factor = 1 + min(0.3, 0.1 * helper_output)
```

For a nonnegative input this is only `1.00` to `1.03`. That consumer operates on
signal-mixing values, as do the other clear helper callers around `0x005C9A5C` and
`0x053151EA`; they were not shown to multiply drive force. The bounded `0.30` can still
be a useful clue about how much the stock wake may ultimately matter, but the raw `1.5`
must not be quoted as a power, acceleration or speed gain.

The audio/visual signal paths and the vehicle physics state both respond to the same
switch. Enabling it activates the whole stock package, not one isolated force term.

### Authored drag values used only for interpretation

The handling dump under the game asset catalog names `fInitialDragCoeff` and maps it to
the raw handling path `_0xB4E0F8B0/_0x864AAADD/_0x864AAADD`. It gives these values for the
models used in the measured races:

| Model | Mass (kg) | `fInitialDragCoeff` |
| --- | ---: | ---: |
| Banshee | 1565 | 0.00051 |
| Coquette4 | 1600 | 0.00050 |
| Emerus | 1374 | 0.000595 |
| Furia | 1465 | 0.00058 |
| Growler | 1420 | 0.00062 |
| Tempesta | 1575 | 0.00052 |
| Vitello | 1575 | 0.00050 |

These values are model handling data, not proof that the runtime uses
`deceleration = coefficient * speed^2`. They are used below only as a physical scale for
interpreting the Emerus measurements.

## Measurement setup

The branch DLL was installed in CNF 2.0 with cnf-loader as part of the complete FGTA
package. The Release DLL had SHA-256
`A8370489EAE89A92B46C7B6738316D27662DE4B4A8F80C715E62621438C6E6B0`.
CNF resolved the game as build 1.0.2.1; all 21 hooks matched; `crash.log` stayed empty.

The installed `race_ai/track_guide.json` enabled `keepLogs` and `recordWheelData` for
these runs. `engineLogs` and `recordGearbox` stayed off. The captures contain the full
session probe, 4 Hz control and guidance snapshots, a 10 Hz racer feed, and raw vehicle
records every telemetry cycle.

### Capture 1: Fun mode on

The player used the installed Better Drivers setting with Fun mode on, Medium difficulty,
and the game's native catch-up disabled. Two races on Intermediate Loop, 4102.854 m long,
were recorded: about 303 seconds and 274 seconds. The raw performance counter stream of
the first race has two short recording gaps, so four time clusters appear in the raw
data; speed and unwrapped course progress continue through the first three, showing that
they are one race.

The saved evidence was:

| File | Bytes | Contents |
| --- | ---: | --- |
| `track_recording.bin` | 4,942,464 | 77,225 records: 64,661 racer observations, 5,321 player observations, settings, markers, weather and nearby vehicles |
| `wheel_data.bin` | 214,445,472 | 8,074 raw records of 26,560 bytes |
| `mode_a_control.log` | 19,629,988 | 26,839 snapshots before removing 90 duplicate target/timestamp rows |
| `track_guide.log` | 9,321,524 | 26,838 guidance snapshots |
| `probe.log` | 1,034,962 | Full session log |

Each measured race contained 15 mod-driven opponents from seven models: Banshee,
Coquette4, Emerus, Furia, Growler, Tempesta and Vitello. The player's manual car was not
tagged in the raw wheel writer in this capture: every wheel record had `players=0`.

Fun mode was active. Of 26,838 guidance rows, 15,919 (59.3 percent) had positive
`fun_loss`; the mean while active was `0.071`, the 95th percentile was `0.2`, and the
configured maximum was `0.2`.

### Capture 2: Fun mode off, with player velocity

The next installed profile set `funMode` to false while retaining Better Drivers, Medium
difficulty, native catch-up disabled, and the same logging. The race produced:

| File | Bytes |
| --- | ---: |
| `track_recording.bin` | 2,337,664 |
| `wheel_data.bin` | 106,611,872 |
| `mode_a_control.log` | 10,530,399 |
| `track_guide.log` | 4,742,110 |
| `probe.log` | about 0.5 MB at analysis time |

There were 30,882 racer observations, 2,150 player observations, and 4,014 raw vehicle
records. All 14,344 analyzed control rows had `fun_loss=0`. The player panel was opened
under the logging run and showed Better Drivers on, Fun mode off, Medium difficulty and
catch-up disabled.

F12 was less responsive while all logging was on. A short synthetic tap was often missed;
holding the key for roughly half a second and repeating if necessary opened it. This is
a logging-load/input-pulse issue worth retesting without verbose logging before release.

## Analysis method

### Mod-driven opponents

Snapshots were joined to guidance by vehicle and time. Position along the closed course
was unwrapped over laps. For each follower, the nearest other measured car ahead was
found and separated into longitudinal gap and lateral offset between their path
positions.

Longitudinal acceleration was the central slope of measured speed over about 0.64 s.
The controlled comparison retained stable, full-throttle straight samples: middle
throttle above 0.95, brake below 0.01, no corner flag, speed above 15 m/s, and absolute
acceleration below 10 m/s2. Regressions allowed for individual cars, individual speed
bands and slopes, 20 m course-location bins, throttle, yaw rate, steering, lateral rate,
and linear and quadratic Fun-mode loss.

The primary wake corridor was 5-20 m behind the nearest car and at most 2.5 m laterally
offset. The baseline was the same population with no aligned car within 50 m.

### Player

The track feed already records `FeedKind::kPlayer` with the player's position and
two-dimensional velocity when the native player tracker has a current in-vehicle reading.
The second capture contained 2,150 samples at about 7.85 Hz. Speed is the magnitude of
that velocity vector. Position was advanced 2 m along the velocity vector before
comparison with racer positions, following the existing `AtDriversPoint` convention.

The player's human pedal inputs are not logged. To isolate likely powered straight
motion, samples required longitudinal acceleration above 0.3 m/s2, lateral acceleration
below 0.5 m/s2, straight travel, and speed above 20 m/s. This is a proxy, not proof that
the throttle was fully applied.

## Results: mod-driven opponents

### Fun mode on

There were 10,882 usable full-throttle straight samples. The adjusted acceleration gain
5-20 m behind a car and at most 2.5 m laterally offset was:

**`+0.132 m/s2`, cluster-bootstrap 95% interval `+0.053` to `+0.214`.**

The bootstrap resampled 60 vehicle/stint groups 10,000 times. Mean speed in this corridor
was 45.7 m/s (164 km/h). The gain was present in each race: `+0.132` in race one and
`+0.111 m/s2` in race two.

| Closest car ahead, lateral <=2.5 m | Samples | Gain relative to no car within 50 m |
| --- | ---: | ---: |
| 5-10 m | 138 | +0.144 m/s2 |
| 10-15 m | 520 | +0.167 m/s2 |
| 15-20 m | 841 | +0.108 m/s2 |
| 20-30 m | 1,302 | -0.001 m/s2, 95% interval -0.073 to +0.070 |
| 30-50 m | 2,423 | +0.035 m/s2, 95% interval -0.028 to +0.103 |

Narrowing the lateral corridor to 2 m gave `+0.109 m/s2` (interval `+0.031` to `+0.185`);
widening it to 3 m gave `+0.146 m/s2` (`+0.066` to `+0.230`). Five of seven model point
estimates were positive; Tempesta and Vitello were slightly negative. With only two
samples per model per race, this is not enough to claim a model-specific difference.

Usable powered wake runs had median duration about 1.3 s and mean about 1.6 s. At the
measured average, that is roughly `0.17-0.22 m/s` (0.6-0.8 km/h) of velocity gained in a
typical short run. Five seconds at the same average would add about `0.66 m/s`
(2.4 km/h). These are integrations of an acceleration estimate, not a separately measured
top-speed result.

Fun mode was included in the model and was not the source of the estimate: the wake-band
rows actually had lower average Fun-mode loss than the no-car baseline. The effect is
therefore measured on top of the fun-mode slowdown, not created by it.

### Fun mode off

There were 5,947 usable opponent samples on full-throttle straights. With the same 2.5 m
lateral corridor and 5-20 m gap, adjusted acceleration was **`+0.091 m/s2`** above the
no-car baseline. A 2 m corridor gave `+0.102 m/s2`; a 3 m corridor gave `+0.077 m/s2`.

The gap pattern was less clean than in the Fun-mode-on capture, with much of the average
coming from the 15-20 m bin. There was again no clear gain beyond 20 m. The test has one
race and substantial noise, but its direction and approximate size agree with the first
capture: a modest positive effect, not a large fixed acceleration multiplier.

## Results: player car

The player's car was an Emerus. The second raw wheel file contained all 16 cars: a
persistent 255-record stream for each opponent, including one Emerus, plus a second
Emerus stream with 191 records. The latter is the player's rental car. Its `players=1`
flag was correct for those 191 records. Four opponents also received one to seven
transient false `players=1` tags at transition moments, so the boolean must be used with
the persistent stream rather than alone.

Of 391 straight, accelerating player samples above 20 m/s, only 17 met the 5-20 m,
at-most-2.5-m wake corridor:

- Eleven were low-speed samples, approximately 32.7-37.8 m/s, leaving the start in
  traffic. They showed no acceleration gain over other accelerating straight samples at
  the same speeds. Traction, lifting, gearing and the launch pack dominate there.
- Six were at 54.5-62.8 m/s (196-226 km/h). All six accelerated above the player's own
  non-wake acceleration curve at the same speed.

The six high-speed samples were:

| Speed (m/s) | Gap (m) | Lateral offset (m) | Measured acceleration (m/s2) | Excess over nearby non-wake samples (m/s2) |
| ---: | ---: | ---: | ---: | ---: |
| 54.54 | 16.80 | 1.24 | 3.46 | +0.86 |
| 54.84 | 16.45 | 1.12 | 3.05 | +0.48 |
| 57.35 | 11.80 | 0.32 | 2.82 | +0.47 |
| 57.82 | 9.61 | 0.48 | 2.62 | +0.38 |
| 61.53 | 18.05 | 1.54 | 1.94 | +0.76 |
| 62.75 | 13.69 | 2.31 | 1.36 | +0.25 |

The average local excess was about `+0.55 m/s2`. At those speeds the Emerus authored
coefficient times speed squared is about `1.77-2.35 m/s2`; the observed excess is about
23-31 percent of that drag scale. This is a striking match to a strong real tow and to
the stock path's `0.30` ceiling. It is a clue, not proof of the force equation: there
are only six samples in three short bursts, throttle is not logged, and the direct stock
state logger described below was invalid.

## Interpretation

The clear measured effect is a positive acceleration gain while a car follows another
inside a short, fairly centered wake. On opponents it averages about `0.09-0.13 m/s2`
across the useful corridor. The strongest player samples average about `0.55 m/s2` at
high speed. The high-speed size is physically plausible for a strong supercar tow; the
low-speed player samples do not show a noticeable gain, as expected because drag force is
much smaller there.

No dirty-air effect was identified. The recovered downstream multipliers are positive,
and no wake-conditioned loss of lateral grip, braking or cornering downforce was found in
the code path. The straight-line telemetry cannot rule out a subtle handling penalty in
high-speed corners, but nothing observed suggests one. The stock mechanism currently
looks like a positive slipstream assist only.

The exact mechanism remains unproven. The measurements show a wake-dependent increase in
measured acceleration. They do not distinguish literal drag-coefficient reduction from a
positive longitudinal force applied by a physics consumer. The stock code also drives
audio/visual signal state, so enabling it is not just a silent force edit.

The measurements are observational. There was no randomized on/off repeat with identical
traffic on the same server tick, and human throttle was not recorded. The high-speed
player result is the strongest reason to believe the stock effect is more than a fixed
boost, and also the result most in need of a repeat with state and pedal logging.

## Telemetry defects and lessons

The branch currently includes an experimental `stock_slipstream.log` writer. Its fields
were not valid in the second capture and must not be used:

- every `wake480`, `aux484` and `timer488` value was zero;
- some `flags220` values were unrelated memory such as `0xC5D1E7CA`;
- it produced rows for only four models and two wrong player rows;
- the cause is that `FindCarPart(kPhysicsPart)`, used for the mod's existing physics
  record, is not the `CVehicleECS_C01` base returned by getter `0x04DB7A10`.

The logging was read-only and did not change the race, but it cannot be used to identify
stock wake activation. Before another tuning capture, resolve the actual C01 component
through the getter/table and validate that zero-strength rows occur outside wakes while
`+0x480` rises to `0.2` inside them. Remove or correct the experimental stream before a
release.

The player-car nearest-vehicle match also produced transient false wheel tags on four
opponents. The persistent Emerus stream was unambiguous. A production-quality player
logger should use a stable canonical vehicle identity, not only a nearest-position match
at each cycle.

## Next measurement

1. Log the actual `CVehicleECS_C01` pointer and the `+0x480`, `+0x484`, `+0x488` and
   `+0x220` values for every racer, including the manual player.
2. Record player throttle, brake and steering so positive acceleration can be separated
   from full throttle and coasting without a proxy.
3. Repeat sustained high-speed straight running behind an opponent at controlled gaps
   and lateral offsets. Compare measured acceleration with the C01 strength on every
   frame.
4. In a high-speed corner, compare the follower's lateral acceleration and yaw response
   with equal steering and throttle out of the wake. This is the direct dirty-air test.
5. Only then choose whether to tune the stock strength or replace its force application.
   The current evidence suggests retaining the stock wake detector is worthwhile: it is
   bounded, ramps and fades, and produced a plausible-size tow.

## Raw evidence

Raw captures are outside the branch checkout because of their size:

- `work/cnf-stock-slipstream-20270101`: Fun mode on, plus `ANALYSIS.md`, the two logs and
  the analysis pickles.
- `work/cnf-stock-slipstream-funoff-20270101`: Fun mode off, including player velocity
  and the known-invalid experimental state log.
- `work/cnf-aero-results` and `work/stock-slipstream-cnf-result`: earlier smoke-test
  evidence for enabling and restoring the stock byte.

The asset facts came from `vehicles/game_catalog/vehicle_catalog.json` and
`vehicles/game_catalog/handling_numeric.json`. The binary RVAs came from the local game
executable and the analysis scripts under `tools`; no game executable is included in this
branch.
