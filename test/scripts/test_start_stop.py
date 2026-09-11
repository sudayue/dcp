#!/usr/bin/env python3
"""start.sh / stop.sh 薄启动器行为验证测试。

验证 F10 契约：
  * start.sh 写「纯数字 PID」文件，--foreground 时前台 exec 不写 PID；
  * stop.sh 仅按 PID 文件停止，先校验 /proc/<pid>/exe 再 SIGTERM，
    超时 SIGKILL，最后删除 PID 文件；
  * PID 复用（exe 不匹配）时 stop.sh 拒绝误杀；
  * 无 pgrep/pkill，无重启循环。

使用编译出的假二进制（pause 进程）保证 /proc/<pid>/exe 可被精确校验；
缺少编译器时跳过整套测试。

"""

import os
import pathlib
import shutil
import signal
import subprocess
import tempfile
import time
import unittest


ROOT_DIRECTORY = pathlib.Path(__file__).resolve().parents[2]
START_SCRIPT = ROOT_DIRECTORY / "scripts" / "deploy" / "start.sh"
STOP_SCRIPT = ROOT_DIRECTORY / "scripts" / "deploy" / "stop.sh"

FAKE_SOURCE = r"""
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char** argv) {
    const char* path = getenv("DCP_TEST_ARGS_PATH");
    if (path != NULL) {
        FILE* output = fopen(path, "w");
        if (output != NULL) {
            for (int index = 1; index < argc; ++index) {
                fprintf(output, "%s\n", argv[index]);
            }
            fclose(output);
        }
    }
    const char* exit_code = getenv("DCP_TEST_EXIT_CODE");
    if (exit_code != NULL) return atoi(exit_code);
    signal(SIGTERM, SIG_DFL);
    for (;;) {
        pause();
    }
    return 0;
}
"""


def _find_compiler():
    """返回可用 C 编译器路径，缺失时返回 None。"""
    for candidate in ("cc", "gcc", "clang"):
        path = shutil.which(candidate)
        if path:
            return path
    return None


