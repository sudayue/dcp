#!/usr/bin/env python3
"""原值验收工具的非空选择、类型、关联、形状和偏差拒绝回归；不运行求解器。"""
import argparse
import copy
import hashlib
import importlib.util
import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("scenario_verify", ROOT / "VerifyScenarios.py")
VERIFY = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VERIFY)


class ScenarioToolTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fixture = json.loads((ROOT / "ToolGuardActual.json").read_text())
        cls.original = copy.deepcopy(json.loads((ROOT / "S4Expected.json").read_text())["cases"][0])
        VERIFY.exact(cls.fixture["lineage"]["s4ExpectedSha256"],
                     hashlib.sha256((ROOT / "S4Expected.json").read_bytes()).hexdigest(), "原值身份")
        # 仅选择原记录首方向，保留该方向完整物理输入和矩阵；不重建预期计算。
        cls.original["case"]["argv"][3] = "1"
        cls.original["case"]["argv"][4] = "0"
        for role in cls.original["roles"]:
            role["physicalInputs"] = role["physicalInputs"][:1]
            role["directions"] = role["directions"][:1]
        cls.original["delivered"] = cls.original["delivered"][:1]

    def assert_rejected(self, change):
        actual = copy.deepcopy(self.fixture["case"])
        change(actual)
        with self.assertRaises((ValueError, KeyError, IndexError, TypeError)):
            VERIFY.compare_case(actual, self.original, True)

    def test_actual_baseline_and_float_boundaries(self):
        self.assertEqual(VERIFY.compare_case(self.fixture["case"], self.original, True), 0)
        self.assertEqual(VERIFY.float32(-29.9), -29.899999618530273)
        self.assertEqual(VERIFY.linspace(0, 100, 4), [0, 100/3, 2*(100/3), 100])
        self.assertEqual(VERIFY.linspace(7, 11, 1), [7])

    def test_empty_unknown_duplicate_selections(self):
        for choices, names in [([], []), ([self.original], ["missing"]),
                               ([self.original], [self.original["name"], self.original["name"]]),
                               ([self.original, self.original], [])]:
            with self.subTest(names=names), self.assertRaises(ValueError):
                VERIFY.select_cases(choices, names)
        self.assertEqual(len(VERIFY.select_cases([self.original], [])), 1)

    def test_schema_and_empty_case_rejected(self):
        for payload in [{"schema":"wrong", "cases":[{}]},
                        {"schema":"s7-physical-consumer/v1", "cases":[]},
                        {"schema":"s7-physical-consumer/v1", "cases":[{},{}]}]:
            with self.subTest(payload=payload), self.assertRaises(ValueError):
                VERIFY.actual_case(payload)

    def test_nonfinite_and_bool_numbers_rejected(self):
        for value in [float("nan"), float("inf"), True]:
            with self.subTest(value=value):
                self.assert_rejected(lambda a: a["roles"][0]["directions"][0]["preparedWire"].__setitem__("frequency", value))
        with self.assertRaises(ValueError):
            VERIFY.exact(1, True, "bool")

    def test_missing_physical_shape_rejected(self):
        self.assert_rejected(lambda a: a["roles"][0]["directions"][0]["preparedWire"].pop("medium"))
        self.assert_rejected(lambda a: a["roles"][0]["directions"][0]["preparedWire"]["medium"]["soundSpeed"]["speed"].pop())

    def test_wrong_role_and_source_rejected(self):
        self.assert_rejected(lambda a: a["roles"][0].__setitem__("role", "transmit"))
        self.assert_rejected(lambda a: a["roles"][0].__setitem__("sourceDepth", 999))
        self.assert_rejected(lambda a: a["roles"][0].__setitem__("noPropagation", 0))

    def test_wrong_slot_and_bearing_rejected(self):
        self.assert_rejected(lambda a: a["roles"][0]["directions"][0].__setitem__("index", 1))
        self.assert_rejected(lambda a: a["directions"][0].__setitem__("bearing", 90))
        self.assert_rejected(lambda a: a.__setitem__("index", 1))

    def test_wrong_unit_and_unquantized_wire_rejected(self):
        self.assert_rejected(lambda a: a["roles"][0]["directions"][0]["preparedWire"]["solver"].__setitem__("attenuationUnit", 1))
        self.assert_rejected(lambda a: a["roles"][0]["directions"][0]["preparedWire"]["solver"].__setitem__("minLaunchAngle", -29.899999618530273))
        self.assert_rejected(lambda a: a["roles"][0]["directions"][0]["effectiveInput"]["solver"].__setitem__("minLaunchAngle", -29.9))

    def test_axes_and_matrix_shape_rejected(self):
        self.assert_rejected(lambda a: a["roles"][0]["directions"][0]["field"]["range"].__setitem__(1, 101))
        self.assert_rejected(lambda a: a["directions"][0]["field"]["depth"].pop())
        self.assert_rejected(lambda a: a["directions"][0]["field"]["tl"].pop())

    def test_tl_error_and_fixed_fill_rejected(self):
        rows = self.original["roles"][0]["directions"][0]["tlDbDepthRange"]
        flat = [cell for row in rows for cell in row]
        finite_index = next(i for i,v in enumerate(flat) if v not in (120,160))
        fill_index = next(i for i,v in enumerate(flat) if v == 160)
        self.assert_rejected(lambda a: a["roles"][0]["directions"][0]["field"]["tl"].__setitem__(finite_index, flat[finite_index]+0.0101))
        self.assert_rejected(lambda a: a["roles"][0]["directions"][0]["field"]["tl"].__setitem__(fill_index, 159.999))
        self.assert_rejected(lambda a: a["roles"][0]["directions"][0]["field"].__setitem__("displayThreshold", 11))



class DirectNoneToolTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        spec=importlib.util.spec_from_file_location("direct_verify",ROOT/"RunDirectComparison.py")
        cls.direct=importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.direct)
        cls.fixture=json.loads((ROOT/"ToolGuardDirectActual.json").read_text())
        VERIFY.exact(cls.fixture["lineage"]["directExpectedSha256"],
                     hashlib.sha256((ROOT/"DirectNoneExpected.json").read_bytes()).hexdigest(),"真实None原值身份")
        choices=json.loads((ROOT/"DirectNoneExpected.json").read_text())["cases"]
        cls.original=VERIFY.select_cases(choices,[cls.fixture["name"]])[0]

    def assert_rejected(self,change):
        actual=copy.deepcopy(self.fixture["actual"])
        change(actual)
        with self.assertRaises((ValueError,KeyError,IndexError,TypeError)):
            self.direct.compare(actual,self.original)

    def test_true_none_actual_baseline(self):
        self.assertEqual(self.direct.compare(self.fixture["actual"],self.original),0)

    def test_none_model_and_unit_rejected(self):
        self.assert_rejected(lambda a:a["wirePhysical"]["SSP"].__setitem__("Thorp",True))
        self.assert_rejected(lambda a:a["wirePhysical"]["SSP"].__setitem__("AttnUnit","dB/m"))

    def test_full_material_and_shape_rejected(self):
        self.assert_rejected(lambda a:a["wirePhysical"]["Boudnary"]["Bottom"]["halfspace"].__setitem__("AlphaI",0.5))
        self.assert_rejected(lambda a:a["wirePhysical"]["SSP"]["Dim2"]["C2D"][0].pop())
        self.assert_rejected(lambda a:a["wirePhysical"].__setitem__("NumThreads",True))

    def test_effective_boundary_rejected(self):
        self.assert_rejected(lambda a:a["effectivePhysical"]["Angles"].__setitem__("Start",-29.9))
        self.assert_rejected(lambda a:a["effectivePhysical"].__setitem__("deltas",0))

    def test_count_axes_and_nonfinite_rejected(self):
        self.assert_rejected(lambda a:a.__setitem__("depthCount",70))
        self.assert_rejected(lambda a:a["range"].__setitem__(1,501))
        self.assert_rejected(lambda a:a["tl"].__setitem__(0,float("nan")))

    def test_matrix_deviation_and_bool_rejected(self):
        values=self.original["tl"]
        normal=next(i for i,v in enumerate(values) if v not in (120,160))
        self.assert_rejected(lambda a:a["tl"].__setitem__(normal,values[normal]+0.0101))
        self.assert_rejected(lambda a:a["tl"].__setitem__(normal,True))

    def test_public_statistics_rejected(self):
        self.assert_rejected(lambda a:a.__setitem__("minimum",self.original["minimum"]+1))
        self.assert_rejected(lambda a:a.__setitem__("displayThreshold",11))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    suite = unittest.TestSuite([unittest.defaultTestLoader.loadTestsFromTestCase(ScenarioToolTest),
                               unittest.defaultTestLoader.loadTestsFromTestCase(DirectNoneToolTest)])
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if args.report:
        evidence = {"selectedCount":result.testsRun, "failures":len(result.failures), "errors":len(result.errors),
                    "exitCode":0 if result.wasSuccessful() else 1,
                    "actualFixtureSha256":hashlib.sha256((ROOT/"ToolGuardActual.json").read_bytes()).hexdigest(),
                    "verifierSha256":hashlib.sha256((ROOT/"VerifyScenarios.py").read_bytes()).hexdigest(),
                    "boundary":"纯Python拒绝工具回归，真实CLI首方向快照；不代表新一次生产求解"}
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(evidence,ensure_ascii=False,indent=2)+chr(10),encoding="utf-8")
    raise SystemExit(0 if result.wasSuccessful() else 1)


if __name__ == "__main__":
    main()
