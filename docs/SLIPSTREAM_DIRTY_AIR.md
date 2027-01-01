# Slipstream and dirty air: feasibility and first experiment

Status: feasibility checked and first runtime probe tested on 2027-01-01 with CNF 2.0 and
cnf-loader. The physical wake controller is a tested model only; it is not connected to the
car's forces yet.

## What is possible now

The stock game already contains a slipstream switch that the mod can observe and set. In
game build 1.0.2.1 its script native `SET_ENABLE_VEHICLE_SLIPSTREAMING`
(`0x20D901CF8C0E1B09`) has a stub at image RVA `0x04A8F420`. The stub reaches a three
instruction handler at RVA `0x04AA2630`, which copies the boolean into the byte at image
RVA `0x0A4B9C38`.

There is racing code behind that byte. Direct reads remain at RVAs `0x005CA17D`,
`0x03D53E70`, and `0x03D53F3B`. A small helper at `0x05CA140` returns zero when the switch
is off; with the switch on and its game conditions met, it multiplies a positive input by
the float at RVA `0x06159CC0`, which is `1.5`. A caller at `0x03D05810` turns the helper's
output into a bounded multiplier. Another path at `0x03D53F00` accumulates state and sets
vehicle flags while the switch is on.

That is evidence for a stock racing assist with a substantial speed multiplier. It is not
evidence that the game reduces drag. I did not recover a separate dirty-air penalty that
can be selected independently. Turning this switch on therefore tests R*'s assist as a
whole; it does not implement a symmetric physical tow and dirty-air loss.

The handling data does contain a named per-model drag coefficient, `fInitialDragCoeff`. Its
runtime use is still unresolved. The authored handling value alone is not enough to edit:
it appears to be shared model data, not a per-car force, and changing it would affect every
car of that model. No writable per-car drag or downforce force has been verified yet.

Conclusion: a stock-assist prototype is feasible today. A physically faithful version is
feasible only after one of these application points is mapped for each effect:

1. a per-car runtime drag/downforce coefficient or force that can be changed temporarily;
2. a longitudinal and lateral force function whose game-thread call can be wrapped; or
3. as a fallback, the follower's speed command, limited to a short correction that
   approximates wake drag without raising the car's power or speed cap.

The first two preserve the cause of the effect. The fallback is less exact and must be
kept behind its own experimental setting.

## First branch change

The branch `feature/slipstream-dirty-air` adds two deliberately separate pieces.

`aero_experiment.flag` in the active `race_ai` data folder enables a runtime probe. While
it exists, the mod captures the original stock byte, writes `1`, checks the value it reads
back, and keeps applying it so a script or race load cannot silently reset the experiment.
Removing the marker restores the captured byte. Normal installations do not include the
marker and do not change the stock setting.

The probe logs one of:

```text
aero_experiment enabled stock_slipstream=true rva=0xA4B9C38 original=0 expected=arcade-assist
aero_experiment disabled stock_slipstream_restored=true original=0
```

This is a diagnostic switch, not a proposed game setting. It writes the observed game
global directly because the racing script has no call site for the native. The existing
build fingerprint and hook installation still gate the mod to the supported game build.

`race_ai::core::EvaluateWakes` is the first physical model. It takes the same kinematics
for every car and returns fractions of normal drag and downforce. With its initial
settings:

- drag falls by at most 30 percent and downforce by at most 35 percent;
- a wake reaches 45 m, fades with gap and sideways offset, and widens slightly with gap;
- only forward cars at 15 m/s or faster participate, and headings differ by at most
  25 degrees;
- a car directly behind another gets the tow; the leading car does not;
- dirty air extends a little wider than useful slipstream and remains when useful drag
  reduction is zero;
- the strongest wake for each component counts; wakes from several cars do not stack.

These are starting estimates for a road-racing prototype, not measured GTA VI constants.
The model does not add engine power, change a speed cap, or alter a vehicle yet.

## How to apply it to the game

The next implementation should leave the arcade switch off for normal play and apply the
model inside the game thread to every road-racing car, including the player.

1. **Find the runtime drag application.** Start with the authored drag coefficient and
   trace where it is copied into a per-car block or read while coasting in a straight
   line. Compare a player car with two game-driven cars. A candidate write must affect
   coasting deceleration while leaving full throttle power unchanged.
2. **Apply drag reduction only in a wake.** Update the model from each car's world
   position, heading and speed. Scale the follower's drag so its normal drag becomes
   `drag * (1 - drag_reduction)`. Restore the game's value immediately when the wake
   ends, the marker is removed, the race ends, or the car leaves the experiment.
3. **Apply dirty air separately.** Lower only the affected car's available downforce by
   the model's `downforce_loss`. The visible target is earlier understeer or a lower corner
   speed through the affected corner, while straight-line acceleration and braking from
   the reduced drag remain physically consistent.
4. **Retune the mod's drivers last.** They currently plan for normal grip and a normal
   following distance. Once the forces are visible, teach their following and passing
   plans about the smaller gap, lower corner grip and higher straight-line closing rate.

If step 1 finds no safe per-car force write, pause before the speed-command fallback. It
must never use `SpeedHelp`, which intentionally adds speed to the mod's cars, and must
never apply only to opponents. A one-sided version would fail the equal-rules goal.

## Validation plan

The first CNF run was a smoke and reversibility test, not a lap-time measurement.

- Built the branch in Release. The new wake-model test passed.
- Launched with CNF 2.0 and cnf-loader. The mod identified build 1.0.2.1 and all 21 hook
  sites matched.
- With `aero_experiment.flag` present, the log recorded original `0` and enabled `1`.
- Using the project's existing race test kit, reached an actual 16-car race on Basic Loop
  CCW, gave the player car driving input, and left the race running. The game remained
  responsive, the test kit reported zero faults, and the crash log stayed empty.
- Read the live game byte after the race had reached lap 1 of 5: it was still `1`.
- Renamed the marker away during the same run. The mod logged restoration and the live
  byte returned to `0`. The original release DLL was then restored to CNF.

This shows that the branch loads, the game-side switch changes in a real race, and the
change can be undone safely. It does not show whether stock slipstream improved lap time,
whether it affected the player and opponents equally, or whether it has a dirty-air
penalty.

Once the forces are wired in, validate each effect independently before enabling either
by default:

- On a straight, coast from the same speed alone and 5, 15 and 30 m behind a car. Drag
  reduction must fall with gap and vanish outside the wake. Repeat with a lateral offset.
  The leading car must not change.
- At full throttle, confirm peak power and the unassisted speed cap are unchanged. The
  smaller drag should change acceleration and terminal speed only by its physical size.
- In a constant-radius corner, compare lateral acceleration and understeer alone, while
  following closely, and alongside. Dirty air must affect the following car and fade when
  it moves out of the wake.
- Compare the same car, course, tyre state and grid with the feature off and on. Record
  time gained over a fixed distance, overtakes completed, contacts, off-track excursions
  and spins. Increase strength only while time gained stays plausible and contact or spin
  rates do not rise clearly. Measure the player and game-driven rivals separately as well
  as together.

Only after those checks should the two effects get normal menu switches. The physical
model should be the default; any stronger arcade mode should be named separately.
