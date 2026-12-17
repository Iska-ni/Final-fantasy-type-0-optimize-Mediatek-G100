"""Tests for tools/iso_inspect.py using a tiny synthetic ISO9660 image.

The image holds invented bytes only; no commercial data is used.
"""

import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import iso_inspect  # noqa: E402

S = 2048


def dir_record(name: bytes, lba: int, size: int, is_dir: bool) -> bytes:
    rec = bytearray(33 + len(name))
    rec[0] = len(rec) + (len(rec) & 1)
    rec = rec.ljust(rec[0], b"\x00")
    struct.pack_into("<I", rec, 2, lba)
    struct.pack_into("<I", rec, 10, size)
    rec[25] = 2 if is_dir else 0
    rec[32] = len(name)
    rec[33 : 33 + len(name)] = name
    return bytes(rec)


def make_sfo(entries: dict) -> bytes:
    keys = b""
    datas = b""
    idx = b""
    for k, v in entries.items():
        raw = v.encode() + b"\x00"
        idx += struct.pack("<HHIII", len(keys), 0x0204, len(raw), len(raw), len(datas))
        keys += k.encode() + b"\x00"
        datas += raw
    key_off = 20 + len(idx)
    data_off = key_off + len(keys)
    head = b"\x00PSF" + struct.pack("<IIII", 0x101, key_off, data_off, len(entries))
    return head + idx + keys + datas


