# Nitrous and KERS for opponents: what is known, the recording, and the plan

**Nothing here was seen in the running game by us.** Each line says where it comes from: **published** (others read it
in the game's code, two sources where noted), **derived** (follows from that), **guessed**.

## Verdict

The mod cannot switch this on safely yet, so **it does not, and the menu has no row for it**. What is missing is one
thing: what makes a car fire. Everything around it is built and tested: a read-only recording, its reader, the rules for
who may have it and when a driver uses it, and the row, which stays hidden (`kNitrousTriggerKnown` in
`nitrous_trace.hpp`).

| Question | Answer | From |
| --- | --- | --- |
| Where are level, capacity and "is firing"? | In part `0x12` of a car, at `+0xA4`, `+0xA8`, `+0xAC` | Published twice: rage.tools and VISE |
| Can the mod get there without calling anything? | Yes. VISE prints the game's whole way to that part: column `0x12`, store `0x120` | Published, and it matches the rule our known parts follow |
| Is it still the same function in the player's game? | The mod compares all 72 bytes, except how far two jumps go, and logs `nitrous_part_known` | Derived; never run against the game |
| Nitrous or KERS? | Both sit in the slot `BOOST`. Nitrous is the item `0x587B20F4` (`NITROUS_BOOST_BASIC`), KERS `0x1B6F6504` (`KERS_BOOST_BASIC`) | Published by Kerosene; the words hash to these numbers |
| Does KERS use the same tank? | Not known. Guides say that it lasts a few seconds and refills off the throttle | Guides only |
| What makes a car fire? | **Not known.** `+0xAC` may be a request or only a result | – |
| Does the drive task `0x1DF` run in a race? | **Not known** | – |
| Do the game's own opponents use it? | **Not known.** Two missions set it up for cars the game drives | Published |

## Who pulls the trigger: four routes

| Route | For | Against |
| --- | --- | --- |
| **1. Press the button for him** | The mod already sets opponents' pedals through two functions of the game (`0x05299B70`, `0x05299B00`). These turn out to set *named controls*, `brake` and `handbrake`, in a list of part `0x0C`. Firing is probably one more name in there. Then the game does the rest: it drains, pulls, sounds and glows as for the player | That it is in this list, and its name, are guessed |
| 2. The game's own AI flag | Made for this. `_SET_NITROUS_AI_ENABLED` writes one byte and 28 bytes of settings into task `0x1DF` | That task may not run in our races. What the 28 bytes mean is not known. It fires when the game likes, not when our driver has planned for it |
| 3. Write the "firing" byte | Simple | If it is only a result it does nothing, or glows without pulling |
| 4. Imitate it | Works today, with the speed percentage of Verstappen mode | It is no nitrous: no tank, no flame, and more top speed as well. It shares its place with the game's catch-up. Nobody knows yet how strong the real one is |

**Chosen: route 1**, with level and capacity set as two of the game's own missions do. The recording shows whether it is
there. Route 2 is next if `1DF` turns up in races. Route 4 only if both fail, and then the row has to say "imitated".

## Is it fair?

The README promises that opponents' cars get no extra speed on the four difficulties. So:

- **Chosen: like mine.** Every opponent has what the player's own car has: nitrous, KERS or nothing, with the same tank and
  refill. Who did not pay for it does not meet it.
- *Every opponent, always* would be a free upgrade for them and not for the player.
- *Only cars that come with it* is the purest, but as far as we know no opponent's car does, and the row would do nothing.
  The recording counts them.

With the other settings:

- **Verstappen mode:** no nitrous. That mode's extra speed was measured for cars without, and both would add up.
- **Fun mode:** yes, but never a driver who is waiting for the player.
- **Difficulty:** the same for all. They differ in corners and braking, where nobody fires.
- **Slipstream:** both may be on. Its on/off test and this recording exclude each other; the recording wins.
- **Better Drivers off:** nothing. Then the game drives.
- **Motorcycles:** left out.

## When a driver uses it

All numbers are guesses until a race is recorded (`NitrousRules`). On a straight, flat out, above 20 m/s, hardly turning
and not sliding, in the dry, nobody in his lane within 1.2 s, not in the first 12 s, and with room: 2.5 s to begin and 0.7 s
to go on. It takes half a tank to begin.

- **Braking.** Room is the time until a car that pulls harder is as fast as the course's plan allows. The plan already
  has the braking for the next corner in it, so a faster car simply arrives there sooner.
- **Following and passing.** He never fires up to somebody. He may when he has pulled out and his lane is clear.
- **Learning.** `NitrousMemory` says which times are clean. A lap with firing in it, or begun within 10 s of it, must not teach
  the usual pace. **This is not connected yet.** It has to be before the row is shown, and belongs into the lap times of
  `race_session` and `track_learning`, which are being changed elsewhere at the moment.

## The recording

An empty file `nitrous_trace.flag` in the folder `race_ai`. It only reads. Each race writes `nitrous_trace_<time>.csv`, ten
times a second: everybody's tank, speed and pedals, the player's control lists, upgrades, what looks like a task of the
game's drivers, and every call of a script to the functions above. It also notes when our drivers would have fired. A race
of five minutes should take some 40 MB (calculated), and a file stops at about 120 MB.

1. Put the empty file `nitrous_trace.flag` into `race_ai`. Take `slipstream_test.flag` out.
2. Verstappen mode and Fun mode off, highest difficulty, dry, a car with **nitrous**, a course with long straights.
3. **Race 1, Better Drivers on.** Use nitrous about six times: on a straight, flat out, for two or three seconds each. Once
   keep it pressed until it is empty. On other laps drive the same straights flat out without it. After it is empty stay on
   the throttle for ten seconds, and another time let go of it for ten seconds.
4. **Race 2, Better Drivers off.** Just race. Do the game's own opponents use it?
5. **Race 3, Better Drivers on, a car with KERS**, as race 1.
6. `python tools/nitrous_trace.py race_ai/nitrous_trace_*.csv`, and keep the files.
7. Delete the flag file.

What the answers mean:

| It says | Then |
| --- | --- |
| `Goes with firing: ... in controls` | Route 1. The word that looks like a name (not 0, 1 or a round number) is the button |
| Nothing goes with firing, but a task has `1DF` | Route 2 |
| Neither | Route 3 needs a test that writes, on one car; else route 4 |
| The level does not fall while firing, or numbers that cannot be a tank | Wrong place. Nothing may ever be written there |
| `Opponents: ... that fired` above 0 with Better Drivers off | The game does it by itself in races, and our drivers may meet it already |

`--self-test` proves the reader on invented races only.

## Before the row may be shown

1. The recording confirms the place, the scale and the trigger, for nitrous and for KERS on its own.
2. Writing, as the race camera does it: the function's bytes and sane numbers first, only the original or our own number is
   ever replaced, never on the player's car, and everything given back after the race, when switched off, and on every way the
   mod can end. None of this is written yet, because it depends on the route.
3. The learning is connected to `NitrousMemory`.
4. The rules get measured numbers, and a race shows that nobody misses his braking point.

## Sources

[rage.tools / vi-natives](https://github.com/ragetools/vi-natives) and [vi-data](https://github.com/ragetools/vi-data),
[VISE](https://github.com/letilav0/VISE) (MIT; the part's function, the control and upgrade lists),
[Kerosene](https://github.com/ACDevkit/Kerosene) (MIT; the two items). Players' guides, for refill times only:
[Beebom](https://beebom.com/gta-6-nitrous-nos-guide/), [GTA Wiki on the Lectro](https://gta.wiki/w/Lectro).
