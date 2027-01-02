"""Says what the game's slipstream does, from races in which the mod switched it on and off at random.

    python tools/slipstream_test.py <slipstream_test_....csv> [more files, one per race]
    python tools/slipstream_test.py --self-test

It compares full-throttle acceleration on straights, 5 to 20 m behind another car, between the blocks with the effect on and
those with it off, and takes away the same difference for cars with a clear road. Chance is judged by what the races would
have shown had each pair of blocks been on and off the other way round: that needs no belief about how the noise behaves.
"""
import argparse
import bisect
import collections
import concurrent.futures
import csv
import math
import pathlib
import random
import statistics
import sys
import tempfile

SETTLE_SEC = 3.0  # The effect may take a moment to build up or fade after a switch.
HALF_WINDOW_SEC = 0.40  # Acceleration is the slope of the speed over twice this.
WAKE_M = (5.0, 20.0)  # From middle to middle.
CLEAR_M = 50.0
ASIDE_M = 2.5
SPEED_BIN = 4.0
PLACE_BIN = 40.0
SHUFFLES = 4000
TYPICAL_DRAG = 0.00055  # fInitialDragCoeff of the cars measured so far.

Sample = collections.namedtuple("Sample", "unit block on who model car v a gap follow place wake")


def read(path):
    rows, last, poll = [], None, 0
    with open(path, newline="", encoding="ascii", errors="replace") as file:
        for row in csv.DictReader(line for line in file if not line.startswith("#")):
            try:
                car = dict(t=float(row["t"]), block=int(row["block"]), on=int(row["on"]), byte=int(row["byte"]), who=row["who"],
                           id=row["vehicle"], model=row["model"], x=float(row["x"]), y=float(row["y"]), hx=float(row["hx"]),
                           hy=float(row["hy"]), v=float(row["speed"]), vt=float(row["speed_t"]), thr=float(row["throttle"]),
                           brk=float(row["brake"]), corner=int(row["corner"]), level=int(row["level"]),
                           wake=float(row["wake"]) if row["wake"] else None)
            except (TypeError, ValueError):
                continue  # The line the game was writing when it ended.
            if last is None or car["t"] - last > 0.05 or car["t"] < last:
                poll, last = poll + 1, car["t"]
            car["poll"] = poll
            rows.append(car)
    return rows


def unsuitable(path):
    """Settings that spoil the comparison, from the lines that begin each block."""
    with open(path, encoding="ascii", errors="replace") as file:
        words = {word for line in file if line.startswith("# block") for word in line.split()}
    return sorted(words & {"drivers=0", "verstappen=1", "fun=1", "catchup_off=0"})


def find_gaps(rows):
    """The nearest car ahead in the same lane, for everyone at every moment, and for how long it has been 5 to 20 m ahead."""
    polls = collections.defaultdict(list)
    for car in rows:
        polls[car["poll"]].append(car)
    since = {}
    for number in sorted(polls):
        cars = polls[number]
        for own in cars:
            gap = math.inf
            for other in cars:
                if other is own or own["hx"] * other["hx"] + own["hy"] * other["hy"] < 0.9:
                    continue
                dx, dy = other["x"] - own["x"], other["y"] - own["y"]
                ahead = dx * own["hx"] + dy * own["hy"]
                if 0.0 < ahead < gap and abs(dx * own["hy"] - dy * own["hx"]) <= ASIDE_M:
                    gap = ahead
            own["gap"] = gap
            if WAKE_M[0] <= gap < WAKE_M[1]:
                own["follow"] = own["t"] - since.setdefault(own["id"], own["t"])
            else:
                since.pop(own["id"], None)
                own["follow"] = 0.0


