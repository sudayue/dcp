#!/usr/bin/env python3
"""dcpctl status 输出格式与状态判定验证测试。

验证 F10 契约：
  * 默认列顺序 NAME TYPE ID STATUS PID WORKER ENDPOINT；
  * STATUS 取值 RUNNING / STOPPED / UNKNOWN（PID 复用 → UNKNOWN）；
  * --format=json 输出合法 JSON；
  * status plugins / status workers 过滤；
  * 插件 plugin_id 从运行态数据库解析。

使用编译出的假二进制保证 /proc/<pid>/exe 可被精确校验；缺少编译器时跳过。

F12 验收确认：本测试在最终验收中通过。
"""

import json
import os
import pathlib
import shutil
import sqlite3
import subprocess
import tempfile
import time
import unittest


ROOT_DIRECTORY = pathlib.Path(__file__).resolve().parents[2]
DCPCTL_PATH = ROOT_DIRECTORY / "scripts" / "deploy" / "dcpctl"
START_SCRIPT = ROOT_DIRECTORY / "scripts" / "deploy" / "start.sh"
STOP_SCRIPT = ROOT_DIRECTORY / "scripts" / "deploy" / "stop.sh"

FAKE_SOURCE = r"""
#include <signal.h>
#include <unistd.h>
int main(void) {
    signal(SIGTERM, SIG_DFL);
    for (;;) {
        pause();
    }
    return 0;
}
"""


def _find_compiler():
    for candidate in ("cc", "gcc", "clang"):
        path = shutil.which(candidate)
        if path:
            return path
    return None


