"""Reads recordings of auto-play and of the player's own runs
(build/recordings/*.jsonl, see sim/recorder.hpp). A run played by hand has no
tasks: `summary` and `plot` show where the time and the walking went, `seen`
what was around and what the player did about it.

    python tools/trace.py summary [REC]          where the time went, switches and
                                                 flip-flops, speed, tours, loot and chests
    python tools/trace.py seen [REC]             items, chests and kills around, and which the
                                                 player picked up, opened or left (any run)
    python tools/trace.py compare [REC]          a hand-played run (auto-play watching): where its
                                                 choices and the player's agree and differ
    python tools/trace.py input [REC]            keys and clicks pressed, input while it drove
    python tools/trace.py fight [REC]            auto-play and the player side by side: standing
                                                 still near monsters, attacks (length, hits, the
                                                 move between them), being crowded
    python tools/trace.py at T [--span S] [REC]  every tick and log line around T seconds
    python tools/trace.py items [REC]            each item and chest seen: offered, chosen,
                                                 picked up, and why not
    python tools/trace.py plot [REC] [--from T] [--to T] [--scale N] [--out F]
                                                 the path over the walk grid, coloured by
                                                 the chosen task; tours' stops, replans

REC is a recording's path or a prefix of its name; the newest one when left out.
Tick tasks are [kind, id, label, x, y, worth, cost, risk, rate, why_not].
"""

from __future__ import annotations

import argparse
import bisect
import collections
import json
import math
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parent.parent
RECORDINGS = ROOT / "build" / "recordings"

# A tick further from the one before is a pause, not time spent.
MAX_DT = 0.25
# Location cells moved in one tick that are a teleport (area change), not walking.
JUMP = 60
# A -> B -> A within this many seconds is a flip-flop.
FLIP_S = 2.0

KIND, ID, LABEL, X, Y, WORTH, COST, RISK, RATE, WHY_NOT = range(10)


def find(rec: str | None) -> pathlib.Path:
    if rec:
        p = pathlib.Path(rec)
        if p.exists():
            return p
        hits = sorted(RECORDINGS.glob(rec + "*.jsonl"))
        if hits:
            return hits[-1]
        raise SystemExit(f"no recording {rec!r} in {RECORDINGS}")
    hits = sorted(RECORDINGS.glob("*.jsonl"))
    if not hits:
        raise SystemExit(f"no recordings in {RECORDINGS}")
    return hits[-1]


class Rec:
    def __init__(self, path: pathlib.Path):
        self.path = path
        self.start: dict = {}
        self.ticks: list[dict] = []
        self.logs: list[dict] = []
        self.worlds: list[dict] = []
        self.inputs: list[dict] = []
        self.tours: list[dict] = []
        self.areas: list[dict] = []
        self.end: float | None = None
        with open(path, encoding="utf-8") as f:
            for raw in f:
                try:
                    o = json.loads(raw)
                except json.JSONDecodeError:
                    continue  # a line cut off by a crash or an unload
                kind = o.get("type")
                if kind == "tick":
                    self.ticks.append(o)
                elif kind == "log":
                    self.logs.append(o)
                elif kind == "world":
                    self.worlds.append(o)
                elif kind == "input":
                    self.inputs.append(o)
                elif kind == "tour":
                    self.tours.append(o)
                elif kind == "area":
                    self.areas.append(o)
                elif kind == "start":
                    self.start = o
                elif kind == "stop":
                    self.end = o["t"]
        # How long each tick's decision stood.
        for a, b in zip(self.ticks, self.ticks[1:]):
            a["dt"] = min(b["t"] - a["t"], MAX_DT)
        if self.ticks:
            self.ticks[-1]["dt"] = 0.0

    def duration(self) -> float:
        return self.ticks[-1]["t"] - self.ticks[0]["t"] if self.ticks else 0.0


def chosen(t: dict) -> list | None:
    i = t["chosen"]
    return t["tasks"][i] if 0 <= i < len(t["tasks"]) else None


def key(task: list | None) -> tuple:
    return (task[KIND], task[ID]) if task else ("none", 0)


def name(task: list | None) -> str:
    return f"{task[KIND]} {task[LABEL]}" if task else "none"


def pct(part: float, whole: float) -> str:
    return f"{100 * part / whole:5.1f}%" if whole > 0 else "    -"


def dist(a, b) -> float:
    return math.hypot(a[0] - b[0], a[1] - b[1])


# ---- summary ----------------------------------------------------------------


