[![Watch a demo of Formula GTA](https://img.youtube.com/vi/QegHkOcHlJc/maxresdefault.jpg)](https://www.youtube.com/watch?v=QegHkOcHlJc)

# Formula GTA

**Fixing the god awful racing in Grand Theft Auto 6.**

Most of the people who have played GTA 6 to this point agree: racing is absolutely infuriating. We've all felt it -- you're in a flow state, hitting apexes and nailing your braking zones. You're on the last lap, headed into the last corner of a race, and a car warps behind you out of nowhere and yeets you off the track, and you finish in sixth.

That's what inspired Formula GTA. Now, some of what should have been the most fun races in the game -- supercar races -- are actually fair and bearable (but we fixed all races, not just supercar races. Those just happened to be the worst in the vanilla game, because faster cars = stupider crashes).

With help from my buddy Claude, I decided to tackle the root causes of what causes this frustration. First, I wanted to get rid of that god-awful rubberbanding, which actually ended up being the easiest part of the fix somehow? But when we removed the rubberbanding, it became pretty clear that R* programmed the dumbest freaking AI drivers to ever drive. They pretty much miss apexes and braking points and crash, and I was demolishing every race. Except I'm not a good driver, so that's NOT GOOD. So we created a **difficulty-based slider model** that goes from difficult to easily beatable, in case you want to just get your 100%, take your ball, and go home.

That inspired the next three weeks of testing, through which we developed a simulator and modeling to improve the racing to the point where it's actually challenging, albeit in a fair way -- no artificial acceleration, catch-up, etc. We tuned the cars so that they could actually see you (for some reason they couldn't?), so they move around traffic sensibly, and so they don't bleed speed throughout the course with dumb mistakes. Then we created Verstappen mode, which runs the cars to their limits and should be pretty ridiculously difficult to beat in the same car and even in a better car for most people. For now it cheats in terms of its acceleration and top speed, but only to the mathematical limit of each car (basically it makes up for some sim issues I haven't solved yet). The long term plan is to fix those issues and make Verstappen mode work organically and give you a crazy challenge for those racing nerds out there.

If you'd like to support my work and help pay for the API costs of developing this mod (which occasionally went above my Claude subscription and I ate initially just from love of the game) you can send me a tip here: https://buymeacoffee.com/pancakeofwallst

If there's enough support for the mod and people like it enough, my development roadmap for this mod includes:

