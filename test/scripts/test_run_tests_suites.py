#!/usr/bin/env python3
"""Validate run_tests.sh suite coverage and active documentation terminology."""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import unittest
from pathlib import Path
from typing import List, Optional, Set, Tuple

MODULES = {"common", "master", "worker", "plugin", "standalone", "platform", "scripts", "acoustic", "environment"}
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
    "src/platform/plugin/README.md",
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
        cls.run_tests = cls.source_dir / "scripts/run_tests.sh"

    def run_list(self, *args: str) -> subprocess.CompletedProcess:
        mode = self.build_dir.name.lower()
        return subprocess.run(
            [str(self.run_tests), "--mode", mode, "--list", *args],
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
                self.assertTrue(expected, f"已注册 suite 不得为空：{suite}")
                self.assertEqual(result.returncode, 0, result.stderr)
                actual = {line for line in result.stdout.splitlines() if line}
                self.assertEqual(actual, expected)

    def test_repeated_suites_are_union_and_regex_is_intersection(self) -> None:
        result = self.run_list("--suite", "platform", "--suite", "plugin", "--regex", "config")
        self.assertEqual(result.returncode, 0, result.stderr)
        actual = {line for line in result.stdout.splitlines() if line}
        expected = {
            name
            for suite in ("platform", "plugin")
            for name in self.expected_for_suite(suite)
            if re.search("config", name)
        }
        self.assertEqual(actual, expected)

    def test_ctest_filters_apply_to_list_and_execution_selection(self) -> None:
        result = self.run_list("--suite", "master", "--", "-L", "layer:unit")
        self.assertEqual(result.returncode, 0, result.stderr)
        actual = {line for line in result.stdout.splitlines() if line}
        expected = self.expected_for_suite("master") & self.expected_for_suite("unit")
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

        self.assertNotIn("test/common/unit/EndpointTest.cpp", commands("all"))
        endpoint_commands = commands("dcp_common_endpoint_test")
        self.assertIn("test/common/unit/EndpointTest.cpp", endpoint_commands)
        self.assertNotIn("test/common/unit/YamlReaderTest.cpp", endpoint_commands)

    def test_ctest_catalog_declares_required_build_targets(self) -> None:
        tests_by_name = {test["name"]: test for test in self.tests}

        def build_targets(name: str) -> Set[str]:
            for prop in tests_by_name[name].get("properties", []):
                if prop.get("name") == "DCP_BUILD_TARGETS":
                    return set(prop["value"].split(";"))
            return set()

        self.assertEqual(build_targets("dcp_common_endpoint_test"), {"dcp_common_endpoint_test"})
        self.assertEqual(
            build_targets("dcp_model_cli_test"), {"dcp_model", "dcp_test_algo"}
        )
        self.assertTrue(
            {"dcp_platform", "dcp_model", "dcp_test_algo"}
            <= build_targets("dcp_http_e2e_test")
        )

    def test_empty_and_unknown_selection_fail(self) -> None:
        empty = self.run_list("--regex", "^__missing_test__$")
        self.assertNotEqual(empty.returncode, 0)
        self.assertIn("No tests matched", empty.stderr)

        unknown = self.run_list("--suite", "deleted-suite")
        self.assertNotEqual(unknown.returncode, 0)
        self.assertIn("Unknown suite", unknown.stderr)

    def test_build_policy_uses_target_arch_and_target_scoped_warnings(self) -> None:
        root_cmake = (self.source_dir / "CMakeLists.txt").read_text(encoding="utf-8")
        warnings_cmake = (self.source_dir / "cmake/DcpWarnings.cmake").read_text(encoding="utf-8")
        test_cmake = (self.source_dir / "test/CMakeLists.txt").read_text(encoding="utf-8")
        common_cmake = (self.source_dir / "src/platform/common/CMakeLists.txt").read_text(encoding="utf-8")
        worker_cmake = (self.source_dir / "src/platform/CMakeLists.txt").read_text(encoding="utf-8")
        standalone_cmake = (self.source_dir / "src/platform/CMakeLists.txt").read_text(encoding="utf-8")

        self.assertIn("CMAKE_SYSTEM_PROCESSOR", root_cmake)
        self.assertNotIn("uname -m", root_cmake)
        self.assertNotIn("DCP_UNAME_ARCH", root_cmake)
        self.assertIn("add_library(dcp_warnings INTERFACE)", warnings_cmake)
        self.assertIn("add_library(dcp::warnings ALIAS dcp_warnings)", warnings_cmake)
        self.assertIn("DCP_WARNINGS_AS_ERRORS", warnings_cmake)
        self.assertNotIn("link_libraries(dcp::warnings)", root_cmake)
        self.assertNotIn("link_libraries(dcp::warnings)",
                         (self.source_dir / "src/CMakeLists.txt").read_text(encoding="utf-8"))
        self.assertIn("link_libraries(dcp::warnings)", test_cmake)
        for relative in (
            "src/platform/common/CMakeLists.txt",
            "src/platform/CMakeLists.txt",
            "src/platform/CMakeLists.txt",
            "src/platform/CMakeLists.txt",
        ):
            self.assertIn(
                "link_libraries(dcp::warnings)",
                (self.source_dir / relative).read_text(encoding="utf-8"),
                relative,
            )
        plugin_cmake = (self.source_dir / "src/platform/plugin/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("link_libraries(dcp::warnings)", plugin_cmake)
        self.assertIn("add_library(dcp_plugin_runtime STATIC", plugin_cmake)
        removed_sdk_target = "dcp_" + "plugin_" + "sdk"
        self.assertNotIn(removed_sdk_target, plugin_cmake)
        self.assertNotIn("install(EXPORT", plugin_cmake)
        removed_install_path = "DESTINATION include/" + "plugins"
        self.assertNotIn(removed_install_path, plugin_cmake)
        self.assertNotIn("-Wno-error", worker_cmake)
        self.assertNotIn("-Wno-error", standalone_cmake)
        self.assertIn("DCP_common_v4_PROTO_SRCS", common_cmake)
        self.assertNotIn("dcp_protocol_common_v3", common_cmake)
        self.assertIn("-Wno-error", common_cmake)
        master_cmake = (self.source_dir / "src/platform/CMakeLists.txt").read_text(encoding="utf-8")
        # R10：北向 HTTP 切换为 cpp-httplib，master 不再有 protoc 生成目标与局部 -Wno-error 豁免
        self.assertNotIn("dcp_master_http_protocol", master_cmake)
        self.assertNotIn("-Wno-error", master_cmake)

    def test_model_contract_has_no_public_sdk_or_function_table_abi(self) -> None:
        model_directory = self.source_dir / "src/plugins/External/Model"
        model_executor = (model_directory / "ModelExecutor.cpp").read_text(encoding="utf-8")
        model_package = (model_directory / "ModelPackage.cpp").read_text(encoding="utf-8")
        plugin_cmake = (self.source_dir / "src/platform/plugin/CMakeLists.txt").read_text(encoding="utf-8")
        reference = (self.source_dir / "docs/reference.md").read_text(encoding="utf-8")

        removed_header = self.source_dir / "src/plugins" / "sdk" / ("DcpModel" + "Api.h")
        removed_signature = "dcp_model_" + "api_v1"
        removed_sdk_target = "dcp_" + "plugin_" + "sdk"
        self.assertFalse(removed_header.exists())
        self.assertNotIn(removed_signature, model_executor)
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
        runtime = self.source_dir / "src/platform/runtime/task/TaskCoordinator.cpp"
        self.assertTrue(runtime.is_file())
        cmake = (self.source_dir / "src/platform/CMakeLists.txt").read_text(encoding="utf-8")
        architecture = (self.source_dir / "docs/architecture.md").read_text(encoding="utf-8")
        self.assertIn("runtime/task/TaskCoordinator.cpp", cmake)
        self.assertIn("TaskCoordinator", architecture)


ARGS = parse_args()

if __name__ == "__main__":
    unittest.main(argv=[__file__])
