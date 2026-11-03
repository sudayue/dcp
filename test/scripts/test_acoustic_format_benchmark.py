#!/usr/bin/env python3
"""验证 p50/p95 稳定退化、吞吐门槛和成对测量的完整性。"""
import copy
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "FastAcoustic/performance"))
from run_format_benchmark import evaluate_gate, merge_record_report


def report():
    samples = []
    prepared = []
    for case, size in (("small", 120), ("large", 2 * 1024 * 1024), ("multiple", 2 * 1024 * 1024)):
        for trial in (1, 2, 3):
            for implementation in ("baseline", "dar1"):
                samples.append({"case": case, "round": trial, "implementation": implementation,
                                "logical_tl_bytes": size,
                                **{phase: {"p50_ms": 1.0, "p95_ms": 2.0}
                                   for phase in ("encode", "decode", "total")}})
                if case == "multiple":
                    prepared.append({"round": trial, "implementation": implementation,
                                     "logical_tl_bytes": size, "prepare": {"p50_ms": 1.0, "p95_ms": 2.0}})
    return {"samples": samples, "preparation_samples": prepared}


def slow(value, case, phase, quantile, trials):
    for row in value["samples"]:
        if row["case"] == case and row["implementation"] == "dar1" and row["round"] in trials:
            row[phase][quantile] *= 1.06


def record_samples():
    return [{"round": trial, "case": case, "implementation": implementation,
             **{phase: {"p50_ms": .001, "p95_ms": .002}
                for phase in ("context", "prepare", "encode", "decode", "total")}}
            for trial in (1, 2, 3) for case in ("events", "arrivals")
            for implementation in ("baseline", "dar1")]