- **Further improvement of the full-strength race modeling**, including incorporating machine learning methodologies to improve the racecraft and simulation
- **Adding slipstream effects and physics improvements to the game's racing**
- **Turning on car damage during races as a difficulty lever for both player and AI racers**
- **Developing a driver trainer to show you where you're losing time and how to improve your racing**
- **Full support for dirt races** (right now it turns rubberbanding off, lets the AI drivers know where you are so they don't delete you into next week, and lets the game AI race -- much better experience than the base game, but still not optimized like our road races run)
- **Potentially modded races with new tracks, new cars, etc.** This has actually worked somewhat in a proof of concept but would require substantial new development
- **Tyre wear** -- WHY NOT?

This has been extensively tested on larp based launchers, including Vodka and LMB. It should work across all launchers but let me know if you run into issues and I'll make it compatible. My PC is Nvidia/Windows but I'd consider building a Linux stick and testing PengVIn if you run into issues there.

Now, for Claude's summary of our release:


<!-- ============ YOUR PART ENDS HERE ============ -->

**[Download](https://github.com/pancakeofwallst/formulagta/releases/latest)** ·
[What's new](#whats-new) · [Install](#install) · [Launchers](#launchers) · [Settings](#settings) · [Courses](#courses) · [Known limits](#known-limits) · [Report a problem](#something-wrong)

> [!NOTE]
> This is version **1.1.2**, for game build **1.0.2.1**. It runs in [eleven launchers](#launchers). It has been raced
> a lot, but only on one PC so far. If it misbehaves on yours, please [say so](#something-wrong).

## What's new

**In 1.1.2:**

- **Full Loop and Airport Run keep our drivers.** On these two courses the mod handed the race back to the game as soon as you
  passed a certain checkpoint, which made them far too easy. Both have been driven to the end since.
- **Catch-up is only switched off in races.** Before, that part of the game was left out from launch on, also in the open world.
- **Fairer crash reports.** Formula GTA logs every crash of the game, no matter what caused it, and now says so. Logs of crashes
  in which its code was not running stay on your PC, in `race_ai/other_crashes`.
- **F12 recovers by itself** if Windows drops the mod's keyboard hook, and a slider is saved once, when you let go of it.

To update, copy the new files over the old ones. Your settings and what the drivers have learned stay. All versions
are in the [changelog](CHANGELOG.md).

## What it does

Formula GTA takes over your opponents in road races and drives their cars for them, with steering, throttle and brakes.

- **They know the course.** 17 courses come with a practised racing line and a speed for every corner. The lines were
  practised in a simulator built for this mod and then corrected with what happened in real races in the game.
- **They race you.** They brake for corners at real braking points, leave room for the car beside them, close up behind the
  car ahead and pull out to pass.
- **They cope with the street.** They steer round traffic, parked cars and wrecks, and take it easier in the rain.
- **No rubber banding.** The game speeds up cars behind you and slows down cars ahead. The mod switches that off, so only
  driving decides the race.
- **Honest cars.** On the four normal difficulty levels, your opponents' cars get no extra speed or grip from the mod.
- **They learn.** Drivers find out how much grip each car really has. On a road course without a practised line, the mod learns
  the way while you race there, and its drivers take over once they know it.

And then there is [Verstappen mode](#verstappen-mode), which cheats and says so, and [Fun mode](#fun-mode), where the drivers
ahead of you wait.

## Install

> [!IMPORTANT]
> Close the game and the launcher first.

1. [Download the zip](https://github.com/pancakeofwallst/formulagta/releases/latest) and open it. It holds a folder named `mods`.
2. Copy what is **inside** that folder into the mods folder of [your launcher](#launchers). Make the folder if it is missing.
   It should then look like this:

   ```text
   mods/
   ├── race_ai.dll
   └── race_ai/       settings, car data and courses
   ```

3. Start the game with native mods switched on, and press **F12**. If the settings window opens, you are done.

There is nothing else to install. If you use several launchers, copy the files into the mods folder of each.
Some launchers read more than one mods folder: keep the mod in only one of them.

**AmericasLauncher** can also do the first install for you: Mods, Browse Portwatch mods, Formula GTA.
If it says "This file already exists", you already have the mod. To update, copy the new files over the old ones by hand.

**To update,** copy the new files over the old ones by hand. Your settings and what the drivers have learned stay.

**To remove it,** delete `race_ai.dll` and the folder `race_ai`. The mod never touches your save.

### Launchers

The same files work in all of these, in limited testing so far. You can paste a path that starts with `%LOCALAPPDATA%` into the Explorer's address bar.

| Launcher | Its mods folder | Tested |
| --- | --- | --- |
| CNF 2.0 with [cnf-loader](https://github.com/scarlettdoppler/cnf-loader) | `%LOCALAPPDATA%\cnf-ee424ca0e9\bin\mods` | Confirmed in the full game with 1.1.1-rc.1 |
| VODKA | Mods > Folders > "Open folder" in the launcher | Raced, works as expected |
| Larp More Better (LMB) | `%LOCALAPPDATA%\larp\mods` | Raced, works as expected |
| LarpCity | `%LOCALAPPDATA%\larp\mods`, the same folder as LMB | Raced, works as expected |
| Darner | `%LOCALAPPDATA%\darner\mods` | Raced, works as expected |
| Tequila | `mods` beside `tequila.exe` | Raced, works as expected |
| VIctory Bogdy | `mods` beside `victory-amd.exe` | Raced, works as expected |
| Suspect, Classic engine | `%LOCALAPPDATA%\Suspect\mods` | Raced, works as expected |
| Coroq | `%LOCALAPPDATA%\Coroq\mods` | Raced, works as expected |
| FoxHound | `%LOCALAPPDATA%\victory\mods` | Installs and loads, not raced yet |
| SandBar | `%LOCALAPPDATA%\victory\mods`, the same folder as FoxHound | Installs and loads, not raced yet |

**Another launcher?** One that loads DLLs from a `mods` folder and runs game build 1.0.2.1 may work. If you try one,
[let me know](https://github.com/pancakeofwallst/formulagta/issues) how it went. On any other game build, the mod is made to do nothing.

## Settings

![The settings window of Formula GTA](docs/settings.png)

Press **F12** in the game. Choose and change with the arrow keys or the mouse; **R** resets, **F12** closes. Changes are saved
and count at once, even in the middle of a race.

| Setting | What it does |
| --- | --- |
| **Disable catch-up** | On: only driving decides the race. Off: the game's rubber banding is back. |
| **Better Drivers** | On: the mod drives your opponents. Off: the game does, as if the mod's drivers were not there. |
| **Verstappen mode** | See below. Needs catch-up to be disabled. |
| **Fun mode** | Drivers ahead of you ease off until you catch them. [See below](#fun-mode). Off unless you switch it on. |
| **Slipstream** | A try-out of the game's own slipstream, which it normally leaves off. Counts for you, your opponents and traffic alike, during races only. Off unless you switch it on. |
| **Difficulty** | How quick your opponents are. See the next table. |
| **Fine-tune** | Two sliders. *Pace* is the difficulty in small steps. *Aggression* is how closely they race you; it does not make them faster. |
| **Race camera** | *Cockpit* shows your races through your driver's eyes, with the game's own first-person view. Off unless you choose it. The row is missing when the mod does not recognise that part of your game. |
| **Race setup** | A wet road for your next race, without rain. It counts for one race and is off at every start of the game. |
| **Record for a problem report** | Off unless you switch it on. See [Something wrong?](#something-wrong) |

| Difficulty | A lap takes about |
| --- | --- |
| **Hard** | as long as the drivers need at their best, in honest cars |
| **Medium** (where you start) | 5% longer |
| **Easy** | 9% longer |
| **Very Easy** | 13% longer |

They get slower the way a person would: they brake earlier and take corners more slowly.

### Verstappen mode

The drivers do all they can, whatever the difficulty, and their cars pull harder and run faster on the straights: just enough to
come close to the best the car could do. In equal machinery, most people will either lose or have to cheat to win. Just
imagine Max is using the flexi-wing before it got banned. Good luck!

### Fun mode

For close races rather than fair ones. It keeps the game's rubber banding off and does something milder instead:

- **Drivers ahead of you ease off** until you catch them, one after the other. They brake earlier and corner more slowly, as on a
  lower difficulty, by up to about 10% of a lap, and by half as much once you are right behind them. How much that comes to
  differs from course to course.
- **Drivers far ahead ease off twice as much.** From 5 seconds up the road it rises, up to about 20% of a lap from 8 seconds on,
  so that the field closes up and you can come back from a crash. Once they are within reach they race as above. In races on the
  Intermediate Loop it really cost them about 13% of a lap far ahead and about 6% closer to you. Nobody gives away more than
  about 20% in all, difficulty included.
- **Drivers behind you** race at the difficulty you chose. They are never sped up to reach you.
- **Drivers you pass** get back up to speed over about 25 seconds, so that you have a moment to get away.

It cannot slow *you* down: if you are quicker than the difficulty, you still drive off, so choose one that is about as quick as
you or a little quicker. It works where the mod drives your opponents, which leaves out dirt races, motorcycles and courses it is
still learning; there it only keeps the rubber banding off. Verstappen mode comes first when both are on.

What the mod learns stays clean: races in Fun mode never count against a course it learned. The amounts are the ten settings
that begin with `fun` in `race_ai/track_guide.json`.

## Courses

These have a practised line:

| Gellhorn | Vice City street races |
| --- | --- |
| Basic Loop, both directions | Airport Run |
| Short Loop | Beach Blast |
| Intermediate Loop, both directions | Freeway Run |
| Long Loop, both directions* | Little Cuba Run |
| Full Loop | Mural Tour |
| | Port Cruise |
| | Rialto Run |
| | Shoreline |
| | The Tunnel |

\* The counter-clockwise race there is for superbikes, which the game's own riders ride.

**Any other road race:** the mod learns the course while you race.

**Dirt races and motorcycles:** the game's own drivers stay at the wheel, without catch-up and more careful around you.

## Known limits

- Now and then a driver overdoes it and spins. That is the price of driving near the limit; if it happens at the same place
  every time, please report it.
- How much slower Medium is than Hard differs from course to course. It is least where a
  race is mostly flat out, as on The Tunnel and Freeway Run.
- The first wet race on a course is the most careful one, because the drivers learn each car's grip in the wet afresh.
- A car that crashed far away from you and was put back on the track by the game sometimes crawls along until you come near.
- Fun mode has been raced on one course so far, the Intermediate Loop. With the field closer together, cars may touch more often.
- The extra speed in Verstappen mode was measured on the Gellhorn circuits. Elsewhere it is a careful estimate.

## Something wrong?

**If the game crashed,** start it again. Formula GTA logs every crash of the game, no matter what caused it, so a log from it
does not mean that it is to blame. It asks you to report a crash only when its own code was running at that moment. If you do,
it opens a filled-in form on GitHub in your browser and the folder with the crash file, the newest `formula-gta-crash` zip in
`race_ai/reports`: drag the file into the form, say what you were doing, and submit it.

If nothing asks, its code was not running when the game crashed, so the game itself or another mod is the likelier cause. The
logs of the last five of those stay in `race_ai/other_crashes`. They can help whoever made the program file that the line
`where:` names. Some crashes leave no log, for example when Windows or another program closes the game.

**For anything else,** [open an issue](https://github.com/pancakeofwallst/formulagta/issues/new/choose) and say which launcher,
which race and which car. A recording helps most:

1. Press **F12** and switch on **Record for a problem report**.
2. Race until it happens, then switch it off again.
3. Attach the zip that this puts into `race_ai/reports` in your mods folder.

If the game closes while it records, the zip is made at the next start. If F12 does not work, attach `race_ai/probe.log` instead; it
is written anew at each start, so copy it before you start the game again.

**Your data:** the mod never goes online and sends nothing. It only opens your browser when you choose to report a crash. It
records races only while that switch is on: where the cars were and what their drivers did, with your settings for the mod.
A crash file holds what crashed and where in which program file, what the processor was working with (its registers), your
version of Windows, the file names of other mods beside this one, your settings for the mod and its start-up log, but no copy
of the game's memory. Your name, accounts, save and folder names are in neither. What you submit on GitHub is public.

| Problem | Try this |
| --- | --- |
| It should stop asking after crashes | Choose "Don't ask again". To be asked again, delete `no_crash_question.flag` in the folder `race_ai`. |
| F12 does nothing | Check that `race_ai.dll` lies in the mods folder of the launcher you started, and that native mods are switched on. |
| Opponents drive as they always did | Check that Better Drivers is on. On a new course they first have to learn the way, and dirt and motorcycle races stay with the game. |
| Odd behaviour after an update | Close the game and delete `live_controls.json` and `car_grip.json` in the folder `race_ai`. Both are made again, with the settings back at their start. |

## Building it yourself

You need Windows, Visual Studio with C++, CMake 3.20 or newer and Python 3.

```powershell
cmake -S src -B build -A x64
cmake --build build --config Release --parallel
python tools/pack.py build/Release/race_ai.dll
```

The zip for players ends up in `dist`, and beside it the `.pdb` that belongs to it. To see which function a place such as
`race_ai.dll+0x1234` in a crash log is, put that version's `.pdb` beside its `race_ai.dll`, named `race_ai.pdb`, and run
`llvm-symbolizer --obj=race_ai.dll --relative-address 0x1234`.

What changed in each version is in the [changelog](CHANGELOG.md).

## Credits and licence

- **worldsmith by worldsmithh** ([WorldSmith](https://gitlab.com/WorldSmithVI/WorldSmithTrainerVI)), whose public work showed how to
  reach the game's own functions.

Formula GTA is free software under the [GNU General Public License](LICENSE), version 3 or later. The course and car files hold numbers
worked out from races and from the game's own road and car data. No game files are included.

A fan project, not connected to or endorsed by Rockstar Games, Take-Two Interactive, Formula 1 or Max Verstappen.
