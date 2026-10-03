#!/usr/bin/env python3
"""架构守卫回归：每条生产禁链、传递禁链、合法组合和失败关闭。"""

import importlib.util
import json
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

    def test_sdk_cannot_link_local_solver_and_platform_cannot_link_acoustic_business(self):
        for source, dependency in [("dcp_acoustic_sdk", "dcp_acoustic_solver"),
                                   ("dcp_acoustic_sdk_internal", "dcp_plugin_runtime"),
                                   ("dcp_master_rpc", "dcp_protocol_acoustic_v1"),
                                   ("dcp_worker_runtime", "dcp_acoustic_contract"),
                                   ("dcp_plugin_app", "dcp_environment")]:
            with self.subTest(source=source, dependency=dependency):
                self.assertTrue(CHECKER.check_graph(graph_with_edges([(source, "helper"), ("helper", dependency)])))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([("dcp_acoustic_tl", "dcp_acoustic_solver")])))

    def test_acoustic_contract_solver_and_consumers_reject_transitive_dependencies(self):
        pairs = [(source, dependency)
                 for source in ("dcp_acoustic_contract", "dcp_acoustic_contract_test")
                 for dependency in ("Eigen3::Eigen", "protobuf::libprotobuf", "httplib::httplib",
                                    "netCDF::netcdf", "dcp_plugin_runtime", "dcp_acoustic_solver")]
        pairs += [("dcp_acoustic_solver", dependency) for dependency in
                  ("dcp_acoustic_codec", "dcp_acoustic_preparation", "dcp_environment", "httplib::httplib",
                   "dcp_protocol_acoustic_v1", "dcp_acoustic_sdk", "/opt/lib/libnetcdf.so")]
        for source, dependency in pairs:
            for transitive in (False, True):
                with self.subTest(source=source, dependency=dependency, transitive=transitive):
                    edges = [(source, "bridge"), ("bridge", dependency)] if transitive else [(source, dependency)]
                    self.assertTrue(CHECKER.check_graph(graph_with_edges(edges)))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_acoustic_solver", "dcp_acoustic_contract"), ("dcp_acoustic_solver", "Eigen3::Eigen"),
            ("dcp_acoustic_solver", "Threads::Threads"), ("dcp_acoustic_codec", "dcp_acoustic_contract"),
            ("dcp_acoustic_codec", "dcp_protocol_acoustic_v1"), ("dcp_acoustic_sdk", "dcp_acoustic_codec"),
            ("dcp_acoustic_sdk", "dcp_acoustic_preparation"), ("dcp_acoustic_preparation", "dcp_environment")
        ])))

    def test_acoustic_private_and_transitive_headers_have_one_owner(self):
        private = ROOT / "src/modules/acoustic/Internal/FastAcousticInput.h"
        for target in ("dcp_acoustic_codec", "dcp_acoustic_sdk", "dcp_acoustic_solver_test", "custom_consumer"):
            self.assertTrue(CHECKER.acoustic_header_errors(target, [private]))
        self.assertEqual([], CHECKER.acoustic_header_errors("dcp_acoustic_solver", [private, Path("/usr/include/thread")]))
        for header in ("/usr/include/Eigen/Core", "/usr/include/google/protobuf/message.h",
                       "/repo/src/modules/environment/EnvironmentReader.h", "/usr/include/netcdf.h"):
            self.assertTrue(CHECKER.acoustic_header_errors("dcp_acoustic_contract", [Path(header)]))
        self.assertEqual([], CHECKER.acoustic_header_errors("dcp_acoustic_contract",
            [ROOT / "include/dcp/acoustic/EnvironmentOptions.h"]))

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
        self.assertEqual({"helper", "dcp::worker"}, graph["dcp_worker_core"])
        self.assertEqual({"dcp_worker_core"}, graph["dcp::worker"])
        self.assertEqual({"SQLite::SQLite3"}, graph["helper"])

    def test_invalid_or_incomplete_graph_is_rejected(self):
        for content in ("", 'digraph "dcp" {}', 'digraph "dcp" { "a" -> "b"; }',
                        'digraph "dcp" { "a" [ label = "target" ]; "a" -> "missing"; }'):
            with self.subTest(content=content), self.assertRaises(ValueError):
                CHECKER.parse_graph(content)

    def test_multiple_alias_lines_do_not_create_phantom_nodes(self):
        graph = CHECKER.parse_graph(r'''digraph "dcp" {
            "a" [ label = "identity\n(dcp::identity,\ndcp::contract)" ];
        }''')
        self.assertEqual({"identity", "dcp::identity", "dcp::contract"}, set(graph))
        self.assertEqual({"dcp::identity", "dcp::contract"}, graph["identity"])

    def test_core_rpc_aliases_paths_and_runtime_bridges(self):
        for core in CHECKER.CORES | CHECKER.CORE_TESTS:
            for dependency in ("dcp::brpc", "brpc::brpc", "CONAN_LIB::brpc_brpc_brpc_RELEASE",
                               "/opt/lib/libbrpc.a", "/opt/lib/libprotobuf.so.32", "protobuf::libprotobuf",
                               "bthread", "butil", "-lbrpc", "-lprotobuf", "dcp_protocol_worker_v2", "dcp_protocol_common_v3", "dcp_protocol_plugin_v3",
                                "dcp_execution_rpc_codec", "dcp_master_runtime",
                               "dcp_worker_rpc", "dcp_plugin_app"):
                with self.subTest(core=core, dependency=dependency):
                    graph = graph_with_edges([(core, "helper"), ("helper", dependency)])
                    self.assertTrue(CHECKER.check_graph(graph))
        graph = CHECKER.parse_graph(r'''digraph "dcp" {
            "a" [ label = "custom_library\n(dcp::brpc)" ];
            "b" [ label = "dcp_master_core" ];
            "b" -> "a";
        }''')
        graph.update({target: set() for target in CHECKER.REQUIRED - graph.keys()})
        self.assertTrue(any("dcp::brpc" in error for error in CHECKER.check_graph(graph)))

    def test_source_boundary_checks_explicit_code(self):
        for source in ('#include <brpc/channel.h>', '#include "worker_execution_v2.pb.h"',
                       '#include <mutex>', 'std::atomic<int> active;', 'std::thread worker;',
                       'using Lock = bthread::Mutex;', 'google::protobuf::Message* message;',
                       'pthread_mutex_t mutex;'):
            with self.subTest(source=source):
                self.assertTrue(CHECKER.source_errors(Path("Core.cpp"), source))
        valid = '''// std::mutex 仅为文档
        /** std::thread 不是这里的实现 */
        const char* description = "brpc::Channel";
        #include <chrono>
        std::chrono::steady_clock::time_point deadline;
        '''
        self.assertEqual([], CHECKER.source_errors(Path("Core.cpp"), valid))

    def test_missing_actual_build_evidence_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaises(OSError):
                CHECKER.check_build(Path(directory))
            (Path(directory) / "compile_commands.json").write_text("[]")
            errors = CHECKER.check_build(Path(directory))
            self.assertEqual(len(CHECKER.CORES | CHECKER.CORE_TESTS | CHECKER.ACOUSTIC), len(errors))

    def test_acoustic_missing_object_or_valid_dependencies_fails_closed(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            target = "dcp_acoustic_contract"
            output = root / f"CMakeFiles/{target}.dir/InputContract.cpp.o"
            entry = {"file": str(root / "InputContract.cpp"), "command": f"c++ -o {output} -c InputContract.cpp",
                     "directory": directory, "output": str(output)}
            missing = CHECKER.check_acoustic_headers([entry], root)
            self.assertTrue(any("缺少声学已编译对象" in error for error in missing))
            output.parent.mkdir(parents=True)
            output.touch()
            with mock.patch.object(CHECKER, "run_tool", return_value="missing dependencies"):
                invalid = CHECKER.check_acoustic_headers([entry], root)
            self.assertTrue(any("缺少声学实际编译依赖" in error for error in invalid))

    def test_duplicate_production_source_ownership_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            entries = [{"file": str(Path(directory) / "State.cpp"),
                        "command": "c++ -o State.o -c State.cpp",
                        "directory": directory,
                        "output": str(Path(directory) / f"CMakeFiles/{target}.dir/State.o")}
                       for target in ("dcp_master_core", "dcp_master_runtime")]
            (Path(directory) / "compile_commands.json").write_text(json.dumps(entries))
            self.assertTrue(any("生产实现重复归属" in error for error in CHECKER.check_build(Path(directory))))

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
