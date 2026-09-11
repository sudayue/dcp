#!/usr/bin/env python3
"""架构守卫回归：每条生产禁链、传递禁链、合法组合和失败关闭。"""

import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("target_dependencies", ROOT / "scripts/ci/check-target-dependencies.py")
CHECKER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CHECKER)


def graph_with_edges(edges=()):
    graph = {target: set() for target in CHECKER.REQUIRED}
    for source, target in edges:
        graph.setdefault(source, set()).add(target)
        graph.setdefault(target, set())
    return graph


class TargetDependenciesTest(unittest.TestCase):
    def test_every_direct_and_transitive_forbidden_link(self):
        pairs = [(source, target) for source in CHECKER.MASTER for target in CHECKER.WORKER]
        pairs += [(source, target) for source in CHECKER.WORKER for target in CHECKER.MASTER | {"SQLite::SQLite3"}]
        pairs += [(source, target) for source in CHECKER.PLUGIN for target in CHECKER.MASTER | CHECKER.WORKER]
        for source, target in pairs:
            for transitive in (False, True):
                with self.subTest(source=source, target=target, transitive=transitive):
                    edges = [(source, "bridge"), ("bridge", target)] if transitive else [(source, target)]
                    errors = CHECKER.check_graph(graph_with_edges(edges))
                    expected = " -> ".join([source, "bridge", target] if transitive else [source, target])
                    self.assertTrue(any(expected in error for error in errors), errors)

    def test_standalone_and_cross_module_tests_are_allowed(self):
        graph = graph_with_edges([
            ("dcp_standalone", "dcp_standalone_core"),
            ("dcp_standalone_core", "dcp_master_core"),
            ("dcp_standalone_core", "dcp_worker_core"),
            ("dcp_cross_module_test", "dcp_master_core"),
            ("dcp_cross_module_test", "dcp_worker_core"),
            ("dcp_cross_module_test", "dcp_plugin_runtime"),
            ("dcp_master_core", "SQLite::SQLite3"),
        ])
        self.assertEqual([], CHECKER.check_graph(graph))
        graph["dcp_worker_core"].add("dcp_cross_module_test")
        self.assertTrue(CHECKER.check_graph(graph))

    def test_each_required_target_must_exist(self):
        for missing in CHECKER.REQUIRED:
            with self.subTest(missing=missing):
                graph = graph_with_edges()
                del graph[missing]
                self.assertTrue(any(missing in error for error in CHECKER.check_graph(graph)))

    def test_sqlite_alias_and_direct_library_links(self):
        for sqlite in ("SQLite::SQLite3", "sqlite3", "CONAN_LIB::sqlite3_SQLite_SQLite3_sqlite3_RELEASE",
                       "/opt/lib/libsqlite3.so.0", "libsqlite3.a"):
            with self.subTest(sqlite=sqlite):
                self.assertTrue(CHECKER.check_graph(graph_with_edges([("dcp_worker_core", sqlite)])))
        self.assertFalse(CHECKER.is_sqlite("dcp_sqlite_documentation_test"))

    def test_parses_actual_cmake_node_and_edge_shapes(self):
        graph = CHECKER.parse_graph(r'''digraph "dcp" {
            "node0" [ label = "dcp_worker_core\n(dcp::worker)", shape = octagon ];
            "node1" [ label = "helper", shape = pentagon ];
            "node2" [ label = "SQLite::SQLite3", shape = pentagon ];
            "node0" -> "node1" [ style = dotted ] // 私有依赖
            "node1" -> "node2" // 传递依赖
        }''')
        self.assertEqual({"helper"}, graph["dcp_worker_core"])
        self.assertEqual({"SQLite::SQLite3"}, graph["helper"])

    def test_invalid_or_incomplete_graph_is_rejected(self):
        for content in ("", 'digraph "dcp" {}', 'digraph "dcp" { "a" -> "b"; }',
                        'digraph "dcp" { "a" [ label = "target" ]; "a" -> "missing"; }'):
            with self.subTest(content=content), self.assertRaises(ValueError):
                CHECKER.parse_graph(content)

    def test_unconfigured_build_directory_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaises(ValueError):
                CHECKER.load_configured_graph(Path(directory))

    def test_generation_read_and_timeout_failures_are_not_ignored(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / "CMakeCache.txt").touch()
            failure = subprocess.CompletedProcess([], 1, "", "配置失败")
            with mock.patch.object(CHECKER.subprocess, "run", return_value=failure):
                with self.assertRaises(ValueError):
                    CHECKER.load_configured_graph(path)
            success_without_file = subprocess.CompletedProcess([], 0, "", "")
            with mock.patch.object(CHECKER.subprocess, "run", return_value=success_without_file):
                with self.assertRaises(OSError):
                    CHECKER.load_configured_graph(path)
            with mock.patch.object(CHECKER.subprocess, "run", side_effect=subprocess.TimeoutExpired("cmake", 120)):
                with self.assertRaises(subprocess.TimeoutExpired):
                    CHECKER.load_configured_graph(path)


if __name__ == "__main__":
    unittest.main()
