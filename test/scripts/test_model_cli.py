#!/usr/bin/env python3
"""通过正式 Model 进程公开接口验证身份匹配、包版本和启动前校验。"""

import argparse
from contextlib import closing
import json
import os
from pathlib import Path
import platform
import re
import shlex
import shutil
import socket
import sqlite3
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "test/support"))
from process_group import run_bounded
PARSER = argparse.ArgumentParser(add_help=False)
PARSER.add_argument("--model", required=True)
PARSER.add_argument("--test-algorithm", required=True)
PARSER.add_argument("--acoustic")
PARSER.add_argument("--model-package", type=Path)
PARSER.add_argument("--acoustic-package", type=Path)
ARGS, REMAINING = PARSER.parse_known_args()


class ModelCliTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-model-cli-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.package = self.root / "model"
        (self.package / "lib").mkdir(parents=True)
        shutil.copy2(ARGS.test_algorithm, self.package / "lib/libtest_algo.so")
        self.database = self.root / "data/db/plugin.db"
        self.database.parent.mkdir(parents=True)
        self.metadata = {
            "name": "外部测试模型", "model_version": "V1.5", "version": "V1.1", "function_type": "TEST",
            "dynamic_link_lib_name": "libtest_algo.so", "calc_function_name": "SolveTestStringRef",
            "calc_func_signature": "string_ref",
        }
        self.write_metadata()
        self.prepare_identity_database()

    def write_metadata(self):
        (self.package / "model_info.json").write_text(json.dumps(self.metadata, ensure_ascii=False), encoding="utf-8")

    def run_model(self, *arguments, **overrides):
        config = self.root / "instance.yaml"
        business = {"model_dir": str(overrides.pop("model_dir", self.package))}
        config.write_text(json.dumps({"plugin_config": business, "instance_name": "model", **overrides}))
        command = [ARGS.model, f"--config={config}"]
        if "--inspect" in arguments or "--describe_config" in arguments:
            runner = subprocess.run
        else:
            runner = run_bounded
        return runner([*command, *map(str, arguments)], cwd=self.root, capture_output=True, text=True,
                      timeout=10, check=False)

    def inspect(self):
        result = self.run_model("--describe_config")
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def prepare_identity_database(self):
        if self.database.exists():
            self.database.unlink()
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.executescript((ROOT / "resources/db/plugin_schema.sql").read_text())
            connection.execute("INSERT INTO plugin VALUES('model.test.1','测试','model','test','1','外部测试模型')")

    def verify(self):
        return self.run_model("--verify")

    def test_inspect_has_one_release_version_and_separate_runtime_format(self):
        descriptor = self.inspect()
        self.assertNotIn("package_digest", descriptor)
        self.assertEqual(descriptor["external_name"], "外部测试模型")
        self.assertEqual(descriptor["version"], "1.5")
        self.assertNotIn("external_version", descriptor)
        self.assertEqual(descriptor["runtime_version"], "1.1")
        self.assertEqual(descriptor["success_return_codes"], 0)
        self.assertEqual(descriptor["plugin_id"], "model.test.1")
        self.assertEqual(descriptor["function_type"], "test")
        self.assertEqual(descriptor["model_id"], "1")
        (self.package / "dependency.txt").write_text("依赖变化")
        self.assertEqual(self.inspect()["version"], descriptor["version"])

    def expected_compatibility(self):
        rpc = re.search(r"set\(DCP_RPC_VERSION ([0-9]+)\)",
                        (ROOT / "cmake/DcpRpcVersion.cmake").read_text())
        self.assertIsNotNone(rpc)
        architecture = {"amd64": "x86_64", "arm64": "aarch64"}.get(
            platform.machine().lower(), platform.machine().lower())
        return {"dcp_version": (ROOT / "VERSION").read_text().strip(),
                "rpc_version": int(rpc.group(1)), "system": platform.system(), "arch": architecture}

    def test_model_inspection_and_description_publish_the_actual_compatibility(self):
        before = (self.package / "model_info.json").read_bytes()
        self.assertEqual(self.inspect()["runtime_compatibility"], self.expected_compatibility())
        result = self.run_model("--describe_config", instance_name="described", endpoint="127.0.0.1:8740")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["runtime_compatibility"], self.expected_compatibility())
        self.assertEqual((self.package / "model_info.json").read_bytes(), before)

    def test_describe_reports_selected_model_directory_as_an_absolute_normalized_path(self):
        before = (self.package / "model_info.json").read_bytes()
        for directory in (str(self.package), "model", "model/../model"):
            with self.subTest(directory=directory):
                result = self.run_model("--describe_config", model_dir=directory, instance_name="selected",
                                        endpoint="127.0.0.1:8740")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(result.stdout)["model_dir"], str(self.package))
        self.assertEqual(self.inspect()["model_dir"], str(self.package))
        self.assertEqual((self.package / "model_info.json").read_bytes(), before)

    def test_acoustic_inspection_publishes_the_same_compatibility_without_configuration(self):
        if not ARGS.acoustic:
            self.skipTest("未提供声学正式程序")
        result = subprocess.run([ARGS.acoustic, "--inspect"], cwd=self.root, capture_output=True,
                                text=True, timeout=10, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        description = json.loads(result.stdout)
        self.assertEqual(description["runtime_compatibility"], self.expected_compatibility())
        self.assertEqual(description["version"], self.expected_compatibility()["dcp_version"])

    @unittest.skipUnless(ARGS.acoustic_package, "仅适用于声学 ABI 运行包")
    def test_acoustic_release_uses_configuration_from_relocated_package(self):
        package = self.root / "acoustic-abi"
        shutil.copytree(ARGS.acoustic_package, package)
        manifest = json.loads((package / "plugin.json").read_text())
        defaults = package / manifest["configuration"]
        self.assertEqual(json.loads(defaults.read_text())["max_running"], 8)
        defaults.write_text('{"max_running": 3}')
        result = subprocess.run([ARGS.acoustic, f"--package={package}", "--inspect"], cwd=self.root,
                                capture_output=True, text=True, timeout=10, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["limits"]["max_running"], 3)

    @unittest.skipUnless(ARGS.model_package, "仅适用于 Model ABI 运行包")
    def test_model_package_defaults_and_instance_overrides(self):
        package = self.root / "model-abi"
        shutil.copytree(ARGS.model_package, package)
        manifest = json.loads((package / "plugin.json").read_text())
        defaults = package / manifest["configuration"]
        self.assertEqual(json.loads(defaults.read_text())["model_dir"], "")
        defaults.write_text(json.dumps({"model_dir": str(self.package), "extra": {"replace": 1}}))
        package_arg = f"--package={package}"
        result = subprocess.run([ARGS.model, package_arg, "--inspect"], cwd=self.root, capture_output=True,
                                text=True, timeout=10, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["plugin_id"], "model.test.1")

        result = self.run_model("--describe_config", package_arg, model_dir="invalid-legacy-path",
                                plugin_config={"model_dir": "model", "extra": {"replace": {"value": 2}}})
        self.assertEqual(result.returncode, 0, result.stderr)
        description = json.loads(result.stdout)
        self.assertEqual(description["model_dir"], str(self.package))
        self.assertIn(str(defaults), description["description_inputs"])
        self.assertIn(str(self.package / "model_info.json"), description["description_inputs"])

        for overrides, message in (([], "plugin_config 必须为映射"), ({"model_dir": None}, "model_dir")):
            with self.subTest(overrides=overrides):
                result = self.run_model("--describe_config", package_arg, plugin_config=overrides)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(message, result.stderr)

    @unittest.skipUnless(ARGS.model_package, "仅适用于 Model ABI 运行包")
    def test_invalid_package_configuration_is_reported_and_tracked(self):
        package = self.root / "model-abi"
        shutil.copytree(ARGS.model_package, package)
        manifest = json.loads((package / "plugin.json").read_text())
        defaults = package / manifest["configuration"]
        package_arg = f"--package={package}"
        defaults.unlink()
        result = self.run_model("--describe_config", package_arg)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("插件业务配置必须是存在的常规文件", result.stderr)
        inputs = next(line.split("=", 1)[1] for line in result.stderr.splitlines()
                      if line.startswith("DCP_DESCRIPTION_INPUTS="))
        self.assertIn(str(defaults), json.loads(inputs))

        defaults.write_text("[]")
        result = self.run_model("--describe_config", package_arg)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("插件业务配置必须为有效的 JSON 对象", result.stderr)

        defaults.unlink()
        outside = self.root / "outside.json"
        outside.write_text(json.dumps({"model_dir": str(self.package)}))
        defaults.symlink_to(outside)
        result = self.run_model("--describe_config", package_arg)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("插件业务配置不得通过链接越出插件包", result.stderr)

    def test_missing_model_version_defaults_to_one_point_zero_in_all_native_modes(self):
        self.metadata.pop("model_version")
        self.metadata["version"] = "V9.4"
        self.write_metadata()
        before = (self.package / "model_info.json").read_bytes()
        for mode in ("--describe_config", "--verify"):
            with self.subTest(mode=mode):
                result = self.run_model(mode, instance_name="defaulted", endpoint="127.0.0.1:8740")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(result.stdout)["version"], "1.0")
        self.assertEqual(self.inspect()["runtime_version"], "9.4")
        self.assertEqual((self.package / "model_info.json").read_bytes(), before)

    def test_explicit_empty_or_invalid_model_version_does_not_use_a_default(self):
        for value in ("", "V", None, [], {}, 1):
            with self.subTest(value=value):
                self.metadata["model_version"] = value
                self.write_metadata()
                for mode in ("--describe_config", "--verify"):
                    result = self.run_model(mode)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertTrue("model_version" in result.stderr or "模型版本" in result.stderr)

    def test_inspect_reports_configured_success_return_code(self):
        self.metadata["success_return_codes"] = 200
        self.write_metadata()
        self.assertEqual(self.inspect()["success_return_codes"], 200)

    def test_inspect_rejects_invalid_success_return_code_before_loading(self):
        for value in ([200], "200", True, None, 200.0, 2**31, -(2**31) - 1):
            with self.subTest(value=value):
                self.metadata["success_return_codes"] = value
                self.write_metadata()
                result = self.run_model("--describe_config")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("success_return_codes", result.stderr)

    def test_inspect_rejects_instance_config_before_reading_business_data(self):
        before = (self.package / "model_info.json").read_bytes()
        result = self.run_model("--inspect", max_running=0, execution_timeout=0, instance_name="another-deployment")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("不接受实例 config", result.stderr)
        self.assertEqual((self.package / "model_info.json").read_bytes(), before)
        self.assertFalse((self.root / "logs/plugins/model").exists())

    def test_host_policy_rejects_unknown_keys(self):
        package = self.root / "acoustic-policy"
        shutil.copytree(ARGS.acoustic_package, package)
        # 使用真实 C 入口构造含未知策略字段的发布描述。
        library = package / "unknown.so"
        source = package / "unknown.c"
        source.write_text("""
#include <dcp/plugin/Abi.h>
static int32_t create(dcp_plugin_bytes b, dcp_plugin_instance** p, dcp_plugin_emit e, void* u)
{ *p = (dcp_plugin_instance*)p; return DCP_PLUGIN_OK; }
static int32_t describe(dcp_plugin_instance* p, dcp_plugin_emit e, void* u)
{ const char doc[] = "{\\"host\\":{\\"snapshots\\":true}}"; e(u, DCP_PLUGIN_DESCRIPTION, (dcp_plugin_bytes){doc, sizeof(doc)-1}); return DCP_PLUGIN_OK; }
static int32_t init(dcp_plugin_instance* p, uint64_t n, dcp_plugin_emit e, void* u) { return 0; }
static int32_t execute(dcp_plugin_instance* p, const dcp_plugin_call* c, dcp_plugin_buffer* b) { return 0; }
static int32_t drain(dcp_plugin_instance* p, uint64_t n) { return 0; }
static void destroy(dcp_plugin_instance* p) {}
int32_t dcp_plugin_entry_v1(dcp_plugin_api* p)
{ const dcp_plugin_api api = {sizeof(api), create, describe, init, execute, drain, destroy, 0, 0}; return dcp_plugin_publish_api(p, &api); }
""")
        subprocess.run(["cc", "-shared", "-fPIC", "-I" + str(ROOT / "sdk/include"), str(source), "-o", str(library)],
                       check=True, timeout=10)
        manifest_path = package / "plugin.json"
        manifest = json.loads(manifest_path.read_text())
        manifest["library"] = library.name
        manifest_path.write_text(json.dumps(manifest))
        result = subprocess.run([ARGS.acoustic, f"--package={package}", "--inspect"], cwd=self.root,
                                capture_output=True, text=True, timeout=10)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("未知插件 host 策略字段：snapshots", result.stderr)
        original = source.read_text()
        for field in ("timeout_overridable", "instance_overridable"):
            with self.subTest(field=field):
                source.write_text(original.replace("snapshots", field).replace(":true", ":1"))
                subprocess.run(["cc", "-shared", "-fPIC", "-I" + str(ROOT / "sdk/include"),
                                str(source), "-o", str(library)], check=True, timeout=10)
                result = subprocess.run([ARGS.acoustic, f"--package={package}", "--inspect"], cwd=self.root,
                                        capture_output=True, text=True, timeout=10)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(f"插件 host 策略字段 {field} 必须为布尔值", result.stderr)
        manifest["snapshots"] = True
        manifest_path.write_text(json.dumps(manifest))
        result = subprocess.run([ARGS.acoustic, f"--package={package}", "--inspect"], cwd=self.root,
                                capture_output=True, text=True, timeout=10)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("未知插件清单字段：snapshots", result.stderr)

    def test_describe_validates_startup_profile_and_effective_capacity_without_loading_library(self):
        self.metadata["max_concurrency"] = 3
        self.write_metadata()
        (self.package / "lib/libtest_algo.so").write_bytes(b"not a shared library")
        before = self.database.read_bytes()
        result = self.run_model("--describe_config", max_running=2, instance_name="described", endpoint="127.0.0.1:8740")
        self.assertEqual(result.returncode, 0, result.stderr)
        description = json.loads(result.stdout)
        self.assertEqual(description["adapter"], "model")
        self.assertEqual(description["plugin_id"], "model.test.1")
        self.assertEqual(description["instance_name"], "described")
        self.assertEqual(description["endpoint"], "127.0.0.1:8740")
        self.assertNotIn("listen_endpoint", description)
        self.assertNotIn("advertise_endpoint", description)
        self.assertEqual(description["log_file"], "logs/plugins/model/described.log")
        self.assertEqual(description["limits"]["max_running"], 2)
        self.assertEqual(self.database.read_bytes(), before)
        self.assertFalse((self.root / "logs/plugins/model").exists())

    def test_reads_handwritten_yaml_and_requires_configured_model_directory(self):
        config = self.root / "handwritten.yaml"
        config.write_text(f"plugin_config:\n  model_dir: {self.package}\ninstance_name: handwritten\n"
                          "endpoint: 127.0.0.1:8740\nplatform_endpoint: 127.0.0.1:8720\nexecution_timeout: 3600\n")
        result = subprocess.run([ARGS.model, f"--config={config}", "--describe_config"], cwd=self.root,
                                capture_output=True, text=True, timeout=5, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["instance_name"], "handwritten")
        self.assertEqual(json.loads(result.stdout)["execution_timeout"], 3600)
        for value in ("{}", f"model_dir: {self.package}",
                      "plugin_config:\n  model_dir: ''", "plugin_config:\n  model_dir: null"):
            config.write_text(value)
            result = subprocess.run([ARGS.model, f"--config={config}", "--describe_config"], cwd=self.root,
                                    capture_output=True, text=True, timeout=5, check=False)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("model_dir", result.stderr)
        self.assertFalse((self.root / "plugins").exists())

    def test_describe_reports_execution_timeout_in_seconds_without_loading_library(self):
        (self.package / "lib/libtest_algo.so").write_bytes(b"not a shared library")
        result = self.run_model("--describe_config")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["execution_timeout"], 1800)
        for seconds in (1, 3600, (2**31 - 1) // 1000):
            with self.subTest(seconds=seconds):
                result = self.run_model("--describe_config", execution_timeout=seconds)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(result.stdout)["execution_timeout"], seconds)
        self.assertFalse((self.root / "logs/plugins/model").exists())

    def test_execution_timeout_rejects_invalid_seconds_before_startup_or_verify(self):
        for mode in ((), ("--describe_config",), ("--verify",)):
            for value in (0, -1, 2147484, 2**63 - 1, 2**63, 1.5, True, None, "wrong", [], {}):
                with self.subTest(mode=mode, value=value):
                    result = self.run_model(*mode, execution_timeout=value)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("execution_timeout", result.stderr)
                    self.assertFalse(result.stdout)
        self.assertFalse((self.root / "logs/plugins/model").exists())

    def test_describe_rejects_invalid_startup_limits_without_kernel_delegation(self):
        for argument in ("--max_running=0", "--max_running=2"):
            with self.subTest(argument=argument):
                key, value = argument[2:].split("=", 1)
                result = self.run_model("--describe_config", **{key: int(value)})
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(result.stdout)
                self.assertFalse((self.root / "logs/plugins/model").exists())

    def test_unknown_and_retired_yaml_keys_do_not_affect_supported_configuration(self):
        for mode in ("--describe_config", "--verify"):
            for extra in ({"endpont": "bad"}, {"logging": {"leve": "DEBUG"}}, {"plugin_db": "old.db"}):
                with self.subTest(mode=mode, extra=extra):
                    result = self.run_model(mode, **extra)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertIsInstance(json.loads(result.stdout), dict)

    def test_retired_model_directory_and_manual_identity_flags_are_rejected(self):
        before = self.database.read_bytes()
        for argument in ("--model_dir=other", "--plugin_id=model.test.1"):
            with self.subTest(argument=argument):
                result = self.run_model(argument)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(self.database.read_bytes(), before)

    def test_function_type_is_required_without_package_id(self):
        for value in (None, "", "invalid type", 12):
            with self.subTest(value=value):
                self.metadata["function_type"] = value
                if value is None:
                    self.metadata.pop("function_type")
                self.write_metadata()
                result = self.run_model("--describe_config")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("function_type", result.stderr)
                self.assertFalse((self.root / "logs/plugins/model").exists())

    def test_inspect_and_bounded_verify_need_no_endpoint_options(self):
        before = self.database.read_bytes()
        for mode in ("--describe_config", "--verify"):
            with self.subTest(mode=mode):
                result = self.run_model(mode)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(self.database.read_bytes(), before)

    def test_native_gflags_verify_boolean_forms_and_last_value_control_the_mode(self):
        for mode in ("--verify", "--verify=true"):
            with self.subTest(mode=mode):
                result = self.run_model(mode)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertTrue(json.loads(result.stdout)["valid"])
        (self.package / "lib/libtest_algo.so").write_bytes(b"not a shared library")
        for mode in ("--verify", "--verify=true", "--verify=false"):
            with self.subTest(describe_after=mode):
                result = self.run_model(mode, "--verify=false", "--describe_config")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(result.stdout)["adapter"], "model")
                self.assertNotIn("valid", json.loads(result.stdout))
        self.assertFalse((self.root / "logs/plugins/model").exists())

    def test_verify_uses_defaults_when_memory_profile_is_omitted(self):
        result = self.run_model("--verify")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(json.loads(result.stdout)["valid"])

    def test_identity_match_then_verify_both_abis_preserves_readonly_database(self):
        for abi, function in [("string_ref", "SolveTestStringRef"), ("cstr", "SolveTestCstr")]:
            with self.subTest(abi=abi):
                if self.database.exists():
                    self.database.unlink()
                self.metadata.update(calc_func_signature=abi, calc_function_name=function)
                self.write_metadata()
                self.prepare_identity_database()
                before = self.database.read_bytes()
                result = self.verify()
                self.assertEqual(result.returncode, 0, result.stderr)
                report = json.loads(result.stdout)
                self.assertEqual(report["plugin_id"], "model.test.1")
                self.assertEqual(report["version"], "1.5")
                self.assertNotIn("package_digest", report)
                self.assertEqual(self.database.read_bytes(), before)

    def test_changed_non_library_content_does_not_require_reregistration(self):
        self.prepare_identity_database()
        (self.package / "changed.txt").write_text("内容变化")
        before = self.database.read_bytes()
        result = self.verify()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.database.read_bytes(), before)

    def test_package_id_if_present_must_match_catalogue(self):
        self.metadata["id"] = 2
        self.write_metadata()
        result = self.run_model("--describe_config")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("身份", result.stderr)

    def test_model_host_rejects_other_adapters_before_loading_the_library(self):
        # 旧入口可将模型动态库登记为 builtin/其它 adapter；错误应先于动态库符号装载。
        self.metadata["calc_function_name"] = "MissingExport"
        self.write_metadata()
        for adapter in ("", "other"):
            with self.subTest(adapter=adapter):
                if self.database.exists():
                    self.database.unlink()
                with closing(sqlite3.connect(self.database)) as connection, connection:
                    connection.executescript((ROOT / "resources/db/plugin_schema.sql").read_text())
                    connection.execute("INSERT INTO plugin VALUES('test.native','测试',?,NULL,NULL,NULL)", (adapter,))
                before = self.database.read_bytes()
                result = self.run_model("--verify")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("匹配", result.stderr)
                self.assertNotIn("MissingExport", result.stderr)
                self.assertEqual(self.database.read_bytes(), before)

    def test_unknown_model_does_not_create_missing_database(self):
        self.database.unlink()
        result = self.verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.database.exists())

    def test_missing_symbol_fails_verify_after_identity_match(self):
        self.metadata["calc_function_name"] = "MissingExport"
        self.write_metadata()
        self.prepare_identity_database()
        result = self.verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("MissingExport", result.stderr)

    def test_enabled_operations_must_be_a_nonempty_subset(self):
        for selection in ([], None, ["not_published"]):
            with self.subTest(selection=selection):
                result = self.run_model("--describe_config", enabled_operations=selection)
                self.assertNotEqual(result.returncode, 0, result.stdout)
        result = self.run_model("--describe_config", enabled_operations=["model.invoke"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["enabled_operations"], ["model.invoke"])

    def test_dynamic_endpoint_and_capacity_increase_rejected(self):
        self.prepare_identity_database()
        result = self.run_model(endpoint="127.0.0.1:0")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("固定", result.stderr)
        result = self.run_model(endpoint="127.0.0.1:1", max_running=2, instance_name="oversubscribed")
        self.assertNotEqual(result.returncode, 0)
        log = self.root / "logs/plugins/model/oversubscribed.log"
        diagnostic = result.stderr + (log.read_text() if log.is_file() else "")
        self.assertIn("maxRunning 实例容量覆盖 2 不得超过发布声明 1", diagnostic)

    def test_native_machine_budget_rejects_invalid_values_before_log_resources(self):
        for value, field in ((-2, "max_running"), (0, "max_running"), (2147483648, "maxRunning")):
            with self.subTest(value=value):
                result = self.run_model(endpoint="127.0.0.1:1", max_running=value)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(field, result.stderr)
                self.assertFalse((self.root / "logs/plugins/model").exists())

    def test_metadata_embedded_nul_rejected_without_loading_prefix_path_or_symbol(self):
        for key, value in [("name", "模型\0别名"), ("model_version", "V1.5\0别名"),
                           ("dynamic_link_lib_name", "libtest_algo.so\0额外路径"),
                           ("calc_function_name", "SolveTestStringRef\0额外符号")]:
            with self.subTest(key=key):
                original = self.metadata[key]
                self.metadata[key] = value
                self.write_metadata()
                result = self.run_model("--describe_config")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(key, result.stderr)
                self.metadata[key] = original

    def test_model_version_cannot_disambiguate_duplicate_identities(self):
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.execute("INSERT INTO plugin VALUES('model.test.2','同名','model','test','2','外部测试模型')")
        before = self.database.read_bytes()
        result = self.run_model("--describe_config")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.database.read_bytes(), before)
        self.assertFalse(result.stdout)

    def test_same_model_identity_accepts_multiple_package_versions_without_database_changes(self):
        before = self.database.read_bytes()
        for version in ("V1.5", "V2.0", "V9.0"):
            with self.subTest(version=version):
                self.metadata["model_version"] = version
                self.write_metadata()
                self.assertEqual(self.inspect()["version"], version[1:])
        self.assertEqual(self.database.read_bytes(), before)

    def test_known_identity_with_new_package_version_passes_inspect_and_abi_verify(self):
        self.metadata["model_version"] = "V9.0"
        self.write_metadata()
        before = self.database.read_bytes()
        for mode in ("--describe_config", "--verify"):
            with self.subTest(mode=mode):
                result = self.run_model(mode)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(result.stdout)["version"], "9.0")
                self.assertEqual(self.database.read_bytes(), before)

    def test_removed_runtime_flags_are_rejected(self):
        for name in ("solver_threads", "rpc_threads", "max_live_sessions", "max_retained_input_size", "max_call_input_size",
                     "max_call_window", "max_payload_cache_size", "max_queued", "max_queued_size", "max_input_size",
                     "max_result_size", "heartbeat_interval", "registration_timeout", "registration_retry_backoff",
                     "execution_timeout", "shutdown_timeout", "plugin_db", "payload_directory", "log_file",
                     "listen_endpoint", "advertise_endpoint", "endpoint", "platform_endpoint", "instance_name",
                     "max_running", "model_dir"):
            with self.subTest(flag=name):
                result = self.run_model(f"--{name}=1")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(name, result.stderr)

    def test_runtime_directory_rejects_unsafe_instance_names_before_creating_files(self):
        for name in ("../escape", "/outside", "a/b", "a\\b", ".", ".."):
            with self.subTest(instance_name=name):
                result = self.run_model("--describe_config", instance_name=name)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("实例名", result.stderr)
                self.assertFalse((self.root / "plugins").exists())

    def test_readonly_description_and_verify_modes_are_exclusive(self):
        for modes in (("--inspect", "--verify"), ("--inspect", "--describe_config"),
                      ("--describe_config", "--verify")):
            with self.subTest(modes=modes):
                self.assertNotEqual(self.run_model(*modes).returncode, 0)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="dcp-model-cli-launchers-") as directory:
        for component in ("model", "acoustic"):
            package = getattr(ARGS, component + "_package")
            if package is None:
                continue
            program = getattr(ARGS, component)
            launcher = Path(directory) / component
            command = shlex.join([str(Path(program).resolve()), "--package=" + str(package.resolve())])
            launcher.write_text("#!/bin/sh\nexec " + command + ' "$@"\n', encoding="utf-8")
            launcher.chmod(0o700)
            setattr(ARGS, component, str(launcher))
        unittest.main(argv=[__file__, *REMAINING])
