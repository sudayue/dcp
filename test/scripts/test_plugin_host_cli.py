#!/usr/bin/env python3
"""dcp_plugin_host 身份参数与包清单快速失败测试。"""

import argparse
import pathlib
import socket
import sqlite3
import subprocess
import tempfile
import unittest


def parse_args():
    """解析 CTest 传入的宿主二进制路径。"""
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--plugin-host", required=True)
    return parser.parse_known_args()


CLI_ARGS, UNITTEST_ARGS = parse_args()
PLUGIN_HOST_PATH = pathlib.Path(CLI_ARGS.plugin_host).resolve()


class PluginHostCliTest(unittest.TestCase):
    """验证 Host 在加载插件代码前拒绝无权威身份的启动。"""

    def setUp(self):
        self.temporary_directory = tempfile.TemporaryDirectory(prefix="dcp_plugin_host_cli_")
        self.addCleanup(self.temporary_directory.cleanup)
        self.root = pathlib.Path(self.temporary_directory.name)
        self.plugin_directory = self.root / "plugin"
        self.plugin_directory.mkdir()
        (self.plugin_directory / "libplugin.so").touch()
        self.database_path = self.root / "plugin.db"

    def write_manifest(self, include_name=True, version="1.0"):
        """写入无需真正 dlopen 即可完成身份前置校验的清单。"""
        lines = []
        if include_name:
            lines.append("name: demo_model")
        lines.extend(
            (
                f'plugin_version: "{version}"',
                "protocol_version: 3",
                "display_name: Demo Model",
                "library: libplugin.so",
                "algorithms:",
                "  - calculate",
            )
        )
        (self.plugin_directory / "plugin.yaml").write_text("\n".join(lines) + "\n", encoding="utf-8")

    def write_database(self, enabled=1):
        """写入 PluginIdentityResolver 所需的最小 v5 数据库。"""
        with sqlite3.connect(self.database_path) as database:
            database.executescript(
                "CREATE TABLE plugin("
                "type TEXT,subtype TEXT,id INTEGER,name TEXT,"
                "package_version TEXT,enabled INTEGER,PRIMARY KEY(type,subtype,id));"
                f"INSERT INTO plugin VALUES('host','',1001,'demo_model','1.0',{enabled});"
                "PRAGMA user_version=5;"
            )

    @staticmethod
    def free_endpoint():
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            return f"127.0.0.1:{listener.getsockname()[1]}"

    def run_host(self, extra_arguments=()):
        """通过旧位置参数运行宿主，验证一个发布周期的兼容入口。"""
        result = subprocess.run(
            [
                str(PLUGIN_HOST_PATH),
                self.free_endpoint(),
                "-1",
                str(self.plugin_directory),
                *extra_arguments,
            ],
            cwd=self.root,
            capture_output=True,
            text=True,
            timeout=10,
        )
        return result, self.combined_output(result)

    def write_process_config(self, listen_endpoint=None):
        """写入由新部署入口直接交给 C++ 的完整实例配置。"""
        endpoint = listen_endpoint or self.free_endpoint()
        config_path = self.root / "host-instance.yaml"
        config_path.write_text(
            "plugin:\n"
            f'  package_dir: "{self.plugin_directory}"\n'
            f'  listen_endpoint: "{endpoint}"\n'
            f'  advertise_endpoint: "{endpoint}"\n'
            f'  db_path: "{self.database_path}"\n'
            "  protocol_version: 3\n",
            encoding="utf-8",
        )
        return config_path

    def run_config_host(self, config_path, *arguments):
        result = subprocess.run(
            [str(PLUGIN_HOST_PATH), f"--config={config_path}", *arguments],
            cwd=self.root,
            capture_output=True,
            text=True,
            timeout=10,
        )
        return result, self.combined_output(result)

    def combined_output(self, result):
        log_path = self.root / "logs" / "plugin_host.log"
        file_log = log_path.read_text(encoding="utf-8") if log_path.is_file() else ""
        return result.stdout + result.stderr + file_log

    def test_unknown_option_is_rejected(self):
        result, output = self.run_host(("--unknown-option",))

        self.assertNotEqual(0, result.returncode)
        self.assertIn("未知参数", output)

    def test_missing_plugin_database_argument_fails(self):
        """缺少 --plugin_db 时立即失败并给出可操作错误。"""
        result, output = self.run_host()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("必须通过 --plugin_db", output)

    def test_manifest_without_name_fails_before_library_load(self):
        """清单缺少 name 时拒绝启动。"""
        self.write_manifest(include_name=False)
        self.write_database()
        result, output = self.run_host((f"--plugin_db={self.database_path}",))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("name", output)

    def test_unavailable_database_fails_before_library_load(self):
        """权威数据库不可用时拒绝启动。"""
        self.write_manifest()
        result, output = self.run_host((f"--plugin_db={self.root / 'missing.db'}",))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("无法只读打开插件数据库", output)

    def test_disabled_identity_fails_before_library_load(self):
        """已禁用 Host 身份不能启动。"""
        self.write_manifest()
        self.write_database(enabled=0)
        result, output = self.run_host((f"--plugin_db={self.database_path}",))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Host 已禁用", output)

    def test_unregistered_version_fails_before_library_load(self):
        """包版本未登记时不能冒用其他版本的 Host 身份。"""
        self.write_manifest(version="2.0")
        self.write_database()
        result, output = self.run_host((f"--plugin_db={self.database_path}",))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Host 未登记", output)

    def test_verify_mode_validates_package_without_starting_listener(self):
        self.write_manifest()
        self.write_database()
        result, output = self.run_host(
            (f"--plugin_db={self.database_path}", "--verify")
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("verify=FAILED", output)
        self.assertIn("dlopen 加载失败", output)
        self.assertNotIn("listening", output)

    def test_config_only_verify_loads_instance_yaml(self):
        self.write_manifest()
        self.write_database()
        config_path = self.write_process_config()

        result, output = self.run_config_host(config_path, "--verify")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("verify=FAILED", output)
        self.assertIn("dlopen 加载失败", output)
        self.assertNotIn("用法:", output)

    def test_config_only_missing_file_fails_before_start(self):
        result, output = self.run_config_host(
            self.root / "missing-instance.yaml", "--verify"
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("实例配置不存在", output)

    def test_config_only_dynamic_listener_is_rejected(self):
        self.write_manifest()
        self.write_database()
        config_path = self.write_process_config("127.0.0.1:0")

        result, output = self.run_config_host(config_path, "--verify")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("固定", output)

    def test_dynamic_listener_is_rejected_before_package_load(self):
        result = subprocess.run(
            [
                str(PLUGIN_HOST_PATH), "127.0.0.1:0", "-1",
                str(self.plugin_directory), f"--plugin_db={self.database_path}",
            ],
            cwd=self.root, capture_output=True, text=True, timeout=10, check=False,
        )
        log_path = self.root / "logs" / "plugin_host.log"
        output = result.stdout + result.stderr + (log_path.read_text(encoding="utf-8") if log_path.is_file() else "")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("固定", output)


if __name__ == "__main__":
    unittest.main(argv=[__file__, *UNITTEST_ARGS])
