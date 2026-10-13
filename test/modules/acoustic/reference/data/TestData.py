#!/usr/bin/env python3
"""隔离生成器的缺测差异、身份失败和严格预期编码合同。"""

import argparse
import io
import json
import os
from pathlib import Path
import tempfile
import unittest

from GenerateData import finite_json, identity, process_column, verify_identity, write_json


class DataContractTest(unittest.TestCase):
    def test_fio_truncates_first_negative(self):
        result = process_column([1470.0, -7.0, 1490.0], "FIO", "legacy1")
        self.assertEqual(result, {"maxDepthCount": 1, "values": [1470.0, 1470.0, 1470.0]})

    def test_global_keeps_both_negative_values_without_nan(self):
        raw = [1470.0, -7.0, -32000.0]
        self.assertEqual(process_column(raw, "OPENSOURCE", "legacy1"), {"maxDepthCount": 3, "values": raw})

    def test_global_nan_after_negative_fills_1500(self):
        result = process_column([-7.0, float("nan"), 1490.0], "OPENSOURCE", "legacy1")
        self.assertEqual(result, {"maxDepthCount": 1, "values": [-7.0, 1500.0, 1500.0]})

    def test_top_nan_uses_standard_speed(self):
        for source in ["FIO", "OPENSOURCE"]:
            self.assertEqual(process_column([float("nan"), 1490.0], source, "legacy1"),
                             {"maxDepthCount": 0, "values": [1500.0, 1500.0]})

    def test_flat_keeps_minus_seven_but_truncates_minus_32000(self):
        self.assertEqual(process_column([1470.0, -7.0, 1490.0], "FIO", "currentFlat")["maxDepthCount"], 3)
        self.assertEqual(process_column([1470.0, -32000.0, 1490.0], "OPENSOURCE", "currentFlat"),
                         {"maxDepthCount": 1, "values": [1470.0, 1470.0, 1470.0]})

    def test_strict_json_uses_explicit_nan_string(self):
        self.assertEqual(json.loads(json.dumps(finite_json({"values": [float("nan"), float("inf")]}), allow_nan=False)),
                         {"values": ["NaN", "Infinity"]})

    def test_unchanged_identity_passes(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "input.nc"
            path.write_bytes(b"same")
            verify_identity(identity(path, include_hash=True))

    def test_same_size_content_change_fails_even_if_mtime_restored(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "input.nc"
            path.write_bytes(b"old!")
            before = identity(path, include_hash=True)
            path.write_bytes(b"new!")
            os.utime(path, ns=(path.stat().st_atime_ns, before["mtimeNs"]))
            self.assertEqual(identity(path)["size"], before["size"])
            with self.assertRaisesRegex(RuntimeError, "DatasetChanged"):
                verify_identity(before)

    def test_replacement_same_content_changes_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "input.nc"
            path.write_bytes(b"same")
            before = identity(path, include_hash=True)
            other = path.with_suffix(".replacement")
            other.write_bytes(b"same")
            other.replace(path)
            with self.assertRaisesRegex(RuntimeError, "DatasetChanged"):
                verify_identity(before)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence", type=Path, required=True)
    args = parser.parse_args()
    log, summary = args.evidence.with_suffix(".log"), args.evidence.with_suffix(".json")
    if log.exists() or summary.exists():
        raise RuntimeError("证据已存在，请指定新前缀")
    stream = io.StringIO()
    result = unittest.TextTestRunner(stream=stream, verbosity=2).run(unittest.defaultTestLoader.loadTestsFromTestCase(DataContractTest))
    log.write_text(stream.getvalue(), encoding="utf-8")
    write_json(summary, {"testCount": result.testsRun, "failureCount": len(result.failures),
                        "errorCount": len(result.errors), "exitCode": 0 if result.wasSuccessful() else 1})
    print(stream.getvalue(), end="")
    raise SystemExit(0 if result.wasSuccessful() else 1)
