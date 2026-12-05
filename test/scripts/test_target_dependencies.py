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
    def setUp(self):
        # 纯规则单测自行提供声学归属夹具，不要求初始化具体插件仓库。
        owners = {
            "plugins/acoustic/src/AcousticResultCbor.h": "dcp_fast_acoustic_cbor_reader",
        }
        patcher = mock.patch.dict(CHECKER.FILE_OWNERS, owners)
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_compile_record_names_relative_object_and_source_without_checking_policy(self):
        entry = {"directory": "/tmp/dcp-build", "file": "/workspace/dcp/State.cpp",
                 "command": 'c++ -I"/tmp/headers with spaces" -o CMakeFiles/dcp_platform_job.dir/State.cpp.o -c State.cpp'}
        record = CHECKER.compile_record(entry)
        self.assertEqual(record.target, "dcp_platform_job")
        self.assertEqual(record.source_path, Path(entry["file"]))
        self.assertEqual(record.object_path, Path("/tmp/dcp-build/CMakeFiles/dcp_platform_job.dir/State.cpp.o"))
        self.assertIn("-I/tmp/headers with spaces", record.arguments)

    def test_standard_partition_requires_strict_effective_compiler_option(self):
        for target in ("dcp_fast_acoustic_core", "dcp_fast_acoustic_output", "dcp_fast_acoustic_cbor_reader", "dcp_test_algo", "dcp_platform_job",
                       "dcp_protocol_task_execution", "dcp_new_consumer_test"):
            standard = "17" if target in CHECKER.CXX17_TARGETS else "20"
            record = CHECKER.CompileRecord(target, ROOT / "Example.cpp", ROOT / "Example.o",
                                           ["c++", "-std=c++" + standard])
            self.assertEqual([], CHECKER.compile_option_errors(record))
            for wrong in ([], ["-std=gnu++" + standard], ["-std=c++17" if standard == "20" else "-std=c++20"]):
                with self.subTest(target=target, options=wrong):
                    invalid = CHECKER.CompileRecord(target, record.source_path, record.object_path, ["c++", *wrong])
                    self.assertTrue(CHECKER.compile_option_errors(invalid))
            # 编译器只使用最后一个标准选项，不能用前面的合规参数掩盖末尾覆盖。
            invalid = CHECKER.CompileRecord(target, record.source_path, record.object_path,
                                            [*record.arguments, "-std=c++23"])
            self.assertTrue(CHECKER.compile_option_errors(invalid))
        probe = CHECKER.CompileRecord("cmTC_probe", ROOT / "Probe.cpp", ROOT / "Probe.o", ["c++"])
        self.assertEqual([], CHECKER.compile_option_errors(probe))

    def test_cmake_316_strict_cxx20_alias_is_accepted_without_enabling_gnu_extensions(self):
        record = CHECKER.CompileRecord("dcp_platform_job", ROOT / "Example.cpp", ROOT / "Example.o",
                                       ["c++", "-std=c++17", "-std=c++2a"])
        self.assertEqual([], CHECKER.compile_option_errors(record))
        for target, option in (("dcp_test_algo", "c++2a"), ("dcp_platform_job", "gnu++2a"),
                               ("dcp_platform_job", "c++17")):
            with self.subTest(target=target, option=option):
                invalid = CHECKER.CompileRecord(target, record.source_path, record.object_path,
                                                [*record.arguments, "-std=" + option])
                self.assertTrue(CHECKER.compile_option_errors(invalid))

    def test_configured_compile_objects_use_ninja_rules_without_a_target_whitelist(self):
        output = """src/CMakeFiles/dcp_added_test.dir/Example.cpp.o: CXX_COMPILER__dcp_added_test_unscanned_Debug
src/CMakeFiles/dcp_protocol_new.dir/new.pb.cc.o: CXX_COMPILER__dcp_protocol_new_Debug
CMakeFiles/cmTC_probe.dir/probe.cpp.o: CXX_COMPILER__cmTC_probe_Debug
libdcp_new.so: CXX_SHARED_LIBRARY_LINKER__dcp_new_Debug
"""
        build_dir = Path("/tmp/dcp-policy")
        with mock.patch.object(CHECKER, "run_tool", return_value=output):
            objects = CHECKER.configured_compile_objects(build_dir)
        self.assertEqual(objects, {
            ("dcp_added_test", build_dir / "src/CMakeFiles/dcp_added_test.dir/Example.cpp.o"),
            ("dcp_protocol_new", build_dir / "src/CMakeFiles/dcp_protocol_new.dir/new.pb.cc.o"),
        })

    def test_compilation_policy_rejects_missing_or_stale_records_and_empty_selection(self):
        with tempfile.TemporaryDirectory() as directory:
            build_dir = Path(directory)
            (build_dir / "build.ninja").touch()
            record = CHECKER.CompileRecord("dcp_new_test", ROOT / "Example.cpp", build_dir / "Example.o",
                                           ["c++", "-std=c++20"])
            recorded = (record.target, record.object_path)
            missing = ("dcp_protocol_added", build_dir / "Generated.o")
            with mock.patch.object(CHECKER, "configured_compile_objects", return_value={recorded, missing}):
                errors = CHECKER.check_compilation_policy([record], build_dir)
                self.assertEqual(len(errors), 1)
                self.assertIn("缺少标准分区实际编译记录：dcp_protocol_added", errors[0])
            with mock.patch.object(CHECKER, "configured_compile_objects", return_value={missing}):
                errors = CHECKER.check_compilation_policy([record], build_dir)
                self.assertTrue(any("不属于当前 Ninja 配置" in error for error in errors))
            with mock.patch.object(CHECKER, "configured_compile_objects", return_value=set()):
                self.assertTrue(CHECKER.check_compilation_policy([], build_dir))

    def test_cxx17_compatibility_target_requires_a_compiled_object(self):
        with tempfile.TemporaryDirectory() as directory:
            build_dir = Path(directory)
            (build_dir / "build.ninja").touch()
            record = CHECKER.CompileRecord("dcp_test_algo", ROOT / "TestAlgo.cpp", build_dir / "TestAlgo.o",
                                           ["c++", "-std=c++17"])
            with mock.patch.object(CHECKER, "configured_compile_objects",
                                   return_value={(record.target, record.object_path)}):
                errors = CHECKER.check_compilation_policy([record], build_dir)
            self.assertEqual(len(errors), 1)
            self.assertIn("C++17 兼容边界已编译对象", errors[0])

    def test_concrete_plugin_compiles_with_only_public_sdk_headers(self):
        build_dir = ROOT / "build"
        sdk_root = ROOT / "sdk/include"
        public = [sdk_root / "dcp/plugin/Abi.h", Path("/dependencies/nlohmann/json.hpp")]
        record = CHECKER.CompileRecord("dcp_model_abi", ROOT / "plugins/model/src/ModelAbi.cpp",
                                       build_dir / "ModelAbi.cpp.o", ["c++", "-I" + str(sdk_root)])
        self.assertEqual([], CHECKER.plugin_header_errors(record, public, build_dir))
        leaked = CHECKER.CompileRecord(record.target, record.source_path, record.object_path,
                                       [*record.arguments, "-I../src", "-isystem", str(ROOT / "src/platform")])
        self.assertEqual(2, len(CHECKER.plugin_header_errors(leaked, public, build_dir)))
        for header in (ROOT / "src/contracts/PluginContract.h", sdk_root / "dcp/plugin/Private.h",
                       build_dir / "generated/Task.pb.h", Path("/dependencies/yaml-cpp/yaml.h")):
            with self.subTest(header=header):
                self.assertEqual(1, len(CHECKER.plugin_header_errors(record, [*public, header], build_dir)))

    def test_json_functionality_follows_actual_headers_and_effective_macro_options(self):
        options = ["c++", "-std=c++20", "-DJSON_HAS_CPP_11=1", "-D", "JSON_HAS_CPP_14=1",
                   "-DJSON_HAS_CPP_17=1", "-DJSON_HAS_THREE_WAY_COMPARISON=0", "-DJSON_HAS_RANGES=0"]
        record = CHECKER.CompileRecord("dcp_json_consumer", ROOT / "Example.cpp", ROOT / "Example.o", options)
        for header in ("/dependencies/nlohmann/json.hpp", "/dependencies/nlohmann/json_fwd.hpp",
                       "/dependencies/nlohmann/detail/value_t.hpp"):
            with self.subTest(header=header):
                self.assertEqual([], CHECKER.json_definition_errors(record, [Path(header)]))
        without_macros = CHECKER.CompileRecord(record.target, record.source_path, record.object_path, ["c++"])
        self.assertEqual([], CHECKER.json_definition_errors(without_macros, [Path("/usr/include/vector")]))
        for option in ("-UJSON_HAS_CPP_17", "-DJSON_HAS_THREE_WAY_COMPARISON=1", "-DJSON_HAS_RANGES=1",
                       "-DJSON_HAS_CPP_20=0", "-DJSON_HAS_CPP_23=1"):
            with self.subTest(option=option):
                invalid = CHECKER.CompileRecord(record.target, record.source_path, record.object_path,
                                                [*options, option])
                self.assertTrue(CHECKER.json_definition_errors(invalid, [Path("/dependencies/nlohmann/json.hpp")]))
        restored = CHECKER.CompileRecord(record.target, record.source_path, record.object_path,
                                         [*options, "-DJSON_HAS_CPP_20=1", "-U", "JSON_HAS_CPP_20"])
        self.assertEqual([], CHECKER.json_definition_errors(restored, [Path("/dependencies/nlohmann/json.hpp")]))

    def test_compilation_policy_checks_json_macros_from_indirect_actual_dependencies(self):
        with tempfile.TemporaryDirectory() as directory:
            build_dir = Path(directory)
            (build_dir / "build.ninja").touch()
            output = build_dir / "Example.o"
            output.touch()
            record = CHECKER.CompileRecord("dcp_consumer_test", ROOT / "Example.cpp", output,
                                           ["c++", "-std=c++20"])
            with mock.patch.object(CHECKER, "configured_compile_objects", return_value={(record.target, output)}):
                ordinary = CHECKER.ObjectDependencies("(VALID)", [record.source_path, Path("/usr/include/vector")])
                with mock.patch.object(CHECKER, "read_object_dependencies", return_value=ordinary):
                    self.assertEqual([], CHECKER.check_compilation_policy([record], build_dir))
                indirect = CHECKER.ObjectDependencies("(VALID)", [record.source_path,
                                                      Path("/dependencies/nlohmann/detail/value_t.hpp")])
                with mock.patch.object(CHECKER, "read_object_dependencies", return_value=indirect):
                    self.assertTrue(any("JSON 功能面不一致" in error for error in
                                        CHECKER.check_compilation_policy([record], build_dir)))
                with mock.patch.object(CHECKER, "read_object_dependencies", return_value=CHECKER.ObjectDependencies("", [])):
                    self.assertTrue(any("有效头闭包" in error for error in
                                        CHECKER.check_compilation_policy([record], build_dir)))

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

    def test_persistent_storage_sqlite_remains_a_private_implementation_dependency(self):
        sqlite = "SQLite::SQLite3"
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_payload", "dcp_storage"), ("dcp_storage", sqlite),
            (sqlite, "CONAN_LIB::sqlite3_SQLite_SQLite3_sqlite3_DEBUG")])))
        # 合法分支不能让另一条未经过 storage 的相同 SQLite 目标免检。
        self.assertTrue(CHECKER.check_graph(graph_with_edges([
            ("dcp_payload", "dcp_storage"), ("dcp_storage", sqlite),
            ("dcp_payload", "another_bridge"), ("another_bridge", sqlite)])))
        for source in CHECKER.FOUNDATIONS - {"dcp_storage"}:
            with self.subTest(source=source):
                self.assertTrue(CHECKER.check_graph(graph_with_edges([(source, sqlite)])))

    def test_stateful_plugin_author_api_may_include_its_own_headers_only(self):
        self.assertEqual(CHECKER.MODULE_ROLES["dcp_plugin_api"]["role"], "state")
        self.assertFalse(CHECKER.forbidden("dcp_plugin_api", "dcp_plugin_api"))
        source = ROOT / "src/plugins/framework/api/PluginExecutionContext.cpp"
        self.assertEqual([], CHECKER.layer_source_errors(source, '#include "PluginExecutionContext.h"'))
        self.assertTrue(CHECKER.forbidden("dcp_plugin_api", "dcp_plugin_runtime"))
        self.assertTrue(CHECKER.forbidden("dcp_plugin_api", "dcp_storage"))

    def test_runtime_rejects_direct_and_transitive_transport_dependencies(self):
        for source in ("dcp_platform_job", "dcp_payload", "dcp_plugin_runtime"):
            for target in ("dcp_task_stream", "dcp_protocol_task_execution", "dcp_execution_client", "dcp_execution_codec",
                           "protobuf::libprotobuf", "dcp_platform_application"):
                with self.subTest(source=source, target=target):
                    self.assertTrue(CHECKER.check_graph(graph_with_edges([
                        (source, "bridge"), ("bridge", target)])))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_platform_job", "dcp_payload"), ("dcp_platform_job", "dcp_platform_job_values"),
            ("dcp_platform_task_transport", "dcp_platform_task"), ("dcp_platform_job", "dcp::brpc")])))

    def test_job_task_session_and_optional_input_keep_one_way_dependencies(self):
        pairs = [(source, target) for source in CHECKER.TASK for target in CHECKER.JOB]
        pairs += [(source, "dcp_platform_task_transport") for source in CHECKER.JOB]
        pairs += [("dcp_platform_task", "dcp_platform_execution")]
        pairs += [("dcp_platform_node_client", "dcp_platform_node_session")]
        pairs += [(source, "dcp_platform_node") for source in CHECKER.NODE_SESSION]
        pairs += [("dcp_plugin_runtime", target) for target in CHECKER.PLUGIN_INPUT]
        pairs += [(source, "dcp_plugin_runtime") for source in CHECKER.PLUGIN_INPUT]
        pairs += [("dcp_plugin_api", target) for target in
                  ("dcp_plugin_runtime", "dcp_plugin_rpc", "dcp_storage", "SQLite::SQLite3", "protobuf::libprotobuf")]
        for source, target in pairs:
            for transitive in (False, True):
                with self.subTest(source=source, target=target, transitive=transitive):
                    edges = [(source, "bridge"), ("bridge", target)] if transitive else [(source, target)]
                    self.assertTrue(CHECKER.check_graph(graph_with_edges(edges)))
        for target in ("dcp::platform_node", "-ldcp_platform_node", "/opt/lib/libdcp_platform_node.so.1"):
            with self.subTest(target=target):
                self.assertTrue(CHECKER.check_graph(graph_with_edges([("dcp_platform_node_client", target)])))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_platform_job", "dcp_platform_task"),
            ("dcp_platform_task", "dcp_platform_node"),
            ("dcp_platform_node_session", "dcp_platform_node_values"),
            ("dcp_platform_node_client", "dcp_platform_node_values"),
            ("dcp_plugin_application", "dcp_plugin_rpc"),
            ("dcp_plugin_application", "dcp_plugin_input_snapshot"),
            ("dcp_plugin_json_input", "dcp_plugin_api")
        ])))

    def test_node_client_cannot_reintroduce_session_implementation_through_alias_or_headers(self):
        for target in ("dcp_platform_node_session", "dcp::platform_node_session",
                       "-ldcp_platform_node_session", "/opt/lib/libdcp_platform_node_session.a"):
            for transitive in (False, True):
                with self.subTest(target=target, transitive=transitive):
                    edges = [("dcp_platform_node_client", "bridge"), ("bridge", target)] if transitive else [
                        ("dcp_platform_node_client", target)]
                    self.assertTrue(CHECKER.check_graph(graph_with_edges(edges)))
        source = ROOT / "src/platform/node/NodeControlClient.cpp"
        self.assertTrue(CHECKER.layer_source_errors(source, '#include "node/NodeSession.h"'))
        self.assertTrue(CHECKER.runtime_header_errors(
            "dcp_platform_node_client", [ROOT / "src/platform/node/NodeSession.h"]))
        self.assertEqual([], CHECKER.runtime_header_errors(
            "dcp_platform_node_client", [ROOT / "src/platform/node/NodeTypes.h",
                                        ROOT / "build/generated/node_control.pb.h"]))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_platform_node_client", "dcp_platform_node_values"),
            ("dcp_platform_node_session", "dcp_platform_node_values")])))

    def test_role_rpc_only_links_protocol_and_infrastructure(self):
        forbidden = ("dcp_platform_node", "dcp_platform_task", "dcp_platform_execution",
                     "dcp_platform_application", "dcp_platform_task_values", "dcp_platform_task_transport")
        for target in forbidden:
            for transitive in (False, True):
                with self.subTest(target=target, transitive=transitive):
                    edges = [("dcp_platform_role_rpc", "bridge"), ("bridge", target)] if transitive else [
                        ("dcp_platform_role_rpc", target)]
                    self.assertTrue(CHECKER.check_graph(graph_with_edges(edges)))
        for target in ("dcp::platform_execution", "-ldcp_platform_application",
                       "/opt/lib/libdcp_platform_task.so.1"):
            self.assertTrue(CHECKER.check_graph(graph_with_edges([("dcp_platform_role_rpc", target)])))
        source = ROOT / "src/platform/application/CombinedTaskRpc.cpp"
        for header in ("execution/NodeExecutionService.h", "application/PlatformExecutionRuntime.h"):
            with self.subTest(header=header):
                self.assertTrue(CHECKER.layer_source_errors(source, f'#include "{header}"'))
                self.assertTrue(CHECKER.runtime_header_errors(
                    "dcp_platform_role_rpc", [ROOT / "src/platform" / header]))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_platform_role_rpc", "dcp_protocol_workflow"),
            ("dcp_platform_role_rpc", "dcp_protocol_task_lifecycle"),
            ("dcp_platform_role_rpc", "dcp::brpc"), ("dcp_platform_role_rpc", "dcp_log")])))
        self.assertEqual([], CHECKER.layer_source_errors(source,
                         '#include "workflow.pb.h"\n#include "infra/log/Log.h"'))
        self.assertEqual([], CHECKER.runtime_header_errors(
            "dcp_platform_role_rpc", [ROOT / "build/generated/workflow.pb.h"]))

    def test_generation_cannot_interpret_protocol_and_local_ports_keep_value_boundaries(self):
        for relative in ("src/platform/application/PlatformGeneration.cpp",
                         "src/plugins/framework/application/PluginHostGeneration.cpp"):
            source = ROOT / relative
            for content in ('#include "workflow.pb.h"', 'request->requester_instance_id();',
                            'request->state().reporter_instance_id();',
                            'dcp::workflow::ChildTaskHeader request;',
                            'protocol::ReadTaskReport(request);',
                            '#include "dcp/ProtocolVersion.h"'):
                with self.subTest(source=relative, content=content):
                    self.assertTrue(CHECKER.layer_source_errors(source, content))
            self.assertEqual([], CHECKER.layer_source_errors(source,
                             'auto id = ports.identity.instanceId;\n'
                             '// request->requester_instance_id();\n'
                             'const char* note = "requester_instance_id()";'))
        ports = ROOT / "src/platform/application/ExecutionPorts.h"
        for header in ("application/PlatformExecutionRuntime.h", "ControlRuntime.h", "task/TaskControlRpc.h"):
            with self.subTest(header=header):
                self.assertTrue(CHECKER.layer_source_errors(ports, f'#include "{header}"'))
        self.assertEqual([], CHECKER.layer_source_errors(ports,
                         '#include "task/TaskPublication.h"\n#include "transport/TaskStream.h"\n'
                         '#include "execution/ExecutionTypes.h"'))
        # Publication 本身拥有传输职责，不能套用仅限本地端口文件的实现头限制。
        self.assertEqual([], CHECKER.layer_source_errors(
            ROOT / "src/platform/task/TaskPublication.cpp", '#include "task/TaskControlRpc.h"'))

    def test_plugin_contracts_cannot_restore_retired_author_bundles(self):
        source = ROOT / "src/plugins/framework/api/Plugin.h"
        for retired in ("PluginDefinition", "PluginCapabilities", "PluginCapacity",
                        "PluginOperationCapability", "LoadedPlugin", "PluginLoader"):
            for statement in (f"struct {retired} {{}};", f"using {retired} = PluginContract;"):
                with self.subTest(statement=statement):
                    errors = CHECKER.layer_source_errors(source, statement)
                    self.assertTrue(any("旧插件契约" in error for error in errors))
        self.assertEqual([], CHECKER.layer_source_errors(
            source, 'const char* diagnostic = "LoadedPlugin"; // PluginDefinition 已删除\n'
                    '#include "contracts/PluginRegistration.h"\nclass Plugin {};'))
        self.assertEqual([], CHECKER.layer_source_errors(
            ROOT / "src/plugins/framework/api/PluginExecutionConfig.h",
            '#include "contracts/PluginRegistration.h"\nstruct PluginExecutionConfig {};'))
        for source in ("src/contracts/PluginRegistration.h",
                       "src/plugins/framework/api/PluginExecutionConfig.h"):
            with self.subTest(source=source):
                self.assertTrue(CHECKER.layer_source_errors(
                    ROOT / source, '#include "plugins/framework/execution/PluginRuntime.h"'))

    def test_framework_child_modules_and_task_value_consumer_remain_guarded(self):
        targets = {target for target, record in CHECKER.MODULE_ROLES.items()
                   if record["module"].startswith("plugins.framework.")}
        self.assertEqual(targets, CHECKER.GENERIC_PLUGIN)
        self.assertTrue(CHECKER.PLUGIN_INPUT <= targets)
        self.assertIn("dcp_platform_task_values", CHECKER.CORES)
        self.assertIn("dcp_platform_task_tree_test", CHECKER.CORE_TESTS)
        for target in targets:
            self.assertTrue(CHECKER.check_graph(graph_with_edges([(target, "dcp_platform_task_values")])))
        self.assertTrue(CHECKER.check_graph(graph_with_edges([("custom", "dcp_platform_job_transport")])))

    def test_module_dependency_rules_cover_explicit_headers_and_runtime_closure(self):
        for source, header in (("src/platform/task/TaskCoordinator.cpp", "job/JobTypes.h"),
                               ("src/platform/node/NodeSession.cpp", "node/NodeService.h"),
                               ("src/plugins/framework/execution/PluginRuntime.cpp",
                                "plugins/framework/input/JsonInput.h"),
                               ("src/plugins/framework/input/JsonInput.cpp",
                                "plugins/framework/execution/PluginRuntime.h")):
            with self.subTest(source=source, header=header):
                self.assertTrue(CHECKER.layer_source_errors(ROOT / source, f'#include "{header}"'))
        self.assertTrue(CHECKER.runtime_header_errors(
            "dcp_platform_task", [ROOT / "src/platform/job/JobTypes.h"]))
        self.assertTrue(CHECKER.runtime_header_errors(
            "dcp_platform_node_session", [ROOT / "src/platform/node/NodeService.h"]))
        self.assertTrue(CHECKER.runtime_header_errors(
            "dcp_plugin_runtime", [ROOT / "src/plugins/framework/input/InputSnapshotWriter.h"]))
        self.assertEqual([], CHECKER.runtime_header_errors(
            "dcp_platform_node_session", [ROOT / "src/platform/node/NodeTypes.h"]))

    def test_layer_sources_reject_ownership_inversions_and_allow_value_ports(self):
        for path, include in (("src/platform/job/JobTypes.h", "job/JobService.h"),
                              ("src/platform/job/JobRegistry.h", "transport/TaskStream.h"),
                              ("src/platform/execution/NodeExecutionService.cpp", "task_execution.pb.h"),
                              ("src/plugins/framework/execution/ExecutionRuntime.h", "plugins/framework/delivery/PluginRuntimeRpc.h"),
                              ("src/platform/execution/PluginInvocationRpc.h", "plugins/framework/api/Plugin.h")):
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
            ("brpc::brpc", "dcp_protocol_task_execution")])))

    def test_plugin_implementations_only_link_author_targets_directly(self):
        edges = [("dcp_model_abi", "dcp_plugin_abi"),
                 ("dcp_model_abi", "dcp_model_native")]
        self.assertEqual([], CHECKER.check_graph(graph_with_edges(edges)))
        for internal in ("dcp::plugin_runtime", "dcp::_sdk_plugin_runtime", "brpc::brpc", "SQLite::SQLite3"):
            with self.subTest(internal=internal):
                errors = CHECKER.check_graph(graph_with_edges(edges + [("dcp_model_abi", internal)]))
                self.assertTrue(any("插件必须通过公开 SDK 目标" in error for error in errors))
        model = ROOT / "plugins/model/src/ModelAbi.cpp"
        self.assertTrue(CHECKER.layer_source_errors(
            model, '#include "plugins/framework/application/PluginProcessOptions.h"'))
        self.assertEqual([], CHECKER.layer_source_errors(
            model, '#include <dcp/plugin/Abi.h>'))
        self.assertTrue(CHECKER.layer_source_errors(model, '#include <dcp/plugin/Internal.h>'))
        self.assertTrue(CHECKER.layer_source_errors(model, '#include <yaml-cpp/yaml.h>'))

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
            self.assertTrue(CHECKER.runtime_header_errors(target, [ROOT / "build/generated/task_execution.pb.h"]))
            self.assertTrue(CHECKER.runtime_header_errors(target, [ROOT / "src/transport/TaskStream.h"]))
            self.assertEqual([], CHECKER.runtime_header_errors(target, [
                ROOT / "src/transport/TaskExecution.h", Path("/usr/include/bthread/mutex.h")]))
        with tempfile.TemporaryDirectory() as directory:
            build_dir = Path(directory)
            output = build_dir / "CMakeFiles/dcp_platform_job.dir/Job.cpp.o"
            output.parent.mkdir(parents=True)
            output.touch()
            entry = {"directory": directory, "file": str(ROOT / "src/platform/job/Job.cpp"),
                     "command": f"c++ -o {output} -c Job.cpp"}
            dependencies = f"{output}: #deps 1, deps mtime 1 (VALID)\n    {ROOT}/build/generated/task_execution.pb.h\n"
            with mock.patch.object(CHECKER, "run_tool", return_value=dependencies):
                self.assertTrue(CHECKER.check_runtime_headers([CHECKER.compile_record(entry)], build_dir))
            output.unlink()
            self.assertTrue(CHECKER.check_runtime_headers([CHECKER.compile_record(entry)], build_dir))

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
                       "src/plugins/framework/delivery/PluginRuntimeRpc.cpp"):
            for header in ("node_control.pb.h", "node_execution.pb.h", "task_control.pb.h", "http_gateway.pb.h"):
                with self.subTest(source=source, header=header):
                    self.assertTrue(CHECKER.layer_source_errors(ROOT / source, f'#include "{header}"'))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_execution_client", "dcp_protocol_task_execution"),
            ("dcp_plugin_rpc", "dcp_protocol_task_execution"),
            ("dcp_platform_node_transport", "dcp_protocol_task_control")
        ])))

    def test_http_service_registration_proto_stays_private_to_platform_api(self):
        target = "dcp_protocol_platform_http"
        self.assertIn(target, CHECKER.PLATFORM_PROTOCOL)
        self.assertIn(target, CHECKER.REQUIRED)
        self.assertNotIn(target, CHECKER.SHARED_PROTOCOL)
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_platform_application", "dcp_platform_api"),
            ("dcp_platform_api", target), (target, "protobuf::libprotobuf")
        ])))
        self.assertEqual([], CHECKER.layer_source_errors(
            ROOT / "src/platform/api/HttpServer.cpp", '#include "http_gateway.pb.h"'))

    def test_platform_composes_components_and_rejects_old_apps_and_business(self):
        for dependency in ("dcp_master_app", "dcp_worker_app", "dcp_standalone_core",
                           "dcp_acoustic_core", "dcp_environment", "dcp_acoustic_sdk"):
            with self.subTest(dependency=dependency):
                self.assertTrue(CHECKER.check_graph(graph_with_edges([
                    ("dcp_platform_application", "bridge"), ("bridge", dependency)])))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_platform_application", "dcp_platform_task_transport"), ("dcp_platform_application", "dcp_platform_job"),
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

    def test_retired_protocols_cannot_reenter_any_build(self):
        for source in ("dcp_platform_task_transport", "dcp_plugin_application"):
            for target in ("dcp_protocol_acoustic_v2", "dcp_test_protocol_acoustic_v1"):
                for transitive in (False, True):
                    with self.subTest(source=source, target=target, transitive=transitive):
                        edges = [(source, "bridge"), ("bridge", target)] if transitive else [(source, target)]
                        self.assertTrue(CHECKER.check_graph(graph_with_edges(edges)))
        self.assertTrue(CHECKER.check_graph(graph_with_edges([
            ("dcp_acoustic_codec", "dcp_protocol_acoustic_v2"),
            ("dcp_acoustic_v1_reference_codec", "dcp_test_protocol_acoustic_v1"),
        ])))


    def test_fast_acoustic_and_external_core_keep_protocol_and_runtime_boundaries(self):
        pairs = [("dcp_platform_job", "dcp_fast_acoustic_core"),
                 ("dcp_plugin_runtime", "dcp_fast_acoustic_core"),
                 ("dcp_fast_acoustic_core", "dcp_plugin_runtime"),
                 ("dcp_fast_acoustic_core", "httplib::httplib")]
        for source, dependency in pairs:
            with self.subTest(source=source, dependency=dependency):
                self.assertTrue(CHECKER.check_graph(graph_with_edges([(source, dependency)])))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_fast_acoustic_test_fixture", "dcp_fast_acoustic_core"),
            ("dcp_fast_acoustic_core", "Eigen3::Eigen"),
            ("dcp_fast_acoustic_core", "nlohmann_json::nlohmann_json")])))


    def test_eigen_plugin_subdirectory_is_not_a_dcp_plugin_dependency(self):
        eigen_root = Path("/opt/eigen/include/Eigen")
        for name in ("ArrayCwiseUnaryOps.h", "ArrayCwiseBinaryOps.h", "BlockMethods.h"):
            eigen_header = eigen_root / "src/plugins" / name
            with self.subTest(header=eigen_header):
                self.assertEqual([], CHECKER.acoustic_header_errors("dcp_fast_acoustic_core", [eigen_header]))
        for header in (ROOT / "src/plugins/framework/execution/PluginRuntime.h",
                       ROOT / "plugins/acoustic/test/FastAcoustic/integration/FastAcousticPlugin.h",
                       Path("/usr/include/netcdf.h"),
                       Path("/usr/include/httplib.h")):
            with self.subTest(header=header):
                self.assertTrue(CHECKER.acoustic_header_errors("dcp_fast_acoustic_core", [header]))

    def test_fast_acoustic_headers_and_plugin_private_headers_keep_current_boundaries(self):
        private = ROOT / "plugins/acoustic/test/FastAcoustic/integration/FastAcousticPlugin.h"
        for target in CHECKER.FAST_ACOUSTIC_PLUGIN_CONSUMERS:
            self.assertEqual([], CHECKER.acoustic_header_errors(target, [private]))
        for target in ("custom_consumer", "dcp_plugin_runtime", "dcp_fast_acoustic_core"):
            self.assertTrue(CHECKER.acoustic_header_errors(target, [private]))

    def test_acoustic_request_contract_stays_inside_the_two_plugin_entries(self):
        header = ROOT / "plugins/acoustic/src/FastAcousticRequest.h"
        for target in CHECKER.FAST_ACOUSTIC_REQUEST_CONSUMERS:
            self.assertEqual([], CHECKER.acoustic_header_errors(target, [header]))
        for target in ("dcp_plugin_host", "dcp_fast_acoustic_cbor_reader", "dcp_fast_acoustic_core"):
            self.assertTrue(CHECKER.acoustic_header_errors(target, [header]))
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_acoustic_abi", "dcp_fast_acoustic_request"),
            ("dcp_acoustic_abi", "dcp_plugin_abi"),
            ("dcp_fast_acoustic_request", "nlohmann_json::nlohmann_json")])))

    def test_acoustic_reader_is_independent_and_does_not_expose_plugin_private_headers(self):
        reader = ROOT / "plugins/acoustic/src/AcousticResultCbor.h"
        private = ROOT / "plugins/acoustic/test/FastAcoustic/integration/FastAcousticPlugin.h"
        for target in CHECKER.FAST_ACOUSTIC_READER_CONSUMERS:
            self.assertEqual([], CHECKER.acoustic_header_errors(target, [reader]))
        for target in ("custom_consumer", "dcp_plugin_runtime", "dcp_fast_acoustic_core", "dcp_platform_job"):
            self.assertTrue(CHECKER.acoustic_header_errors(target, [reader]))
        for target in CHECKER.FAST_ACOUSTIC_READER_CONSUMERS - CHECKER.FAST_ACOUSTIC_PLUGIN_CONSUMERS:
            self.assertTrue(CHECKER.acoustic_header_errors(target, [private]))

    def test_acoustic_output_and_reader_keep_single_direction_dependencies(self):
        self.assertEqual([], CHECKER.check_graph(graph_with_edges([
            ("dcp_fast_acoustic_core", "dcp::warnings"),
            ("dcp_fast_acoustic_output", "dcp_fast_acoustic_core"),
            ("dcp_fast_acoustic_output", "tinycbor::tinycbor"),
            ("dcp_fast_acoustic_cbor_reader", "dcp::warnings"),
            ("dcp_fast_acoustic_cbor_reader", "tinycbor::tinycbor"),
            ("tinycbor::tinycbor", "CONAN_LIB::tinycbor_tinycbor_RELEASE"),
            ("CONAN_LIB::tinycbor_tinycbor_RELEASE", "tinycbor_DEPS_TARGET"),
            ("tinycbor_DEPS_TARGET", "m"),
            ("dcp_fast_acoustic_test_fixture", "dcp_fast_acoustic_output"),
            ("dcp_fast_acoustic_test_fixture", "dcp_plugin_api"),
            ("dcp_fast_acoustic_full_result_test", "dcp_fast_acoustic_output"),
            ("dcp_fast_acoustic_full_result_test", "dcp_fast_acoustic_cbor_reader"),
        ])))
        for dependency in ("dcp_fast_acoustic_core", "dcp_fast_acoustic_output", "dcp_plugin_api",
                           "dcp_plugin_runtime", "nlohmann_json::nlohmann_json", "Eigen3::Eigen",
                           "Threads::Threads", "brpc::brpc"):
            for transitive in (False, True):
                with self.subTest(dependency=dependency, transitive=transitive):
                    edges = [("dcp_fast_acoustic_cbor_reader", dependency)]
                    if transitive:
                        edges = [("dcp_fast_acoustic_cbor_reader", "tinycbor_bridge"),
                                 ("tinycbor_bridge", dependency)]
                    self.assertTrue(CHECKER.check_graph(graph_with_edges(edges)))
        for dependency in ("tinycbor::tinycbor", "dcp_fast_acoustic_output", "dcp_fast_acoustic_cbor_reader"):
            with self.subTest(core_dependency=dependency):
                graph = graph_with_edges([("dcp_fast_acoustic_core", "core_bridge"),
                                          ("core_bridge", dependency)])
                self.assertTrue(any("dcp_fast_acoustic_core -> core_bridge ->" in error
                                    for error in CHECKER.check_graph(graph)))
        self.assertTrue(CHECKER.check_graph(graph_with_edges([
            ("dcp_fast_acoustic_output", "dcp_fast_acoustic_cbor_reader")])))
        self.assertTrue(CHECKER.check_graph(graph_with_edges([
            ("dcp_fast_acoustic_output", "dcp_plugin_api")])))

    def test_acoustic_reader_contract_exception_does_not_open_the_native_directory(self):
        target = "dcp_fast_acoustic_cbor_reader"
        contract = ROOT / "plugins/acoustic/algorithm/AcousticResult.h"
        self.assertEqual([], CHECKER.acoustic_header_errors(target, [contract]))
        for header in (ROOT / "plugins/acoustic/algorithm/FastAcoustic.h",
                       ROOT / "plugins/acoustic/algorithm/FastAcousticOutput.h",
                       ROOT / "plugins/acoustic/algorithm/include/bhc_interface.h",
                       ROOT / "plugins/acoustic/algorithm/include/AcousticResult.h",
                       ROOT / "src/plugins/framework/input/JsonInput.h",
                       ROOT / "src/contracts/execution/ExecutionCode.h",
                       Path("/opt/include/nlohmann/json.hpp"),
                       Path("/opt/include/Eigen/Core")):
            with self.subTest(header=header):
                self.assertTrue(CHECKER.acoustic_header_errors(target, [header]), str(header))
        for header in (contract, ROOT / "plugins/acoustic/algorithm/FastAcousticOutput.h",
                       Path("/opt/include/tinycbor/cbor.h")):
            self.assertTrue(CHECKER.acoustic_header_errors("dcp_fast_acoustic_core", [header]))
        for header in (contract, ROOT / "plugins/acoustic/algorithm/FastAcoustic.h",
                       Path("/opt/include/tinycbor/cbor.h"), Path("/opt/include/nlohmann/json.hpp")):
            self.assertEqual([], CHECKER.acoustic_header_errors("dcp_fast_acoustic_output", [header]))

    def test_acoustic_scientific_consumers_do_not_include_plugin_private_headers(self):
        for target in ("dcp_fast_acoustic_core_test", "dcp_fast_acoustic_full_result_test",
                       "dcp_fast_acoustic_full_reference"):
            self.assertEqual([], CHECKER.acoustic_header_errors(
                target, [ROOT / "plugins/acoustic/src/AcousticResultCbor.h"]))
            self.assertTrue(CHECKER.acoustic_header_errors(
                target, [ROOT / "plugins/acoustic/test/FastAcoustic/integration/FastAcousticPlugin.h"]))

    def test_fast_acoustic_core_requires_directly_maintained_source(self):
        self.assertEqual([], CHECKER.acoustic_source_errors(
            "dcp_fast_acoustic_core", ROOT / "plugins/acoustic/algorithm/FastAcoustic.cpp"))
        self.assertTrue(CHECKER.acoustic_source_errors(
            "dcp_fast_acoustic_core", ROOT / "build/external/fastaf/source/FastAcoustic.cpp"))
        self.assertTrue(CHECKER.acoustic_source_errors(
            "dcp_fast_acoustic_core", ROOT / "plugins/acoustic/algorithm/FastAcousticOutput.cpp"))
        self.assertEqual([], CHECKER.acoustic_source_errors(
            "dcp_fast_acoustic_executor_test", ROOT / "plugins/acoustic/test/FastAcoustic/integration/FastAcousticPluginTest.cpp"))


    def test_removed_acoustic_targets_are_not_permitted_as_compatibility_libraries(self):
        for target in ("dcp_acoustic_contract", "dcp_acoustic_solver", "dcp_acoustic_preparation",
                       "dcp_acoustic_request_codec", "dcp_acoustic_result_codec", "dcp_environment_types", "dcp_acoustic_types",
                       "dcp_acoustic_core", "dcp_acoustic_codec", "dcp_acoustic_execution",
                       "dcp_reference_acoustic_core", "dcp_reference_acoustic_types", "dcp_environment",
                       "dcp_prepared_field", "dcp_fastaf_bellhop_core",
                       "dcp_fast_acoustic_format", "dcp_fast_acoustic_result_codec"):
            with self.subTest(target=target):
                self.assertIn(f"正式构建包含已移除目标：{target}",
                              CHECKER.check_graph(graph_with_edges([("custom_consumer", target)])))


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
        protocols = {"dcp_protocol_" + path.stem
                     for path in (ROOT / "src/contracts/protocol").glob("*.proto")}
        self.assertEqual(len(protocols), 6)
        self.assertEqual(CHECKER.SHARED_PROTOCOL, protocols)
        self.assertTrue(protocols <= CHECKER.REQUIRED)
        self.assertTrue(all(name == name.strip() and not any(char.isspace() for char in name)
                            for name in CHECKER.REQUIRED))
        contracts_cmake = (ROOT / "test/contracts/CMakeLists.txt").read_text(encoding="utf-8")
        consumers = set(re.findall(r"dcp_add_gtest\((dcp_contracts_\w+)", contracts_cmake))
        self.assertEqual({name for name in CHECKER.CORE_TESTS if name.startswith("dcp_contracts_")}, consumers)
        self.assertEqual(consumers, {
            "dcp_contracts_execution_contract_test", "dcp_contracts_plugin_contract_test",
            "dcp_contracts_plugin_version_test",
        })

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
                               "dcp_protocol_platform_http", "dcp::protocol_platform_http",
                               "/opt/lib/libdcp_protocol_platform_http.a", "-ldcp_protocol_platform_http",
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
            prior = len(CHECKER.CORES | CHECKER.CORE_TESTS | CHECKER.FAST_ACOUSTIC_CORE |
                        CHECKER.FAST_ACOUSTIC_OUTPUT | CHECKER.FAST_ACOUSTIC_READER | {"dcp_fast_acoustic_test_fixture"})
            production = sum(len(record["sources"]) for record in CHECKER.MODULE_ROLES.values())
            self.assertEqual(prior + production + 1, len(errors))
            for target in CHECKER.CORES | CHECKER.CORE_TESTS:
                self.assertIn(f"缺少核心实际编译记录：{target}", errors)

    def test_fast_acoustic_missing_object_or_valid_dependencies_fails_closed(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            target = "dcp_fast_acoustic_executor_test"
            output = root / f"CMakeFiles/{target}.dir/InputContract.cpp.o"
            entry = {"file": str(root / "InputContract.cpp"), "command": f"c++ -o {output} -c InputContract.cpp",
                     "directory": directory, "output": str(output)}
            missing = CHECKER.check_acoustic_headers([CHECKER.compile_record(entry)], root)
            self.assertTrue(any("缺少FastAcoustic已编译对象" in error for error in missing))
            output.parent.mkdir(parents=True)
            output.touch()
            with mock.patch.object(CHECKER, "run_tool", return_value="missing dependencies"):
                invalid = CHECKER.check_acoustic_headers([CHECKER.compile_record(entry)], root)
            self.assertTrue(any("缺少FastAcoustic实际编译依赖" in error for error in invalid))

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