def cmd_summary(r: Rec, _args) -> None:
    total = sum(t["dt"] for t in r.ticks)
    cfg = r.start.get("config", {})
    print(f"{r.path.name}  {r.start.get('when', '?')}  {r.duration():.0f}s, "
          f"{len(r.ticks)} ticks ({len(r.ticks) / max(r.duration(), 1e-9):.0f}/s)")
    print(f"config: range {cfg.get('range')}  attack {cfg.get('attack')!r}  "
          f"travel {cfg.get('travel')!r}  blink {cfg.get('blink')!r}  "
          f"flee {cfg.get('flee_health')}-{cfg.get('recover_health')} careful {cfg.get('careful_health')}"
          f"/{cfg.get('danger_space')}  "
          f"targets {cfg.get('targets')}")

    by_kind = collections.Counter()
    by_mode = collections.Counter()
    by_lock = collections.Counter()
    by_note = collections.Counter()
    for t in r.ticks:
        by_kind[key(chosen(t))[0]] += t["dt"]
        by_mode[t["mode"]] += t["dt"]
        by_lock[t["lock"]] += t["dt"]
        by_note[(t["mode"], t["note"])] += t["dt"]
    print("\ntime by chosen task:  " + "  ".join(f"{k} {pct(v, total)}" for k, v in by_kind.most_common()))
    print("time by mode:         " + "  ".join(f"{k} {pct(v, total)}" for k, v in by_mode.most_common()))
    print("time by lock:         " + "  ".join(f"{k} {pct(v, total)}" for k, v in by_lock.most_common()))
    print("top notes:            " + "  ".join(f"{m}/{n!r} {pct(v, total)}" for (m, n), v in by_note.most_common(8)))

    # Switches and flip-flops.
    switches = []
    prev = None
    for t in r.ticks:
        k = key(chosen(t))
        if prev is not None and k != prev[0]:
            switches.append((t["t"], prev[0], k, t["why"]))
        if prev is None or k != prev[0]:
            prev = (k, t["t"])
    flips = [(b[0], a[1], a[2]) for a, b in zip(switches, switches[1:])
             if b[2] == a[1] and b[0] - a[0] <= FLIP_S]
    minutes = max(total / 60, 1e-9)
    print(f"\nswitches: {len(switches)} ({len(switches) / minutes:.0f}/min); "
          f"flip-flops A>B>A within {FLIP_S:.0f}s: {len(flips)}")
    pairs = collections.Counter((a[0], b[0]) for _, a, b in flips)
    if pairs:
        print("  flip-flops by kinds: " + "  ".join(f"{a}<>{b} {n}" for (a, b), n in pairs.most_common(6)))
        print("  first ones at: " + "  ".join(f"{t:.1f}s" for t, _, _ in flips[:12]))
    whys = collections.Counter(w for _, _, _, w in switches)
    print("  why switched: " + "  ".join(f"{w!r} {n}" for w, n in whys.most_common(6)))

    # Movement.
    walked = 0.0
    explore_walked = 0.0
    explore_time = 0.0
    for a, b in zip(r.ticks, r.ticks[1:]):
        d = dist(a["pos"], b["pos"])
        if d >= JUMP or b["t"] - a["t"] > MAX_DT:
            continue
        walked += d
        if key(chosen(a))[0] == "explore":
            explore_walked += d
            explore_time += a["dt"]
    print(f"\nmoved {walked:.0f} cells, {walked / max(total, 1e-9):.1f} cells/s overall; "
          f"{explore_walked / max(explore_time, 1e-9):.1f} cells/s while exploring "
          f"({explore_time:.0f}s)")
    standing = sum(t["dt"] for t in r.ticks if t["did"][0] == "wait")
    print(f"handed the game nothing (wait) {pct(standing, total)} of the time; "
          f"while exploring: " + pct(sum(t["dt"] for t in r.ticks
                                         if t["did"][0] == "wait" and key(chosen(t))[0] == "explore"),
                                     explore_time))

    # Route.
    print(f"\ntours: {len(r.tours)}")
    for tour in r.tours:
        pending = sum(1 for s in tour["stops"] if s[2] == "pending")
        print(f"  {tour['t']:7.1f}s  tour {tour['n']}  {tour['reason']!r}  {pending} stops pending")
    reached = sum(1 for l in r.logs if re.search(r"explore: stop \d+/\d+ reached", l["line"]))
    skipped = sum(1 for l in r.logs if re.search(r"explore: stop \d+/\d+ skipped", l["line"]))
    stuck = sum(1 for l in r.logs if "explore: stuck" in l["line"])
    print(f"  stops reached {reached}, skipped {skipped}; stucks {stuck}")

    # Fights, errands, risk.
    kills = sum(1 for l in r.logs if re.search(r"combat: #\d+ killed", l["line"]))
    gave_up = sum(1 for l in r.logs if "gave up" in l["line"])
    fought = {key(chosen(t)) for t in r.ticks if key(chosen(t))[0] == "kill"}
    print(f"\nfights: {len(fought)} monsters chosen, {kills} kills seen, {gave_up} given up")
    healthy = [t for t in r.ticks if "health" in t and t["mode"] != "manual control"]
    if healthy:
        careful = sum(t["dt"] for t in healthy if t.get("careful"))
        flees = sum(1 for l in r.logs if l["line"].startswith("combat: fleeing"))
        low = min(healthy, key=lambda t: t["health"])
        print(f"health: lowest {100 * low['health']:.0f}% at {low['t']:.1f}s; careful "
              f"{pct(careful, total)} of the time; fled {flees} times")
        walks = collections.Counter(t["action"] for t in r.ticks
                                    if key(chosen(t))[0] in ("loot", "activate") and t["did"][0] == "wait")
        if walks:
            print("actions while walking to loot/chests: " +
                  "  ".join(f"{a} {n}" for a, n in walks.most_common(4)))
    threat = [t["threat"] for t in r.ticks]
    print(f"threat (risk/s of errands): >0 in {pct(sum(1 for x in threat if x > 0), len(threat))} "
          f"of ticks, mean {sum(threat) / max(len(threat), 1):.1f}")
    _items_brief(r)


