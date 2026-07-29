#!/usr/bin/env python3
"""dcp-model-ctl 参数传递回归测试。"""

import json
import os
import shutil
import sqlite3
import subprocess
import tempfile
import time
import unittest


ROOT_DIRECTORY = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
CONTROL_SCRIPT = os.path.join(ROOT_DIRECTORY, "scripts", "deploy", "dcp-model-ctl")


class ModelControlTest(unittest.TestCase):
    """通过控制脚本公开命令验证 ModelHost argv。"""

    def setUp(self):
        self.temporary_directory = tempfile.TemporaryDirectory(prefix="dcp ctl test ")
        self.addCleanup(self.temporary_directory.cleanup)
        self.install_root = os.path.join(self.temporary_directory.name, "install root")
        self.control_directory = os.path.join(self.install_root, "plugins", "models", "bin")
        self.model_directory = os.path.join(
            self.install_root, "plugins", "models", "installed", "sample model"
        )
        os.makedirs(self.control_directory)
        os.makedirs(self.model_directory)
        os.makedirs(os.path.join(self.install_root, "conf"))
        os.makedirs(os.path.join(self.install_root, "data"))
        os.makedirs(os.path.join(self.model_directory, "lib"))
        shutil.copy2(CONTROL_SCRIPT, os.path.join(self.control_directory, "dcp-model-ctl"))
        with open(os.path.join(self.model_directory, "model_info.json"), "w", encoding="utf-8") as model_file:
            model_file.write("{}")
        with open(os.path.join(self.install_root, "data", "plugin.db"), "wb"):
            pass
        self.arguments_path = os.path.join(self.temporary_directory.name, "captured arguments.json")
        self._write_fake_model_host()

    def _write_fake_model_host(self):
        """写入持续运行并记录 argv 的假 ModelHost。"""
        executable_path = os.path.join(self.control_directory, "dcp_model_host")
        script = """#!/usr/bin/env python3
import json
import os
import signal
import sys
import time

with open(os.environ["DCP_CTL_ARGS_FILE"], "w", encoding="utf-8") as output_file:
    json.dump(sys.argv[1:], output_file)

if "--verify" in sys.argv:
    sys.exit(0)

print("准备插件注册: instance_id=123e4567-e89b-42d3-a456-426614174000", flush=True)
signal.signal(signal.SIGTERM, lambda _signal, _frame: sys.exit(0))
while True:
    time.sleep(0.1)
"""
        with open(executable_path, "w", encoding="utf-8") as executable_file:
            executable_file.write(script)
        os.chmod(executable_path, 0o755)

    def test_authority_database_path_is_passed_as_one_argument(self):
        """安装根目录包含空格时，plugin.db 路径仍作为单个 argv 传递。"""
        environment = os.environ.copy()
        environment["DCP_CTL_ARGS_FILE"] = self.arguments_path
        environment["DCP_REGISTER_TO"] = "127.0.0.1:18720"
        control_script = os.path.join(self.control_directory, "dcp-model-ctl")
        supervisor = subprocess.Popen(
            ["bash", control_script, "start", "sample model"],
            env=environment,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )

        def stop_supervisor():
            if supervisor.poll() is None:
                supervisor.terminate()
            try:
                supervisor.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                supervisor.kill()
                supervisor.communicate()

        self.addCleanup(stop_supervisor)

        deadline = time.monotonic() + 5
        while time.monotonic() < deadline and not os.path.exists(self.arguments_path):
            if supervisor.poll() is not None:
                standard_output, standard_error = supervisor.communicate()
                self.fail(standard_output + standard_error)
            time.sleep(0.05)

        self.assertTrue(os.path.exists(self.arguments_path))
        with open(self.arguments_path, "r", encoding="utf-8") as arguments_file:
            arguments = json.load(arguments_file)
        plugin_database_index = arguments.index("--plugin_db")
        self.assertEqual(arguments[plugin_database_index + 1], os.path.join(self.install_root, "data", "plugin.db"))

        supervisor.terminate()
        supervisor.communicate(timeout=5)

    def test_verify_checks_installed_model_offline(self):
        """verify 遍历 installed 模型并调用 ModelHost 离线预检。"""
        environment = os.environ.copy()
        environment["DCP_CTL_ARGS_FILE"] = self.arguments_path
        control_script = os.path.join(self.control_directory, "dcp-model-ctl")
        subprocess.run(["bash", control_script, "verify"], env=environment, check=True, capture_output=True, text=True)
        with open(self.arguments_path, "r", encoding="utf-8") as arguments_file:
            arguments = json.load(arguments_file)
        self.assertIn("--verify", arguments)
        self.assertIn("--plugin_db", arguments)

    def test_status_displays_registered_plugin_id(self):
        """status 从运行态数据库显示已注册插件的 plugin_id。"""
        environment = os.environ.copy()
        environment["DCP_CTL_ARGS_FILE"] = self.arguments_path
        environment["DCP_REGISTER_TO"] = "127.0.0.1:18720"
        control_script = os.path.join(self.control_directory, "dcp-model-ctl")
        supervisor = subprocess.Popen(
            ["bash", control_script, "start", "sample model"],
            env=environment,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )

        def stop_supervisor():
            if supervisor.poll() is None:
                supervisor.terminate()
            try:
                supervisor.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                supervisor.kill()
                supervisor.communicate()

        self.addCleanup(stop_supervisor)
        pid_file = os.path.join(self.install_root, "plugins", "models", "run", "sample model.pid")
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline and not os.path.exists(pid_file):
            if supervisor.poll() is not None:
                standard_output, standard_error = supervisor.communicate()
                self.fail(standard_output + standard_error)
            time.sleep(0.05)
        self.assertTrue(os.path.exists(pid_file))

        runtime_database = os.path.join(self.install_root, "data", "plugin_runtime.db")
        with sqlite3.connect(runtime_database) as connection:
            connection.execute(
                "CREATE TABLE plugin_runtime ("
                "instance_id TEXT PRIMARY KEY, plugin_id INTEGER NOT NULL, "
                "rpc_endpoint TEXT NOT NULL, updated_at TEXT NOT NULL)"
            )
            connection.execute(
                "INSERT INTO plugin_runtime VALUES (?, ?, ?, CURRENT_TIMESTAMP)",
                ("123e4567-e89b-42d3-a456-426614174999", 99, "0.0.0.0:8721"),
            )

        stale_status = subprocess.run(
            ["bash", control_script, "status", "sample model"],
            env=environment,
            check=True,
            capture_output=True,
            text=True,
        )
        self.assertIn("PLUGINID", stale_status.stdout)
        stale_plugin_row = next(line for line in stale_status.stdout.splitlines() if "sample model" in line)
        self.assertEqual(stale_plugin_row.split()[-1], "-")

        with sqlite3.connect(runtime_database) as connection:
            connection.execute(
                "INSERT INTO plugin_runtime VALUES (?, ?, ?, CURRENT_TIMESTAMP)",
                ("123e4567-e89b-42d3-a456-426614174000", 7, "0.0.0.0:8721"),
            )

        registered_status = subprocess.run(
            ["bash", control_script, "status", "sample model"],
            env=environment,
            check=True,
            capture_output=True,
            text=True,
        )
        plugin_row = next(line for line in registered_status.stdout.splitlines() if "sample model" in line)
        self.assertEqual(plugin_row.split()[-1], "7")


if __name__ == "__main__":
    unittest.main()
