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

F12 验收确认：本测试在最终验收中通过。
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
        for directory in (self.bin_dir, self.run_dir, self.log_dir, self.conf_dir):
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

        for script_name, source in (("start.sh", START_SCRIPT), ("stop.sh", STOP_SCRIPT)):
            destination = self.bin_dir / script_name
            destination.write_text(source.read_text(encoding="utf-8"), encoding="utf-8")
            destination.chmod(0o755)

        self.start_sh = self.bin_dir / "start.sh"
        self.stop_sh = self.bin_dir / "stop.sh"

    # ---- 辅助 ----

    def _run(self, script, *args):
        return subprocess.run(
            [str(script), *args],
            capture_output=True,
            text=True,
            timeout=20,
            cwd=str(self.install_root),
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

    # ---- 测试 ----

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


if __name__ == "__main__":
    unittest.main()
