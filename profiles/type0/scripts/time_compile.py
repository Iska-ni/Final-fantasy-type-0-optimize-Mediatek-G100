#!/usr/bin/env python3
"""Times the compilation of generated translation units, one process per unit.

Records only: unit index, wall seconds, CPU seconds, peak RSS and the compiler exit code.
Compiler output is discarded on purpose: diagnostics quote generated (game-derived) source lines,
and this script is meant to run where logs must not contain game code.

    time_compile.py --cxx CLANG++ --gen DIR --include DIR [--shard I --shards N --limit K]
                    [--flags "-O1 -std=c++20"] --out timing.csv
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def run_one(cxx: str, flags: list[str], includes: list[str], src: Path, obj: Path) -> tuple[float, float, float, int]:
    cmd = [cxx, *flags, *[f"-I{i}" for i in includes], "-c", str(src), "-o", str(obj)]
    start = time.monotonic()
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    _, status, usage = os.wait4(proc.pid, 0)
    wall = time.monotonic() - start
    code = os.waitstatus_to_exitcode(status)
    proc.returncode = code  # reaped by wait4
    return wall, usage.ru_utime + usage.ru_stime, usage.ru_maxrss / 1024.0, code  # ru_maxrss is KiB on Linux


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cxx", required=True)
    ap.add_argument("--gen", type=Path, required=True)
    ap.add_argument("--include", action="append", default=[], help="extra include dir (repeatable)")
    ap.add_argument("--flags", default="-O1 -std=c++20")
    ap.add_argument("--shard", type=int, default=0)
    ap.add_argument("--shards", type=int, default=1)
    ap.add_argument("--limit", type=int, default=0, help="max units for this shard (0 = all)")
    ap.add_argument("--out", type=Path, required=True)
    a = ap.parse_args()

    units = sorted(a.gen.glob("generated_unit_*.cpp"))
    if not units:
        print("no generated units found", file=sys.stderr)
        return 2
    mine = [u for i, u in enumerate(units) if i % a.shards == a.shard]
    if a.limit:
        mine = mine[: a.limit]
    includes = [str(a.gen), *a.include]
    failures = 0
    with tempfile.TemporaryDirectory() as tmp, open(a.out, "w") as out:
        out.write("unit,bytes,wall_s,cpu_s,peak_rss_mb,exit\n")
        for u in mine:
            wall, cpu, rss, code = run_one(a.cxx, a.flags.split(), includes, u, Path(tmp) / "u.o")
            failures += code != 0
            out.write(f"{u.stem},{u.stat().st_size},{wall:.1f},{cpu:.1f},{rss:.0f},{code}\n")
            out.flush()
            print(f"{u.stem}: {wall:.1f}s {rss:.0f}MB exit={code}", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
