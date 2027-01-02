# Slipstream: verdict, switch, test and design

What was measured in the first three races, and the code found in the game, are in
[STOCK_SLIPSTREAM.md](STOCK_SLIPSTREAM.md). This file says what to make of it.

**Measured**, **calculated** and **guessed** are kept apart. Nothing here was run in the game yet.

## Verdict on the game's own effect

| Question | Answer | How sure | What would change it |
| --- | --- | --- | --- |
| Is it a real slipstream function? | Yes. Code watches whether a car follows another, builds a number up and lets it fade. Scripts of the game call the switch (12 calls in 4 script files, says [rage.tools](https://rage.tools/#/gta6/natives)), so it is an optional feature and no dead code. GTA V has the same switch, described as ["slipstream physics"](https://github.com/alloc8or/gta5-nativedb-data). | High | – |
| Does it pull the car? | Probably. | About 70% | The on/off test below. Nobody has compared on with off under the same conditions. |
| Is it well coded? | The part that was read is: limits, build-up, fade, one switch. | Medium | How the number becomes a force was not found. A limit of ten seconds may end the tow while a car still follows. |
| Is it realistic? | The size is plausible if the pull is real. The shape is not known, and there is no dirty air. | Low to medium | The test shows the size by gap, speed and time behind a car. |

### Why not more certain

- All races had the effect on. A car close behind another one is there for a reason: it came out of the corner
  faster, or brakes later. That alone can look like a pull. The older measurement with the effect off used another
  method and saw -0.19 +/- 0.14 m/s2 at 0-10 m, so the two cannot be subtracted from each other.
- Cars near the player are simulated in full and pull harder than those far away. Who follows closely is often
  near the player.
- The player's figure rests on six samples in three short bursts of one race. They average +0.53 m/s2. As shares
  of the drag they run from 11% to 49% and do not grow with speed, as a tow should.
- The opponents' gain ends at 20 m. A real wake is weaker there, but not gone.

### An inconsistency worth ten minutes on the game's PC

The document says the number stops at `0.2`. The code it goes through does not fit that:

```text
helper  = 1.5 * number
factor  = 1 + min(0.3, 0.1 * helper)
```

With `0.2` the limit of `0.3` could never be reached. With `2.0` the helper gives at most `3.0`, and the factor
runs from 1.0 to exactly 1.3. GTA V's `GET_VEHICLE_CURRENT_SLIPSTREAM_DRAFT` is documented as returning
["between 0.0 and 3.0"](https://github.com/alloc8or/gta5-nativedb-data), which is 1.5 * 2.0. So the `0.2` may be a
misread `2.0` (guessed), and the consumer written off as sound mixing may be a pull of up to 30%. The test records
the number, so it will say which.

### The size against published figures

| Source | Vehicles | Drag saved by the one behind |
| --- | --- | --- |
| [Zabat and others 1995](https://sites.usc.edu/drydenwt/files/2023/05/zabat-path-1995.pdf), figure 9 | Minivan models, wind tunnel | 31% at half a length, 24% at one, 16% at two, 13% at three. Read off the figure. Measurable "perhaps to a spacing of ten" |
| SAE 710213 (1971), as told by [supercars.net](https://www.supercars.net/blog/joining-the-draft/) | Stock-car sedans | About a third, close behind |
| [Closed-wheel race cars, CFD, 2021](https://link.springer.com/article/10.1007/s12206-020-1217-x) (abstract) | Two race cars | Less drag only close behind; further back generally *more* than alone |

No measurement of road-going GT cars was found. Their wake is smaller than a minivan's, so these are upper
figures, and the last source is a warning.

Calculated, with drag = 0.00055 v2 and the curve below: at 46 m/s, 5 to 20 m behind and exactly in line, 0.14 to
0.29 m/s2. Cars are rarely exactly in line. The opponents' +0.09 to +0.13 is what one would expect. At 57 m/s it is
0.23 to 0.46, and the player's +0.53 is above that.

## The switch

The menu row **Slipstream** has two choices, off (the default) and the game's own. It is stored as
`"slipstream": "off"` or `"game"`; a missing key or an unknown word means off.

- One byte serves every vehicle: player, opponents and traffic. There is no way to have it for some only.
- **Off never writes.** What the game or another mod put there stays.
- It is held only while a race is on (until five seconds after the last sign of a racer), so free roam keeps
  the game's own behaviour.
- It is given back when the choice goes to off, when the race ends, when the mod is stopped, and when its worker
  thread fails. Before, a failed worker left it on. When the game ends, the byte ends with it.
- If a script sets the byte meanwhile, its value is what the byte gets back. Calls by scripts are watched, as one
  that asks for what is there already leaves no trace.
- Not covered: another native mod that writes a 1 straight into the byte while we hold it at 1. That cannot be
  seen, and it would be set back to 0 after the race.

## The test

The effect is switched on and off within a race: pairs of blocks, one on and one off in random order, each 20 to
30 s. The same cars, course and traffic are compared, and the player cannot know which it is.

1. Put an empty file `slipstream_test.flag` into the mod's folder `race_ai`. It overrules the menu.
2. Better Drivers on, Fun mode off, Verstappen mode off, highest difficulty, catch-up disabled. The same
   course every time, one with long straights, in the dry.
3. Race. Each race of five minutes writes one `slipstream_test_<time>.csv`. **Sit 5 to 20 m behind an opponent
   at full throttle on the straights whenever you can**; passing straight away gives no data.
4. `python tools/slipstream_test.py race_ai/slipstream_test_*.csv`
5. Delete the flag file.

How many races (calculated, for finding the effect in 8 of 10 tries):

| Effect | Races |
| --- | ---: |
| Opponents +0.13 m/s2 | 7 |
| Opponents +0.11 m/s2 | 9 |
| Opponents +0.09 m/s2 | 14 |
| Player +0.53 m/s2, with about 20 s per race close behind somebody | 4 |

The opponents' rows come from the uncertainty of the first two races: about 0.041 m/s2 for both, so 0.116 per race
once the samples are split into on and off. The player's row comes from invented races and is a rough guess. The
script says how many races it needs at the noise it really finds. **Race eight, then look**: looking after every
race and stopping at the first good result finds effects that are not there.

What the result means:

- Nothing for opponents after eight races (the range includes 0 and ends below +0.10): the effect does not pull
  enough to matter. Then take the row out of the menu, or build our own.
- A pull that ends after about ten seconds behind a car: the time limit is real, and the effect needs help.
- The game's number above 0 only while on and behind a car: it is the right number, and its highest value
  settles `0.2` against `2.0`. Above 0 at random, or outside 0 to 3: wrong place, ignore it.

`--self-test` proves the script on invented races: it finds a planted tow of 0.30 and nothing where there is
none. In those races a pull for cars behind others is built in that has nothing to do with the switch. Comparing
with a clear road finds it, on against off does not. A tow reads up to a tenth too low there, because a car that
is pulled more leaves the zone sooner.

## Realism: what a slipstream of our own would be

The model is in `core/aerodynamics`, with tests. Nothing in the game uses it. Following a car changes two things:

- **Drag** falls by up to 30% and less with gap and offset. The gain is `c * v^2 * share`, so four times as much at
  twice the speed.
- **Downforce** falls too, and with it the grip in fast corners. Published, for Formula One only: 45% and 35%
  less at 10 and 20 m in 2019, 15% and 5% in 2022 ([FIA figures in The Race](https://www.the-race.com/formula-1/exclusive-new-data-f1-aero-losses-ruining-close-racing)). The model has 27% and 19% (guessed for road cars).

Most road cars have little downforce to lose. The McLaren Senna, which the Emerus resembles, claims [800 kg at 250
km/h](https://www.caradvice.com.au/news/mclaren-senna-details/). At 200 km/h and 10 m behind a car it would lose 7% of its
grip (calculated), and about 4% of its corner speed. Ordinary sports cars would lose next to nothing. Honest dirty air
for these cars is a small effect.

What changed against the first version of the model (6afa911). Its drag curve was sound and stays:

- It took the wake as a straight line behind the car. In a bend of 60 m radius a car 20 m behind is 3 m beside
  that line, so the model had no dirty air in corners, the only place where it matters. It now works along the road.
- Dirty air was wider than the tow. Measured on Formula One cars, downforce comes [back sooner than drag](https://saemobilus.sae.org/content/2017-01-1546)
  when a car moves aside. Now it is narrower.
- Half a metre off the line already cost half the effect. The middle is flat now.

### What can be built today

| Part | Opponents driven by the mod | Player |
| --- | --- | --- |
| Tow | With the speed percentage Verstappen mode uses. It adds pull and top speed and takes no drag away, and both cannot use it at once. | The same place exists in every car, but it was never tried on the player's. |
| Dirty air | They can plan corners with less grip. | **No verified way.** |

So there is no "Realistic" choice yet. Built today, it would slow opponents behind others and leave the player
untouched, which is not fair and not what the name says.

### What to look for in the game

Addresses are offsets in build 1.0.2.1. Names with a source are from [rage.tools](https://github.com/ragetools/vi-natives) and
partly estimates.

1. **The limit.** In the updater at `0x03D53F00`: the constant that caps `+0x480`, `0.2` or `2.0`.
2. **The force.** Everything that reads `+0x480` of the part returned by `0x04DB7A10`, and where the factor made at
   `0x03D05810` ends up. Is it multiplied with engine torque or drag?
3. **The time limit.** What reads the flag set when `+0x488` reaches ten seconds.
4. **Drag.** What reads `fInitialDragCoeff`, at `+12` in the handling structure `0xB4E0F8B0` (the mass is at `+8`). The
   structure `0x42673D59` has a `DragModifier` at `+40` and a `DownforceModifier` at `+48`, so something in the
   game already changes both on the move. That code is the best place for a tow and for dirty air.
5. **Grip.** What the handlers of `SET_VEHICLE_FRICTION_OVERRIDE(vehicle, float)` at `0x04A93420` and
   `SET_VEHICLE_REDUCE_GRIP(vehicle, bool)` at `0x04A94350` write, and into which part. The first would be dirty air for
   everybody, the player included, if it takes any value and counts for the player's car.

With 4 or 5 found, both sides get both effects and "Realistic" can be built.

### How the slipstream number was found

The first log read the wrong part of the car. The getter `0x04DB7A10` returns part **1**, which the mod already knows
(the speed percentages at `+0x460` and `+0x464` are in it). Two natives show it: one is described as setting the deformation
scale at `+0x284` of "component 0x1", the other as setting the same scale at `+0x284` of the part from `0x04DB7A10`. Still
derived and not seen in the game: the mod only reads there, and only if the part is large enough.

## What closing faster does to our drivers

Calculated from the code, not raced. At +0.13 m/s2 a driver gains 0.65 m/s and 1.6 m in five seconds; at +0.5
it is 2.5 m/s and 6 m.

- **Braking for corners** goes by the speed the car really has, so it starts earlier by itself: 3 m at 60 m/s and
  0.65 m/s more, 13 m at 2.5 m/s more.
- **Following** limits the speed to what 8 m/s2 can still brake away, counted from 12 m behind the car ahead. So a
  follower settles around 12 m between middles, well inside the wake, and a tow does not pull him in further. What it
  adds is braking and lifting there. More bumps in the back are possible where a train brakes. Watch for that.
- **Passing** starts from a speed difference. A tow gives one, so expect more attempts, late on straights.
  When the follower moves aside the pull ends, so a pass that was only just on can stall side by side.
- **Trains** get closer and longer, as in real racing. Without dirty air nothing pulls them apart in corners.
- **What the mod learns** about the pace on straights can rise a little when learnt in the wake.
- **Verstappen mode** is independent: another number, and both add up.