# ---- items --------------------------------------------------------------------


def _items(r: Rec) -> dict:
    """Per loot/chest task seen: ticks offered, chosen, rejected by reason, best
    rate vs. the winner's."""
    seen: dict = {}
    for t in r.ticks:
        win = chosen(t)
        for task in t["tasks"]:
            if task[KIND] not in ("loot", "activate") or task[ID] == 0:
                continue
            s = seen.setdefault(key(task), {"label": name(task), "first": t["t"], "last": t["t"],
                                            "offered": 0, "chosen": 0, "why_not": collections.Counter(),
                                            "risk_blocked": 0, "beaten_by": collections.Counter(),
                                            "best_rate": -1e9})
            s["last"] = t["t"]
            if task[WHY_NOT] is not None:
                s["why_not"][task[WHY_NOT]] += 1
                continue
            s["offered"] += 1
            s["best_rate"] = max(s["best_rate"], task[RATE])
            if win is task:
                s["chosen"] += 1
            elif task[RATE] <= 0:
                s["risk_blocked"] += 1
            elif win is not None:
                s["beaten_by"][win[KIND]] += 1
    picked = collections.Counter()
    for l in r.logs:
        m = re.match(r"loot: picked up (.*)", l["line"])
        if m:
            picked[m.group(1)] += 1
        m = re.match(r"activate: (.*) took", l["line"])
        if m:
            picked[m.group(1)] += 1
    for s in seen.values():
        label = s["label"].split(" ", 1)[1]
        s["picked"] = picked.get(label, 0) > 0
    return seen


def _items_brief(r: Rec) -> None:
    seen = _items(r)
    for kind in ("loot", "activate"):
        mine = [s for k, s in seen.items() if k[0] == kind]
        if not mine:
            continue
        never = [s for s in mine if s["chosen"] == 0]
        print(f"{kind}: {len(mine)} seen, {len(mine) - len(never)} chosen at some point, "
              f"{sum(1 for s in mine if s['picked'])} picked up/taken")
        reasons = collections.Counter()
        for s in never:
            if s["risk_blocked"] and s["risk_blocked"] >= s["offered"] / 2:
                reasons["worth less than its risk"] += 1
            elif s["beaten_by"]:
                reasons["beaten by " + s["beaten_by"].most_common(1)[0][0]] += 1
            elif s["why_not"]:
                reasons[s["why_not"].most_common(1)[0][0]] += 1
            else:
                reasons["?"] += 1
        if reasons:
            print("  never chosen because (mostly): " + "  ".join(f"{k!r} {n}" for k, n in reasons.most_common()))


