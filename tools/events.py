# /// script
# requires-python = ">=3.11"
# dependencies = ["duckdb>=1.1"]
# ///
"""Queries the overlay's event log (build/events/*.jsonl beside the DLL, see
include/base/event_log.hpp and AGENTS.md) with DuckDB.

    uv run tools/events.py sessions                 every session: when, how long, lines
    uv run tools/events.py areas                    each area entered: entities, server's, walk grid
    uv run tools/events.py range [--min-age S]      how far from the player the server's
                                                    entities appear, go, sleep and wake
    uv run tools/events.py at T [--span S]          every event within S seconds of T
    uv run tools/events.py tail [-n N] [-f]         the newest events (and follow)
    uv run tools/events.py sql "SELECT ..."         anything else, over the view `events`

The view `events` has one row per line: t (seconds since the session began),
area (its number in the session), ev (the kind), every other field as a column
(NULL where a line has none), and session (the log's start time). Positions are
[x, y] lists of location cells: pos[1], pos[2]. Ids from 3221225472 (0xC0000000)
up are the client's own entities.

Kinds, and where each is written (its fields described there):
    session reload dropped                  the log itself (src/base/event_log.cpp)
    area frame go_to resume use pause       the tick (src/sim/core.cpp)
    player vitals action buff flask item poi door walk autoplay decision input ui
    travel blink                            what the game shows (src/sim/observer.cpp)
    memo skipped                            auto-play's memory, for a reload (src/sim/resume.cpp)
    entity died                             the census (src/game/census.cpp)
    explore combat interact move learn pilot
                                            what auto-play's parts did, `what` saying what
                                            (src/sim/{explore,combat,decide,mover,
                                            move_knowledge,trainer,pilot}.cpp)
    host scan game perf                     the overlay: loading, hooks and drawing (`ok`
                                            false for a failure), finding the game's code,
                                            reading it, slow ticks and draws (src/host,
                                            src/game, src/app)
Lines of the kind `log` (free text) are from builds before these.

A session is one game process: an overlay loaded again (a reload) goes on with
it, `t` and `area` included, after a `reload` line; `resume` says what it put
back. The `build` (commit, branch) of the 'session' start line and of each
'reload' line wrote the lines that follow it.

By default only the newest session is read; --session picks another (a prefix
of its start time, e.g. 20261202-1015) and --all reads every one. --dir reads
another directory (the default is build/events; tools/deploy.sh events runs
this in the guest, where the log is written).
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys
import time

import duckdb

ROOT = pathlib.Path(__file__).resolve().parent.parent
EVENTS = ROOT / "build" / "events"
SESSION_RE = re.compile(r"^(\d{8}-\d{6})-\d{3}\.jsonl$")
CLIENT_IDS = 0xC0000000


def sessions(directory: pathlib.Path) -> dict[str, list[pathlib.Path]]:
    out: dict[str, list[pathlib.Path]] = {}
    for p in sorted(directory.glob("*.jsonl")):
        m = SESSION_RE.match(p.name)
        if m:
            out.setdefault(m.group(1), []).append(p)
    return out


def files(args) -> list[pathlib.Path]:
    by_session = sessions(args.dir)
    if not by_session:
        raise SystemExit(f"no event log in {args.dir}")
    if args.all:
        return [p for ps in by_session.values() for p in ps]
    if args.session:
        hits = [s for s in by_session if s.startswith(args.session)]
        if not hits:
            raise SystemExit(f"no session {args.session!r} in {args.dir}")
        return by_session[hits[-1]]
    return by_session[max(by_session)]


def connect(args) -> duckdb.DuckDBPyConnection:
    con = duckdb.connect()
    paths = ", ".join(f"'{p.as_posix()}'" for p in files(args))
    con.execute(f"""
        CREATE VIEW events AS
        SELECT regexp_extract(filename, '(\\d{{8}}-\\d{{6}})-\\d{{3}}\\.jsonl$', 1) AS session,
               * EXCLUDE (filename)
        FROM read_json([{paths}], format = 'newline_delimited', union_by_name = true,
                       filename = true, sample_size = -1, ignore_errors = true)
    """)
    return con


def show(con, query: str, params=None) -> None:
    rel = con.sql(query, params=params) if params else con.sql(query)
    rel.show(max_width=250, max_rows=10_000)


def cmd_sessions(args) -> None:
    by_session = sessions(args.dir)
    for s, ps in sorted(by_session.items()):
        size = sum(p.stat().st_size for p in ps)
        print(f"{s}  {len(ps):3} files  {size / 2**20:8.1f} MB")
    side = [p for p in args.dir.iterdir() if p.is_file() and p.suffix != ".jsonl"]
    print(f"side files: {len(side)}, {sum(p.stat().st_size for p in side) / 2**20:.1f} MB")


def cmd_areas(args) -> None:
    con = connect(args)
    show(con, f"""
        WITH a AS (
            SELECT session, area, round(min(t), 1) AS from_t, round(max(t), 1) AS to_t,
                   count(*) FILTER (ev = 'entity' AND what = 'appear') AS appeared,
                   count(*) FILTER (ev = 'entity' AND what = 'appear' AND id < {CLIENT_IDS}) AS server,
                   count(*) FILTER (ev = 'died') AS died,
                   count(*) FILTER (ev = 'item' AND what = 'appear') AS items,
                   count(*) AS lines
            FROM events WHERE area > 0 GROUP BY ALL
        ), w AS (
            SELECT session, area, any_value(width) AS width, any_value(height) AS height
            FROM events WHERE ev = 'walk' GROUP BY ALL
        )
        SELECT a.*, round(to_t - from_t) AS seconds, w.width, w.height
        FROM a LEFT JOIN w USING (session, area) ORDER BY session, area
    """)


def cmd_range(args) -> None:
    """Distance from the player, by what happened, which list, and the path's
    top folders. Appearances in the first --min-age seconds of an area are left
    out: those are everything already there when it loaded."""
    con = connect(args)
    show(con, f"""
        WITH start AS (SELECT session, area, min(t) AS t0 FROM events WHERE ev = 'area' GROUP BY ALL),
        e AS (
            SELECT e.*, regexp_extract(path, '^Metadata/([^/]+(/[^/]+)?)', 1) AS folder
            FROM events e JOIN start USING (session, area)
            WHERE ev = 'entity' AND id < {CLIENT_IDS} AND d IS NOT NULL
              AND NOT (what = 'appear' AND t < t0 + ?)
        )
        SELECT what, list, folder, count(*) AS n,
               min(d) AS min, quantile_disc(d, 0.1) AS p10, quantile_disc(d, 0.5) AS p50,
               quantile_disc(d, 0.9) AS p90, max(d) AS max
        FROM e GROUP BY ALL HAVING count(*) >= ? ORDER BY what, list, n DESC
    """, params=[args.min_age, args.min_n])


def cmd_at(args) -> None:
    """One line an event: t, area, ev, then its fields (the empty ones left out)."""
    con = connect(args)
    rel = con.sql("SELECT * EXCLUDE (session) FROM events WHERE t BETWEEN ? AND ? ORDER BY t",
                  params=[args.t - args.span, args.t + args.span])
    cols = rel.columns
    for row in rel.fetchall():
        rec = dict(zip(cols, row))
        head = f"{rec.pop('t'):9.3f} {rec.pop('area'):3} {rec.pop('ev'):8}"
        print(head + " " + " ".join(f"{k}={v}" for k, v in rec.items() if v is not None))


def cmd_tail(args) -> None:
    newest = files(args)[-1]
    with newest.open("rb") as f:
        lines = f.readlines()[-args.n:]
        for line in lines:
            sys.stdout.write(line.decode("utf-8", "replace"))
        while args.follow:
            line = f.readline()
            if line:
                sys.stdout.write(line.decode("utf-8", "replace"))
                sys.stdout.flush()
            else:
                time.sleep(0.5)


def cmd_sql(args) -> None:
    show(connect(args), args.query)


def main() -> None:
    # The Windows console's code page has no box drawing.
    sys.stdout.reconfigure(encoding="utf-8")
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dir", type=pathlib.Path, default=EVENTS)
    ap.add_argument("--session")
    ap.add_argument("--all", action="store_true")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("sessions").set_defaults(fn=cmd_sessions)
    sub.add_parser("areas").set_defaults(fn=cmd_areas)
    r = sub.add_parser("range")
    r.add_argument("--min-age", type=float, default=5.0)
    r.add_argument("--min-n", type=int, default=3)
    r.set_defaults(fn=cmd_range)
    a = sub.add_parser("at")
    a.add_argument("t", type=float)
    a.add_argument("--span", type=float, default=2.0)
    a.set_defaults(fn=cmd_at)
    t = sub.add_parser("tail")
    t.add_argument("-n", type=int, default=40)
    t.add_argument("-f", "--follow", action="store_true")
    t.set_defaults(fn=cmd_tail)
    q = sub.add_parser("sql")
    q.add_argument("query")
    q.set_defaults(fn=cmd_sql)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
