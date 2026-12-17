#!/usr/bin/env python3
"""Merges timing CSVs from time_compile.py into a Markdown summary (no game content)."""
from __future__ import annotations

import csv
import statistics
import sys
from pathlib import Path


def main(paths: list[str], total_units: int) -> int:
    rows = []
    for p in paths:
        with open(p) as fh:
            rows += list(csv.DictReader(fh))
    if not rows:
        print("no timing rows")
        return 1
    ok = [r for r in rows if r["exit"] == "0"]
    bad = [r for r in rows if r["exit"] != "0"]
    wall = sorted(float(r["wall_s"]) for r in ok)
    rss = sorted(float(r["peak_rss_mb"]) for r in ok)

    def pct(v: list[float], q: float) -> float:
        return v[min(len(v) - 1, int(q * len(v)))] if v else float("nan")

    print("## Type-0 generated-unit compile benchmark\n")
    print(f"- units measured: {len(rows)} (compiled OK: {len(ok)}, failed: {len(bad)}); full set: {total_units}")
    if ok:
        mean = statistics.mean(wall)
        print(f"- wall seconds per unit: median {pct(wall, .5):.1f}, p90 {pct(wall, .9):.1f}, max {wall[-1]:.1f}, mean {mean:.1f}")
        print(f"- peak RSS per unit (MB): median {pct(rss, .5):.0f}, p90 {pct(rss, .9):.0f}, max {rss[-1]:.0f}")
        print(f"- extrapolated total for {total_units} units: about {mean * total_units / 3600:.1f} CPU-hours "
              "(sample mean x unit count; the sample may not represent the largest units)")
    if bad:
        print("\nFailed units (exit codes only; compiler output is deliberately not kept):")
        for r in bad:
            print(f"- {r['unit']}: exit {r['exit']}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[2:], int(sys.argv[1])))
