#!/usr/bin/env python3
"""通过正式 Model 进程公开接口验证包登记和启动前校验。"""

import argparse
from contextlib import closing
import json
from pathlib import Path
import shutil
import socket
import sqlite3
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
PARSER = argparse.ArgumentParser(add_help=False)
PARSER.add_argument("--model", required=True)
PARSER.add_argument("--test-algorithm", required=True)
ARGS, REMAINING = PARSER.parse_known_args()


class ModelCliTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-model-cli-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.package = self.root / "model"
        (self.package / "lib").mkdir(parents=True)
        shutil.copy2(ARGS.test_algorithm, self.package / "lib/libtest_algo.so")
        self.database = self.root / "plugin.db"
        self.metadata = {
            "name": "外部测试模型", "model_version": "V1.5", "version": "V1.1",
            "dynamic_link_lib_name": "libtest_algo.so", "calc_function_name": "SolveTestStringRef",
            "calc_func_signature": "string_ref",
        }
        self.write_metadata()

    def write_metadata(self):
        (self.package / "model_info.json").write_text(json.dumps(self.metadata, ensure_ascii=False), encoding="utf-8")

    def run_model(self, *arguments):
        return subprocess.run([ARGS.model, "--plugin_id=model.test.1", f"--model_dir={self.package}",
                               f"--log_file={self.root / 'logs/model.log'}", *map(str, arguments)],
                              cwd=self.root, capture_output=True, text=True, timeout=5, check=False)

    def inspect(self):
        result = self.run_model("--inspect")
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def register(self):
        descriptor = self.inspect()
        descriptor["plugin_id"] = "model.test.1"
        # 原模型版本与 DCP 发布版本明确区分，验证进程使用登记值。
        descriptor["version"] = "1.5"
        path = self.root / "descriptor.json"
        path.write_text(json.dumps(descriptor, ensure_ascii=False), encoding="utf-8")
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.executescript((ROOT / "resources/db/plugin_schema.sql").read_text())
            connection.execute("INSERT INTO plugin VALUES('model.test.1','测试','model','test','1')")
        result = subprocess.run(["python3", str(ROOT / "scripts/deploy/plugin_registry.py"), "register",
                                 "--database", str(self.database), "--descriptor", str(path)],
                                capture_output=True, text=True, timeout=5, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        return descriptor

    def verify(self):
        return self.run_model(f"--plugin_db={self.database}", "--verify")

    def test_inspect_has_release_and_separate_versions(self):
        descriptor = self.inspect()
        self.assertNotIn("package_digest", descriptor)
        self.assertEqual(descriptor["external_name"], "外部测试模型")
        self.assertEqual(descriptor["external_version"], "1.5")
        self.assertEqual(descriptor["runtime_version"], "1.1")
        self.assertFalse(self.database.exists())
        (self.package / "dependency.txt").write_text("依赖变化")
        self.assertEqual(self.inspect()["version"], descriptor["version"])

    def test_describe_config_reports_selected_plugin_id_for_each_instance_without_database(self):
        for index, identity in enumerate(("model.propogation.1", "model.propogation.20"), 1):
            with self.subTest(plugin_id=identity):
                config = self.root / f"model_{index}.yaml"
                config.write_text(f"instance_name: model_{index}\nplugin_id: {identity}\n"
                                  "listen_endpoint: 127.0.0.1:8740\nadvertise_endpoint: 127.0.0.1:8740\n"
                                  "platform_endpoint: 127.0.0.1:8720\n")
                result = subprocess.run([ARGS.model, f"--config={config}", "--describe_config"],
                                        cwd=self.root, capture_output=True, text=True, timeout=5)
                self.assertEqual(result.returncode, 0, result.stderr)
                description = json.loads(result.stdout)
                self.assertEqual(description["instance_name"], f"model_{index}")
                self.assertEqual(description["plugin_id"], identity)
                self.assertFalse(self.database.exists())

    def test_describe_rejects_invalid_final_deployment_without_creating_runtime_files(self):
        config = self.root / "invalid-instance.json"
        source = {"instance_name": "node", "listen_endpoint": "127.0.0.1:9000",
                  "advertise_endpoint": "127.0.0.1:9000", "log_file": str(self.root / "logs/model.log")}
        for override in ({"advertise_endpoint": "0.0.0.0:9000"}, {"max_running": 0},
                         {"payload_directory": ""}):
            with self.subTest(override=override):
                config.write_text(json.dumps({**source, **override}), encoding="utf-8")
                result = self.run_model(f"--config={config}", "--describe_config")
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(result.stdout)
                self.assertFalse((self.root / "logs").exists())
                self.assertFalse((self.root / "data").exists())
                self.assertFalse(self.database.exists())

    def test_inspect_and_verify_without_deployment_options_keep_identity_only_scope(self):
        self.register()
        config = self.root / "identity-only.json"
        config.write_text(json.dumps({"plugin_id": "model.test.1", "model_dir": str(self.package)}),
                          encoding="utf-8")
        for mode in ("--inspect", "--verify"):
            with self.subTest(mode=mode):
                result = self.run_model(f"--config={config}", f"--plugin_db={self.database}", mode)
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_register_then_verify_both_abis_preserves_readonly_database(self):
        for abi, function in [("string_ref", "SolveTestStringRef"), ("cstr", "SolveTestCstr")]:
            with self.subTest(abi=abi):
                if self.database.exists():
                    self.database.unlink()
                self.metadata.update(calc_func_signature=abi, calc_function_name=function)
                self.write_metadata()
                descriptor = self.register()
                before = self.database.read_bytes()
                result = self.verify()
                self.assertEqual(result.returncode, 0, result.stderr)
                report = json.loads(result.stdout)
                self.assertEqual(report["plugin_id"], "model.test.1")
                self.assertEqual(report["version"], "1.5")
                self.assertNotIn("package_digest", report)
                self.assertEqual(self.database.read_bytes(), before)

    def test_changed_non_library_content_does_not_require_reregistration(self):
        self.register()
        (self.package / "changed.txt").write_text("内容变化")
        before = self.database.read_bytes()
        result = self.verify()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.database.read_bytes(), before)

    def test_declared_combination_must_match_selected_identity(self):
        self.metadata.update({"function_type": "OTHER", "id": 1})
        self.write_metadata()
        result = self.run_model("--inspect")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("组合身份不一致", result.stderr)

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
                    connection.execute("INSERT INTO plugin VALUES('test.native','测试',?,NULL,NULL)", (adapter,))
                    connection.execute("INSERT INTO plugin_release VALUES('test.native','1.5',NULL,NULL)")
                before = self.database.read_bytes()
                result = self.run_model("--plugin_id=test.native", f"--plugin_db={self.database}", "--verify")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("adapter=model", result.stderr)
                self.assertNotIn("MissingExport", result.stderr)
                self.assertEqual(self.database.read_bytes(), before)

    def test_unknown_model_does_not_create_missing_database(self):
        result = self.verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.database.exists())

    def test_missing_symbol_fails_verify_after_explicit_registration(self):
        self.metadata["calc_function_name"] = "MissingExport"
        self.write_metadata()
        self.register()
        result = self.verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("MissingExport", result.stderr)

    def test_dynamic_endpoint_and_capacity_increase_rejected(self):
        self.register()
        result = self.run_model(f"--plugin_db={self.database}", "--listen_endpoint=127.0.0.1:0",
                                "--advertise_endpoint=127.0.0.1:1")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("固定", result.stderr)
        result = self.run_model(f"--plugin_db={self.database}", "--listen_endpoint=127.0.0.1:1",
                                "--advertise_endpoint=127.0.0.1:1", "--max_running=2")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("maxRunning 实例容量覆盖 2 不得超过发布声明 1",
                      result.stderr + (self.root / "logs/model.log").read_text())

    def test_metadata_embedded_nul_rejected_without_loading_prefix_path_or_symbol(self):
        for key, value in [("name", "模型\0别名"), ("model_version", "V1.5\0别名"),
                           ("dynamic_link_lib_name", "libtest_algo.so\0额外路径"),
                           ("calc_function_name", "SolveTestStringRef\0额外符号")]:
            with self.subTest(key=key):
                original = self.metadata[key]
                self.metadata[key] = value
                self.write_metadata()
                result = self.run_model("--inspect")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(key, result.stderr)
                self.metadata[key] = original

    def test_yaml_common_flags_never_silently_ignore_cli_overrides(self):
        config = self.root / "instance.yaml"
        config.write_text("instance_name: node\nlisten_endpoint: 127.0.0.1:9000\n"
                          "advertise_endpoint: 127.0.0.1:9000\n")
        valid = self.run_model(f"--config={config}", "--describe_config")
        self.assertEqual(valid.returncode, 0, valid.stderr)
        for argument in ["--max_running=1", "--instance_name=override",
                         "--platform_endpoint=127.0.0.1:9001"]:
            with self.subTest(argument=argument):
                result = self.run_model(f"--config={config}", "--describe_config", argument)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("公共启动参数不能混用", result.stderr)

    def test_removed_runtime_flags_are_rejected(self):
        for name in ("solver_threads", "rpc_threads", "max_live_sessions", "max_retained_input_size", "max_call_input_size",
                     "max_call_window", "max_payload_cache_size", "max_queued", "max_queued_size", "max_input_size",
                     "max_result_size", "heartbeat_interval", "registration_timeout", "registration_retry_backoff",
                     "execution_timeout", "shutdown_timeout"):
            with self.subTest(flag=name):
                result = self.run_model("--describe_config", f"--{name}=1")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(name, result.stderr)

    def test_inspect_and_verify_are_exclusive(self):
        self.assertNotEqual(self.run_model("--inspect", "--verify").returncode, 0)


if __name__ == "__main__":
    unittest.main(argv=[__file__, *REMAINING])