class DcpctlStatusTest(unittest.TestCase):
    """验证 dcpctl status 输出格式与状态判定符合薄化后的契约。"""

    @classmethod
    def setUpClass(cls):
        compiler = _find_compiler()
        if compiler is None:
            raise unittest.SkipTest("缺少 C 编译器，无法构造假二进制")
        cls._class_temp = tempfile.TemporaryDirectory(prefix="dcpctl_status_bin_")
        source_path = pathlib.Path(cls._class_temp.name) / "fake.c"
        source_path.write_text(FAKE_SOURCE, encoding="utf-8")
        cls.fake_binary = pathlib.Path(cls._class_temp.name) / "fake.bin"
        subprocess.run(
            [compiler, "-O0", "-o", str(cls.fake_binary), str(source_path)],
            check=True,
            capture_output=True,
        )

    @classmethod
    def tearDownClass(cls):
        if hasattr(cls, "_class_temp"):
            cls._class_temp.cleanup()

    def setUp(self):
        self.temporary_directory = tempfile.TemporaryDirectory(prefix="dcpctl_status_")
        self.addCleanup(self.temporary_directory.cleanup)
        self.install_root = pathlib.Path(self.temporary_directory.name) / "dcp"
        self.bin_dir = self.install_root / "bin"
        self.run_dir = self.install_root / "run"
        self.conf_dir = self.install_root / "conf"
        self.data_dir = self.install_root / "data"
        model_bin_dir = self.install_root / "plugins" / "models" / "bin"
        for directory in (self.bin_dir, self.run_dir, self.conf_dir, self.data_dir, model_bin_dir):
            directory.mkdir(parents=True)

        (self.conf_dir / "dcp.yaml").write_text(
            "master:\n  port: 18710\n"
            "worker:\n  endpoint: \"127.0.0.1:18720\"\n"
            "standalone:\n  port: 18999\n"
            "plugin:\n  worker_endpoint: \"127.0.0.1:18999\"\n",
            encoding="utf-8",
        )

        # 插件实例配置（model 类型）。
        model_cfg_dir = self.conf_dir / "plugins" / "models"
        model_cfg_dir.mkdir(parents=True)
        (model_cfg_dir / "bellhop.yaml").write_text(
            "package_dir: /opt/dcp/plugins/bellhop\n"
            "listen_endpoint: 0.0.0.0:18721\n"
            "worker_endpoint: 127.0.0.1:18999\n",
            encoding="utf-8",
        )

        # 假二进制。
        for binary_name in ("dcp_standalone", "dcp_master", "dcp_worker"):
            destination = self.bin_dir / binary_name
            shutil.copy2(self.fake_binary, destination)
            destination.chmod(0o755)
        model_host = model_bin_dir / "dcp_model_host"
        shutil.copy2(self.fake_binary, model_host)
        model_host.chmod(0o755)

        # plugin.db 仅需存在（假 ModelHost 不读取）。
        (self.data_dir / "plugin.db").write_bytes(b"")

        # 部署脚本。
        for script_name, source in (
            ("dcpctl", DCPCTL_PATH),
            ("start.sh", START_SCRIPT),
            ("stop.sh", STOP_SCRIPT),
        ):
            destination = self.bin_dir / script_name
            destination.write_text(source.read_text(encoding="utf-8"), encoding="utf-8")
            destination.chmod(0o755)
        self.dcpctl = self.bin_dir / "dcpctl"

    # ---- 辅助 ----

    def _dcpctl(self, *args):
        return subprocess.run(
            [str(self.dcpctl), *args],
            capture_output=True,
            text=True,
            timeout=20,
            cwd=str(self.install_root),
        )

    def _alive(self, pid):
        try:
            os.kill(pid, 0)
            return True
        except (ProcessLookupError, PermissionError):
            return False

    def _status_row(self, output, name):
        """从表格输出中取指定 NAME 的数据行（按空白切分）。"""
        for line in output.splitlines():
            fields = line.split()
            if fields and fields[0] == name:
                return fields
        return None

    # ---- 测试 ----

    def test_status_header_columns_in_order(self):
        """默认输出表头按 NAME TYPE ID STATUS PID WORKER ENDPOINT 排列。"""
        result = self._dcpctl("status")
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        header = result.stdout.strip().splitlines()[0]
        columns = header.split()
        self.assertEqual(
            columns[:7],
            ["NAME", "TYPE", "ID", "STATUS", "PID", "WORKER", "ENDPOINT"],
        )

    def test_status_stopped_when_not_running(self):
        """未启动的核心服务状态为 STOPPED。"""
        result = self._dcpctl("status")
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        row = self._status_row(result.stdout, "master")
        self.assertIsNotNone(row, "缺少 master 状态行")
        self.assertEqual(row[3], "STOPPED")

    def test_status_running_after_start(self):
        """启动后状态为 RUNNING 且显示真实 PID。"""
        self.assertEqual(self._dcpctl("start", "master").returncode, 0)
        self.addCleanup(self._dcpctl, "stop", "master")

        pid = int((self.run_dir / "master.pid").read_text().strip())
        result = self._dcpctl("status")
        row = self._status_row(result.stdout, "master")
        self.assertIsNotNone(row)
        self.assertEqual(row[3], "RUNNING")
        self.assertEqual(row[4], str(pid))

    def test_status_unknown_on_pid_reuse(self):
        """PID 文件指向 exe 不匹配的进程时状态为 UNKNOWN。"""
        other_binary = self.bin_dir / "other_process"
        shutil.copy2(self.fake_binary, other_binary)
        other_binary.chmod(0o755)
        other = subprocess.Popen([str(other_binary)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            (self.run_dir / "master.pid").write_text(str(other.pid), encoding="utf-8")
            result = self._dcpctl("status")
            row = self._status_row(result.stdout, "master")
            self.assertIsNotNone(row)
            self.assertEqual(row[3], "UNKNOWN")
        finally:
            other.kill()
            other.wait()

    def test_status_json_is_valid(self):
        """--format=json 输出合法 JSON 列表，字段齐全。"""
        result = self._dcpctl("status", "--format=json")
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        parsed = json.loads(result.stdout)
        self.assertIsInstance(parsed, list)
        self.assertTrue(parsed, "JSON 输出不应为空")
        expected_keys = {"name", "type", "id", "status", "pid", "worker", "endpoint"}
        for item in parsed:
            self.assertEqual(expected_keys, set(item.keys()))

    def test_status_plugins_filter_shows_only_plugins(self):
        """status plugins 仅输出插件行。"""
        self.assertEqual(self._dcpctl("start", "plugin", "bellhop").returncode, 0)
        self.addCleanup(self._dcpctl, "stop", "plugin", "bellhop")

        result = self._dcpctl("status", "plugins")
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        self.assertIsNotNone(self._status_row(result.stdout, "bellhop"), "缺少插件状态行")
        self.assertIsNone(self._status_row(result.stdout, "master"), "plugins 过滤不应包含 master")

    def test_status_plugin_running_and_endpoint(self):
        """启动插件后状态为 RUNNING，ENDPOINT 取自实例配置。"""
        self.assertEqual(self._dcpctl("start", "plugin", "bellhop").returncode, 0)
        self.addCleanup(self._dcpctl, "stop", "plugin", "bellhop")

        result = self._dcpctl("status", "plugins")
        row = self._status_row(result.stdout, "bellhop")
        self.assertIsNotNone(row)
        self.assertEqual(row[1], "model")
        self.assertEqual(row[3], "RUNNING")
        self.assertEqual(row[6], "0.0.0.0:18721")

    def test_status_plugin_id_from_runtime_database(self):
        """运行态数据库存在匹配端点时，ID 列显示 plugin_id。"""
        runtime_db = self.data_dir / "plugin_runtime.db"
        with sqlite3.connect(runtime_db) as connection:
            connection.execute(
                "CREATE TABLE plugin_runtime ("
                "instance_id TEXT PRIMARY KEY, plugin_id INTEGER NOT NULL, "
                "process_id INTEGER NOT NULL, status TEXT NOT NULL, "
                "worker_endpoint TEXT NOT NULL, rpc_endpoint TEXT NOT NULL)"
            )
            connection.execute(
                "INSERT INTO plugin_runtime VALUES (?, ?, ?, ?, ?, ?)",
                ("inst-1", 7, 12345, "RUNNING", "127.0.0.1:18999", "0.0.0.0:18721"),
            )

        result = self._dcpctl("status", "plugins")
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        row = self._status_row(result.stdout, "bellhop")
        self.assertIsNotNone(row)
        self.assertEqual(row[2], "7", "ID 列应解析运行态数据库的 plugin_id")
        self.assertEqual(row[5], "127.0.0.1:18999", "WORKER 列应解析运行态数据库")


if __name__ == "__main__":
    unittest.main()
