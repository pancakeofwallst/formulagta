Formula GTA {version}
for Grand Theft Auto VI, game build 1.0.2.1

Your opponents in road races drive for themselves: a practised racing line, real
braking points, room for the car beside them, and no speeding up when they fall
behind. Nothing about their cars is changed, except in Verstappen mode, which
says so.


INSTALL
1. Close the game and the launcher.
2. Open the mods folder of your launcher:
     VODKA   Mods > Folders > "Open folder" in the launcher
     LMB     %LOCALAPPDATA%\larp\mods  (paste it into the Explorer's address bar)
     Others  see "Launchers" at https://github.com/pancakeofwallst/formulagta
3. Copy what is inside the folder "mods" of this zip into it: race_ai.dll and
   the folder race_ai, side by side.
4. Start the game from the launcher, with native mods switched on.
Using several launchers? Copy it into the mods folder of each.
To update, copy the new files over the old ones. Your settings are kept.
To remove the mod, delete the two again. Your save is never touched.


SETTINGS
Press F12 in the game. Arrow keys choose and change, R resets, F12 closes.
  Disable catch-up      On is fair: only driving decides the race. Off: the game
                        speeds up cars behind you and slows those ahead.
  Better Drivers        On: the mod drives your opponents. Off: the game does, and
                        the settings below are grey.
  Verstappen mode       Cheats, and says so. The drivers do all they can, whatever
                        the difficulty, and their cars pull harder and run faster
                        on the straights, by just enough to come close to the best
                        the car could do. Needs catch-up disabled.
  Fun mode              For close races: drivers ahead of you ease off until you
                        catch them, by up to about 10% of a lap, and by up to 20%
                        while they are far ahead, so that you can come back from a
                        crash. Those behind keep the pace of the difficulty. Nobody
                        gets extra speed or grip.
                        Only where the mod drives your opponents.
  Slipstream            A try-out of the game's own slipstream, which it normally
                        leaves off. For you, your opponents and traffic alike,
                        during races only. Off unless you switch it on.
  Difficulty            Very Easy, Easy, Medium (the start) or Hard. Hard is as fast
                        as the drivers get in honest cars. A lap takes about 5%
                        longer on Medium, 9% on Easy, 13% on Very Easy.
  Fine-tune             Folds out two sliders. Pace is the difficulty in small
                        steps. Aggression is how closely they race you; it does not
                        change their speed.
  Race camera           Cockpit shows your races in the game's own first-person
                        view. If the row is missing, the mod did not recognise
                        that part of your game.
  Race setup            A wet road for your next race. It counts for one race and
                        is off at every start of the game.
Changes count at once, also in the middle of a race.


WHERE IT WORKS
Launchers: confirmed working in the full game with CNF 2.0 using cnf-loader,
Scarlett Doppler's mod loader for CNF 2.0:
https://github.com/scarlettdoppler/cnf-loader
Formula GTA 1.1.1-rc.1 fixes F12 menu responsiveness with that loader: the menu
opens and closes reliably after settings are viewed or changed.
Practised lines: 17 road courses, among them the Gellhorn circuits and the
street races of Vice City.
Any other road race: the mod learns the course while you race there, and its
drivers take over once they know the way.
Dirt races and motorcycles: the game's own drivers ride, without catch-up and
more careful around you.


IF SOMETHING IS WRONG
- F12 does nothing: check that race_ai.dll is in the mods folder of the launcher
  you started, and in VODKA under Mods that it is switched on.
- The game crashed: start it again. The mod logs every crash of the game, no
  matter what caused it, so a log from it does not mean that it is to blame. Only
  when its own code was running at that moment does it ask whether you want to
  report it. If you do, it opens a filled-in form on GitHub in your browser and
  the folder with the crash file, race_ai/reports. Drag the newest
  formula-gta-crash zip into the form and submit it. After "Don't ask again",
  delete race_ai/no_crash_question.flag to be asked again.
- If nothing asks, the mod's code was not running when the game crashed, so the
  game itself or another mod is the likelier cause. The logs of the last five of
  those are in race_ai/other_crashes. The line "where:" says in which program
  file it happened.
- To report a problem in a race: press F12, switch on "Record for a problem
  report", race until it happens, and switch it off again. That puts one zip into
  the folder race_ai/reports. Attach it to your report at
  https://github.com/pancakeofwallst/formulagta/issues and say which race it was,
  which car you drove and what went wrong. If the game closes while it records,
  the zip is made at the next start.
- If F12 does not work, attach race_ai/probe.log instead.
- Odd behaviour after an update: delete race_ai/live_controls.json and
  race_ai/car_grip.json. Both are made again.
Known limits are listed on the project's page.


WHAT IT KEEPS
The mod never goes online and sends nothing. It only opens your browser when you
choose to report a crash. In its folder race_ai it keeps your settings, the grip
and pace it measured for cars, courses it learned, and probe.log, a short log of
the last start. Races are recorded only while you have switched on "Record for a
problem report": where the cars were and what their drivers did. After a crash it
keeps what crashed and where in which program file, the processor's registers,
your version of Windows and the file names of other mods. Nothing of it holds your
name, accounts, save or folder names.


Credits: worldsmith by worldsmithh, whose public work showed how to reach the
game's own functions.
Free software under the GNU GPL, version 3 or later: see LICENSE.txt.
