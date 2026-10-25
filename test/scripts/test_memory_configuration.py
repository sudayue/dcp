#!/usr/bin/env python3
"""验证内存额度的 MiB 配置、CLI 转换及字节快照合同；兼容 Python 3.7。"""

from contextlib import redirect_stderr, redirect_stdout
import copy
import io
import json
from pathlib import Path
import sys
import unittest
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))

import process_control as control
from resource_control import memory_configuration, model_memory_limits

kBytesPerMiB = 1024 * 1024
kMemoryFields = ("memory_max", "managed_memory", "working_memory")
kModelDefaults = {"memory_max_bytes": 2048 * kBytesPerMiB,
                  "managed_memory_bytes": 1024 * kBytesPerMiB, "working_memory_bytes": 256 * kBytesPerMiB}


class MemoryConfigurationTest(unittest.TestCase):
    def test_model_default_profile_fills_only_missing_fields_and_returns_independent_values(self):
        self.assertEqual(model_memory_limits(), kModelDefaults)
        overrides = {"managed_memory_bytes": 768 * kBytesPerMiB + 1}
        selected = model_memory_limits(overrides)
        self.assertEqual(selected, dict(kModelDefaults, **overrides))
        self.assertEqual(overrides, {"managed_memory_bytes": 768 * kBytesPerMiB + 1})
        selected["memory_max_bytes"] = 1
        self.assertEqual(model_memory_limits(), kModelDefaults)

    def test_model_defaults_do_not_replace_explicit_invalid_values_or_relax_cross_field_limits(self):
        for overrides in ({"memory_max_bytes": None}, {"managed_memory_bytes": 0}, {"working_memory_bytes": -1},
                          {"managed_memory_bytes": 1.5}, {"working_memory_bytes": True},
                          {"memory_max_bytes": 512 * kBytesPerMiB},
                          {"managed_memory_bytes": 128 * kBytesPerMiB}):
            with self.subTest(overrides=overrides), self.assertRaises(ValueError):
                model_memory_limits(overrides)

    def test_complete_mib_values_are_written_with_explicit_mib_keys(self):
        resources = {"memory_max_bytes": 4096 * kBytesPerMiB,
                     "managed_memory_bytes": 2048 * kBytesPerMiB,
                     "working_memory_bytes": 256 * kBytesPerMiB}
        original = dict(resources)
        self.assertEqual(memory_configuration(resources),
                         {"memory_max_mib": 4096, "managed_memory_mib": 2048, "working_memory_mib": 256})
        self.assertEqual(resources, original)

    def test_nonintegral_mib_values_keep_exact_legacy_bytes_per_field(self):
        resources = {"memory_max_bytes": 4 * kBytesPerMiB + 1,
                     "managed_memory_bytes": 2 * kBytesPerMiB,
                     "working_memory_bytes": kBytesPerMiB // 2 + 3}
        original = dict(resources)
        self.assertEqual(memory_configuration(resources),
                         {"memory_max_bytes": 4 * kBytesPerMiB + 1, "managed_memory_mib": 2,
                          "working_memory_bytes": kBytesPerMiB // 2 + 3})
        self.assertEqual(resources, original)


class MemoryCliTest(unittest.TestCase):
    def invoke(self, words, result=None):
        output = io.StringIO()
        errors = io.StringIO()
        with mock.patch.object(sys, "argv", ["dcpctl", "--prefix", "/tmp/dcp-memory-test", *words]), \
             mock.patch.object(control, "run_cli", return_value={} if result is None else result) as execute, \
             redirect_stdout(output), redirect_stderr(errors):
            try:
                code = control.main()
            except SystemExit as error:
                code = error.code
        return code, output.getvalue(), errors.getvalue(), execute

    def imported_arguments(self, options):
        code, output, errors, execute = self.invoke(["plugin", "import", "model", "--format", "json", *options])
        self.assertEqual(code, 0, errors)
        self.assertEqual(json.loads(output), {})
        self.assertEqual(errors, "")
        execute.assert_called_once()
        return execute.call_args[0][0]

    def test_mib_cli_options_become_business_byte_values_in_one_execution(self):
        arguments = self.imported_arguments(["--memory-max-mib", "4096", "--managed-memory-mib", "2048",
                                             "--working-memory-mib", "256"])
        self.assertEqual(arguments.memory_max_bytes, 4096 * kBytesPerMiB)
        self.assertEqual(arguments.managed_memory_bytes, 2048 * kBytesPerMiB)
        self.assertEqual(arguments.working_memory_bytes, 256 * kBytesPerMiB)

    def test_omitted_cli_memory_options_use_the_model_default_profile(self):
        arguments = self.imported_arguments([])
        for field, value in kModelDefaults.items():
            self.assertEqual(getattr(arguments, field), value)

    def test_each_cli_memory_field_can_override_defaults_in_either_unit(self):
        choices = {"memory_max": 3072, "managed_memory": 768, "working_memory": 128}
        for field, value in choices.items():
            for unit in ("mib", "bytes"):
                with self.subTest(field=field, unit=unit):
                    amount = value if unit == "mib" else value * kBytesPerMiB + 1
                    option = "--" + field.replace("_", "-") + "-" + unit
                    arguments = self.imported_arguments([option, str(amount)])
                    expected = dict(kModelDefaults)
                    expected[field + "_bytes"] = value * kBytesPerMiB if unit == "mib" else amount
                    for key, byte_value in expected.items():
                        self.assertEqual(getattr(arguments, key), byte_value)

    def test_nonimport_plugin_commands_do_not_receive_default_memory_arguments(self):
        code, output, errors, execute = self.invoke(["plugin", "verify", "model", "--format", "json"])
        self.assertEqual(code, 0, errors)
        self.assertEqual(json.loads(output), {})
        execute.assert_called_once()
        arguments = execute.call_args[0][0]
        for field in kMemoryFields:
            self.assertIsNone(getattr(arguments, field + "_bytes"))

    def test_legacy_byte_cli_options_preserve_nonintegral_mib_values(self):
        values = {"memory_max": 10000001, "managed_memory": 5000001, "working_memory": 1000001}
        options = []
        for field in kMemoryFields:
            options.extend(["--" + field.replace("_", "-") + "-bytes", str(values[field])])
        arguments = self.imported_arguments(options)
        for field in kMemoryFields:
            self.assertEqual(getattr(arguments, field + "_bytes"), values[field])

    def test_each_field_can_independently_choose_mib_or_legacy_bytes(self):
        arguments = self.imported_arguments(["--memory-max-mib", "32", "--managed-memory-bytes", "10000001",
                                             "--working-memory-mib", "1"])
        self.assertEqual(arguments.memory_max_bytes, 32 * kBytesPerMiB)
        self.assertEqual(arguments.managed_memory_bytes, 10000001)
        self.assertEqual(arguments.working_memory_bytes, kBytesPerMiB)

    def test_same_field_mib_and_byte_options_are_mutually_exclusive(self):
        for field in kMemoryFields:
            with self.subTest(field=field):
                option = "--" + field.replace("_", "-")
                code, output, errors, execute = self.invoke(
                    ["plugin", "import", "model", option + "-mib", "1", option + "-bytes", str(kBytesPerMiB)])
                self.assertEqual(code, 2)
                self.assertEqual(output, "")
                self.assertIn(option + "-mib", errors)
                self.assertIn(option + "-bytes", errors)
                execute.assert_not_called()

    def test_invalid_mib_values_are_rejected_before_any_business_execution(self):
        maximum_mib = ((1 << 64) - 1) // kBytesPerMiB
        for field in kMemoryFields:
            for value in ("-1", "0", "1.5", str(maximum_mib + 1), str(1 << 65)):
                with self.subTest(field=field, value=value):
                    code, output, errors, execute = self.invoke(
                        ["plugin", "import", "model", "--" + field.replace("_", "-") + "-mib", value])
                    self.assertEqual(code, 2)
                    self.assertEqual(output, "")
                    self.assertTrue(errors)
                    execute.assert_not_called()

    def test_explicit_byte_values_and_overrides_incompatible_with_defaults_are_rejected(self):
        for options in (["--memory-max-bytes", "0"], ["--managed-memory-bytes", "-1"],
                        ["--working-memory-bytes", "1.5"], ["--memory-max-mib", "512"],
                        ["--managed-memory-mib", "128"], ["--working-memory-mib", "1024"]):
            with self.subTest(options=options):
                code, output, errors, execute = self.invoke(["plugin", "import", "model", *options])
                self.assertEqual(code, 2)
                self.assertEqual(output, "")
                self.assertTrue(errors)
                execute.assert_not_called()

    def test_largest_mib_value_that_fits_unsigned_64_bit_bytes_is_accepted(self):
        maximum_mib = ((1 << 64) - 1) // kBytesPerMiB
        arguments = self.imported_arguments(["--memory-max-mib", str(maximum_mib),
                                             "--managed-memory-mib", str(maximum_mib - 1),
                                             "--working-memory-mib", str(maximum_mib - 2)])
        for index, field in enumerate(kMemoryFields):
            self.assertEqual(getattr(arguments, field + "_bytes"), (maximum_mib - index) * kBytesPerMiB)

    def test_verbose_mib_display_and_json_keep_the_same_byte_snapshot(self):
        resources = {"path": "/cgroup/model", "effective_memory_max_bytes": 64 * kBytesPerMiB,
                     "managed_memory_bytes": 32 * kBytesPerMiB, "memory_current_bytes": 3 * kBytesPerMiB // 2,
                     "memory_peak_bytes": 13 * kBytesPerMiB // 4, "memory_events": {"oom": 2, "oom_kill": 1}}
        result = {"children": [{"instance_name": "model", "kind": "plugin", "resources": resources}]}
        original = copy.deepcopy(result)
        rows = [control.InstanceDisplayRow.from_attributes(result["children"][0])]
        human = "\n".join(control.verbose_instances(rows, {}))
        self.assertIn("系统内存上限（MiB）：64", human)
        self.assertIn("受管预算（MiB）：32", human)
        self.assertIn("cgroup 当前内存（MiB）：1.5", human)
        self.assertIn("本代内存峰值（MiB）：3.25", human)
        code, output, errors, execute = self.invoke(["status", "--format", "json"], result=result)
        self.assertEqual(code, 0, errors)
        execute.assert_called_once()
        self.assertEqual(json.loads(output), original)
        self.assertEqual(result, original)

    def test_v1_display_does_not_invent_an_oom_count(self):
        resources = {"cgroup_version": 1, "memory_events": {"max": 12, "oom_kill": 2, "under_oom": 0}}
        row = control.InstanceDisplayRow("model", "plugin", {"resources": resources})
        human = "\n".join(control.verbose_instances([row], {}))
        self.assertIn("资源控制：cgroup v1", human)
        self.assertIn("本代 OOM 次数：未知", human)
        self.assertIn("本代 OOM 退出数：2", human)
        self.assertEqual(resources["memory_events"]["max"], 12)


if __name__ == "__main__":
    unittest.main()
