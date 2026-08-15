#!/usr/bin/env python3
"""dcp_model_host CLI 与离线 plugin_id 校验测试。"""

import argparse
import hashlib
import json
import os
import shutil
import socket
import sqlite3
import subprocess
import tempfile
import unittest


def parse_test_arguments():
    """解析 CTest 传入的二进制路径，并保留 unittest 参数。"""
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--model-host", required=True)
    parser.add_argument("--test-algorithm", required=True)
    arguments, remaining_arguments = parser.parse_known_args()
    return arguments, [__file__] + remaining_arguments


TEST_ARGUMENTS, UNITTEST_ARGUMENTS = parse_test_arguments()


class ModelHostCliTest(unittest.TestCase):
    """通过进程公开接口验证加载、plugin_id 解析和退出语义。"""

    def setUp(self):
        self.temporary_directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary_directory.cleanup)
        self.model_directory = os.path.join(self.temporary_directory.name, "model")
        self.library_directory = os.path.join(self.model_directory, "lib")
        os.makedirs(self.library_directory)
        shutil.copy2(TEST_ARGUMENTS.test_algorithm,
                     os.path.join(self.library_directory, "libtest_algo.so"))
        self.database_path = os.path.join(self.temporary_directory.name, "plugin.db")

    def write_model_info(self, name="known_model", model_version="V1.5"):
        """写入使用 string_ref 调用约定的最小模型包。"""
        model_info = {
            "name": name,
            "model_version": model_version,
            "version": "V1.1",
            "function_type": "PROPOGATION",
            "theory": ["RAYS"],
            "institution": "研究所",
            "operating_system": "KYLIN",
            "dynamic_link_lib_name": "libtest_algo.so",
            "calc_function_name": "SolveTestStringRef",
            "calc_func_signature": "string_ref",
            "function": ["PROPOGATION_TL"],
        }
        with open(os.path.join(self.model_directory, "model_info.json"), "w", encoding="utf-8") as model_file:
            json.dump(model_info, model_file, ensure_ascii=False)

    def create_database(self, enabled=1, plugin_id=7):
        """创建一条已知模型 PluginKey 记录。"""
        connection = sqlite3.connect(self.database_path)
        try:
            connection.executescript(
                "CREATE TABLE plugin("
                "type TEXT,subtype TEXT,id INTEGER,name TEXT,"
                "package_version TEXT,enabled INTEGER,PRIMARY KEY(type,subtype,id));"
                "PRAGMA user_version=5;"
            )
            connection.execute(
                "INSERT INTO plugin VALUES('model','',?,'known_model','1.5',?)",
                (plugin_id, enabled),
            )
            connection.commit()
        finally:
            connection.close()

    def run_host(self, *arguments):
        """运行 ModelHost 并捕获输出，超时可检测 verify 意外监听。"""
        result = subprocess.run(
            [TEST_ARGUMENTS.model_host, "--model_dir", self.model_directory, *arguments],
            cwd=self.temporary_directory.name,
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
        log_path = os.path.join(self.temporary_directory.name, "logs", "model_host.log")
        file_log = open(log_path, encoding="utf-8").read() if os.path.isfile(log_path) else ""
        result.combined_output = result.stdout + result.stderr + file_log
        return result

    def write_process_config(self):
        config_path = os.path.join(self.temporary_directory.name, "model-instance.yaml")
        with open(config_path, "w", encoding="utf-8") as config_file:
            config_file.write(
                "plugin:\n"
                f'  package_dir: "{self.model_directory}"\n'
                f'  db_path: "{self.database_path}"\n'
                "  protocol_version: 3\n"
            )
        return config_path

    def run_config_host(self, config_path, *arguments):
        result = subprocess.run(
            [TEST_ARGUMENTS.model_host, f"--config={config_path}", *arguments],
            cwd=self.temporary_directory.name,
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
        log_path = os.path.join(self.temporary_directory.name, "logs", "model_host.log")
        file_log = open(log_path, encoding="utf-8").read() if os.path.isfile(log_path) else ""
        result.combined_output = result.stdout + result.stderr + file_log
        return result

    def test_input_mode_does_not_require_plugin_database(self):
        self.write_model_info()
        result = self.run_host("--input", '{"value":1}')

        self.assertEqual(result.returncode, 0, msg=result.stderr + result.stdout)
        self.assertIn('{"echo":{"value":1}}', result.stdout)

    def test_service_mode_requires_plugin_database(self):
        self.write_model_info()
        result = self.run_host("--rpc", "127.0.0.1:9101")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--plugin_db", result.stdout + result.stderr)

    def test_registration_target_requires_listener(self):
        self.write_model_info()
        result = self.run_host("--register_to", "127.0.0.1:8720", "--plugin_db", self.database_path)

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--rpc", result.stdout + result.stderr)

    def test_verify_known_model_reports_plugin_id_without_modifying_database(self):
        self.write_model_info()
        self.create_database()
        with open(self.database_path, "rb") as database_file:
            digest_before = hashlib.sha256(database_file.read()).hexdigest()

        result = self.run_host("--plugin_db", self.database_path, "--verify")

        with open(self.database_path, "rb") as database_file:
            digest_after = hashlib.sha256(database_file.read()).hexdigest()
        self.assertEqual(result.returncode, 0, msg=result.stderr + result.stdout)
        self.assertIn("plugin_id=7", result.stdout)
        self.assertIn("route_key=model/7", result.stdout)
        self.assertEqual(digest_before, digest_after)

    def test_config_only_verify_uses_instance_yaml(self):
        self.write_model_info()
        self.create_database()
        config_path = self.write_process_config()

        result = self.run_config_host(config_path, "--verify")

        self.assertEqual(result.returncode, 0, result.combined_output)
        self.assertIn("plugin_id=7", result.stdout)
        self.assertIn("route_key=model/7", result.stdout)

    def test_verify_unknown_model_fails(self):
        self.write_model_info(name="unknown_model")
        self.create_database()

        result = self.run_host("--plugin_db", self.database_path, "--verify")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("模型名称未登记", result.stdout)

    def test_unknown_model_service_exits_before_listener_start(self):
        self.write_model_info(name="unknown_model")
        self.create_database()

        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            endpoint = f"127.0.0.1:{listener.getsockname()[1]}"
        result = self.run_host(
            "--plugin_db",
            self.database_path,
            "--rpc",
            endpoint,
        )

        combined_output = result.combined_output
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("plugin_id 解析失败", combined_output)
        self.assertNotIn("listening on", combined_output)

    def test_verify_version_mismatch_reports_difference(self):
        self.write_model_info(model_version="V2.0")
        self.create_database()

        result = self.run_host("--plugin_db", self.database_path, "--verify")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("diff.model_version", result.stdout)
        self.assertIn("actual=2.0", result.stdout)
        self.assertIn("baseline=1.5", result.stdout)

    def test_verify_disabled_model_fails(self):
        self.write_model_info()
        self.create_database(enabled=0)

        result = self.run_host("--plugin_db", self.database_path, "--verify")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("模型已禁用", result.stdout)

    def test_verify_preserves_plugin_id_beyond_int32_range(self):
        self.write_model_info()
        self.create_database(plugin_id=2**31)

        result = self.run_host("--plugin_db", self.database_path, "--verify")

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(f"plugin_id={2**31}", result.stdout)

    def test_dynamic_service_endpoint_is_rejected(self):
        self.write_model_info()
        self.create_database()
        result = self.run_host("--plugin_db", self.database_path, "--rpc", "127.0.0.1:0")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("固定", result.combined_output)


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGUMENTS)