def cmd_items(r: Rec, _args) -> None:
    seen = _items(r)
    print(f"{'task':40} {'seen':>13} {'offered':>7} {'chosen':>6} {'risk<0':>6} {'best':>6} "
          f"{'picked':>6}  beaten by / why not")
    for s in sorted(seen.values(), key=lambda s: s["first"]):
        beaten = "  ".join(f"{k} {n}" for k, n in s["beaten_by"].most_common(3))
        why = "  ".join(f"{k!r} {n}" for k, n in s["why_not"].most_common(3))
        print(f"{s['label'][:40]:40} {s['first']:6.1f}-{s['last']:6.1f} {s['offered']:7} {s['chosen']:6} "
              f"{s['risk_blocked']:6} {s['best_rate']:6.2f} {'yes' if s['picked'] else 'no':>6}  "
              f"{beaten}{'  |  ' if beaten and why else ''}{why}")


# ---- seen -----------------------------------------------------------------------

# An item gone from the ground while the player was this close was picked up.
PICKUP_CELLS = 25
RARITY = ["Normal", "Magic", "Rare", "Unique", "Currency", "Gem", "Quest"]


def _rarity(n: int) -> str:
    return RARITY[n] if 0 <= n < len(RARITY) else str(n)


def _world(r: Rec) -> tuple[dict, dict]:
    """Each ground item and POI seen in the world lines, by id: where, when,
    how close the player came, and when it was gone (items) or opened (POIs)."""
    if not r.worlds:
        raise SystemExit("the recording has no world lines")
    items: dict[int, dict] = {}
    pois: dict[int, dict] = {}
    prev_ids: set[int] = set()
    for w in r.worlds:
        pos = w["pos"]
        now_ids = set()
        for iid, at, rarity, name, path in w["items"]:
            now_ids.add(iid)
            s = items.setdefault(iid, {"name": name, "rarity": rarity, "at": at, "first": w["t"],
                                       "min": 1e9, "last_d": 0.0, "gone": None})
            s["min"] = min(s["min"], dist(pos, at))
            s["last_d"] = dist(pos, at)
            s["last"] = w["t"]
        for iid in prev_ids - now_ids:
            items[iid]["gone"] = w["t"]
        prev_ids = now_ids
        for pid, kind, at, state in w["pois"]:
            s = pois.setdefault(pid, {"kind": kind, "at": at, "first": w["t"], "opened": None, "min": 1e9})
            s["state"] = state
            if state & 2 and s["opened"] is None:
                s["opened"] = w["t"]
        for s in pois.values():
            s["min"] = min(s["min"], dist(pos, s["at"]))
    for s in items.values():
        # Gone with the player this close: picked up, not out of the scan range.
        s["picked"] = s["gone"] is not None and s["last_d"] <= PICKUP_CELLS
    return items, pois


def cmd_seen(r: Rec, _args) -> None:
    """What was around and what the player did about it, from the world lines:
    the same questions `items` answers for auto-play, answered for any run."""
    items, pois = _world(r)
    print(f"{r.path.name}  {r.start.get('when', '?')}  {r.duration():.0f}s, {len(r.worlds)} world lines")
    kills = collections.Counter()
    for l in r.logs:
        m = re.match(r"combat: #\d+ killed, rarity (\d+)", l["line"])
        if m:
            kills[_rarity(int(m.group(1)))] += 1
    print("kills seen: " + ("  ".join(f"{k} {n}" for k, n in kills.most_common()) or "none"))

    print("\nground items by rarity: seen / picked up (vanished with the player within "
          f"{PICKUP_CELLS} cells) / left")
    by_rarity: dict[str, list] = collections.defaultdict(lambda: [0, 0, 0])
    left = []
    for s in items.values():
        row = by_rarity[_rarity(s["rarity"])]
        row[0] += 1
        row[1] += s["picked"]
        row[2] += not s["picked"]
        if not s["picked"]:
            left.append(s)
    for k, (n, p, l) in sorted(by_rarity.items()):
        print(f"  {k:8} {n:4} / {p:4} / {l:4}")
    if left:
        print("\nleft behind (closest the player came, cells):")
        for s in sorted(left, key=lambda s: s["first"]):
            print(f"  {s['first']:7.1f}s  {_rarity(s['rarity']):7} {s['name'][:36]:36} at {s['at'][0]},{s['at'][1]}  "
                  f"closest {s['min']:5.0f}")

    print("\npoints of interest: kind, first seen, opened (state bit 2), closest the player came")
    for pid, s in sorted(pois.items(), key=lambda kv: kv[1]["first"]):
        opened = f"opened {s['opened']:7.1f}s" if s["opened"] is not None else "not opened"
        print(f"  #{pid:<6} {s['kind']:16} {s['first']:7.1f}s  {opened:18} closest {s['min']:5.0f}")


