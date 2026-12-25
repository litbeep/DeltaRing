# Halo 1 co-op test on copies started by `bench.ps1 up`: sets the player count, starts a fixed mission from the mission list, samples every copy's
# simulation, and at the end compares the copies tick by tick.
#   uv run --no-project python scratch\bench\h1coop.py [mission=7] [seconds=60] [ticks=300] [count=N] [stock] [move=0,1] [again] [attach]
# mission: 1 Pillar of Autumn .. 10 The Maw. 7 (The Library) gives control after about 35 s, so use ticks=1600 with move=; the others start in a cutscene or a dropship.
# stock: leaves the mod's player count alone (plain two-player co-op); count=N forces another count than the number of copies.
# move: these copies walk, turn and shoot with the virtual pad, so that a copy that misses input drifts away from the others.
#   The last lines tell how far each player walked. Player numbers are engine client numbers, not copy numbers (see role=).
# again: the host already stands in the mission list, as after `send 0 "engine exit"`.
# attach: the mission is already running, only watch, move and compare.
# Stops once every copy has all players and bodies and has run `ticks` more ticks; seconds= is the limit when that never happens.
import json, math, os, re, sys, time
from drive import send

HERE = os.path.dirname(os.path.abspath(__file__))
TO_LIST = "A wait=2 DOWN A wait=2 DOWN A wait=2.5".split()   # main menu -> Halo 1 -> Missions; the list opens on the mission played last

def copies():
    n = json.load(open(os.path.join(HERE, "state.json")))
    return [x["Index"] for x in (n if isinstance(n, list) else [n])]

def ask(i, text):
    try: return send(i, text)
    except (OSError, ValueError) as e: return {"ok": False, "error": type(e).__name__}

def press(steps):
    for step in steps:
        if step.startswith("wait="): time.sleep(float(step[5:])); continue
        r = ask(0, "pad buttons=%s ms=120" % step)
        if not r.get("ok"): sys.exit("%s -> %s" % (step, r))
        time.sleep(0.6 if step not in ("LEFT", "RIGHT") else 0.3)

def log_of(i):
    return os.path.join(HERE, "inst", str(i), r"MCC\Binaries\Win64\alpha_ring_info.log")

# "[CT] sum" lines: random seed and player positions before a given tick. Equal lines mean equal worlds.
def sums(i, offset):
    with open(log_of(i), encoding="utf-8", errors="replace") as f:
        f.seek(offset); text = f.read()
    return {int(m[1]): m[2].strip() for m in re.finditer(r"\[CT\] sum tick=(\d+) (.*)", text)}, re.findall(r"\[CT\] DESYNC.*", text)

# Distance each player covered between checks, in world units. Longer steps than anyone can run in 150 ticks are teleports by the mission.
def walked(checks):
    total, last = [0.0] * 3, [None] * 3
    for tick in sorted(checks):
        for m in re.finditer(r"p(\d)=(?:null|\(([^)]*)\))", checks[tick]):
            p, now = int(m[1]), [float(x) for x in m[2].split(",")] if m[2] else None
            step = math.dist(now, last[p]) if now and last[p] else 0
            if step < 15: total[p] += step
            last[p] = now
    return total

def compare(ids, offsets):
    data = {i: sums(i, offsets[i]) for i in ids}
    for i in ids[1:]:
        common = sorted(set(data[ids[0]][0]) & set(data[i][0]))
        bad = [t for t in common if data[ids[0]][0][t] != data[i][0][t]]
        print("copy %d against copy %d: %d common checks up to tick %s, %s" % (i, ids[0], len(common), common[-1] if common else "-",
              "all equal" if common and not bad else "FIRST DIFFERENCE at tick %d" % bad[0] if bad else "NOTHING TO COMPARE"))
        if bad: print("  %d: %s\n  %d: %s" % (ids[0], data[ids[0]][0][bad[0]], i, data[i][0][bad[0]]))
    for i in ids:
        if data[i][1]: print("copy %d logged: %s" % (i, data[i][1][0]))
        print("copy %d saw the players walk: %s" % (i, ", ".join("p%d %.1f" % (p, d) for p, d in enumerate(walked(data[i][0])))))

# Stock play has no "[CT] sum" lines: sample all copies in quick turns and compare positions wherever two of them hit the same tick.
def burst(ids):
    seen = {i: {} for i in ids}
    for _ in range(40):
        for i in ids:
            h = ask(i, "h1"); seen[i][h.get("tick")] = h.get("pos")
    for i in ids[1:]:
        common = [t for t in seen[i] if t in seen[ids[0]]]
        bad = [t for t in common if seen[i][t] != seen[ids[0]][t]]
        print("copy %d against copy %d, sampled: %d common ticks, %d differ" % (i, ids[0], len(common), len(bad)))

def main():
    opts = dict(a.split("=", 1) for a in sys.argv[1:] if "=" in a)
    ids, stock = copies(), "stock" in sys.argv[1:]
    seconds, ticks, mission = float(opts.get("seconds", 60)), int(opts.get("ticks", 300)), int(opts.get("mission", 7))
    movers = [int(x) for x in opts.get("move", "").split(",") if x]
    attach = "attach" in sys.argv[1:]
    offsets = {i: 0 if attach else os.path.getsize(log_of(i)) for i in ids}
    count = 0 if stock else int(opts.get("count", len(ids)))
    if not attach:
        for i in ids:
            r = ask(i, "coop count=%d" % count)
            print("copy", i, r)
            if not r.get("ok") and not stock: sys.exit("could not set the player count")
        press((TO_LIST if "again" not in sys.argv[1:] else []) + ["LEFT"] * 9 + ["RIGHT"] * (mission - 1) + "RB RB RB RB wait=1 A".split())
    start, last, good, shown, step = time.time(), {}, {}, None, 0
    while time.time() - start < seconds:
        row = []
        for i in ids:
            h = ask(i, "h1")
            if not h.get("loaded"): row.append("%d: %s" % (i, h.get("error", "not loaded"))); continue
            last[i] = h
            if h["players"] == h["bipeds"] == max(2, count, len(ids)): good.setdefault(i, h["tick"])
            row.append("%d: tick=%s players=%s bodies=%s role=%s" % (i, h["tick"], h["players"], h["bipeds"], h["role"]))
        line = "  |  ".join(row)
        if line != shown: print("%5.1fs  %s" % (time.time() - start, line), flush=True); shown = line
        if len(good) == len(ids) and all(last[i]["tick"] - good[i] >= ticks for i in ids): print("every copy plays"); break
        for i in movers:   # forward, turn, shoot, forward, turn ...
            ask(i, ("pad ly=32767 ms=900", "pad rx=%d ms=400" % (26000 if step % 7 else -26000), "pad rt=255 ly=20000 ms=700")[(step + i) % 3])
        step += 1
        time.sleep(1)
    for i in ids: print("copy %d last: %s" % (i, last.get(i)))
    compare(ids, offsets) if count >= 3 else burst(ids)

if __name__ == "__main__": main()
