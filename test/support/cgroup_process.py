"""正式子进程测试的资源叶所有者；复用部署实现，测试仍拥有原生 PID。"""

import os
from pathlib import Path
import subprocess
import sys
import time

kRoot = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(kRoot / "scripts/deploy"))

from resource_control import ResourceController

kTestLimits = {"memory_max_bytes": 2 * 1024 * 1024 * 1024, "managed_memory_bytes": 1024 * 1024 * 1024}
kModelLimits = dict(kTestLimits, working_memory_bytes=256 * 1024 * 1024)


def require_delegation():
    root = os.environ.get("DCP_TEST_CGROUP_ROOT")
    if not root:
        print("跳过：正式进程验收需要 DCP_TEST_CGROUP_ROOT 独立 cgroup v1/v2 委派根", flush=True)
        raise SystemExit(77)
    return Path(root)


class ProcessBoundaries:
    """测试已持 Popen 时只接管资源叶，close 在测试进程停止后完成派生进程收尾。"""

    def __init__(self):
        self.controller = ResourceController(require_delegation())
        self.groups = []

    def command(self, command, limits=kTestLimits):
        group = self.controller.create("native-test", limits)
        self.groups.append(group)
        return group.command(command)

    def close(self):
        for group in self.groups:
            group.kill()
        deadline = time.monotonic() + 5
        while any(group.populated() for group in self.groups) and time.monotonic() < deadline:
            time.sleep(.01)
        for group in self.groups:
            group.remove()
        self.groups.clear()

    def __enter__(self):
        return self

    def __exit__(self, kind, value, trace):
        self.close()


def run_bounded(command, **options):
    """一次性 verify 等子进程在返回前清理本次校验叶及派生进程。"""
    limits = options.pop("limits", kTestLimits)
    timeout = options.pop("timeout", None)
    check = options.pop("check", False)
    if options.pop("capture_output", False):
        options.update(stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    with ProcessBoundaries() as boundaries:
        with subprocess.Popen(boundaries.command(command, limits), **options) as process:
            try:
                output, error = process.communicate(timeout=timeout)
            except BaseException:
                # 先关闭整个受限叶，避免派生进程继续持 pipe 导致 communicate 永久等尾部。
                boundaries.close()
                process.communicate()
                raise
            result = subprocess.CompletedProcess(command, process.returncode, output, error)
            if check:
                result.check_returncode()
            return result