class GateDecisionTest(unittest.TestCase):
    def test_small_both_quantiles_reported_without_failing_throughput_gate(self):
        value = report()
        slow(value, "small", "decode", "p50_ms", (1, 2, 3))
        slow(value, "small", "decode", "p95_ms", (1, 2, 3))
        result = evaluate_gate(value)
        self.assertTrue(result["gate_passed"])
        self.assertEqual(result["gated_regressions"], [])
        self.assertEqual({row["quantile"] for row in result["ungated_small_regressions"]}, {"p50", "p95"})

    def test_two_large_p50_regressions_fail(self):
        value = report()
        slow(value, "large", "decode", "p50_ms", (1, 3))
        result = evaluate_gate(value)
        self.assertFalse(result["gate_passed"])
        self.assertEqual(result["gated_regressions"][0]["rounds_over_5_percent"], [1, 3])

    def test_two_large_p95_regressions_fail_even_when_p50_passes(self):
        value = report()
        slow(value, "large", "encode", "p95_ms", (1, 2))
        result = evaluate_gate(value)
        self.assertFalse(result["gate_passed"])
        self.assertEqual(result["gated_regressions"][0]["quantile"], "p95")

    def test_single_p95_regression_is_isolated(self):
        value = report()
        slow(value, "large", "total", "p95_ms", (3,))
        result = evaluate_gate(value)
        self.assertTrue(result["gate_passed"])
        self.assertEqual(result["isolated_regressions"][0]["rounds_over_5_percent"], [3])

    def test_exact_five_percent_is_not_over_threshold(self):
        value = report()
        for row in value["samples"]:
            if row["case"] == "large" and row["implementation"] == "dar1":
                row["total"]["p50_ms"] = 1.05
        self.assertTrue(evaluate_gate(value)["gate_passed"])

    def test_exactly_one_mebibyte_is_gated(self):
        value = report()
        for row in value["samples"]:
            if row["case"] == "large":
                row["logical_tl_bytes"] = 1024 * 1024
        slow(value, "large", "encode", "p50_ms", (1, 2))
        self.assertFalse(evaluate_gate(value)["gate_passed"])

    def test_large_preparation_p95_regressions_fail(self):
        value = report()
        for row in value["preparation_samples"]:
            if row["implementation"] == "dar1" and row["round"] in (1, 3):
                row["prepare"]["p95_ms"] = 2.12
        result = evaluate_gate(value)
        self.assertFalse(result["gate_passed"])
        self.assertEqual(result["gated_regressions"][0]["phase"], "prepare")

    def test_same_case_must_keep_same_logical_bytes(self):
        value = report()
        value["samples"][0]["logical_tl_bytes"] = 121
        with self.assertRaisesRegex(ValueError, "逻辑 TL 字节数不一致"):
            evaluate_gate(value)

    def test_empty_samples_rejected(self):
        value = report()
        value["samples"] = []
        with self.assertRaisesRegex(ValueError, "样本不能为空"):
            evaluate_gate(value)

    def test_missing_baseline_pair_rejected(self):
        value = report()
        value["samples"].pop(0)
        with self.assertRaisesRegex(ValueError, "成对样本"):
            evaluate_gate(value)

    def test_missing_quantile_rejected(self):
        value = report()
        del value["samples"][0]["decode"]["p95_ms"]
        with self.assertRaisesRegex(ValueError, "成对分位数"):
            evaluate_gate(value)

    def test_historical_json_samples_do_not_affect_binary_throughput_gate(self):
        value = report()
        value["json_samples"] = [{"implementation": "json", "encode": {"p50_ms": 1000, "p95_ms": 2000}}]
        self.assertTrue(evaluate_gate(value)["gate_passed"])

    def test_record_retest_preserves_exact_tl_samples_and_reference(self):
        value = report()
        value["rounds"] = 3
        before = copy.deepcopy(value)
        result = merge_record_report(value, record_samples(), {"source_sha256": "fixed"})
        self.assertEqual(value, before)
        self.assertEqual(result["samples"], before["samples"])
        self.assertEqual(result["preparation_samples"], before["preparation_samples"])
        self.assertTrue(result["record_prepare_in_total"])
        self.assertEqual(result["record_reference"]["source_sha256"], "fixed")

    def test_record_retest_labels_preserved_json_samples_as_history(self):
        value = report()
        value["rounds"] = 3
        value["json_samples"] = [{"implementation": "json", "bytes": 1234}]
        before = copy.deepcopy(value)
        result = merge_record_report(value, record_samples(), {})
        self.assertEqual(value, before)
        self.assertNotIn("json_samples", result)
        self.assertEqual(result["historical_json_samples"], before["json_samples"])

    def test_record_retest_rejects_retired_json_implementation(self):
        value = report()
        value["rounds"] = 3
        rows = record_samples()
        extra = copy.deepcopy(rows[0])
        extra["implementation"] = "json"
        rows.append(extra)
        with self.assertRaisesRegex(ValueError, "配对"):
            merge_record_report(value, rows, {})

    def test_record_retest_cannot_hide_original_tl_failure(self):
        value = report()
        value["rounds"] = 3
        slow(value, "large", "encode", "p95_ms", (1, 2))
        self.assertFalse(merge_record_report(value, record_samples(), {})["gate_passed"])

    def test_record_retest_rejects_missing_pairs(self):
        value = report()
        value["rounds"] = 3
        with self.assertRaisesRegex(ValueError, "配对"):
            merge_record_report(value, record_samples()[:-1], {})

    def test_record_retest_rejects_missing_prepare_measurement(self):
        value = report()
        value["rounds"] = 3
        rows = record_samples()
        del rows[0]["prepare"]
        with self.assertRaisesRegex(ValueError, "分段"):
            merge_record_report(value, rows, {})

    def test_records_only_cli_requires_reference_before_side_effects(self):
        script = Path(__file__).resolve().parents[1] / "FastAcoustic/performance/run_format_benchmark.py"
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory) / "must-not-exist"
            value = subprocess.run([sys.executable, "-B", str(script), "--records-only", "--run-only",
                                    "--output", str(target)], capture_output=True, text=True)
            self.assertEqual(value.returncode, 2)
            self.assertIn("reference-summary", value.stderr)
            self.assertFalse(target.exists())

    def test_evaluation_does_not_mutate_raw_report(self):
        value = report()
        before = copy.deepcopy(value)
        evaluate_gate(value)
        self.assertEqual(value, before)


if __name__ == "__main__":
    unittest.main()
