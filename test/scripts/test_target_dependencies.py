#!/usr/bin/env python3
"""架构守卫回归：每条生产禁链、传递禁链、合法组合和失败关闭。"""

import importlib.util
import json
from pathlib import Path
import re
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
    def test_new_production_file_cannot_bypass_declared_module_roles(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            manifest = root / "cmake/DcpModules.cmake"
            manifest.parent.mkdir(parents=True)
            manifest.write_text("dcp_register_module(sample platform.job values\n HEADERS src/platform/job/Value.h\n)\n")
            value = root / "src/platform/job/Value.h"
            value.parent.mkdir(parents=True)
            value.write_text("struct Value {};\n")
            self.assertEqual([], CHECKER.check_layer_sources(root))
            hidden = value.with_name("Hidden.h")
            hidden.write_text("struct Hidden {};\n")
            errors = CHECKER.check_layer_sources(root)
            self.assertTrue(any("未登记职责" in error and "Hidden.h" in error for error in errors))

    def test_classified_build_requires_every_production_compilation_record(self):
        errors = CHECKER.check_declared_build([], ROOT / "build/debug")
        expected = sum(len(record["sources"]) for record in CHECKER.MODULE_ROLES.values())
        self.assertEqual(len(errors), expected)
        self.assertTrue(all("缺少生产实际编译记录" in error for error in errors))

    def test_foundations_reject_business_and_communication_dependencies(self):
        for source in CHECKER.FOUNDATIONS:
            for target in ("dcp_execution_contract", "dcp_task_stream", "dcp_platform_application", "protobuf::libprotobuf"):
                with self.subTest(source=source, target=target):
                    self.assertTrue(CHECKER.check_graph(graph_with_edges([(source, "bridge"), ("bridge", target)])))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_storage", "dcp_file"), ("dcp_storage", "dcp_crypto"), ("dcp_crypto", "OpenSSL::Crypto")])))

    def test_runtime_rejects_direct_and_transitive_transport_dependencies(self):
        for source in ("dcp_platform_job", "dcp_payload", "dcp_plugin_runtime"):
            for target in ("dcp_task_stream", "dcp_protocol_task_execution_v10", "dcp_execution_client", "dcp_execution_codec",
                           "protobuf::libprotobuf", "dcp_platform_application"):
                with self.subTest(source=source, target=target):
                    self.assertTrue(CHECKER.check_graph(graph_with_edges([
                        (source, "bridge"), ("bridge", target)])))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_platform_job", "dcp_payload"), ("dcp_platform_job", "dcp_platform_job_values"),
            ("dcp_platform_job_transport", "dcp_platform_job"), ("dcp_platform_job", "dcp::brpc")])))

    def test_layer_sources_reject_ownership_inversions_and_allow_value_ports(self):
        for path, include in (("src/platform/job/JobTypes.h", "job/JobService.h"),
                              ("src/platform/job/JobRegistry.h", "transport/TaskStream.h"),
                              ("src/platform/execution/NodeExecutionService.cpp", "task_execution_v10.pb.h"),
                              ("src/plugins/framework/execution/ComputeRuntime.h", "plugins/framework/execution/PluginRuntimeRpc.h"),
                              ("src/platform/execution/PluginInvocationRpc.h", "plugins/framework/PluginExecutor.h")):
            with self.subTest(path=path, include=include):
                self.assertTrue(CHECKER.layer_source_errors(ROOT / path, f'#include "{include}"'))
        self.assertEqual([], CHECKER.layer_source_errors(ROOT / "src/platform/job/JobRegistry.h",
                         '#include "transport/TaskExecution.h"\n#include <bthread/mutex.h>'))

    def test_bthread_packaging_does_not_allow_owned_runtime_protocol_dependency(self):
        edges = [("dcp_platform_job", "brpc::brpc"),
                 ("brpc::brpc", "protobuf::libprotobuf")]
        self.assertEqual([], CHECKER.check_graph(graph_with_edges(edges)))
        self.assertTrue(CHECKER.check_graph(graph_with_edges(edges + [
            ("dcp_platform_job", "own-helper"), ("own-helper", "protobuf::libprotobuf")])))
        self.assertTrue(CHECKER.check_graph(graph_with_edges(edges + [
            ("brpc::brpc", "dcp_task_stream")])))
        self.assertTrue(CHECKER.check_graph(graph_with_edges(edges + [
            ("brpc::brpc", "dcp_protocol_task_execution_v10")])))

    def test_layer_scan_covers_uncompiled_headers(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / "src/platform/runtime/task/Hidden.h"
            path.parent.mkdir(parents=True)
            path.write_text('#include "transport/TaskStream.h"', encoding="utf-8")
            self.assertTrue(CHECKER.check_layer_sources(root))
            path.write_text('#include "core/task/TaskTypes.h"', encoding="utf-8")
            self.assertEqual([], CHECKER.check_layer_sources(root))

    def test_runtime_actual_header_closure_rejects_protocol_bridge(self):
        for target in ("dcp_platform_job", "dcp_plugin_runtime", "dcp_payload"):
            self.assertTrue(CHECKER.runtime_header_errors(target, [ROOT / "build/generated/task_execution_v10.pb.h"]))
            self.assertTrue(CHECKER.runtime_header_errors(target, [ROOT / "src/transport/TaskStream.h"]))
            self.assertEqual([], CHECKER.runtime_header_errors(target, [
                ROOT / "src/transport/TaskExecution.h", Path("/usr/include/bthread/mutex.h")]))
        with tempfile.TemporaryDirectory() as directory:
            build_dir = Path(directory)
            output = build_dir / "CMakeFiles/dcp_platform_job.dir/Job.cpp.o"
            output.parent.mkdir(parents=True)
            output.touch()
            entry = {"directory": directory, "command": f"c++ -o {output} -c Job.cpp"}
            dependencies = f"{output}: #deps 1, deps mtime 1 (VALID)\n    {ROOT}/build/generated/task_execution_v10.pb.h\n"
            with mock.patch.object(CHECKER, "run_tool", return_value=dependencies):
                self.assertTrue(CHECKER.check_runtime_headers([entry], build_dir))
            output.unlink()
            self.assertTrue(CHECKER.check_runtime_headers([entry], build_dir))

    def test_shared_data_targets_are_narrow_and_never_link_platform_or_business(self):
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_plugin_application", "dcp_task_stream"), ("dcp_platform_application", "dcp_task_stream"),
            ("dcp_task_stream", "dcp_payload"), ("dcp_payload", "dcp_storage")])))
        for source, dependency in [("dcp_task_stream", "dcp_platform_job"),
                                   ("dcp_payload", "dcp_plugin_runtime"),
                                   ("dcp_execution_contract", "dcp_task_stream"),
                                   ("dcp_task_stream", "dcp_acoustic_core")]:
            with self.subTest(source=source, dependency=dependency):
                self.assertTrue(CHECKER.check_graph(graph_with_edges([
                    (source, "bridge"), ("bridge", dependency)])))

    def test_shared_protocol_and_plugin_cannot_import_platform_internal_protocols(self):
        for source in CHECKER.SHARED_PROTOCOL | CHECKER.DATA | CHECKER.GENERIC_PLUGIN:
            for dependency in CHECKER.PLATFORM_PROTOCOL:
                with self.subTest(source=source, dependency=dependency):
                    errors = CHECKER.check_graph(graph_with_edges([
                        (source, "bridge"), ("bridge", dependency)]))
                    self.assertTrue(errors)
        for source in ("src/transport/TaskInvocationClient.cpp", "src/transport/TaskStream.cpp",
                       "src/plugins/framework/execution/PluginRuntimeRpc.cpp"):
            for header in ("node_control_v10.pb.h", "node_execution_v10.pb.h", "task_control_v10.pb.h"):
                with self.subTest(source=source, header=header):
                    self.assertTrue(CHECKER.layer_source_errors(ROOT / source, f'#include "{header}"'))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_execution_client", "dcp_protocol_task_execution_v10"),
            ("dcp_plugin_rpc", "dcp_protocol_task_execution_v10"),
            ("dcp_platform_node_transport", "dcp_protocol_task_control_v10")
        ])))

    def test_platform_composes_components_and_rejects_old_apps_and_business(self):
        for dependency in ("dcp_master_app", "dcp_worker_app", "dcp_standalone_core",
                           "dcp_acoustic_core", "dcp_environment", "dcp_acoustic_sdk"):
            with self.subTest(dependency=dependency):
                self.assertTrue(CHECKER.check_graph(graph_with_edges([
                    ("dcp_platform_application", "bridge"), ("bridge", dependency)])))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_platform_application", "dcp_platform_job_transport"), ("dcp_platform_application", "dcp_platform_job"),
            ("dcp_platform_job_values", "dcp::execution_contract")])))
        self.assertTrue(CHECKER.check_graph(graph_with_edges([
            ("dcp_platform_job_values", "dcp_platform_application")])))

    def test_every_direct_and_transitive_forbidden_link(self):
        pairs = [(source, target) for source in CHECKER.MASTER for target in CHECKER.WORKER]
        pairs += [(source, target) for source in CHECKER.WORKER for target in CHECKER.MASTER]
        pairs += [(source, target) for source in CHECKER.PLUGIN for target in CHECKER.MASTER | CHECKER.WORKER | CHECKER.PLATFORM]
        for source, target in pairs:
            for transitive in (False, True):
                with self.subTest(source=source, target=target, transitive=transitive):
                    edges = [(source, "bridge"), ("bridge", target)] if transitive else [(source, target)]
                    errors = CHECKER.check_graph(graph_with_edges(edges))
                    expected = " -> ".join([source, "bridge", target] if transitive else [source, target])
                    self.assertTrue(any(expected in error for error in errors), errors)

    def test_v2_and_reference_protocols_cannot_enter_platform_or_generic_host(self):
        for source in ("dcp_platform_job_transport", "dcp_plugin_application"):
            for target in ("dcp_protocol_acoustic_v2", "dcp_test_protocol_acoustic_v1"):
                for transitive in (False, True):
                    with self.subTest(source=source, target=target, transitive=transitive):
                        edges = [(source, "bridge"), ("bridge", target)] if transitive else [(source, target)]
                        self.assertTrue(CHECKER.check_graph(graph_with_edges(edges)))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_acoustic_codec", "dcp_protocol_acoustic_v2"),
            ("dcp_acoustic_v1_reference_codec", "dcp_test_protocol_acoustic_v1"),
        ])))

    def test_sdk_cannot_link_local_solver_and_platform_cannot_link_acoustic_business(self):
        for source, dependency in [("dcp_acoustic_sdk", "dcp_acoustic_core"),
                                   ("dcp_acoustic_sdk_internal", "dcp_plugin_runtime"),
                                   ("dcp_platform_job_transport", "dcp_protocol_acoustic_v1"),
                                   ("dcp_platform_job", "dcp_acoustic_types"),
                                   ("dcp_plugin_application", "dcp_environment")]:
            with self.subTest(source=source, dependency=dependency):
                self.assertTrue(CHECKER.check_graph(graph_with_edges([(source, "helper"), ("helper", dependency)])))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([("dcp_acoustic", "dcp_acoustic_core")])))

    def test_acoustic_types_core_and_consumers_reject_transitive_dependencies(self):
        pairs = [(source, dependency)
                 for source in ("dcp_acoustic_types", "dcp_acoustic_contract_test")
                 for dependency in ("Eigen3::Eigen", "protobuf::libprotobuf", "httplib::httplib",
                                    "netCDF::netcdf", "dcp_plugin_runtime", "dcp_acoustic_core")]
        pairs += [("dcp_acoustic_core", dependency) for dependency in
                  ("dcp_acoustic_codec", "dcp_environment", "httplib::httplib",
                   "dcp_protocol_acoustic_v1", "dcp_acoustic_sdk", "dcp_acoustic_execution",
                   "dcp_model_adapter", "/opt/lib/libnetcdf.so")]
        for source, dependency in pairs:
            for transitive in (False, True):
                with self.subTest(source=source, dependency=dependency, transitive=transitive):
                    edges = [(source, "bridge"), ("bridge", dependency)] if transitive else [(source, dependency)]
                    expected = " -> ".join([source, "bridge", dependency] if transitive else [source, dependency])
                    self.assertTrue(any(expected in error for error in CHECKER.check_graph(graph_with_edges(edges))))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_acoustic_core", "dcp_acoustic_types"), ("dcp_acoustic_core", "Eigen3::Eigen"),
            ("dcp_acoustic_core", "Threads::Threads"), ("dcp_acoustic_codec", "dcp_acoustic_types"),
            ("dcp_acoustic_codec", "dcp_protocol_acoustic_v1"), ("dcp_acoustic_execution", "dcp_acoustic_codec"),
            ("dcp_acoustic_execution", "dcp_acoustic_core"), ("dcp_acoustic_execution", "dcp_environment")
        ])))

    def test_core_codec_environment_seams_cover_paths_aliases_and_bridges(self):
        pairs = [("dcp_acoustic_codec", dependency) for dependency in
                 ("dcp::acoustic_core", "/opt/lib/libdcp_acoustic_core.a", "-ldcp_acoustic_core",
                  "Eigen3::Eigen", "dcp::environment", "/opt/lib/libdcp_environment.so", "netCDF::netcdf",
                  "dcp_acoustic_execution", "dcp_model_adapter")]
        pairs += [("dcp_acoustic_core", dependency) for dependency in
                  ("dcp::environment", "/opt/lib/libdcp_environment.a", "-ldcp_environment", "netCDF::netcdf")]
        pairs += [("dcp_acoustic_sdk", "/opt/lib/libdcp_acoustic_core.a")]
        for source, dependency in pairs:
            with self.subTest(source=source, dependency=dependency):
                errors = CHECKER.check_graph(graph_with_edges([(source, "bridge"), ("bridge", dependency)]))
                self.assertTrue(any(f"{source} -> bridge -> {dependency}" in error for error in errors), errors)
        for source, header in [
                ("dcp_acoustic_codec", "/repo/src/modules/acoustic/include/acoustic/Acoustic.h"),
                ("dcp_acoustic_sdk", "/repo/src/modules/acoustic/include/acoustic/Acoustic.h"),
                ("dcp_acoustic_types", "/repo/src/modules/environment/include/environment/Environment.h")]:
            self.assertTrue(CHECKER.acoustic_header_errors(source, [Path(header)]))
        environment_value = ROOT / "src/modules/environment/include/environment/Environment.h"
        self.assertEqual([], CHECKER.acoustic_header_errors("dcp_acoustic_core", [environment_value]))
        self.assertTrue(CHECKER.acoustic_header_errors("dcp_acoustic_core", [
            ROOT / "src/modules/environment/src/data/NetcdfData.h"]))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_acoustic_execution", "dcp_environment"), ("dcp_acoustic_execution", "dcp_acoustic_core"),
            ("dcp_acoustic_execution", "dcp_acoustic_codec"), ("dcp_acoustic_codec", "dcp_acoustic_types")
        ])))

    def test_acoustic_private_and_transitive_headers_have_one_owner(self):
        private = ROOT / "src/modules/acoustic/src/solver/SectionSolve.h"
        for target in ("dcp_acoustic_codec", "dcp_acoustic_sdk", "dcp_acoustic_solver_test", "custom_consumer"):
            self.assertTrue(CHECKER.acoustic_header_errors(target, [private]))
        self.assertEqual([], CHECKER.acoustic_header_errors("dcp_acoustic_core", [private, Path("/usr/include/thread")]))
        protocol_private = ROOT / "src/modules/acoustic/protocol/src/SectionWireFields.h"
        self.assertEqual([], CHECKER.acoustic_header_errors("dcp_acoustic_codec", [protocol_private]))
        for target in ("dcp_acoustic_core", "dcp_acoustic_execution", "dcp_acoustic_section_codec_test", "custom_consumer"):
            self.assertTrue(CHECKER.acoustic_header_errors(target, [protocol_private]))
        plugin_private = ROOT / "src/plugins/acoustic/src/calculation/CalculationPlan.h"
        for target in {"dcp_acoustic_execution", "dcp_acoustic_native_fixture_tool"} | CHECKER.ACOUSTIC_BUSINESS_TESTS:
            self.assertEqual([], CHECKER.acoustic_header_errors(target, [plugin_private]))
        for target in ("dcp_acoustic", "dcp_acoustic_core", "dcp_acoustic_codec", "custom_consumer"):
            self.assertTrue(CHECKER.acoustic_header_errors(target, [plugin_private]))
        for header in ("/usr/include/Eigen/Core", "/usr/include/google/protobuf/message.h",
                       "/repo/src/modules/environment/include/environment/Environment.h", "/usr/include/netcdf.h"):
            self.assertTrue(CHECKER.acoustic_header_errors("dcp_acoustic_types", [Path(header)]))
        types = ROOT / "src/modules/acoustic/include/acoustic/AcousticTypes.h"
        self.assertEqual([], CHECKER.acoustic_header_errors("dcp_acoustic_types", [types]))
        protocol_public = ROOT / "src/modules/acoustic/protocol/include/acoustic_protocol/AcousticProtocol.h"
        self.assertTrue(CHECKER.acoustic_header_errors("dcp_acoustic_types", [protocol_public]))
        self.assertTrue(CHECKER.acoustic_header_errors("dcp_acoustic_core", [protocol_public]))

    def test_environment_rejects_acoustic_types_aliases_and_direct_libraries(self):
        for source in CHECKER.ENVIRONMENT:
            for dependency in ("dcp_acoustic_types", "dcp_acoustic_types", "dcp_acoustic_core",
                               "dcp_acoustic_execution", "dcp_acoustic_sdk", "dcp_protocol_acoustic_v1",
                               "dcp::acoustic", "dcp::acoustic_core", "/opt/lib/libdcp_acoustic.so.0.2",
                               "libdcp_acoustic_core.a", "-ldcp_acoustic",
                               "/opt/lib/libdcp_protocol_acoustic_v1.a", "-ldcp_protocol_acoustic_v1"):
                for transitive in (False, True):
                    with self.subTest(source=source, dependency=dependency, transitive=transitive):
                        edges = [(source, "bridge"), ("bridge", dependency)] if transitive else [(source, dependency)]
                        errors = CHECKER.check_graph(graph_with_edges(edges))
                        expected = " -> ".join([source, "bridge", dependency] if transitive else [source, dependency])
                        self.assertTrue(any(expected in error for error in errors), errors)
        graph = CHECKER.parse_graph(r'''digraph "dcp" {
            "a" [ label = "custom_library\\n(dcp::acoustic)" ];
            "b" [ label = "dcp_environment" ];
            "b" -> "a";
        }''')
        graph.update({target: set() for target in CHECKER.REQUIRED - graph.keys()})
        self.assertTrue(any("dcp::acoustic" in error for error in CHECKER.check_graph(graph)))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_environment", "netCDF::netcdf"),
            ("dcp_environment_reader_test", "dcp_environment"),
            ("dcp_environment_fixture_tool", "dcp_environment"),
            ("dcp_acoustic_execution", "dcp_environment"),
            ("dcp_acoustic_execution", "dcp_acoustic_core"),
        ])))

    def test_eigen_plugin_subdirectory_is_not_a_dcp_plugin_dependency(self):
        eigen_root = ROOT / ".offline-env/conan-home/p/b/eigen9104fa9b689ae/p/include/Eigen"
        for name in ("ArrayCwiseUnaryOps.h", "ArrayCwiseBinaryOps.h", "BlockMethods.h"):
            eigen_header = eigen_root / "src/plugins" / name
            with self.subTest(header=eigen_header):
                self.assertEqual([], CHECKER.acoustic_header_errors("dcp_acoustic_core", [eigen_header]))
                for pure in CHECKER.PURE_ACOUSTIC:
                    self.assertTrue(CHECKER.acoustic_header_errors(pure, [eigen_header]))
                for codec in CHECKER.ACOUSTIC_CODEC:
                    self.assertTrue(CHECKER.acoustic_header_errors(codec, [eigen_header]))
        # 同名目录不会让仓库自身的框架、插件公开入口或业务私有头进入数值实现。
        for header in (ROOT / "src/plugins/framework/execution/PluginRuntime.h",
                       ROOT / "src/plugins/acoustic/include/acoustic_plugin/AcousticPlugin.h",
                       ROOT / "src/plugins/acoustic/src/calculation/CalculationPlan.h"):
            with self.subTest(header=header):
                self.assertTrue(CHECKER.acoustic_header_errors("dcp_acoustic_core", [header]))

    def test_environment_actual_header_closure_rejects_bridged_acoustic_dependencies(self):
        for target in CHECKER.ENVIRONMENT:
            for header in ("include/dcp/acoustic/EnvironmentOptions.h",
                           "src/sdk/acoustic/Preparation/EnvironmentSelection.h",
                           "src/modules/acoustic/include/acoustic/AcousticTypes.h",
                           "src/platform/common/Protocol/Acoustic/SectionMessage.h",
                           "build/generated/acoustic_section_v1.pb.h"):
                with self.subTest(target=target, header=header):
                    self.assertTrue(CHECKER.acoustic_header_errors(target, [ROOT / header]))
            self.assertEqual([], CHECKER.acoustic_header_errors(target, [
                ROOT / "src/modules/environment/include/environment/Environment.h",
                ROOT / "test/support/EnvironmentFixture.h", Path("/usr/include/netcdf.h")
            ]))

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            target = "dcp_environment"
            output = root / f"CMakeFiles/{target}.dir/EnvironmentReader.cpp.o"
            output.parent.mkdir(parents=True)
            output.touch()
            entry = {"file": str(root / "EnvironmentReader.cpp"), "command": f"c++ -o {output} -c source.cpp",
                     "directory": directory, "output": str(output)}
            dependencies = (f"{output}: #deps 2, deps mtime 1 (VALID)\n"
                            f"    {root}/Bridge.h\n    {ROOT}/include/dcp/acoustic/EnvironmentOptions.h\n")
            with mock.patch.object(CHECKER, "run_tool", return_value=dependencies):
                errors = CHECKER.check_acoustic_headers([entry], root)
            self.assertTrue(any("环境目标包含声场或协议依赖" in error for error in errors), errors)

    def test_native_read_consumer_source_directory_does_not_weaken_header_ownership(self):
        target = "dcp_acoustic_native_environment_consumer"
        source = ROOT / "test/modules/acoustic/native/NativeEnvironmentConsumer.cpp"
        environment_header = ROOT / "src/modules/environment/include/environment/Environment.h"
        acoustic_header = ROOT / "src/modules/acoustic/include/acoustic/AcousticTypes.h"
        self.assertIn(target, CHECKER.ENVIRONMENT)
        self.assertIn("dcp_environment_native_session_test", CHECKER.ENVIRONMENT)
        self.assertIn("dcp_acoustic_native_preparation_test", CHECKER.HEADER_TARGETS)
        self.assertEqual([], CHECKER.acoustic_header_errors(
            target, [source, environment_header], source_file=source))
        self.assertTrue(CHECKER.acoustic_header_errors(
            target, [source, environment_header, acoustic_header], source_file=source))
        # 不能把来自别的 TU 的源文件借用成实现；自身源排除不按目录扩大。
        self.assertTrue(CHECKER.acoustic_header_errors(
            target, [source], source_file=ROOT / "test/Other.cpp"))

    def test_unconfigured_environment_tests_are_not_required(self):
        graph = graph_with_edges([("dcp_environment", "netCDF::netcdf")])
        self.assertEqual([], CHECKER.check_graph(graph))
        with tempfile.TemporaryDirectory() as directory:
            errors = CHECKER.check_acoustic_headers([], Path(directory), graph)
        self.assertFalse(any("dcp_environment_reader_test" in error or
                             "dcp_environment_fixture_tool" in error for error in errors), errors)
        self.assertTrue(any("缺少环境实际编译记录：dcp_environment" == error for error in errors))

    def test_interface_types_require_two_actual_compiled_header_consumers(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            entries = []
            dependencies = {}
            types = ROOT / "src/modules/acoustic/include/acoustic/AcousticTypes.h"
            for target in CHECKER.ACOUSTIC_VALUE_CONSUMERS:
                source = root / f"{target}.cpp"
                source.touch()
                output = root / f"CMakeFiles/{target}.dir/Consumer.cpp.o"
                output.parent.mkdir(parents=True)
                output.touch()
                entries.append({"file": str(source), "command": f"c++ -o {output} -c {source}",
                                "directory": directory, "output": str(output)})
                dependencies[str(output.relative_to(root))] = (
                    f"{output}: #deps 2, deps mtime 1 (VALID)\n    {source}\n    {types}\n")

            def closure(command, _):
                return dependencies[command[-1]]

            with mock.patch.object(CHECKER, "run_tool", side_effect=closure):
                actual = CHECKER.check_acoustic_headers(entries, root)
            self.assertFalse(any("dcp_acoustic_types" in error for error in actual), actual)
            for target in CHECKER.ACOUSTIC_VALUE_CONSUMERS:
                key = f"CMakeFiles/{target}.dir/Consumer.cpp.o"
                original = dependencies[key]
                dependencies[key] = original.replace(f"    {types}\n", "")
                with mock.patch.object(CHECKER, "run_tool", side_effect=closure):
                    missing = CHECKER.check_acoustic_headers(entries, root)
                self.assertIn(f"缺少声学值头实际消费者证据：dcp_acoustic_types -> {target}", missing)
                dependencies[key] = original
            # INTERFACE 目标没有自己编译的对象，也不能用伪造其 TU 替代真实消费者。
            absent = CHECKER.check_acoustic_headers([], root)
            self.assertNotIn("缺少声学实际编译记录：dcp_acoustic_types", absent)
            self.assertEqual(len(CHECKER.ACOUSTIC_VALUE_CONSUMERS),
                             sum("缺少声学值头实际消费者证据" in error for error in absent))
            fake_source = root / "Interface.cpp"
            fake_source.touch()
            fake_output = root / "CMakeFiles/dcp_acoustic_types.dir/Interface.cpp.o"
            fake_output.parent.mkdir(parents=True)
            fake_output.touch()
            fake_entry = {"file": str(fake_source), "command": f"c++ -o {fake_output} -c {fake_source}",
                          "directory": directory, "output": str(fake_output)}
            dependencies[str(fake_output.relative_to(root))] = (
                f"{fake_output}: #deps 2, deps mtime 1 (VALID)\n    {fake_source}\n    {types}\n")
            with mock.patch.object(CHECKER, "run_tool", side_effect=closure):
                forged = CHECKER.check_acoustic_headers([fake_entry], root)
            self.assertEqual(len(CHECKER.ACOUSTIC_VALUE_CONSUMERS),
                             sum("缺少声学值头实际消费者证据" in error for error in forged))

    def test_removed_acoustic_targets_are_not_permitted_as_compatibility_libraries(self):
        for target in ("dcp_acoustic_contract", "dcp_acoustic_solver", "dcp_acoustic_preparation",
                       "dcp_acoustic_request_codec", "dcp_acoustic_result_codec", "dcp_environment_types"):
            with self.subTest(target=target):
                self.assertIn(f"正式构建包含已移除目标：{target}",
                              CHECKER.check_graph(graph_with_edges([("custom_consumer", target)])))

    def test_environment_missing_actual_evidence_fails_closed(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for target in CHECKER.ENVIRONMENT:
                with self.subTest(target=target):
                    absent = CHECKER.check_acoustic_headers([], root, CHECKER.ENVIRONMENT)
                    self.assertTrue(any(f"缺少环境实际编译记录：{target}" in error for error in absent))
                    output = root / f"CMakeFiles/{target}.dir/Environment.cpp.o"
                    entry = {"file": str(root / "Environment.cpp"), "command": f"c++ -o {output} -c source.cpp",
                             "directory": directory, "output": str(output)}
                    missing = CHECKER.check_acoustic_headers([entry], root)
                    self.assertTrue(any("缺少环境已编译对象" in error for error in missing))
                    output.parent.mkdir(parents=True)
                    output.touch()
                    for dependencies in ("missing dependencies", f"{output}: #deps 0, deps mtime 1 (VALID)"):
                        with mock.patch.object(CHECKER, "run_tool", return_value=dependencies):
                            invalid = CHECKER.check_acoustic_headers([entry], root)
                        self.assertTrue(any("缺少环境实际编译依赖" in error for error in invalid))
                    incomplete = f"{output}: #deps 1, deps mtime 1 (VALID)\n    {root}/OnlyBridge.h\n"
                    with mock.patch.object(CHECKER, "run_tool", return_value=incomplete):
                        invalid = CHECKER.check_acoustic_headers([entry], root, CHECKER.ENVIRONMENT)
                    self.assertTrue(any("环境实际编译依赖未包含源文件" in error for error in invalid))

    def test_standalone_and_cross_module_tests_are_allowed(self):
        graph = graph_with_edges([
            ("dcp_platform_integration_test", "dcp_standalone_core"),
            ("dcp_standalone_core", "dcp_platform_job_values"),
            ("dcp_cross_module_test", "dcp_platform_job_values"),
            ("dcp_cross_module_test", "dcp_plugin_runtime"),
            ("dcp_platform_job", "SQLite::SQLite3"),
        ])
        self.assertEqual([], CHECKER.check_graph(graph))
        graph["dcp_platform_job_values"].add("dcp_cross_module_test")
        self.assertTrue(CHECKER.check_graph(graph))

    def test_each_required_target_must_exist(self):
        for missing in CHECKER.REQUIRED:
            with self.subTest(missing=missing):
                graph = graph_with_edges()
                del graph[missing]
                self.assertTrue(any(missing in error for error in CHECKER.check_graph(graph)))

    def test_shared_protocols_and_contract_consumers_match_current_cmake_targets(self):
        protocols = {"dcp_protocol_" + path.stem for path in (ROOT / "src/contracts/protocol").glob("*.proto")}
        self.assertEqual(len(protocols), 9)
        self.assertEqual(CHECKER.SHARED_PROTOCOL, protocols)
        self.assertTrue(protocols <= CHECKER.REQUIRED)
        self.assertTrue(all(name == name.strip() and not any(char.isspace() for char in name)
                            for name in CHECKER.REQUIRED))
        contracts_cmake = (ROOT / "test/contracts/CMakeLists.txt").read_text(encoding="utf-8")
        consumers = set(re.findall(r"dcp_add_gtest\((dcp_contracts_\w+)", contracts_cmake))
        self.assertEqual({name for name in CHECKER.CORE_TESTS if name.startswith("dcp_contracts_")}, consumers)
        self.assertEqual(consumers, {"dcp_contracts_execution_contract_test", "dcp_contracts_plugin_contract_test"})

    def test_sqlite_alias_and_direct_library_links(self):
        for sqlite in ("SQLite::SQLite3", "sqlite3", "CONAN_LIB::sqlite3_SQLite_SQLite3_sqlite3_RELEASE",
                       "/opt/lib/libsqlite3.so.0", "libsqlite3.a"):
            with self.subTest(sqlite=sqlite):
                self.assertTrue(CHECKER.check_graph(graph_with_edges([("dcp_platform_job_values", sqlite)])))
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
                               "dcp_worker_rpc", "dcp_plugin_application"):
                with self.subTest(core=core, dependency=dependency):
                    graph = graph_with_edges([(core, "helper"), ("helper", dependency)])
                    self.assertTrue(CHECKER.check_graph(graph))
        graph = CHECKER.parse_graph(r'''digraph "dcp" {
            "a" [ label = "custom_library\n(dcp::brpc)" ];
            "b" [ label = "dcp_platform_job_values" ];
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
            prior = len(CHECKER.CORES | CHECKER.CORE_TESTS | (CHECKER.ACOUSTIC - {"dcp_acoustic_types"}) |
                        {"dcp_environment", "dcp_acoustic", "dcp_acoustic_execution"})
            production = sum(len(record["sources"]) for record in CHECKER.MODULE_ROLES.values())
            self.assertEqual(prior + production + len(CHECKER.ACOUSTIC_VALUE_CONSUMERS), len(errors))
            for target in CHECKER.CORES | CHECKER.CORE_TESTS:
                self.assertIn(f"缺少核心实际编译记录：{target}", errors)

    def test_acoustic_missing_object_or_valid_dependencies_fails_closed(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            target = "dcp_acoustic_core"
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
                       for target in ("dcp_platform_job_values", "dcp_platform_job")]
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
