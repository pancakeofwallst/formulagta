# Changelog

## Unreleased

- Medium, Easy and Very Easy are slower, so that the difference to Hard shows: a lap takes about 5, 9 and 13% longer, where
  it was 2, 5 and 10%. They brake earlier and corner more slowly, as before. Hard and Verstappen mode are unchanged. A pace
  of your own below full is slower too, and so are the game's own drivers in dirt and motorcycle races.
- Slipstream, off unless you switch it on: a try-out of the game's own slipstream, which it normally leaves off. It counts
  for you, your opponents and traffic alike, and only during a race. How much it pulls is still being measured.
- Race camera, off unless you choose Cockpit: you see your races in the game's own first-person view.
- Race setup: a wet road for your next race, without rain. Starting that race over keeps it.
- For testing, `driveBikes` in `race_ai/track_guide.json` lets Fun mode and a look-out for fallen bikes reach the game's
  motorcycle riders. It is off, and the mod no longer drives a motorcycle as if it were a car when it is on.

## 1.1.1-rc.1

A menu responsiveness update for 1.1.0, for game build 1.0.2.1. It was tested with
[cnf-loader](https://github.com/scarlettdoppler/cnf-loader), Scarlett Doppler's mod loader for CNF 2.0, and is confirmed
working in the full game under that loader.

- F12 now opens and closes the settings window reliably in CNF 2.0. While the window was hidden, F12 was still reaching the
  launcher and game, which could react to the key and make the menu feel unresponsive before input recovered. The mod now
  claims F12 from startup, keeps repeats and release paired with that press, and retries the foreground handoff briefly
  when CNF is still returning focus from its own overlay. Arrow-key navigation, mouse changes and saves remain responsive.

## 1.1.0-rc.2

A hotfix for 1.1.0-rc.1, for game build 1.0.2.1.

- Crash reports are offered only when the unwinder finds Formula GTA or one of its hook gateways on the crashing stack.
  Crashes in the game, a graphics driver or another mod no longer produce a formula-gta-crash zip or a filled-in GitHub
  form. The log is still written during the crashed process, then discarded at the next start. A crash that corrupted the
  game earlier and surfaced later without the mod on the stack cannot be identified this way.

## 1.1.0-rc.1

A release candidate for 1.1.0, for game build 1.0.2.1. New are Fun mode, crash reports and room for other mods. The rest
fixes what could crash or freeze the game.

- Fun mode, off unless you switch it on: drivers ahead of you ease off until you catch them, those far ahead twice as
  much, so that you can come back from a crash. Those behind keep the pace of the difficulty. Nobody gets extra speed or
  grip. Races driven with it are left out when the mod judges whether its drivers are quick enough on a course it
  learned, and eased corners are left out of what it learns about a car's grip.
- When the game crashes, the mod writes down what happened and where. At the next start it packs that into one zip and asks
  whether you want to report it, which opens a filled-in form on GitHub in your browser. The mod itself still sends nothing.
- When something goes wrong inside a function the mod has hooked, the game's own error handling gets to deal with it again.
  Before, the game could close although it would have coped.
- Formula GTA leaves the two places in the game alone that VISE hooks as well, and shares others with mods that were there
  first. So both should run, whichever loads first. Before, VISE could not run its scripts properly when Formula GTA was
  first, and Formula GTA did nothing at all when VISE was (#3).
- The mod now really checks that the game is build 1.0.2.1 and stays off on any other. Before, part of that check never ran.
- Tequila and Suspect change one of the game instructions the mod recognizes before mods load. The mod now accepts that
  launcher-written form, keeps its behaviour while hooked, and puts it back on removal. Before, the mod did not recognize
  the game in these two launchers.
- When the mod does not recognize the game, the F12 window says so. Before, it looked as if the mod was working.
- Closing the game no longer hangs for several seconds because of the mod, and the game no longer crashes when a launcher or
  mod manager unloads the mod while it runs.
- An error inside one of the mod's own threads no longer takes the game down with it.
- Fixed a rare freeze at start-up that could happen when another mod was hooking the game at the same moment. It is now far
  less likely.
- Fixed a mistake in how the mod hooks into the game that could have kept it from working in some builds, and a possible
  crash when Windows refuses to restore memory protection.
- Fixed: a car could get the gear limits of an earlier car, so that it did not use all its gears or was allowed gears it does
  not have.

## 1.0.0-rc.1

The first public version, a release candidate for 1.0.

- Opponents in road races drive for themselves, with practised lines on 17 courses. They learn other road courses while you
  race there.
- The game's catch-up can be switched off.
- Four difficulty levels, sliders for pace and aggression, and Verstappen mode.
- Settings window on F12, with a switch that records a race for a problem report. The mod itself sends nothing.
- For game build 1.0.2.1 on VODKA and LMB.