class StartStopTest(unittest.TestCase):
    """验证 start.sh 写 PID 文件、stop.sh 读 PID 并清理的行为。"""

    @classmethod
    def setUpClass(cls):
        compiler = _find_compiler()
        if compiler is None:
            raise unittest.SkipTest("缺少 C 编译器，无法构造假二进制")
        cls._class_temp = tempfile.TemporaryDirectory(prefix="dcp_start_stop_bin_")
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
        self.temporary_directory = tempfile.TemporaryDirectory(prefix="dcp_start_stop_")
        self.addCleanup(self.temporary_directory.cleanup)
        self.install_root = pathlib.Path(self.temporary_directory.name) / "dcp"
        self.bin_dir = self.install_root / "bin"
        self.run_dir = self.install_root / "run"
        self.log_dir = self.install_root / "logs"
        self.conf_dir = self.install_root / "conf"
        self.model_bin_dir = self.install_root / "plugins" / "models" / "bin"
        self.host_bin_dir = self.install_root / "plugins" / "hosts" / "bin"
        self.data_dir = self.install_root / "data"
        for directory in (
            self.bin_dir,
            self.run_dir,
            self.log_dir,
            self.conf_dir,
            self.model_bin_dir,
            self.host_bin_dir,
            self.data_dir,
        ):
            directory.mkdir(parents=True)

        (self.conf_dir / "dcp.yaml").write_text(
            "master:\n  port: 18710\n"
            "worker:\n  endpoint: \"127.0.0.1:18720\"\n"
            "standalone:\n  port: 18999\n",
            encoding="utf-8",
        )

        # 假二进制：复制到目标名后 /proc/<pid>/exe 的 basename 即为服务名。
        for binary_name in ("dcp_standalone", "dcp_master", "dcp_worker"):
            destination = self.bin_dir / binary_name
            shutil.copy2(self.fake_binary, destination)
            destination.chmod(0o755)
        for directory, binary_name in (
            (self.model_bin_dir, "dcp_model_host"),
            (self.host_bin_dir, "dcp_plugin_host"),
        ):
            destination = directory / binary_name
            shutil.copy2(self.fake_binary, destination)
            destination.chmod(0o755)

        (self.data_dir / "plugin.db").write_bytes(b"authority")
        for kind in ("models", "hosts"):
            (self.conf_dir / "plugins" / kind).mkdir(parents=True)
        model_package = self.install_root / "packages" / "bellhop"
        host_package = self.install_root / "packages" / "host-demo"
        model_package.mkdir(parents=True)
        host_package.mkdir(parents=True)
        (self.conf_dir / "plugins" / "models" / "bellhop.yaml").write_text(
            "plugin:\n"
            "  package_dir: packages/bellhop\n"
            "  listen_endpoint: 0.0.0.0:18721\n"
            "  advertise_endpoint: 127.0.0.1:18721\n"
            "  worker_endpoint: 127.0.0.1:18720\n"
            "  db_path: data/plugin.db\n"
            "  protocol_version: 3\n",
            encoding="utf-8",
        )
        (self.conf_dir / "plugins" / "hosts" / "host-demo.yaml").write_text(
            "plugin:\n"
            "  package_dir: packages/host-demo\n"
            "  listen_endpoint: 0.0.0.0:18722\n"
            "  advertise_endpoint: 127.0.0.1:18722\n"
            "  worker_endpoint: 127.0.0.1:18720\n"
            "  db_path: data/plugin.db\n"
            "  protocol_version: 3\n",
            encoding="utf-8",
        )

        for script_name, source in (("start.sh", START_SCRIPT), ("stop.sh", STOP_SCRIPT)):
            destination = self.bin_dir / script_name
            destination.write_text(source.read_text(encoding="utf-8"), encoding="utf-8")
            destination.chmod(0o755)

        self.start_sh = self.bin_dir / "start.sh"
        self.stop_sh = self.bin_dir / "stop.sh"

    # ---- 辅助 ----

    def _run(self, script, *args, env=None):
        process_env = os.environ.copy()
        if env:
            process_env.update(env)
        return subprocess.run(
            [str(script), *args],
            capture_output=True,
            text=True,
            timeout=20,
            cwd=str(self.install_root),
            env=process_env,
        )

    def _exe_basename(self, pid):
        try:
            return os.path.basename(os.readlink(f"/proc/{pid}/exe"))
        except OSError:
            return ""

    def _alive(self, pid):
        try:
            os.kill(pid, 0)
            return True
        except (ProcessLookupError, PermissionError):
            return False

    def _stop_service(self, service):
        """测试清理：确保服务进程被终止。"""
        self._run(self.stop_sh, service)
        pid_file = self.run_dir / f"{service}.pid"
        if pid_file.exists():
            try:
                pid = int(pid_file.read_text().strip())
                os.kill(pid, signal.SIGKILL)
            except (ValueError, ProcessLookupError):
                pass
            pid_file.unlink(missing_ok=True)

    def _stop_plugin(self, kind, name):
        self._run(self.stop_sh, "plugin", kind, name)
        pid_file = self.run_dir / "plugins" / f"{kind}-{name}.pid"
        if pid_file.exists():
            try:
                os.kill(int(pid_file.read_text().strip()), signal.SIGKILL)
            except (ValueError, ProcessLookupError):
                pass
            pid_file.unlink(missing_ok=True)

    # ---- 测试 ----

    def test_plugin_start_uses_typed_pid_and_exact_host_binary(self):
        result = self._run(self.start_sh, "plugin", "model", "bellhop")
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.addCleanup(self._stop_plugin, "model", "bellhop")
        pid_file = self.run_dir / "plugins" / "model-bellhop.pid"
        self.assertTrue(pid_file.is_file())
        pid = int(pid_file.read_text().strip())
        self.assertEqual("dcp_model_host", self._exe_basename(pid))

    def test_host_and_model_names_do_not_share_pid_namespace(self):
        result = self._run(self.start_sh, "plugin", "host", "host-demo")
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.addCleanup(self._stop_plugin, "host", "host-demo")
        self.assertTrue(
            (self.run_dir / "plugins" / "host-host-demo.pid").is_file()
        )

    def test_plugin_name_rejects_path_traversal(self):
        result = self._run(
            self.start_sh, "plugin", "model", "../escape"
        )
        self.assertNotEqual(0, result.returncode)
        self.assertIn("插件实例名", result.stderr)

    def test_plugin_start_passes_only_instance_config_to_cpp(self):
        arguments_path = self.install_root / "plugin-arguments.txt"
        result = self._run(
            self.start_sh,
            "plugin",
            "model",
            "bellhop",
            env={"DCP_TEST_ARGS_PATH": str(arguments_path)},
        )
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.addCleanup(self._stop_plugin, "model", "bellhop")

        arguments = arguments_path.read_text(encoding="utf-8").splitlines()
        expected_config = self.conf_dir / "plugins" / "models" / "bellhop.yaml"
        self.assertEqual([f"--config={expected_config}"], arguments)
        for forbidden in (
            "package_dir",
            "listen_endpoint",
            "advertise_endpoint",
            "worker_endpoint",
            "plugin_db",
        ):
            self.assertNotIn(forbidden, "\n".join(arguments))

    def test_core_start_passes_exact_config_argument(self):
        arguments_path = self.install_root / "core-arguments.txt"
        result = self._run(
            self.start_sh,
            "master",
            env={"DCP_TEST_ARGS_PATH": str(arguments_path)},
        )
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.addCleanup(self._stop_service, "master")

        arguments = arguments_path.read_text(encoding="utf-8").splitlines()
        self.assertEqual([f"--config={self.conf_dir / 'dcp.yaml'}"], arguments)

    def test_start_writes_numeric_pid_and_process_runs(self):
        """start.sh 启动后写入纯数字 PID，进程存活且 exe 匹配。"""
        result = self._run(self.start_sh, "standalone")
        self.assertEqual(result.returncode, 0, msg=result.stderr + result.stdout)
        self.addCleanup(self._stop_service, "standalone")

        pid_file = self.run_dir / "standalone.pid"
        self.assertTrue(pid_file.is_file(), "PID 文件未创建")
        pid_text = pid_file.read_text(encoding="utf-8").strip()
        self.assertTrue(pid_text.isdigit(), f"PID 文件内容非纯数字: {pid_text!r}")

        pid = int(pid_text)
        self.assertTrue(self._alive(pid), "启动的进程未存活")
        self.assertEqual(self._exe_basename(pid), "dcp_standalone", "exe 与服务名不匹配")

    def test_start_is_idempotent_when_already_running(self):
        """服务已在运行时 start.sh 不重复启动。"""
        self.assertEqual(self._run(self.start_sh, "master").returncode, 0)
        self.addCleanup(self._stop_service, "master")
        first_pid = int((self.run_dir / "master.pid").read_text().strip())

        second = self._run(self.start_sh, "master")
        self.assertEqual(second.returncode, 0, msg=second.stderr + second.stdout)
        second_pid = int((self.run_dir / "master.pid").read_text().strip())
        self.assertEqual(first_pid, second_pid, "重复启动改变了 PID")
        self.assertIn("已在运行", second.stdout)

    def test_dcpctl_foreground_preserves_host_failure_exit_code(self):
        """两类宿主非零退出码经 dcpctl 和 start.sh 原样传递给监督器。"""
        control = self.bin_dir / "dcpctl"
        shutil.copy2(ROOT_DIRECTORY / "scripts" / "deploy" / "dcpctl", control)
        control.chmod(0o755)
        environment = dict(os.environ, DCP_TEST_EXIT_CODE="2", DCP_PROCESS_MANAGER="manual")
        for kind, name in (("model", "bellhop"), ("host", "host-demo")):
            result = subprocess.run(
                [str(control), "start", "plugin", kind, name, "--foreground"],
                env=environment, capture_output=True, text=True, timeout=5,
            )
            self.assertEqual(2, result.returncode, result.stderr)

    def test_start_foreground_execs_without_pid_file(self):
        """--foreground 前台 exec 二进制，不写 PID 文件。"""
        process = subprocess.Popen(
            [str(self.start_sh), "worker", "--foreground"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            cwd=str(self.install_root),
        )
        try:
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline and self._exe_basename(process.pid) != "dcp_worker":
                time.sleep(0.05)
            self.assertEqual(self._exe_basename(process.pid), "dcp_worker", "前台未 exec 二进制")
            self.assertFalse((self.run_dir / "worker.pid").exists(), "前台模式不应写 PID 文件")
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()

    def test_stop_terminates_process_and_removes_pid_file(self):
        """stop.sh 终止进程并删除 PID 文件。"""
        self.assertEqual(self._run(self.start_sh, "standalone").returncode, 0)
        pid = int((self.run_dir / "standalone.pid").read_text().strip())

        stop_start_time = time.monotonic()
        result = self._run(self.stop_sh, "standalone")
        stop_duration_seconds = time.monotonic() - stop_start_time
        self.assertEqual(result.returncode, 0, msg=result.stderr + result.stdout)
        self.assertLess(
            stop_duration_seconds,
            0.8,
            f"快速退出进程的停止耗时过长: {stop_duration_seconds:.3f}s",
        )

        deadline = time.monotonic() + 5
        while time.monotonic() < deadline and self._alive(pid):
            time.sleep(0.05)
        self.assertFalse(self._alive(pid), "进程未被终止")
        self.assertFalse((self.run_dir / "standalone.pid").exists(), "PID 文件未删除")

    def test_invalid_stop_timeout_is_rejected(self):
        result = self._run(
            self.stop_sh,
            "standalone",
            env={"DCP_STOP_TIMEOUT": "invalid"},
        )
        self.assertNotEqual(0, result.returncode)
        self.assertIn("DCP_STOP_TIMEOUT", result.stderr)

    def test_stop_is_idempotent_when_not_running(self):
        """无 PID 文件时 stop.sh 正常退出（幂等）。"""
        result = self._run(self.stop_sh, "standalone")
        self.assertEqual(result.returncode, 0, msg=result.stderr + result.stdout)

    def test_stop_refuses_to_kill_on_exe_mismatch(self):
        """PID 复用（exe 不匹配）时 stop.sh 拒绝误杀并清理陈旧 PID 文件。"""
        # 启动一个 exe 名不同的进程，将其 PID 写入 standalone.pid 模拟复用。
        other_binary = self.bin_dir / "other_process"
        shutil.copy2(self.fake_binary, other_binary)
        other_binary.chmod(0o755)
        other = subprocess.Popen([str(other_binary)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            (self.run_dir / "standalone.pid").write_text(str(other.pid), encoding="utf-8")
            result = self._run(self.stop_sh, "standalone")
            self.assertEqual(result.returncode, 0, msg=result.stderr + result.stdout)
            self.assertIn("PID 复用", result.stdout)
            self.assertTrue(self._alive(other.pid), "exe 不匹配的进程被误杀")
            self.assertFalse((self.run_dir / "standalone.pid").exists(), "陈旧 PID 文件未清理")
        finally:
            other.kill()
            other.wait()

    def test_stop_cleans_invalid_pid_file(self):
        """无效 PID 文件被清理且不崩溃。"""
        pid_file = self.run_dir / "standalone.pid"
        pid_file.write_text("not_a_number", encoding="utf-8")
        result = self._run(self.stop_sh, "standalone")
        self.assertEqual(result.returncode, 0, msg=result.stderr + result.stdout)
        self.assertFalse(pid_file.exists(), "无效 PID 文件未清理")

    def test_scripts_have_no_process_scanning_or_supervisor_loop(self):
        combined = (
            START_SCRIPT.read_text(encoding="utf-8")
            + STOP_SCRIPT.read_text(encoding="utf-8")
        )
        for forbidden in ("pgrep", "pkill", "ss -", "while true"):
            self.assertNotIn(forbidden, combined)

    def test_start_script_does_not_parse_plugin_business_fields(self):
        script = START_SCRIPT.read_text(encoding="utf-8")
        for forbidden in (
            "package_dir",
            "listen_endpoint",
            "advertise_endpoint",
            "worker_endpoint",
            "plugin.yaml",
            "model_info.json",
            "library",
        ):
            self.assertNotIn(forbidden, script)


if __name__ == "__main__":
    unittest.main()
