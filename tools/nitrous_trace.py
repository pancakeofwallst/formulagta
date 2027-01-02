"""Says what a nitrous recording shows: whether the numbers are right, how long a tank lasts, how hard it pulls, who uses it.

    python tools/nitrous_trace.py <nitrous_trace_....csv> [more files]
    python tools/nitrous_trace.py --self-test

See docs/NITROUS.md for how to record. Everything printed is counted from the file; what it means for the mod is in there.
"""
import argparse
import bisect
import collections
import math
import pathlib
import random
import statistics
import struct
import sys
import tempfile

FULL = 0.95  # Throttle that counts as all of it.
GAP_SEC = 0.5  # A longer hole in the samples ends a run.
SPEED_BIN = 4.0
LIST_NAMES = {"1C": "controls", "5C": "second list", "9C": "third list", "0": "the part itself"}


def read(path):
    """Everything in the file. Lines the game did not get to finish are left out."""
    trace = collections.defaultdict(list)
    with open(path, encoding="ascii", errors="replace") as file:
        for line in file:
            if line.startswith("#") or not line.endswith("\n"):
                continue
            row = line[:-1].split(",")
            try:
                kind, t = row[0], float(row[1])
                if kind == "car":
                    trace["car"].append(dict(t=t, who=row[2], driver=row[3], id=row[4], model=row[5], x=float(row[6]), y=float(row[7]),
                                             vt=float(row[10]), v=float(row[11]), thr=float(row[12]), brk=float(row[13]),
                                             sane=row[14] == "1", level=float(row[15]), cap=float(row[16]), active=row[17] == "1",
                                             would=row[18]))
                elif kind == "controls":
                    trace["controls"].append((t, row[2], row[3], bytes.fromhex(row[5])))
                elif kind == "upgrade":
                    trace["upgrade"].append((t, row[2], int(row[3]), row[4], row[5]))
                elif kind == "task":
                    trace["task"].append((t, row[2], row[4], row[5].split(), bytes.fromhex(row[7])))
                elif kind == "call":
                    trace["call"].append((t, row[2], row[3], row[4], row[5]))
                elif kind == "settings":
                    trace["settings"].append((t, ",".join(row[2:])))
            except (IndexError, ValueError):
                continue
    return trace


def runs(rows, test):
    """Stretches of samples in a row for which `test` holds, each with the sample before it."""
    found, now, before = [], [], None
    for row in rows:
        whole = before is None or row["t"] - before["t"] <= GAP_SEC
        if now and (not whole or not test(row)):
            found.append(now)
            now = []
        if test(row):
            now.append(row)
        before = row
    return found + ([now] if now else [])


def slope(points):
    """The steady change per second through these (time, value) points, or None."""
    if len(points) < 3 or points[-1][0] - points[0][0] < 0.25:
        return None
    mean_t, mean_v = (statistics.fmean(column) for column in zip(*points))
    spread = sum((t - mean_t) ** 2 for t, _ in points)
    return sum((t - mean_t) * (v - mean_v) for t, v in points) / spread if spread else None


