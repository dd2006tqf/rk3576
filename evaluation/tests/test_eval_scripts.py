#!/usr/bin/env python3
"""evaluation 脚本的自测（不需要硬件、不需要 iv_eval 二进制）。

运行:
    cd ~/projects/IndustrialVision/evaluation
    python3 -m unittest discover -s tests -v
"""
import csv
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

EVAL = Path(__file__).resolve().parents[1]


def make_png(path, w, h, value=128):
    """用标准库写一个 w×h 的灰度 PNG（无第三方依赖）。"""
    raw = b"".join(b"\x00" + bytes([value]) * w for _ in range(h))

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw))
    png += chunk(b"IEND", b"")
    Path(path).write_bytes(png)


class MakeManifestTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="evtest-"))
        (self.tmp / "images").mkdir()
        shutil.copy(EVAL / "make_manifest.py", self.tmp / "make_manifest.py")
        self.script = self.tmp / "make_manifest.py"

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def write_gt(self, rows):
        with open(self.tmp / "ground_truth.csv", "w", encoding="utf-8", newline="") as f:
            w = csv.writer(f)
            w.writerow(["sample_id", "part_id", "piece_id", "spec", "label", "note"])
            w.writerows(rows)

    def run_manifest(self):
        return subprocess.run([sys.executable, str(self.script)], capture_output=True, text=True, cwd=self.tmp)

    def test_valid_manifest_has_only_three_fields_and_unique_ids(self):
        make_png(self.tmp / "images" / "S1.png", 1280, 720)
        make_png(self.tmp / "images" / "S2.png", 1280, 720)
        self.write_gt([
            ["S1", "P1-r1", "P1", "small", "OK", ""],
            ["S2", "P1-r2", "P1", "small", "OK", ""],
        ])
        r = self.run_manifest()
        self.assertEqual(r.returncode, 0, r.stderr)
        m = json.loads((self.tmp / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(len(m), 2)
        self.assertEqual(set(m[0]), {"part_id", "sample_id", "image"})
        self.assertEqual(m[0]["image"], "images/S1.png")

    def test_duplicate_part_id_rejected(self):
        make_png(self.tmp / "images" / "S1.png", 1280, 720)
        make_png(self.tmp / "images" / "S2.png", 1280, 720)
        self.write_gt([
            ["S1", "P1", "P1", "small", "OK", ""],
            ["S2", "P1", "P1", "small", "OK", ""],
        ])
        r = self.run_manifest()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("part_id 重复", r.stderr)

    def test_missing_image_and_wrong_size_rejected(self):
        self.write_gt([["S9", "P9", "P9", "small", "OK", ""]])
        r = self.run_manifest()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("缺图片", r.stderr)

        make_png(self.tmp / "images" / "S9.png", 640, 480)
        r = self.run_manifest()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("1280x720", r.stderr)


class AnalyzeTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="evtest-"))
        for d in range(1, 5):
            (self.tmp / "run" / str(d)).mkdir(parents=True)

        def rec(d, sid, dec, reason="", trig=None, extra=None):
            rules = {"triggered": trig or []}
            if extra:
                rules.update(extra)
            obj = {
                "directory": str(d), "sample_id": sid, "part_id": "P",
                "decision": dec, "reason": reason,
                "evidence": {"quality": {}, "rules": rules},
            }
            (self.tmp / "run" / str(d) / "record.json").write_text(json.dumps(obj), encoding="utf-8")

        rec(1, "S1", "OK")
        rec(2, "S2", "NG", "疑似划痕", ["scratch"], {"scratch": {"score": 10, "threshold": 0}})
        rec(3, "S3", "NG", "贯通缺口", ["chip"], {"chip": {"method": "through_notch"}})
        rec(4, "S4", "REVIEW", "blur")
        (self.tmp / "run" / "run.json").write_text(
            json.dumps({"run_id": "t", "package": "pkg", "complete": True}), encoding="utf-8")
        (self.tmp / "gt.csv").write_text(
            "sample_id,part_id,piece_id,spec,label,note\n"
            "S1,P1-r1,P1,small,OK,\n"
            "S2,P1-r2,P1,small,scratch,\n"
            "S3,P2-r1,P2,large,through_notch,\n"
            "S4,P3-r1,P3,large,OK,\n", encoding="utf-8")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_report_contains_matrix_and_safety_metrics(self):
        r = subprocess.run(
            [sys.executable, str(EVAL / "analyze.py"), str(self.tmp / "run"), str(self.tmp / "gt.csv")],
            capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        for needle in [
            "判定矩阵", "| OK | 1 | 0 | 1 | 0 | 2 |", "漏检（判 OK）0/2 (0.0%)",
            "| scratch | 1/1 (100.0%) | 0/2 (0.0%) |", "| chip | 1/1 (100.0%) | 0/2 (0.0%) |",
            "P1: OK/NG → 一致 1/2",
        ]:
            self.assertIn(needle, r.stdout)


if __name__ == "__main__":
    unittest.main()