# ---- compare --------------------------------------------------------------------


def cmd_compare(r: Rec, _args) -> None:
    """A run played by hand with auto-play watching (mode "watching": it decides
    and does not act): where its choices and the player's agree."""
    items, pois = _world(r)
    watched = [t for t in r.ticks if t["mode"] == "watching"]
    if not watched:
        raise SystemExit("no watching ticks: the recording is not of a hand-played run")
    total = sum(t["dt"] for t in watched)
    print(f"{r.path.name}  {r.start.get('when', '?')}  watched {total:.0f}s")
    by_kind = collections.Counter()
    for t in watched:
        by_kind[key(chosen(t))[0]] += t["dt"]
    print("it would have spent the time on: " +
          "  ".join(f"{k} {pct(v, total)}" for k, v in by_kind.most_common()))

    # The player's own doing, per errand the watcher offered.
    seen = _items(r)
    rows = []
    for (kind, tid), s in seen.items():
        if kind == "loot":
            fate = items.get(tid)
            took = fate["picked"] if fate else False
            at = fate["gone"] if took else None
        else:
            fate = pois.get(tid)
            took = bool(fate and fate["opened"] is not None)
            at = fate["opened"] if took else None
        rows.append((s, took, at))
    wanted = [(s, took, at) for s, took, at in rows if s["chosen"] > 0]
    taken = [(s, took, at) for s, took, at in rows if took]
    both = [x for x in wanted if x[1]]
    print(f"\nerrands (loot, chests) it chose at some point: {len(wanted)}; the player took "
          f"{len(taken)}; both {len(both)}")

    def show(title, group):
        if not group:
            return
        print(f"\n{title}")
        for s, took, at in sorted(group, key=lambda x: x[0]["first"]):
            beaten = "  ".join(f"{k} {n}" for k, n in s["beaten_by"].most_common(2))
            why = "  ".join(f"{k!r} {n}" for k, n in s["why_not"].most_common(2))
            when = f"taken {at:7.1f}s" if took else "left       "
            print(f"  {s['first']:7.1f}s {s['label'][:34]:34} {when}  chosen {s['chosen']:4} ticks, "
                  f"best rate {s['best_rate']:6.2f}  {beaten}{'  |  ' if beaten and why else ''}{why}")

    show("it chose, the player left alone:", [x for x in wanted if not x[1]])
    show("the player took, it never chose:", [x for x in taken if x[0]["chosen"] == 0])

    # Fights: did the player's kills coincide with its kill choices?
    kills = [l["t"] for l in r.logs if re.search(r"combat: #\d+ killed", l["line"])]
    print(f"\nkills: {len(kills)}")


# ---- fight ----------------------------------------------------------------------

# Monsters within this many cells: a fight is on.
FIGHT_NEAR = 40
# Slower than this (cells/s) is standing still.
STILL_SPEED = 5.0
# A crowd: this many monsters within CROWD_CELLS.
CROWD_N, CROWD_CELLS = 4, 15
# An attack hit something when a monster near lost life (or vanished) this
# long after it started.
HIT_WITHIN = 0.75


def _driver(t: dict) -> str | None:
    """Who moved the character on this tick."""
    if t["mode"] in ("watching", "manual control"):
        return "player"
    if t["mode"] in ("off", "game paused", "waiting"):
        return None
    return "auto-play"