def pull(rows):
    """Full-throttle acceleration while firing and while not, at the same speeds: (difference, pairs of bins, firing samples)."""
    bins = collections.defaultdict(lambda: ([], []))
    for at in range(3, len(rows) - 3):
        part = rows[at - 3:at + 4]
        if part[-1]["t"] - part[0]["t"] > 1.2 or any(r["v"] < 0 or 0 <= r["thr"] < FULL or r["brk"] > 0 for r in part):
            continue
        if len({r["active"] for r in part}) != 1:
            continue
        change = slope([(r["vt"], r["v"]) for r in part])
        if change is not None:
            bins[int(part[3]["v"] // SPEED_BIN)][part[3]["active"]].append(change)
    both = [(statistics.fmean(on) - statistics.fmean(off), min(len(on), len(off)), len(on)) for off, on in bins.values() if on and off]
    weight = sum(w for _, w, _ in both)
    return (sum(d * w for d, w, _ in both) / weight, len(both), sum(n for _, _, n in both)) if weight else None


def triggers(rows, controls, most=8):
    """32-bit words in the car's control lists that are there when it fires and not otherwise, or the other way round."""
    times = [r["t"] for r in rows]
    seen = collections.defaultdict(lambda: [0, 0])
    totals = collections.defaultdict(lambda: [0, 0])
    first = collections.defaultdict(list)
    starts = [run[0]["t"] for run in runs(rows, lambda r: r["active"])]
    for t, _, name, data in controls:
        at = bisect.bisect_left(times, t - 0.001)
        if at == len(times) or abs(times[at] - t) > 0.05:
            continue
        active = rows[at]["active"]
        totals[name][active] += 1
        for word in {struct.unpack_from("<I", data, i)[0] for i in range(0, len(data) - 3, 4)} - {0}:
            seen[name, word][active] += 1
            first[name, word].append(t)
    found = []
    for (name, word), (off, on) in seen.items():
        if totals[name][0] < 5 or totals[name][1] < 3:
            continue
        share_on, share_off = on / totals[name][1], off / totals[name][0]
        if abs(share_on - share_off) >= 0.8:
            leads = [min((t - start for t in first[name, word] if -1.0 <= t - start <= 1.0), default=None) for start in starts]
            leads = [lead for lead in leads if lead is not None]
            found.append((abs(share_on - share_off), name, word, share_on, share_off, statistics.median(leads) if leads else None))
    return sorted(found, reverse=True)[:most]


def report(trace, say=print):
    cars = collections.defaultdict(list)
    for row in trace["car"]:
        cars[row["id"]].append(row)
    result = {}
    for _, text in trace["settings"]:
        say(f"Settings: {text}")
    sane = sum(r["sane"] for r in trace["car"])
    say(f"Numbers that can be a tank: {sane} of {len(trace['car'])} samples")
    result["sane"] = sane / len(trace["car"]) if trace["car"] else 0.0
    kinds = {}
    for _, car, _, item, kind in trace["upgrade"]:
        kinds[car] = (kind, item)
    players = [r for r in trace["car"] if r["who"] == "p" and r["sane"]]
    player = players[-1]["id"] if players else None
    for car, rows in sorted(cars.items(), key=lambda pair: pair[0] != player):
        good = [r for r in rows if r["sane"]]
        fired = runs(good, lambda r: r["active"])
        most = max((r["cap"] for r in good), default=-1.0)
        if car == player or most > 0 or fired:
            kind, item = kinds.get(car, ("not read", "-"))
            say(f"{'Player' if car == player else 'Opponent'} {car}: upgrade {kind} ({item}), capacity {most:g}, fired {len(fired)} times, "
                f"driven by {'/'.join(sorted({r['driver'] for r in rows})) if car != player else 'the player'}")
    others = {car: rows for car, rows in cars.items() if car != player}
    result["others"] = len(others)
    result["others_fitted"] = sum(any(r["cap"] > 0 for r in rows) for rows in others.values())
    result["others_fired"] = sum(any(r["active"] for r in rows) for rows in others.values())
    say(f"Opponents: {len(others)}, with a tank {result['others_fitted']}, that fired {result['others_fired']}")
    if players:
        rows = [r for r in players if r["id"] == player]
        drains, lasted = [], []
        for run in runs(rows, lambda r: r["active"]):
            lasted.append(run[-1]["t"] - run[0]["t"])
            change = slope([(r["t"], r["level"] / r["cap"]) for r in run if r["cap"] > 0])
            if change is not None:
                drains.append(change)
        refills = {True: [], False: []}
        for run in runs(rows, lambda r: not r["active"] and 0 < r["level"] < r["cap"]):
            for before, after in zip(run, run[1:]):
                if min(before["thr"], after["thr"]) >= 0 and (before["thr"] >= 0.05) == (after["thr"] >= 0.05):
                    refills[before["thr"] >= 0.05].append(((after["level"] - before["level"]) / before["cap"], after["t"] - before["t"]))
        if lasted:
            say(f"The player fired {len(lasted)} times, for {min(lasted):.1f} to {max(lasted):.1f} s")
        if drains and statistics.median(drains) < -0.001:
            result["burn_sec"] = -1.0 / statistics.median(drains)
            say(f"A full tank lasts {result['burn_sec']:.1f} s")
        elif drains:
            say("The level does not fall while firing: wrong field, or something keeps the tank full")
        for on, name in ((True, "on the throttle"), (False, "off the throttle")):
            seconds = sum(s for _, s in refills[on])
            if seconds > 1.0:
                rate = sum(change for change, _ in refills[on]) / seconds
                result["refill_on" if on else "refill_off"] = rate
                say(f"Refills {name}: {'not at all' if rate < 1e-4 else f'{1 / rate:.0f} s from empty to full'} (waits included)")
        force = pull(rows)
        if force:
            result["pull"] = force[0]
            say(f"Firing pulls {force[0]:+.2f} m/s2 harder at full throttle, from {force[2]} samples in {force[1]} ranges of speed")
        else:
            say("No pull worked out: the player has to go flat out at the same speeds with and without firing")
        found = triggers(rows, [c for c in trace["controls"] if c[1] == player])
        result["triggers"] = [(name, word) for _, name, word, *_ in found]
        for _, name, word, on, off, lead in found:
            when = "" if lead is None else f", first {abs(lead):.1f} s {'before' if lead < 0 else 'after'} it began"
            say(f"Goes with firing: {word:08X} in {LIST_NAMES.get(name, name)}: there in {on:.0%} of firing samples and {off:.0%} of others{when}")
        if not found and lasted:
            say("Nothing in the car's control lists goes with firing")
    classes = collections.defaultdict(lambda: [0, collections.Counter(), collections.Counter()])
    drivers = {car: rows[-1]["driver"] for car, rows in cars.items()}
    for _, car, name, places, tail in trace["task"]:
        entry = classes[drivers.get(car, "?") if car != player else "player", name]
        entry[0] += 1
        entry[1].update(places)
        if len(tail) >= 12:
            entry[2][tail[8]] += 1
    result["drive_task"] = sorted({who for (who, _), (_, places, _) in classes.items() if places})
    for (who, name), (count, places, flags) in sorted(classes.items()):
        say(f"Task class {name} ({who}): {count} times, 1DF at {dict(places) or 'no place'}, byte 5D8 {dict(flags.most_common(3))}")
    for (script, name, args, answer), count in collections.Counter(c[1:] for c in trace["call"]).most_common(20):
        say(f"Script {script} called {name}({args}), answer {answer}, {count} times")
    result["calls"] = len(trace["call"])
    would = collections.Counter(r["would"] for r in trace["car"] if r["would"])
    if would:
        whole = sum(would.values())
        say("Our drivers would: " + ", ".join(f"{name} {count / whole:.0%}" for name, count in would.most_common()))
    return result


def invent(path, seed, kers=False, works=True):
    """A made-up race: 6 s of firing empties a tank that pulls 3 m/s2, and control 8BFC556C is set while it does."""
    rng = random.Random(seed)
    v, level, active, idle = 30.0, 100.0, False, 9.0
    with open(path, "w", encoding="ascii", newline="\n") as file:
        file.write("#car,...\nsettings,0.000,drivers=1 skill=1.00\n")
        for tick in range(3000):
            t = tick * 0.1
            lap = t % 25.0
            throttle = 1.0 if lap < 18.0 else 0.0
            active = lap < 15.0 and throttle == 1.0 and level > 0.5 and (active or (level > 95.0 and lap > 3.0 and rng.random() < 0.1))
            idle = 0.0 if active else idle + 0.1
            level = max(0.0, level - 100.0 / 60.0) if active else level
            if idle > 1.0 and (throttle == 0.0 or not kers):
                level = min(100.0, level + (100.0 / 120.0 if kers else 100.0 / 300.0))
            force = (7.0 - 0.0015 * v * v - 0.05 * v + (3.0 if active else 0.0)) if throttle else -4.0
            v = max(10.0, v + 0.1 * force)
            shown = level if works else 77.7
            file.write(f"car,{t:.3f},p,game,A0,00000001,{t},0,1,0,{t:.3f},{v + rng.gauss(0, 0.03):.3f},{throttle:.3f},-1.000,1,{shown:.5g},100,"
                       f"{int(active)},,00\n")
            entries = struct.pack("<II", 0x74D5E091, rng.getrandbits(32)) + (struct.pack("<II", 0x8BFC556C, 1) if active else bytes(8))
            file.write(f"controls,{t:.3f},A0,1C,3,{entries.hex().upper()}\n")
            file.write(f"car,{t:.3f},o,mod,B0,00000001,{t},9,1,0,{t:.3f},{v:.3f},1.000,0.000,1,0,0,0,room,00\n")
            if tick % 10 == 0:
                item = "1B6F6504,kers" if kers else "587B20F4,nitrous"
                file.write(f"upgrade,{t:.3f},A0,5,{item}\nupgrade,{t:.3f},B0,0,00000000,none\n")
                file.write(f"task,{t:.3f},B0,0,066BE710,40 ,00,{bytes(40).hex()}\n")
        file.write("call,9.000,0000C0DE,_SET_NITROUS_LEVEL,AA BB 3F800000,00\ncar,300.0,p,ga")


def self_test():
    wrong = []

    def check(what, name):
        if not what:
            wrong.append(name)

    with tempfile.TemporaryDirectory() as folder:
        path = pathlib.Path(folder) / "invented.csv"
        for seed in range(4):
            invent(path, seed)
            lines = []
            result = report(read(path), lines.append)
            check(abs(result.get("burn_sec", 0) - 6.0) < 0.3, f"burn {seed} {result.get('burn_sec')}")
            check(abs(result.get("pull", 0) - 3.0) < 0.5, f"pull {seed} {result.get('pull')}")
            check(29 < 1 / result.get("refill_on", 1) < 40, f"refill {seed} {result.get('refill_on')}")
            check(("1C", 0x8BFC556C) in result["triggers"], f"trigger {seed}")
            check(("1C", 0x74D5E091) not in result["triggers"], f"no trigger {seed}")
            check(result["others"] == 1 and result["others_fitted"] == 0 and result["others_fired"] == 0, f"others {seed}")
            check(result["drive_task"] == ["mod"] and result["calls"] == 1, f"task {seed}")
        invent(path, 9, kers=True)
        result = report(read(path), lambda _: None)
        check(result["refill_on"] < 1e-4 < result["refill_off"], "kers refills off the throttle only")
        invent(path, 9, works=False)
        result = report(read(path), lambda _: None)
        check("burn_sec" not in result, "a level that stands still is not a tank")
        path.write_text("# nothing\n")
        check(report(read(path), lambda _: None)["sane"] == 0.0, "an empty file")
    print("FAILED: " + "; ".join(wrong) if wrong else "All checks passed on invented races. They say nothing about the game.")
    return bool(wrong)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("files", nargs="*")
    parser.add_argument("--self-test", action="store_true")
    options = parser.parse_args()
    if options.self_test:
        return self_test()
    if not options.files:
        parser.error("which recording?")
    for name in options.files:
        print(f"== {name}")
        report(read(name))
    return 0


if __name__ == "__main__":
    sys.exit(main())
