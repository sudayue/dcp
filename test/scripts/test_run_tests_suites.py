#!/usr/bin/env python3
"""验证测试入口的选择、消费者构建、失败传播及现行文档。"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from typing import List, Optional, Set, Tuple
from unittest import mock

MODULES = {"contracts", "infra", "transport", "platform", "plugin_framework", "model", "scripts", "fast_acoustic"}
LAYERS = {"unit", "integration", "system"}
SUITES = ["all", *sorted(MODULES), "http-e2e", *sorted(LAYERS)]
FORBIDDEN_ACTIVE_NAMES = {
    "WorkerRouter",
    "WorkerChannelPool",
    "PluginManager",
    "TaskCapacity",
    "TaskExecutor",
    "PluginHostService",
    "ModelRegistry",
    "StandaloneWorkerExecution",
    "LocalWorkerExecution",
    "WorkerSessionTypes",
}
ACTIVE_DOCS = [
    "AGENTS.md",
    "CLAUDE.md",
    "README.md",
    "docs/architecture.md",
    "docs/reference.md",
    "src/README.md",
    "src/platform/README.md",
    "src/plugins/framework/README.md",
]


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source-dir", required=True, type=Path)
    parser.add_argument("--build-dir", required=True, type=Path)
    return parser.parse_args()


def test_labels(test: dict) -> List[str]:
    labels: List[str] = []
    for prop in test.get("properties", []):
        if prop.get("name") != "LABELS":
            continue
        value = prop.get("value", [])
        labels.extend(value if isinstance(value, list) else [value])
    return labels


def classify(test: dict) -> Tuple[Optional[str], Optional[str], List[str], List[str]]:
    name = test["name"]
    labels = test_labels(test)
    module_labels = [label[len("module:"):] for label in labels if label.startswith("module:")]
    layer_labels = [label[len("layer:"):] for label in labels if label.startswith("layer:")]
    module = module_labels[0] if len(module_labels) == 1 else None
    layer = layer_labels[0] if len(layer_labels) == 1 else None
    return module, layer, module_labels, layer_labels


class SuiteContractTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.source_dir = ARGS.source_dir.resolve()
        cls.build_dir = ARGS.build_dir.resolve()
        result = subprocess.run(
            ["ctest", "--test-dir", str(cls.build_dir), "--show-only=json-v1"],
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        cls.tests = json.loads(result.stdout).get("tests", [])
        cls.run_tests = cls.source_dir / "scripts/run_tests.py"

    def run_list(self, *args: str) -> subprocess.CompletedProcess:
        mode = self.build_dir.name.lower()
        return subprocess.run(
            [sys.executable, str(self.run_tests), "--mode", mode, "--list", *args],
            cwd=self.source_dir,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )

    def expected_for_suite(self, suite: str) -> Set[str]:
        result: Set[str] = set()
        for test in self.tests:
            module, layer, _, _ = classify(test)
            name = test["name"]
            labels = test_labels(test)
            if suite == "all" or suite == module or suite == layer or f"suite:{suite}" in labels:
                result.add(name)
        return result

    def test_every_test_has_one_module_and_layer(self) -> None:
        self.assertTrue(self.tests, "CTest catalog must not be empty")
        for test in self.tests:
            module, layer, module_labels, layer_labels = classify(test)
            with self.subTest(test=test["name"]):
                self.assertRegex(test["name"], r"^[A-Za-z0-9_]+$")
                self.assertEqual(len(module_labels), 1)
                self.assertEqual(len(layer_labels), 1)
                self.assertIn(module, MODULES)
                self.assertIn(layer, LAYERS)

    def test_each_suite_matches_catalog_exactly(self) -> None:
        for suite in SUITES:
            with self.subTest(suite=suite):
                expected = self.expected_for_suite(suite)
                result = self.run_list("--suite", suite)
                if not expected:
                    self.assertNotEqual(result.returncode, 0, result.stderr)
                    self.assertIn("没有命中任何测试", result.stderr)
                    continue
                self.assertEqual(result.returncode, 0, result.stderr)
                actual = {line for line in result.stdout.splitlines() if line}
                self.assertEqual(actual, expected)

    def test_repeated_suites_are_union_and_regex_is_intersection(self) -> None:
        result = self.run_list("--suite", "platform", "--suite", "plugin_framework", "--regex", "config")
        actual = {line for line in result.stdout.splitlines() if line}
        expected = {
            name
            for suite in ("platform", "plugin_framework")
            for name in self.expected_for_suite(suite)
            if re.search("config", name)
        }
        self.assertEqual(result.returncode, 0 if expected else 1, result.stderr)
        self.assertEqual(actual, expected)

    def test_ctest_filters_apply_to_list_and_execution_selection(self) -> None:
        result = self.run_list("--suite", "platform", "--", "-L", "layer:unit")
        actual = {line for line in result.stdout.splitlines() if line}
        expected = self.expected_for_suite("platform") & self.expected_for_suite("unit")
        self.assertEqual(result.returncode, 0 if expected else 1, result.stderr)
        self.assertEqual(actual, expected)

    def test_build_graph_defers_unselected_test_sources(self) -> None:
        def commands(target: str) -> str:
            result = subprocess.run(
                ["ninja", "-C", str(self.build_dir), "-t", "commands", target],
                check=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            return result.stdout

        self.assertNotIn("test/infra/net/unit/EndpointTest.cpp", commands("all"))
        endpoint_commands = commands("dcp_infra_endpoint_test")
        self.assertIn("test/infra/net/unit/EndpointTest.cpp", endpoint_commands)
        self.assertNotIn("test/infra/config/unit/YamlReaderTest.cpp", endpoint_commands)

    def test_ctest_catalog_declares_required_build_targets(self) -> None:
        tests_by_name = {test["name"]: test for test in self.tests}

        def build_targets(name: str) -> Set[str]:
            if name not in tests_by_name:
                return set()
            for prop in tests_by_name[name].get("properties", []):
                if prop.get("name") == "DCP_BUILD_TARGETS":
                    return set(prop["value"].split(";"))
            return set()

        self.assertEqual(build_targets("dcp_infra_endpoint_test"), {"dcp_infra_endpoint_test"})
        if "dcp_model_cli_test" in tests_by_name:
            self.assertEqual(
                build_targets("dcp_model_cli_test"), {"dcp_plugin_host", "dcp_test_algo", "dcp_acoustic_abi", "dcp_model_abi"}
            )
        if "dcp_http_e2e_test" in tests_by_name:
            self.assertTrue(
                {"dcp_platform", "dcp_plugin_host", "dcp_model_abi", "dcp_test_algo"} <= build_targets("dcp_http_e2e_test")
            )

    def test_empty_and_unknown_selection_fail(self) -> None:
        empty = self.run_list("--regex", "^__missing_test__$")
        self.assertNotEqual(empty.returncode, 0)
        self.assertIn("没有命中任何测试", empty.stderr)

        for suite in ("deleted-suite", "tools"):
            with self.subTest(suite=suite):
                unknown = self.run_list("--suite", suite)
                self.assertNotEqual(unknown.returncode, 0)
                self.assertIn("未知测试集合", unknown.stderr)


    def test_build_policy_uses_target_arch_and_target_scoped_warnings(self) -> None:
        root_cmake = (self.source_dir / "CMakeLists.txt").read_text(encoding="utf-8")
        protocol_cmake = (self.source_dir / "src/contracts/protocol/CMakeLists.txt").read_text(encoding="utf-8")
        plugin_cmake = (self.source_dir / "src/plugins/framework/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("CMAKE_SYSTEM_PROCESSOR", root_cmake)
        self.assertNotIn("uname -m", root_cmake)
        self.assertNotIn("link_libraries(dcp::warnings)", root_cmake)
        public_protocols = {
            "execution_types", "plugin_registration_messages", "plugin_registration_service",
            "task_execution", "task_lifecycle", "workflow",
        }
        self.assertEqual(public_protocols, {path.stem for path in
                         (self.source_dir / "src/contracts/protocol").glob("*.proto")})
        for protocol in public_protocols:
            self.assertIn(f"DCP_{protocol}_PROTO_SRCS", protocol_cmake)
        self.assertNotIn("dcp_protocol_common_v3", protocol_cmake)
        self.assertIn("-Wno-error", (self.source_dir / "cmake/DcpProto.cmake").read_text(encoding="utf-8"))
        self.assertNotIn("install(EXPORT", plugin_cmake)
        self.assertNotIn("DESTINATION include/plugins", plugin_cmake)
        entries = json.loads((self.build_dir / "compile_commands.json").read_text())
        # 固定第三方快照在构建树也含 src/；只把仓库生产源码视为手写目标。
        hand_written = [entry for entry in entries
                        if Path(entry["file"]).resolve().is_relative_to(self.source_dir / "src")
                        and not entry["file"].endswith(".pb.cc")]
        self.assertTrue(hand_written)
        for entry in hand_written:
            with self.subTest(source=entry["file"]):
                self.assertIn("-Werror", entry["command"])
                self.assertNotIn("-Wno-error", entry["command"])

    def test_model_adapter_preserves_external_algorithm_signatures(self) -> None:
        model_directory = self.source_dir / "plugins/model/src"
        model_plugin = (model_directory / "ModelAbi.cpp").read_text(encoding="utf-8")
        model_package = (model_directory / "ModelPackage.cpp").read_text(encoding="utf-8")
        plugin_cmake = (self.source_dir / "src/plugins/framework/CMakeLists.txt").read_text(encoding="utf-8")
        reference = (self.source_dir / "docs/reference.md").read_text(encoding="utf-8")

        removed_header = self.source_dir / "src/plugins" / "sdk" / ("DcpModel" + "Api.h")
        removed_signature = "dcp_model_" + "api_v1"
        removed_sdk_target = "dcp_" + "plugin_" + "sdk"
        self.assertFalse(removed_header.exists())
        self.assertIn("dcp_plugin_entry_v1", model_plugin)
        self.assertNotIn(removed_signature, model_plugin)
        self.assertNotIn(removed_sdk_target, plugin_cmake)
        self.assertIn('"string_ref"', model_package)
        self.assertIn('"cstr"', model_package)
        self.assertIn("calc_function_name", reference)
        self.assertIn("string_ref", reference)
        self.assertIn("cstr", reference)

    def test_active_documents_do_not_reference_removed_production_names(self) -> None:
        for relative in ACTIVE_DOCS:
            path = self.source_dir / relative
            self.assertTrue(path.is_file(), relative)
            text = path.read_text(encoding="utf-8")
            hits = sorted(name for name in FORBIDDEN_ACTIVE_NAMES if name in text)
            self.assertEqual(hits, [], f"{relative}: {hits}")

    def test_current_task_coordinator_is_documented_and_built(self) -> None:
        runtime = self.source_dir / "src/platform/task/TaskCoordinator.cpp"
        self.assertTrue(runtime.is_file())
        cmake = (self.source_dir / "src/platform/CMakeLists.txt").read_text(encoding="utf-8")
        architecture = (self.source_dir / "docs/architecture.md").read_text(encoding="utf-8")
        self.assertIn("task/TaskCoordinator.cpp", cmake)
        self.assertIn("TaskCoordinator", architecture)


class TestEntryExecutionTest(unittest.TestCase):
    def setUp(self):
        environment = mock.patch.dict(os.environ)
        environment.start()
        self.addCleanup(environment.stop)
        os.environ.pop("DCP_BUILD_JOBS", None)
        spec = importlib.util.spec_from_file_location("dcp_run_tests", ARGS.source_dir / "scripts/run_tests.py")
        self.runner = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.runner)
        temporary = tempfile.TemporaryDirectory(prefix="dcp-test-entry-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        (self.root / "build/debug").mkdir(parents=True)
        self.runner.ROOT = self.root
        self.catalog = {"tests": [
            {"name": "platform_config", "properties": [
                {"name": "LABELS", "value": ["module:platform", "layer:unit"]},
                {"name": "DCP_BUILD_TARGETS", "value": "platform_config;shared_consumer"}]},
            {"name": "model_config", "properties": [
                {"name": "LABELS", "value": ["module:model", "layer:integration"]},
                {"name": "DCP_BUILD_TARGETS", "value": "model_config;shared_consumer"}]},
        ]}

    def test_passthrough_and_only_selected_consumers_are_built(self):
        options = self.runner.parse_arguments(["--mode", "DEBUG", "--suite", "model", "--", "--repeat", "until-fail:3"])
        catalog = subprocess.CompletedProcess([], 0, stdout=json.dumps(self.catalog))
        with mock.patch.object(self.runner.subprocess, "run", side_effect=[catalog, None, None]) as run:
            with mock.patch.object(self.runner.subprocess, "check_output", return_value="3\n"):
                self.assertEqual(self.runner.run_tests(options), 0)
        commands = [call.args[0] for call in run.call_args_list]
        self.assertEqual(commands[1], ["cmake", "--build", str(self.root / "build/debug"), "--parallel", "3",
                                      "--target", "model_config", "shared_consumer"])
        for command in (commands[0], commands[2]):
            self.assertEqual(command[:3], ["ctest", "--repeat", "until-fail:3"])
        self.assertEqual(commands[2][-2:], ["-R", "^(model_config)$"])

    def test_consumer_build_respects_explicit_parallelism_without_sampling_cpu_count(self):
        options = self.runner.parse_arguments(["--suite", "model"])
        catalog = subprocess.CompletedProcess([], 0, stdout=json.dumps(self.catalog))
        with mock.patch.dict(os.environ, DCP_BUILD_JOBS="2"), \
             mock.patch.object(self.runner.subprocess, "run", side_effect=[catalog, None, None]) as run, \
             mock.patch.object(self.runner.subprocess, "check_output", return_value="12\n") as cpu_count:
            self.assertEqual(self.runner.run_tests(options), 0)
        cpu_count.assert_not_called()
        command = run.call_args_list[1].args[0]
        self.assertEqual(command[command.index("--parallel") + 1], "2")

    def test_invalid_parallelism_fails_before_build_and_list_remains_available(self):
        catalog = subprocess.CompletedProcess([], 0, stdout=json.dumps(self.catalog))
        for value in ("0", "-1", "1.5", " 2", "2 ", "02", "two"):
            with self.subTest(value=value), mock.patch.dict(os.environ, DCP_BUILD_JOBS=value), \
                 mock.patch.object(self.runner.subprocess, "run", return_value=catalog) as run, \
                 mock.patch.object(sys, "argv", ["run_tests.py", "debug"]):
                self.assertEqual(self.runner.main(), 2)
                self.assertEqual(run.call_count, 1)
                options = self.runner.parse_arguments(["--list", "--suite", "model"])
                self.assertEqual(self.runner.run_tests(options), 0)
                self.assertEqual(run.call_count, 2)

    def test_empty_parallelism_uses_cpu_count(self):
        options = self.runner.parse_arguments(["--suite", "model"])
        catalog = subprocess.CompletedProcess([], 0, stdout=json.dumps(self.catalog))
        with mock.patch.dict(os.environ, DCP_BUILD_JOBS=""), \
             mock.patch.object(self.runner.subprocess, "run", side_effect=[catalog, None, None]) as run, \
             mock.patch.object(self.runner.subprocess, "check_output", return_value="3\n") as cpu_count:
            self.assertEqual(self.runner.run_tests(options), 0)
        cpu_count.assert_called_once_with(["nproc"], text=True)
        command = run.call_args_list[1].args[0]
        self.assertEqual(command[command.index("--parallel") + 1], "3")

    def test_list_and_empty_selection_do_not_build_or_execute(self):
        for pattern, expected in (("config", 0), ("^missing$", 1)):
            options = self.runner.parse_arguments(["--list", "--regex", pattern])
            catalog = subprocess.CompletedProcess([], 0, stdout=json.dumps(self.catalog))
            with mock.patch.object(self.runner.subprocess, "run", return_value=catalog) as run:
                self.assertEqual(self.runner.run_tests(options), expected)
                self.assertEqual(run.call_count, 1)

    def test_xml_clears_only_selected_reports_and_preserves_environment(self):
        report_dir = self.root / "test_reports/debug"
        report_dir.mkdir(parents=True)
        selected = report_dir / "model_config.xml"
        selected.write_text("过期报告")
        other = report_dir / "platform_config.xml"
        other.write_text("其他报告")
        options = self.runner.parse_arguments(["--suite", "model", "--xml"])

        def execute(command, **arguments):
            if "--show-only=json-v1" in command:
                return subprocess.CompletedProcess(command, 0, stdout=json.dumps(self.catalog))
            if command[0] == "ctest":
                self.assertFalse(selected.exists())
                self.assertEqual(arguments["env"]["GTEST_OUTPUT"], "xml:" + str(report_dir) + "/")
                self.assertEqual(arguments["env"]["DCP_TEST_EXISTING"], "保留")
                selected.write_text("新报告")
            return None

        with mock.patch.dict(os.environ, DCP_TEST_EXISTING="保留"):
            with mock.patch.object(self.runner.subprocess, "run", side_effect=execute):
                with mock.patch.object(self.runner.subprocess, "check_output", return_value="1\n"):
                    self.assertEqual(self.runner.run_tests(options), 0)
        self.assertEqual(selected.read_text(), "新报告")
        self.assertEqual(other.read_text(), "其他报告")

    def test_each_subprocess_failure_propagates_and_stops_following_phases(self):
        catalog = subprocess.CompletedProcess([], 0, stdout=json.dumps(self.catalog))
        for preceding in ([], [catalog], [catalog, None]):
            with self.subTest(phase=len(preceding)):
                failure = subprocess.CalledProcessError(7, ["工具失败"])
                with mock.patch.object(sys, "argv", ["run_tests.py", "debug"]):
                    with mock.patch.object(self.runner.subprocess, "run", side_effect=[*preceding, failure]) as run:
                        with mock.patch.object(self.runner.subprocess, "check_output", return_value="1\n"):
                            self.assertEqual(self.runner.main(), 7)
                self.assertEqual(run.call_count, len(preceding) + 1)

    def test_invalid_arguments_catalog_and_regex_fail_before_consumer_build(self):
        for arguments in (["--suite"], ["--mode", "unknown"], ["--regex", ""]):
            with self.subTest(arguments=arguments), self.assertRaises(ValueError):
                self.runner.parse_arguments(arguments)
        for arguments in (["--suite", "unknown"], ["--regex", "["]):
            with self.subTest(arguments=arguments), self.assertRaises(ValueError):
                self.runner.select_tests(self.catalog, self.runner.parse_arguments(arguments))
        self.catalog["tests"][0]["properties"][0]["value"] = ["module:platform"]
        with self.assertRaises(ValueError):
            self.runner.select_tests(self.catalog, self.runner.parse_arguments([]))


ARGS = parse_args()

if __name__ == "__main__":
    unittest.main(argv=[__file__])