def cmd_fight(r: Rec, _args) -> None:
    """How auto-play and the player fight, side by side: standing still with
    monsters near, each attack (how long, whether it hit, how far the character
    moved before the next) and being crowded."""
    # The attack: the action most often out, Interact (0xc266) aside.
    actions = collections.Counter(t["action"] for t in r.ticks
                                  if t["using"] and t["action"] not in ("0x0000", "0xc266"))
    if not actions:
        raise SystemExit("no attacks in the recording")
    attack = actions.most_common(1)[0][0]
    print(f"{r.path.name}  {r.start.get('when', '?')}  attack action {attack}")

    stats = collections.defaultdict(collections.Counter)
    attacks = collections.defaultdict(list)  # driver -> [start, end, pos at start, pos at end]
    cur = None
    for a, b in zip(r.ticks, r.ticks[1:]):
        who = _driver(a)
        if who is None or b["t"] - a["t"] > MAX_DT:
            cur = None
            continue
        dt = b["t"] - a["t"]
        s = stats[who]
        s["time"] += dt
        if 0 <= a["nearest"] <= FIGHT_NEAR:
            s["near"] += dt
            if dist(a["pos"], b["pos"]) / dt < STILL_SPEED:
                s["still"] += dt
        if a["action"] == attack:
            if cur is None or cur[4] != who:
                cur = [a["t"], b["t"], a["pos"], b["pos"], who]
                attacks[who].append(cur)
            cur[1], cur[3] = b["t"], b["pos"]
        else:
            cur = None

    worlds = r.worlds
    wt = [w["t"] for w in worlds]

    def hit(start: float) -> bool | None:
        i = max(0, bisect.bisect_left(wt, start) - 1)
        j = bisect.bisect_left(wt, start + HIT_WITHIN)
        if j >= len(worlds):
            return None
        before = {m[0]: m for m in worlds[i]["monsters"] if dist(m[1], worlds[i]["pos"]) <= FIGHT_NEAR + 10}
        after = {m[0]: m[3] for m in worlds[j]["monsters"]}
        return any(mid not in after or after[mid] < m[3] - 1e-6 for mid, m in before.items())

    ts = [t["t"] for t in r.ticks]
    for w in worlds:
        i = min(bisect.bisect_left(ts, w["t"]), len(ts) - 1)
        who = _driver(r.ticks[i])
        if who is None:
            continue
        stats[who]["worlds"] += 1
        close = sum(1 for m in w["monsters"] if dist(m[1], w["pos"]) <= CROWD_CELLS)
        stats[who]["crowded"] += close >= CROWD_N

    def med(xs):
        xs = sorted(xs)
        return xs[len(xs) // 2] if xs else float("nan")

    for who in ("auto-play", "player"):
        s = stats.get(who)
        if not s:
            continue
        runs = attacks[who]
        lengths = [e - b for b, e, *_ in runs]
        gaps, moved = [], []
        for x, y in zip(runs, runs[1:]):
            if y[0] - x[1] < 2.0:
                gaps.append(y[0] - x[1])
                moved.append(dist(x[3], y[2]))
        hits = [h for h in (hit(b) for b, *_ in runs) if h is not None]
        print(f"\n{who}: {s['time']:.0f}s, monsters within {FIGHT_NEAR} cells {s['near']:.0f}s")
        print(f"  standing still with monsters near   {pct(s['still'], s['near'])}")
        print(f"  crowded ({CROWD_N}+ within {CROWD_CELLS} cells)          {pct(s['crowded'], s['worlds'])}")
        print(f"  attacks {len(runs)}: {med(lengths):.2f}s each (median), hit something "
              f"{pct(sum(hits), len(hits))}")
        if gaps:
            print(f"  between attacks: {med(gaps):.2f}s, moved {med(moved):.0f} cells (median), "
                  f"10+ cells {pct(sum(m >= 10 for m in moved), len(moved))}")


# ---- input ----------------------------------------------------------------------

# Virtual-key names for the keys worth naming.
VK = {8: "Back", 9: "Tab", 13: "Enter", 16: "Shift", 17: "Ctrl", 18: "Alt", 27: "Esc", 32: "Space",
      **{0x70 + i: f"F{i + 1}" for i in range(12)}}


def _key(code: int) -> str:
    if code in VK:
        return VK[code]
    return chr(code) if 0x30 <= code <= 0x5A else f"vk{code:#x}"


def cmd_input(r: Rec, _args) -> None:
    """What the player pressed, for reading beside the ticks (`at T` lists them)."""
    if not r.inputs:
        raise SystemExit("the recording has no input lines")
    keys = collections.Counter(_key(i["code"]) for i in r.inputs if i["ev"] == "key" and not i.get("ui"))
    clicks = collections.Counter((i["code"], bool(i.get("ui"))) for i in r.inputs if i["ev"] == "down")
    names = {1: "left", 2: "right", 3: "middle"}
    print(f"{r.path.name}  {r.start.get('when', '?')}  {r.duration():.0f}s, {len(r.inputs)} input events")
    print("keys:   " + ("  ".join(f"{k} {n}" for k, n in keys.most_common(14)) or "none"))
    print("clicks: " + ("  ".join(f"{names.get(b, 'button' + str(b))}{' (overlay)' if ui else ''} {n}"
                                  for (b, ui), n in sorted(clicks.items())) or "none"))
    wheel = sum(i["code"] for i in r.inputs if i["ev"] == "wheel")
    print(f"wheel notches: {wheel}")
    # Keys down at the end of the recording, or never released: stuck input.
    down: dict[int, float] = {}
    for i in r.inputs:
        if i["ev"] == "key":
            down[i["code"]] = i["t"]
        elif i["ev"] == "keyup":
            down.pop(i["code"], None)
    held = {_key(c): t for c, t in down.items() if r.duration() - t > 5}
    if held:
        print("never released: " + "  ".join(f"{k} since {t:.1f}s" for k, t in held.items()))
    # Input while auto-play was driving: it hands control over for a moment.
    driving = [t for t in r.ticks if t["mode"] not in ("off", "watching", "manual control", "game paused")]
    if driving:
        times = [t["t"] for t in driving]
        during = [i for i in r.inputs if i["ev"] in ("key", "down") and not i.get("ui")
                  and any(abs(i["t"] - x) < 0.02 for x in times[:: max(1, len(times) // 4000)])]
        print(f"\nplayer input while auto-play was acting: {len(during)} events")
        for i in during[:10]:
            what = _key(i["code"]) if i["ev"] == "key" else f"click {i['code']} at {i['at']}"
            print(f"  {i['t']:8.2f}s  {what}")


# ---- at -------------------------------------------------------------------------


def cmd_at(r: Rec, args) -> None:
    lo, hi = args.t - args.span, args.t + args.span
    events = [(t["t"], "tick", t) for t in r.ticks if lo <= t["t"] <= hi]
    events += [(l["t"], "log", l) for l in r.logs if lo <= l["t"] <= hi]
    events += [(o["t"], "tour", o) for o in r.tours if lo <= o["t"] <= hi]
    events += [(o["t"], "input", o) for o in r.inputs if lo <= o["t"] <= hi and o["ev"] != "move"]
    events.sort(key=lambda e: e[0])
    last = None
    for at, kind, o in events:
        if kind == "input":
            what = _key(o["code"]) if o["ev"] in ("key", "keyup") else f"{o['code']} at {o['at']}"
            print(f"{at:8.2f}        INPUT {o['ev']} {what}{' (overlay)' if o.get('ui') else ''}")
            continue
        if kind == "log":
            print(f"{at:8.2f}        log  {o['line']}")
            continue
        if kind == "tour":
            print(f"{at:8.2f}        TOUR {o['n']} ({o['reason']}), {len(o['stops'])} stops")
            continue
        win = chosen(o)
        offered = sorted((x for x in o["tasks"] if x[WHY_NOT] is None and x is not win),
                         key=lambda x: -x[RATE])[:3]
        stance = ""
        if "health" in o:
            stance = f"hp{100 * o['health']:3.0f}{'c' if o.get('careful') else ' '} {o['action']} "
        line = (f"{at:8.2f} {o['pos'][0]:4},{o['pos'][1]:<4} {stance}{o['lock'][:4]:4} "
                f"{name(win)[:26]:26} r{win[RATE] if win else 0:6.2f} {o['why'][:22]:22} "
                f"{o['mode']}/{o['note'][:24]:24} did {' '.join(map(str, o['did']))}")
        line += "  | " + "  ".join(f"{name(x)[:20]} {x[RATE]:.2f}" for x in offered)
        if line != last:
            print(line)
        last = line


# ---- plot -------------------------------------------------------------------------

COLORS = {"explore": (70, 140, 255), "kill": (240, 60, 60), "loot": (255, 220, 60),
          "activate": (60, 230, 230), "guard": (60, 160, 160), "leave": (255, 60, 255),
          "none": (160, 160, 160)}


def cmd_plot(r: Rec, args) -> None:
    import numpy as np
    from PIL import Image, ImageDraw

    ticks = [t for t in r.ticks if (args.start is None or t["t"] >= args.start)
             and (args.end is None or t["t"] <= args.end)]
    if not ticks:
        raise SystemExit("no ticks in that time")
    areas = [a for a in r.areas if a["t"] <= ticks[0]["t"] + 1] or r.areas
    if not areas:
        raise SystemExit("the recording has no walk grid")
    stem = r.path.parent / areas[-1]["stem"]
    meta = json.loads(stem.with_suffix(".json").read_text())
    packed = stem.with_suffix(".walk").read_bytes()
    w, h, stride, min_walk = meta["width"], meta["height"], meta["bytes_per_row"], meta["min_walk"]

    xs = [t["pos"][0] for t in ticks]
    ys = [t["pos"][1] for t in ticks]
    m = 60
    x0, x1 = max(0, min(xs) - m), min(w, max(xs) + m)
    y0, y1 = max(0, min(ys) - m), min(h, max(ys) + m)
    s = args.scale
    # Floor lighter further from walls, as render_route.py draws it.
    raw = np.frombuffer(packed, dtype=np.uint8)[: stride * h].reshape(h, stride)
    nib = np.empty((h, stride * 2), dtype=np.uint8)
    nib[:, 0::2] = raw & 0x0F
    nib[:, 1::2] = raw >> 4
    nib = nib[y0:y1, x0:x1]
    v = np.where(nib >= min_walk, 40 + 10 * np.minimum(nib, 5), 16).astype(np.uint8)
    rgb = np.stack([v, v, np.where(nib >= min_walk, v + 6, 20).astype(np.uint8)], axis=-1)
    img = Image.fromarray(rgb, "RGB").resize(((x1 - x0) * s, (y1 - y0) * s), Image.NEAREST)
    d = ImageDraw.Draw(img)

    def at(p):
        return ((p[0] - x0) * s + s // 2, (p[1] - y0) * s + s // 2)

    # The last tour's stops, numbered in walking order.
    tours = [o for o in r.tours if o["t"] <= ticks[-1]["t"]]
    if tours:
        for i, (sx, sy, state, objective) in enumerate(tours[-1]["stops"]):
            c = at((sx, sy))
            col = (255, 255, 255) if state == "pending" else (110, 110, 110)
            d.ellipse((c[0] - 3, c[1] - 3, c[0] + 3, c[1] + 3), outline=col)
            d.text((c[0] + 4, c[1] - 6), str(i + 1), fill=col)
    for a, b in zip(ticks, ticks[1:]):
        if dist(a["pos"], b["pos"]) >= JUMP:
            continue
        d.line([at(a["pos"]), at(b["pos"])], fill=COLORS.get(key(chosen(a))[0], (200, 200, 200)),
               width=max(1, s))
    # Tour replans along the way, as white crosses with their number.
    for o in tours:
        near = min(ticks, key=lambda t: abs(t["t"] - o["t"]))
        c = at(near["pos"])
        d.line((c[0] - 5, c[1] - 5, c[0] + 5, c[1] + 5), fill=(255, 255, 255), width=2)
        d.line((c[0] - 5, c[1] + 5, c[0] + 5, c[1] - 5), fill=(255, 255, 255), width=2)
        d.text((c[0] + 6, c[1] + 2), f"T{o['n']}", fill=(255, 255, 255))
    c = at(ticks[0]["pos"])
    d.ellipse((c[0] - 6, c[1] - 6, c[0] + 6, c[1] + 6), outline=(0, 255, 0), width=2)
    d.text((6, 6), f"{r.path.name}  {ticks[0]['t']:.0f}-{ticks[-1]['t']:.0f}s", fill=(255, 255, 255))
    for i, (k, col) in enumerate(kc for kc in COLORS.items() if kc[0] != "none"):
        d.rectangle((6 + i * 70, 22, 18 + i * 70, 30), fill=col)
        d.text((22 + i * 70, 20), k, fill=col)
    out = args.out or str(r.path.with_suffix("")) + ".png"
    img.save(out)
    print(f"{out}: {img.width}x{img.height}")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd")
    p = sub.add_parser("summary")
    p.add_argument("rec", nargs="?")
    p.set_defaults(fn=cmd_summary)
    p = sub.add_parser("items")
    p.add_argument("rec", nargs="?")
    p.set_defaults(fn=cmd_items)
    p = sub.add_parser("seen")
    p.add_argument("rec", nargs="?")
    p.set_defaults(fn=cmd_seen)
    p = sub.add_parser("compare")
    p.add_argument("rec", nargs="?")
    p.set_defaults(fn=cmd_compare)
    p = sub.add_parser("fight")
    p.add_argument("rec", nargs="?")
    p.set_defaults(fn=cmd_fight)
    p = sub.add_parser("input")
    p.add_argument("rec", nargs="?")
    p.set_defaults(fn=cmd_input)
    p = sub.add_parser("at")
    p.add_argument("t", type=float)
    p.add_argument("rec", nargs="?")
    p.add_argument("--span", type=float, default=2.0)
    p.set_defaults(fn=cmd_at)
    p = sub.add_parser("plot")
    p.add_argument("rec", nargs="?")
    p.add_argument("--from", dest="start", type=float)
    p.add_argument("--to", dest="end", type=float)
    p.add_argument("--scale", type=int, default=2)
    p.add_argument("--out")
    p.set_defaults(fn=cmd_plot)
    args = ap.parse_args()
    if not args.cmd:
        args = ap.parse_args(["summary"])
    args.fn(Rec(find(args.rec)), args)


if __name__ == "__main__":
    main()