def build_iso(files: dict) -> bytes:
    """files: {'PSP_GAME/PARAM.SFO': bytes, ...} with one level of directories."""
    dirs = sorted({p.split("/")[0] for p in files if "/" in p})
    # layout: 16 system, 16 PVD, 17 terminator, 18 root dir, then one sector per dir, then files
    lba = 18
    root_lba = lba
    lba += 1
    dir_lba = {}
    for d in dirs:
        dir_lba[d] = lba
        lba += 1
    file_lba = {}
    for p, data in files.items():
        file_lba[p] = lba
        lba += max(1, -(-len(data) // S))
    img = bytearray(lba * S)
    pvd = bytearray(S)
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[8:40] = b"PSP GAME".ljust(32)
    pvd[40:72] = b"TESTVOL".ljust(32)
    struct.pack_into("<I", pvd, 80, lba)
    pvd[156:190] = dir_record(b"\x00", root_lba, S, True)[:34].ljust(34, b"\x00")
    img[16 * S : 17 * S] = pvd

    root = b"".join(dir_record(b"\x00", root_lba, S, True) for _ in range(0))
    root += dir_record(b"\x00", root_lba, S, True) + dir_record(b"\x01", root_lba, S, True)
    for d in dirs:
        root += dir_record(d.encode(), dir_lba[d], S, True)
    for p, data in files.items():
        if "/" not in p:
            root += dir_record(p.encode() + b";1", file_lba[p], len(data), False)
    img[root_lba * S : root_lba * S + len(root)] = root
    for d in dirs:
        body = dir_record(b"\x00", dir_lba[d], S, True) + dir_record(b"\x01", root_lba, S, True)
        for p, data in files.items():
            if p.startswith(d + "/"):
                body += dir_record(p.split("/", 1)[1].encode() + b";1", file_lba[p], len(data), False)
        img[dir_lba[d] * S : dir_lba[d] * S + len(body)] = body
    for p, data in files.items():
        img[file_lba[p] * S : file_lba[p] * S + len(data)] = data
    return bytes(img)


def fake_elf(e_type: int) -> bytes:
    h = bytearray(52)
    h[:4] = b"\x7fELF"
    h[4] = 1
    h[5] = 1
    struct.pack_into("<HH", h, 16, e_type, 8)
    struct.pack_into("<I", h, 24, 0x1234)
    return bytes(h)


class IsoInspectTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        files = {
            "PSP_GAME/PARAM.SFO": make_sfo({"DISC_ID": "TEST00000", "TITLE": "Synthetic"}),
            "PSP_GAME/SYSDIR/BOOT.BIN": b"~PSPxxxx",
            "UMD_DATA.BIN": b"TEST-00000|0000000000|0001|G",
        }
        # The synthetic builder supports one directory level only.
        files["PSP_GAME/BOOT.BIN"] = files.pop("PSP_GAME/SYSDIR/BOOT.BIN")
        files["PSP_GAME/EBOOT.ELF"] = fake_elf(0xFFA0)
        self.path = Path(self.tmp.name) / "t.iso"
        self.path.write_bytes(build_iso(files))

    def test_identity_and_sfo(self) -> None:
        report = iso_inspect.inspect(self.path, do_hash=True)
        self.assertEqual(report["volume_id"], "TESTVOL")
        self.assertEqual(report["umd_data_bin"], "TEST-00000|0000000000|0001|G")
        self.assertIn("image_sha256", report)
        names = {f["path"] for f in report["files"]}
        self.assertIn("UMD_DATA.BIN", names)
        self.assertEqual(report["param_sfo"]["DISC_ID"], "TEST00000")
        self.assertEqual(report["param_sfo"]["TITLE"], "Synthetic")
        boot = next(f for f in report["files"] if f["path"] == "PSP_GAME/BOOT.BIN")
        self.assertTrue(boot["executable_probe"]["kind"].startswith("encrypted"))

    def test_sfo_parser(self) -> None:
        sfo = iso_inspect.parse_sfo(make_sfo({"DISC_ID": "ABC", "TITLE": "X"}))
        self.assertEqual(sfo, {"DISC_ID": "ABC", "TITLE": "X"})

    def test_sfo_rejects_bad_magic(self) -> None:
        with self.assertRaises(iso_inspect.IsoError):
            iso_inspect.parse_sfo(b"not an sfo at all, long enough......")

    def test_executable_probe(self) -> None:
        self.assertEqual(iso_inspect.describe_executable(b"~PSP1234")["kind"].split()[0], "encrypted")
        self.assertTrue(iso_inspect.describe_executable(fake_elf(0xFFA0))["is_psp_prx"])
        self.assertFalse(iso_inspect.describe_executable(fake_elf(2))["is_psp_prx"])
        self.assertEqual(iso_inspect.describe_executable(b"\x00PBPxxxx")["kind"], "PBP container")

    def test_rejects_non_iso_and_cso(self) -> None:
        bad = Path(self.tmp.name) / "bad.iso"
        bad.write_bytes(b"\x00" * (20 * S))
        with self.assertRaises(iso_inspect.IsoError):
            iso_inspect.inspect(bad, do_hash=False)
        cso = Path(self.tmp.name) / "x.cso"
        cso.write_bytes(b"CISO" + b"\x00" * 100)
        with self.assertRaises(iso_inspect.IsoError):
            iso_inspect.inspect(cso, do_hash=False)

    def test_reference_comparison(self) -> None:
        report = iso_inspect.inspect(self.path, do_hash=True)
        ref = {"name": "synthetic", "files": [{"path": "UMD_DATA.BIN", "size": len(b"TEST-00000|0000000000|0001|G")},
                                              {"path": "GONE.BIN", "size": 1}]}
        ref_path = Path(self.tmp.name) / "ref.json"
        ref_path.write_text(json.dumps(ref))
        cmp = iso_inspect.compare_reference(report, ref_path)
        self.assertEqual(cmp["identical"], 1)
        self.assertEqual(cmp["missing_from_image"], ["GONE.BIN"])



class IsoExtractTests(unittest.TestCase):
    def test_extract_roundtrip(self) -> None:
        import hashlib

        import iso_extract

        payload = bytes(range(256)) * 40
        with tempfile.TemporaryDirectory() as d:
            iso = Path(d) / "x.iso"
            iso.write_bytes(build_iso({"PSP_GAME/SYSDIR/EBOOT.BIN": payload, "UMD_DATA.BIN": b"x"}))
            out = Path(d) / "o" / "EBOOT.BIN"
            digest = iso_extract.extract(iso, "PSP_GAME/SYSDIR/EBOOT.BIN", out)
            self.assertEqual(out.read_bytes(), payload)
            self.assertEqual(digest, hashlib.sha256(payload).hexdigest())
            with self.assertRaises(iso_inspect.IsoError):
                iso_extract.extract(iso, "PSP_GAME/SYSDIR/EBOOT.BIN", out)
            with self.assertRaises(iso_inspect.IsoError):
                iso_extract.extract(iso, "NOPE.BIN", Path(d) / "n.bin")


if __name__ == "__main__":
    unittest.main()
