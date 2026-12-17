#!/usr/bin/env python3
"""Copies ONE file out of a PSP ISO onto the local machine, for local analysis only.

    iso_extract.py IMAGE.iso PSP_GAME/SYSDIR/EBOOT.BIN out/EBOOT.BIN

The extracted file is game data: keep it on your own device or in a PRIVATE repository.
Never commit it to a public repository.
"""
from __future__ import annotations

import argparse
import hashlib
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import iso_inspect  # noqa: E402


def extract(image: Path, inner: str, out: Path, force: bool = False) -> str:
    if out.exists() and not force:
        raise iso_inspect.IsoError(f"{out} exists (use --force)")
    img = iso_inspect.IsoImage(image)
    try:
        e = img.find(inner)
        if e is None or e.directory:
            raise iso_inspect.IsoError(f"{inner} not found in image")
        out.parent.mkdir(parents=True, exist_ok=True)
        h = hashlib.sha256()
        done = 0
        with open(out, "wb") as fh:
            while done < e.size:
                chunk = img.read(e, done, 1 << 22)
                if not chunk:
                    raise iso_inspect.IsoError("short read")
                fh.write(chunk)
                h.update(chunk)
                done += len(chunk)
        return h.hexdigest()
    finally:
        img.close()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", type=Path)
    ap.add_argument("inner_path")
    ap.add_argument("output", type=Path)
    ap.add_argument("--force", action="store_true")
    a = ap.parse_args()
    try:
        digest = extract(a.image, a.inner_path, a.output, a.force)
    except (iso_inspect.IsoError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(f"wrote {a.output} ({a.output.stat().st_size} bytes) sha256={digest}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