def samples(path):
    rows = read(path)
    find_gaps(rows)
    first = {}
    for car in rows:
        first.setdefault(car["block"], car["t"])
    tracks = collections.defaultdict(list)
    for car in rows:
        track = tracks[car["id"], car["who"]]
        if not track or car["vt"] > track[-1]["vt"]:
            track.append(car)
    out = []
    for (vehicle, who), track in tracks.items():
        times = [car["vt"] for car in track]
        for own in track:
            if (own["byte"] != own["on"] or own["corner"] or own["t"] < first[own["block"]] + SETTLE_SEC or own["v"] < 25.0 or
                    own["level"] not in (0, 1) or own["thr"] < 0.95 or own["brk"] > 0.01):
                continue
            near = track[bisect.bisect_left(times, own["vt"] - HALF_WINDOW_SEC):
                         bisect.bisect_right(times, own["vt"] + HALF_WINDOW_SEC)]
            if (len(near) < 4 or near[-1]["vt"] - near[0]["vt"] < 0.5 or near[0]["block"] != near[-1]["block"] or
                    any(car["corner"] or car["brk"] > 0.01 or car["thr"] < 0.95 or
                        abs(car["hx"] * own["hy"] - car["hy"] * own["hx"]) > 0.035 for car in near)):
                continue
            middle = sum(car["vt"] for car in near) / len(near)
            slope = (sum((car["vt"] - middle) * car["v"] for car in near) / sum((car["vt"] - middle) ** 2 for car in near))
            if abs(slope) > 10.0:
                continue
            # Partly behind a car and partly not would water the effect down.
            zones = {0 if WAKE_M[0] <= car["gap"] < WAKE_M[1] else 1 if car["gap"] > CLEAR_M else 2 for car in near}
            gap = own["gap"] if len(zones) == 1 else -1.0
            place = (round(own["x"] / PLACE_BIN), round(own["y"] / PLACE_BIN), round(own["hx"]), round(own["hy"]))
            out.append(Sample((str(path), own["block"] // 2), (str(path), own["block"]), own["on"], who, own["model"], (str(path), vehicle),
                              own["v"],
                              slope, gap, own["follow"], place, own["wake"]))
    return out, wake_summary(rows)


def wake_summary(rows):
    """What the game's own number for the slipstream was: highest and how often above 0, where."""
    seen = collections.defaultdict(lambda: [0, 0, 0.0, 0.0])
    for car in rows:
        if car["wake"] is None or not math.isfinite(car["wake"]):
            continue
        where = "off" if not car["on"] else "on, 5-20 m behind" if WAKE_M[0] <= car["gap"] < WAKE_M[1] else (
            "on, clear road" if car["gap"] > CLEAR_M else "on, other")
        entry = seen[where]
        entry[0] += 1
        entry[1] += car["wake"] > 0.0
        entry[2] = min(entry[2], car["wake"])
        entry[3] = max(entry[3], car["wake"])
    return {where: tuple(entry) for where, entry in seen.items()}


def residuals(data):
    """What is left of the acceleration once the car, its speed and the place on the course are known, learnt from cars with a
    clear road, on or off alike."""
    clear = [one for one in data if one.gap > CLEAR_M]
    middle = lambda one: SPEED_BIN * round(one.v / SPEED_BIN)
    # Each car of each race by itself as well: who is behind somebody is no random choice among quick and slow ones.
    keys = (lambda one: (one.who, one.model, middle(one)), lambda one: one.place, lambda one: one.car)
    weights = (0.0, 5.0, 20.0)
    tables, slopes = ({}, {}, {}), {}

    def expected(one, without=None):
        return slopes.get((one.who, one.model), 0.0) * (one.v - middle(one)) + sum(
            table.get(key(one), 0.0) for table, key in zip(tables, keys) if table is not without)

    for _ in range(8):
        for table, key, weight in zip(tables, keys, weights):
            sums = collections.defaultdict(lambda: [0.0, weight])
            for one in clear:
                entry = sums[key(one)]
                entry[0] += one.a - expected(one, table)
                entry[1] += 1.0
            table.clear()
            table.update({name: total / number for name, (total, number) in sums.items()})
        sums = collections.defaultdict(lambda: [0.0, 1e-9])
        for one in clear:
            off, line = one.v - middle(one), (one.who, one.model)
            entry = sums[line]
            entry[0] += off * (one.a - expected(one) + slopes.get(line, 0.0) * off)
            entry[1] += off * off
        slopes.update({name: total / number for name, (total, number) in sums.items()})
    return [(one, one.a - expected(one)) for one in data if keys[0](one) in tables[0]]


class Comparison:
    """On minus off behind a car, less on minus off on a clear road."""

    def __init__(self, rest, behind, seed=1):
        blocks = {}
        for one, left in rest:
            kind = 0 if behind(one) else 1 if one.gap > CLEAR_M else None
            if kind is None:
                continue
            entry = blocks.setdefault(one.block, [one.unit, one.on, [0.0, 0.0], [0, 0]])
            entry[2][kind] += left
            entry[3][kind] += 1
        self.blocks = list(blocks.values())
        units = sorted({entry[0] for entry in self.blocks})
        self.pairs = len(units)
        number = {unit: index for index, unit in enumerate(units)}
        self.unit = [number[entry[0]] for entry in self.blocks]
        self.behind = sum(entry[3][0] for entry in self.blocks)
        if self.pairs <= 12:
            self.flips = [[mask >> index & 1 for index in range(self.pairs)] for mask in range(1 << self.pairs)]
        else:
            rng = random.Random(seed)
            self.flips = [[0] * self.pairs] + [[rng.getrandbits(1) for _ in units] for _ in range(SHUFFLES)]
        # For every way round: the difference, and how much of it one m/s2 for the blocks that were really on makes.
        self.ways = [way for way in map(self.difference, self.flips) if way is not None]
        self.ok = self.difference([0] * self.pairs) is not None and len(self.ways) >= 32
        self.value = self.ways[0][0] if self.ok else None

    def difference(self, flip):
        total, count, real = [[0.0, 0.0], [0.0, 0.0]], [[0, 0], [0, 0]], [0.0, 0.0]
        for (_, on, sums, numbers), unit in zip(self.blocks, self.unit):
            side = on ^ flip[unit]
            real[side] += numbers[0] * on
            for kind in (0, 1):
                total[side][kind] += sums[kind]
                count[side][kind] += numbers[kind]
        if min(map(min, count)) == 0:
            return None
        mean = [[total[side][kind] / count[side][kind] for kind in (0, 1)] for side in (0, 1)]
        return mean[1][0] - mean[0][0] - mean[1][1] + mean[0][1], real[1] / count[1][0] - real[0] / count[0][0]

    def chance(self, effect=0.0):
        """How often chance alone gives at least this much, if the true effect is `effect`."""
        least = abs(self.value - effect) - 1e-12
        return sum(abs(value - effect * share) >= least for value, share in self.ways) / len(self.ways)

    def spread(self):
        return statistics.pstdev([value - self.value * share for value, share in self.ways])

    def interval(self):
        ends, step = [], max(self.spread(), 1e-6)
        for sign in (-1, 1):
            inside, outside = 0.0, step
            while self.chance(self.value + sign * outside) > 0.05 and outside < 100 * step:
                inside, outside = outside, outside * 1.5
            for _ in range(18):
                middle = 0.5 * (inside + outside)
                if self.chance(self.value + sign * middle) > 0.05:
                    inside = middle
                else:
                    outside = middle
            ends.append(self.value + sign * outside)
        return ends


def analyse(paths, tell=print, target=0.10):
    with concurrent.futures.ProcessPoolExecutor() as pool:
        parts = list(pool.map(samples, paths))
    data = [one for part, _ in parts for one in part]
    for path in paths:
        if wrong := unsuitable(path):
            tell(f"WARNING: {path} was raced with {', '.join(wrong)}; see docs/SLIPSTREAM.md for the settings")
    found = {}
    for who, name in (("o", "Opponents"), ("p", "Player")):
        own = [one for one in data if one.who == who]
        rest = residuals(own) if own else []
        behind = lambda one: WAKE_M[0] <= one.gap < WAKE_M[1]
        whole = Comparison(rest, behind)
        tell(f"\n{name}: {len(own)} full-throttle samples, {whole.behind} of them 5-20 m behind a car, {whole.pairs} pairs of blocks")
        if not whole.ok:
            tell("  too little to compare: race more")
            continue
        low, high = whole.interval()
        found[who] = (whole.value, low, high, whole.chance(), whole.spread())
        speed = statistics.fmean(one.v ** 2 for one, _ in rest if behind(one))
        tell(f"  the effect adds {whole.value:+.3f} m/s2 (95% from {low:+.3f} to {high:+.3f}), by chance in {100 * whole.chance():.1f}% of cases")
        tell(f"  that is {100 * whole.value / (TYPICAL_DRAG * speed):+.0f}% of the drag at {speed ** 0.5:.0f} m/s, if drag is {TYPICAL_DRAG} v^2")
        tell(f"  to find {target:.2f} m/s2 in 8 of 10 tries: about {max(1, math.ceil(len(paths) * (2.8 * whole.spread() / target) ** 2))} races like these in all")
        for label, pick in (
                *((f"{a}-{b} m behind", lambda one, a=a, b=b: a <= one.gap < b) for a, b in ((5, 10), (10, 15), (15, 20), (20, 30), (30, 50))),
                *((f"{a}-{b} s in the wake", lambda one, a=a, b=b: behind(one) and a <= one.follow < b) for a, b in ((0, 1), (1, 3), (3, 10), (10, 60))),
                *((f"{a}-{b} m/s", lambda one, a=a, b=b: behind(one) and a <= one.v < b) for a, b in ((25, 40), (40, 50), (50, 90)))):
            part = Comparison(rest, pick)
            tell(f"    {label:20s} " + (f"{part.value:+.3f} +/- {1.96 * part.spread():.3f}  ({part.behind} samples)" if part.ok else "too little"))
    tell("\nThe game's own number for it (part 1, +0x480), which should rise only behind a car and while on:")
    wakes = collections.defaultdict(list)
    for _, summary in parts:
        for where, entry in summary.items():
            wakes[where].append(entry)
    for where, entries in sorted(wakes.items()):
        count, above = sum(one[0] for one in entries), sum(one[1] for one in entries)
        tell(f"    {where:20s} above 0 in {100 * above / count:5.1f}% of {count}, from {min(one[2] for one in entries):.4g} to {max(one[3] for one in entries):.4g}")
    if not wakes:
        tell("    not recorded")
    return found


def invent(path, seed, tow, seconds=300.0, cars=15, bias=0.10, noise=0.45):
    """A made-up race. `bias` is pull behind a car whatever the switch says, as from drivers who close in because they came out
    of a corner faster: comparing with a clear road finds that, comparing on with off must not."""
    rng = random.Random(seed)
    straight, radius = 700.0, 90.0
    bend = math.pi * radius
    lap = 2 * (straight + bend)
    places = [rng.gauss(0.0, 0.3) for _ in range(int(lap / 40) + 1)]
    field = [dict(s=-16.0 * index, v=40.0, lane=rng.uniform(-3, 3), goal=rng.uniform(-3, 3), left=0.0, pull=rng.uniform(7.0, 8.0),
                  top=rng.uniform(78.0, 86.0), corner=rng.uniform(32.0, 37.0)) for index in range(cars + 1)]
    blocks, at = [], 1000.0
    while at < 1000.0 + seconds:
        first = rng.getrandbits(1)
        for on in (first, 1 - first):
            length = rng.uniform(20.0, 30.0)
            blocks.append((len(blocks), on, at, at + length))
            at += length

    def point(s, lane):
        s %= lap
        half, s = divmod(s, straight + bend)
        if s < straight:
            x, y, angle = s - straight / 2, -radius, 0.0
        else:
            angle = (s - straight) / radius
            x, y = straight / 2 + radius * math.sin(angle), -radius * math.cos(angle)
        x, y = x - lane * math.sin(angle), y + lane * math.cos(angle)
        sign = -1.0 if half else 1.0
        return sign * x, sign * y, sign * math.cos(angle), sign * math.sin(angle), s >= straight

    step = 0.1
    with open(path, "w", newline="", encoding="ascii") as file:
        file.write("# invented\nt,block,on,byte,who,vehicle,model,x,y,hx,hy,speed,speed_t,throttle,brake,corner,level,wake,other,timer,flags\n")
        now = 1000.0
        for tick in range(int(seconds / step)):
            number, on, _, _ = next(block for block in blocks if block[2] <= now < block[3])
            before = [dict(car) for car in field]  # Everybody moves at once.
            for index, car in enumerate(field):
                gap = math.inf
                for number_ahead, other in enumerate(before):
                    ahead = (other["s"] - before[index]["s"]) % lap
                    if number_ahead != index and ahead < gap and abs(other["lane"] - before[index]["lane"]) < ASIDE_M:
                        gap, front = ahead, other
                place = car["s"] % (straight + bend)
                to_bend = straight - place
                v, throttle, brake = car["v"], 1.0, 0.0
                car["left"] += -car["left"] * step / 1.5 + noise * math.sqrt(2 * step / 1.5) * rng.gauss(0.0, 1.0)
                if to_bend <= 0.0:
                    pull, throttle = max(-3.0, min(3.0, 2.0 * (car["corner"] - v))), 0.5
                elif v * v > car["corner"] ** 2 + 2 * 12.0 * to_bend:
                    pull, throttle, brake = -13.0, 0.0, 0.9
                else:
                    pull = car["pull"] * (1.0 - (v / car["top"]) ** 2) + car["left"] + places[int((car["s"] % lap) / 40)]
                    if gap < 20.0 and gap >= 5.0:
                        pull += bias + tow * on
                if gap < 7.0 and v > front["v"]:
                    pull, throttle = min(pull, 4.0 * (front["v"] - v)), 0.4
                car["v"] = max(5.0, v + pull * step)
                car["s"] += car["v"] * step
                if rng.random() < step / 6.0:
                    car["goal"] = rng.uniform(-3.5, 3.5)
                car["lane"] += max(-1.5 * step, min(1.5 * step, car["goal"] - car["lane"]))
                x, y, hx, hy, corner = point(car["s"], car["lane"])
                wake = min(0.2, 0.2 * on) if 5.0 <= gap < 20.0 else 0.0
                who = "p" if index == cars else "o"
                file.write(f"{now:.3f},{number},{on},{on},{who},{index + 1:X},{index % 7:08X},{x:.3f},{y:.3f},{hx:.4f},{hy:.4f},"
                           f"{car['v'] + rng.gauss(0.0, 0.02):.3f},{now:.3f},{throttle:.3f},{-1.0 if who == 'p' else brake:.3f},"
                           f"{int(corner and who == 'o')},1,{wake:.3f},0,0,00000000\n")
            now += step


def self_test():
    bad = 0
    with tempfile.TemporaryDirectory() as folder:
        cases = [("no tow", 0.0, 100), ("a tow of 0.30", 0.30, 200)]
        races = {name: [pathlib.Path(folder) / f"{seed + number}.csv" for number in range(4)] for name, _, seed in cases}
        with concurrent.futures.ProcessPoolExecutor() as pool:
            for job in [pool.submit(invent, path, seed + number, tow) for name, tow, seed in cases
                        for number, path in enumerate(races[name])]:
                job.result()
        for name, tow, _ in cases:
            value, low, high, chance, _ = analyse(races[name], tell=lambda text: None)["o"]
            good = low <= tow <= high and (chance < 0.05) == (tow > 0.0)
            bad += not good
            print(f"{'ok  ' if good else 'FAIL'} 4 invented races with {name}: found {value:+.3f} ({low:+.3f} to {high:+.3f}), chance {chance:.3f}")
    return bad


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("files", nargs="*", type=pathlib.Path)
    parser.add_argument("--self-test", action="store_true", help="finds a tow in invented races, and none where there is none")
    parser.add_argument("--target", type=float, default=0.10, help="the smallest effect worth finding, m/s2")
    options = parser.parse_args()
    if options.self_test:
        return self_test()
    if not options.files:
        parser.error("no files")
    analyse(options.files, target=options.target)
    return 0


if __name__ == "__main__":
    sys.exit(main())
