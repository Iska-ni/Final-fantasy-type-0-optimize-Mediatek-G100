#!/usr/bin/env python3
"""Read-only inspector for a PSP UMD ISO9660 image (Final Fantasy Type-0 profile).

Reports what is actually in the image and makes no assumption about product IDs:

  * ISO9660 volume identity and directory tree (with file sizes and LBAs)
  * PSP_GAME/PARAM.SFO entries (DISC_ID, TITLE, versions, ...) and UMD_DATA.BIN
  * the magic and, for ELF/PRX files, the basic header facts of every executable
    candidate (EBOOT.BIN, BOOT.BIN, *.PRX, ...)
  * SHA-256 of every file (optional; use --no-hash for a fast structural pass)
  * an optional comparison against a reference listing supplied by the user

It never writes into the image, never extracts game data and never prints file
contents. Its output (JSON/Markdown) holds names, sizes, offsets and hashes only,
which is what DISC_AUDIT.md is made from.

Usage:
    iso_inspect.py IMAGE.iso [--json out.json] [--markdown out.md] [--no-hash]
                             [--reference reference_listing.json]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Iterator, List, Optional

SECTOR = 2048
EXEC_SUFFIXES = (".BIN", ".PRX", ".ELF", ".PBP")
MAX_DEPTH = 32
MAX_DIR_BYTES = 64 * 1024 * 1024


class IsoError(Exception):
    pass


@dataclass
class Entry:
    path: str
    lba: int
    size: int
    directory: bool


@dataclass
class IsoImage:
    path: Path
    size_bytes: int = 0
    volume_id: str = ""
    system_id: str = ""
    volume_blocks: int = 0
    entries: Dict[str, Entry] = field(default_factory=dict)

    def __post_init__(self) -> None:
        self._fh = open(self.path, "rb")
        try:
            self.size_bytes = self.path.stat().st_size
            magic = self._read_abs(0, 4)
            if magic == b"CISO" or magic == b"ZISO":
                raise IsoError(
                    f"{magic.decode()} compressed image detected. Provide a plain ISO9660 "
                    "image; this tool does not decompress CSO/ZSO."
                )
            self._parse_pvd()
        except BaseException:
            self._fh.close()
            raise

    def close(self) -> None:
        self._fh.close()

    def _read_abs(self, offset: int, length: int) -> bytes:
        self._fh.seek(offset)
        return self._fh.read(length)

    def read(self, entry: Entry, offset: int = 0, length: Optional[int] = None) -> bytes:
        if entry.directory:
            raise IsoError(f"{entry.path} is a directory")
        remaining = entry.size - offset
        length = remaining if length is None else min(length, remaining)
        if length <= 0:
            return b""
        return self._read_abs(entry.lba * SECTOR + offset, length)

    def _parse_pvd(self) -> None:
        pvd = self._read_abs(16 * SECTOR, SECTOR)
        if len(pvd) < SECTOR or pvd[0] != 1 or pvd[1:6] != b"CD001":
            raise IsoError("No ISO9660 primary volume descriptor at sector 16")
        self.system_id = pvd[8:40].decode("ascii", "replace").strip()
        self.volume_id = pvd[40:72].decode("ascii", "replace").strip()
        self.volume_blocks = struct.unpack_from("<I", pvd, 80)[0]
        root = pvd[156:190]
        lba = struct.unpack_from("<I", root, 2)[0]
        size = struct.unpack_from("<I", root, 10)[0]
        self.entries[""] = Entry("", lba, size, True)
        self._scan(lba, size, "", 0)

    def _scan(self, lba: int, size: int, prefix: str, depth: int) -> None:
        if depth > MAX_DEPTH:
            raise IsoError("Directory nesting too deep")
        if size > MAX_DIR_BYTES:
            raise IsoError("Directory record is implausibly large")
        data = self._read_abs(lba * SECTOR, size)
        pos = 0
        while pos < len(data):
            rec_len = data[pos]
            if rec_len == 0:
                pos = (pos // SECTOR + 1) * SECTOR
                continue
            if pos + rec_len > len(data):
                break
            e_lba = struct.unpack_from("<I", data, pos + 2)[0]
            e_size = struct.unpack_from("<I", data, pos + 10)[0]
            flags = data[pos + 25]
            name_len = data[pos + 32]
            raw = data[pos + 33 : pos + 33 + name_len]
            pos += rec_len
            if raw in (b"\x00", b"\x01"):
                continue
            name = raw.decode("ascii", "replace").split(";")[0]
            full = f"{prefix}/{name}" if prefix else name
            is_dir = bool(flags & 2)
            self.entries[full.upper()] = Entry(full, e_lba, e_size, is_dir)
            if is_dir:
                self._scan(e_lba, e_size, full, depth + 1)

    def find(self, path: str) -> Optional[Entry]:
        return self.entries.get(path.strip("/").upper())

    def files(self) -> Iterator[Entry]:
        for key in sorted(self.entries):
            e = self.entries[key]
            if key and not e.directory:
                yield e


def parse_sfo(data: bytes) -> Dict[str, object]:
    if len(data) < 20 or data[:4] != b"\x00PSF":
        raise IsoError("PARAM.SFO has no \\0PSF magic")
    key_off, data_off, count = struct.unpack_from("<III", data, 8)
    out: Dict[str, object] = {}
    for i in range(count):
        base = 20 + i * 16
        if base + 16 > len(data):
            break
        k_off, fmt, length, _max, d_off = struct.unpack_from("<HHIII", data, base)
        k_start = key_off + k_off
        k_end = data.index(b"\x00", k_start)
        key = data[k_start:k_end].decode("ascii", "replace")
        raw = data[data_off + d_off : data_off + d_off + length]
        if fmt == 0x0404:
            out[key] = struct.unpack_from("<I", raw, 0)[0] if len(raw) >= 4 else None
        else:
            out[key] = raw.split(b"\x00")[0].decode("utf-8", "replace")
    return out


def describe_executable(head: bytes) -> Dict[str, object]:
    """Classify a file by magic only. No decryption is attempted."""
    info: Dict[str, object] = {"magic": head[:4].hex()}
    if head[:4] == b"~PSP":
        info["kind"] = "encrypted ~PSP module (needs external decryption)"
    elif head[:4] == b"\x00PBP":
        info["kind"] = "PBP container"
    elif head[:4] == b"\x7fELF" and len(head) >= 52:
        e_type, machine = struct.unpack_from("<HH", head, 16)
        entry = struct.unpack_from("<I", head, 24)[0]
        info["kind"] = "ELF"
        info["elf_type"] = hex(e_type)
        info["machine"] = machine
        info["entry"] = hex(entry)
        info["is_psp_prx"] = e_type == 0xFFA0
    else:
        info["kind"] = "other/unknown"
    return info


def sha256_entry(img: IsoImage, e: Entry) -> str:
    h = hashlib.sha256()
    done = 0
    while done < e.size:
        chunk = img.read(e, done, 1 << 22)
        if not chunk:
            raise IsoError(f"Short read in {e.path}")
        h.update(chunk)
        done += len(chunk)
    return h.hexdigest()


def inspect(path: Path, do_hash: bool) -> Dict[str, object]:
    img = IsoImage(path)
    try:
        report: Dict[str, object] = {
            "image": path.name,
            "image_size_bytes": img.size_bytes,
            "volume_id": img.volume_id,
            "system_id": img.system_id,
            "volume_blocks": img.volume_blocks,
            "volume_bytes_declared": img.volume_blocks * SECTOR,
        }
        if img.size_bytes < img.volume_blocks * SECTOR:
            report["warning_truncated"] = True
        if do_hash:
            h = hashlib.sha256()
            with open(path, "rb") as fh:
                for chunk in iter(lambda: fh.read(1 << 22), b""):
                    h.update(chunk)
            report["image_sha256"] = h.hexdigest()

        sfo_entry = img.find("PSP_GAME/PARAM.SFO")
        if sfo_entry:
            report["param_sfo_raw_sha256"] = hashlib.sha256(img.read(sfo_entry)).hexdigest()
            report["param_sfo"] = parse_sfo(img.read(sfo_entry))
        else:
            report["param_sfo"] = None
        umd = img.find("UMD_DATA.BIN")
        if umd:
            report["umd_data_bin"] = img.read(umd).split(b"\x00")[0].decode("ascii", "replace")
        else:
            report["umd_data_bin"] = None

        files: List[Dict[str, object]] = []
        for e in img.files():
            row: Dict[str, object] = {"path": e.path, "lba": e.lba, "size": e.size}
            if e.path.upper().endswith(EXEC_SUFFIXES) and e.size >= 4:
                row["executable_probe"] = describe_executable(img.read(e, 0, 64))
            if do_hash:
                row["sha256"] = sha256_entry(img, e)
            files.append(row)
        report["files"] = files
        report["file_count"] = len(files)
        report["total_file_bytes"] = sum(int(f["size"]) for f in files)
        return report
    finally:
        img.close()


def compare_reference(report: Dict[str, object], ref_path: Path) -> Dict[str, object]:
    """Reference format: {"name": str, "files": [{"path": str, "size": int, "sha256": str?}]}"""
    ref = json.loads(ref_path.read_text())
    have = {str(f["path"]).upper(): f for f in report["files"]}  # type: ignore[index]
    want = {str(f["path"]).upper(): f for f in ref["files"]}
    same, size_diff, hash_diff, missing = [], [], [], []
    for key, r in want.items():
        f = have.get(key)
        if f is None:
            missing.append(r["path"])
        elif f["size"] != r["size"]:
            size_diff.append(r["path"])
        elif "sha256" in r and "sha256" in f and r["sha256"] != f["sha256"]:
            hash_diff.append(r["path"])
        else:
            same.append(r["path"])
    return {
        "reference": ref.get("name", ref_path.name),
        "identical": len(same),
        "size_differs": size_diff,
        "hash_differs": hash_diff,
        "missing_from_image": missing,
        "only_in_image": sorted(f["path"] for k, f in have.items() if k not in want),
    }


def to_markdown(report: Dict[str, object]) -> str:
    lines = ["# Image inspection (generated)", ""]
    for k in ("image", "image_size_bytes", "volume_id", "system_id", "volume_bytes_declared", "image_sha256"):
        if k in report:
            lines.append(f"- {k}: `{report[k]}`")
    lines.append(f"- UMD_DATA.BIN: `{report.get('umd_data_bin')}`")
    sfo = report.get("param_sfo")
    lines += ["", "## PARAM.SFO", ""]
    if sfo:
        for k, v in sfo.items():  # type: ignore[union-attr]
            lines.append(f"- {k}: `{v}`")
    else:
        lines.append("PSP_GAME/PARAM.SFO not found.")
    lines += ["", "## Files", "", "| path | size | probe | sha256 |", "| --- | ---: | --- | --- |"]
    for f in report["files"]:  # type: ignore[union-attr]
        probe = f.get("executable_probe", {}).get("kind", "")
        lines.append(f"| {f['path']} | {f['size']} | {probe} | {f.get('sha256', '')} |")
    if "reference_comparison" in report:
        lines += ["", "## Reference comparison", "", "```json", json.dumps(report["reference_comparison"], indent=2), "```"]
    return "\n".join(lines) + "\n"


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", type=Path)
    ap.add_argument("--json", type=Path)
    ap.add_argument("--markdown", type=Path)
    ap.add_argument("--no-hash", action="store_true", help="skip SHA-256 of image and files")
    ap.add_argument("--reference", type=Path, help="reference listing JSON to compare against")
    args = ap.parse_args(argv)
    try:
        report = inspect(args.image, not args.no_hash)
        if args.reference:
            report["reference_comparison"] = compare_reference(report, args.reference)
    except (IsoError, OSError, ValueError, struct.error) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    if args.json:
        args.json.write_text(json.dumps(report, indent=2))
    md = to_markdown(report)
    if args.markdown:
        args.markdown.write_text(md)
    if not args.json and not args.markdown:
        sys.stdout.write(md)
    return 0


if __name__ == "__main__":
    sys.exit(main())
