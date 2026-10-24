"""Plans every layout in layouts/ with explore-plan-cli under the standard
movement models and prints the walk time of each, to compare planner changes.

    python tools/eval_layouts.py [--exe build/explore-plan-cli.exe] [--radius N]
                                 [layout ...]

Layouts come from `python tools/poe_mem.py export-layout <name>`. Routes are
written to plans/<layout>.<model>.json (render with tools/render_route.py
<stem> --route <file>).
"""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
MODELS = {
    "walk": [],
    "travel": ["--travel"],
    "travel+blink": ["--travel", "--blink-cd", "2"],
}
SUMMARY = re.compile(r"(\d+) stops .*?(\d+) cells\s+([\d.]+) s\s+uncovered (\d+)/(\d+)"
                     r".*plan (\d+)ms")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("layouts", nargs="*", help="names in layouts/ (default: all)")
    ap.add_argument("--exe", default=str(ROOT / "build" / "explore-plan-cli.exe"))
    ap.add_argument("--radius", type=int)
    args = ap.parse_args()

    names = args.layouts or sorted(w.stem for w in (ROOT / "layouts").glob("*.walk"))
    if not names:
        raise SystemExit("no layouts: export some with poe_mem.py export-layout")
    (ROOT / "plans").mkdir(exist_ok=True)
    totals = dict.fromkeys(MODELS, 0.0)
    print(f"{'layout':20}" + "".join(f"{m:>16}" for m in MODELS) + "   stops  plan ms  uncovered")
    for name in names:
        row = f"{name:20}"
        info = ""
        for model, flags in MODELS.items():
            cmd = [args.exe, str(ROOT / "layouts" / name), *flags,
                   "--out", str(ROOT / "plans" / f"{name}.{model.replace('+', '_')}.json")]
            if args.radius:
                cmd += ["--radius", str(args.radius)]
            run = subprocess.run(cmd, capture_output=True, text=True)
            m = SUMMARY.search(run.stdout)
            if run.returncode != 0 or not m:
                sys.exit(f"{name} {model}: {run.stderr.strip() or run.stdout.strip()}")
            seconds = float(m[3])
            totals[model] += seconds
            row += f"{seconds:15.1f}s"
            info = f"   {m[1]:>5}  {m[6]:>7}  {m[4]}/{m[5]}"
        print(row + info)
    print(f"{'total':20}" + "".join(f"{t:15.1f}s" for t in totals.values()))


if __name__ == "__main__":
    main()
