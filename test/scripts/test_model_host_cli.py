#!/usr/bin/env python3
"""dcp_model_host CLI 与离线身份校验测试。"""

import argparse
import hashlib
import json
import os
import shutil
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
    """通过进程公开接口验证加载、身份解析和退出语义。"""

    def setUp(self):
        self.temporary_directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary_directory.cleanup)
        self.model_directory = os.path.join(self.temporary_directory.name, "model")
        self.library_directory = os.path.join(self.model_directory, "lib")
        os.makedirs(self.library_directory)
        shutil.copy2(TEST_ARGUMENTS.test_algorithm,
                     os.path.join(self.library_directory, "libtest_algo.so"))
        self.database_path = os.path.join(self.temporary_directory.name, "plugin.db")

    def write_model_info(self, name="known_model", identity_version="V1.5"):
        """写入使用稳定 C ABI 的最小模型包。"""
        model_info = {
            "name": name,
            "model_version": identity_version,
            "version": "V1.1",
            "function_type": "PROPOGATION",
            "theory": ["RAYS"],
            "institution": "研究所",
            "operating_system": "KYLIN",
            "dynamic_link_lib_name": "libtest_algo.so",
            "calc_function_name": "DcpGetModelApiV1",
            "calc_func_signature": "dcp_model_api_v1",
            "function": ["PROPOGATION_TL"],
        }
        with open(os.path.join(self.model_directory, "model_info.json"), "w", encoding="utf-8") as model_file:
            json.dump(model_info, model_file, ensure_ascii=False)

    def create_database(self, enabled=1, plugin_id=7):
        """创建一条已知模型身份记录。"""
        connection = sqlite3.connect(self.database_path)
        try:
            connection.executescript(
                "CREATE TABLE plugin_info("
                "id INTEGER PRIMARY KEY,type TEXT,name TEXT,version TEXT,enabled INTEGER);"
                "CREATE TABLE model_info("
                "plugin_id INTEGER PRIMARY KEY,function_type TEXT,theory TEXT,institution TEXT,operating_system TEXT);"
                "PRAGMA user_version=1;"
            )
            connection.execute(
                "INSERT INTO plugin_info VALUES(?,'model','known_model','1.5',?)",
                (plugin_id, enabled),
            )
            connection.execute(
                "INSERT INTO model_info VALUES(?,'PROPOGATION','RAYS','研究所','KYLIN')",
                (plugin_id,),
            )
            connection.commit()
        finally:
            connection.close()

    def run_host(self, *arguments):
        """运行 ModelHost 并捕获输出，超时可检测 verify 意外监听。"""
        return subprocess.run(
            [TEST_ARGUMENTS.model_host, "--model_dir", self.model_directory, *arguments],
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )

    def test_input_mode_does_not_require_plugin_database(self):
        self.write_model_info()
        result = self.run_host("--input", '{"value":1}')

        self.assertEqual(result.returncode, 0, msg=result.stderr + result.stdout)
        self.assertIn('{"echo":{"value":1}}', result.stdout)

    def test_service_mode_requires_plugin_database(self):
        self.write_model_info()
        result = self.run_host("--rpc", ":0")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--plugin_db", result.stdout + result.stderr)

    def test_registration_target_requires_listener(self):
        self.write_model_info()
        result = self.run_host("--register_to", "127.0.0.1:8720", "--plugin_db", self.database_path)

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--rpc", result.stdout + result.stderr)

    def test_verify_known_model_reports_identity_without_modifying_database(self):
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

    def test_verify_unknown_model_fails(self):
        self.write_model_info(name="unknown_model")
        self.create_database()

        result = self.run_host("--plugin_db", self.database_path, "--verify")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("模型名称未登记", result.stdout)

    def test_unknown_model_service_exits_before_listener_start(self):
        self.write_model_info(name="unknown_model")
        self.create_database()

        result = self.run_host(
            "--plugin_db",
            self.database_path,
            "--rpc",
            "127.0.0.1:0",
        )

        combined_output = result.stdout + result.stderr
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("模型身份解析失败", combined_output)
        self.assertNotIn("listening on", combined_output)

    def test_verify_field_mismatch_reports_difference(self):
        self.write_model_info(identity_version="V2.0")
        self.create_database()

        result = self.run_host("--plugin_db", self.database_path, "--verify")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("diff.identity_version", result.stdout)
        self.assertIn("actual=2.0", result.stdout)
        self.assertIn("baseline=1.5", result.stdout)

    def test_verify_disabled_model_fails(self):
        self.write_model_info()
        self.create_database(enabled=0)

        result = self.run_host("--plugin_db", self.database_path, "--verify")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("模型已禁用", result.stdout)

    def test_incompatible_plugin_id_is_rejected_before_listener_start(self):
        self.write_model_info()
        self.create_database(plugin_id=2**31)

        result = self.run_host(
            "--plugin_db",
            self.database_path,
            "--rpc",
            "127.0.0.1:0",
            "--register_to",
            "127.0.0.1:8720",
        )

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("拒绝启动监听", result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGUMENTS)
