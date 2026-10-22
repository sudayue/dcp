#!/usr/bin/env python3
"""在本次独占 cgroup v2 委派子树内运行测试，退出时只回收本测试子树。"""

import argparse
import os
from pathlib import Path
import pwd
import signal
import subprocess
import sys
import time
import uuid

kRoot = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(kRoot / "scripts/deploy"))

from resource_control import current_cgroup, kCgroupMount, prepare_watchdog_root


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--user", help="以指定非 root 用户执行，避免在构建目录生成 root 资产")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    arguments = parser.parse_args()
    command = arguments.command[1:] if arguments.command[:1] == ["--"] else arguments.command
    if not command or os.geteuid() != 0:
        parser.error("需要 root 创建独占测试委派子树，并在 -- 后指定测试命令")
    root = kCgroupMount / ("dcp-integration-test-" + uuid.uuid4().hex)
    root.mkdir()
    original_cgroup = current_cgroup()
    process = None
    handlers = {}
    try:
        # 测试本身也须处于委派树内；否则非 root 子进程跨委派边界移动会被内核拒绝。
        # 复用监督器的单线程 bootstrap，测试命令从独立 observer 叶继承归属。
        # 给受测 watchdog 留出它自己的叶；observer 不能占用同名且由 root 拥有的控制文件。
        prepare_watchdog_root({"service_manager": "manual", "cgroup_root": str(root)}, observer_name="test-runner")
        if arguments.user:
            account = pwd.getpwnam(arguments.user)
            os.chown(root, account.pw_uid, account.pw_gid)
            for name in ("cgroup.procs", "cgroup.threads", "cgroup.subtree_control"):
                os.chown(root / name, account.pw_uid, account.pw_gid)
            command = ["runuser", "-u", arguments.user, "--", "env", "DCP_TEST_CGROUP_ROOT=" + str(root),
                       "DCP_CGROUP_ROOT=" + str(root), *command]
        environment = dict(os.environ, DCP_TEST_CGROUP_ROOT=str(root), DCP_CGROUP_ROOT=str(root))
        print("测试委派根：" + str(root), flush=True)
        process = subprocess.Popen(command, env=environment)
        def forward(signum, frame):
            if process.poll() is None:
                process.send_signal(signum)
        for signum in (signal.SIGINT, signal.SIGTERM):
            handlers[signum] = signal.signal(signum, forward)
        code = process.wait()
        return code if code >= 0 else 128 - code
    finally:
        for signum, handler in handlers.items():
            signal.signal(signum, handler)
        # 先移出本工具自身，再收敛测试子树，避免 cgroup.kill 杀到清理者。
        (original_cgroup / "cgroup.procs").write_text(str(os.getpid()))
        # 只触碰本次 UUID 根，绝不关闭全机 controller 或清理已有业务根。
        (root / "cgroup.kill").write_text("1")
        if process is not None and process.poll() is None:
            process.terminate()
            process.wait(timeout=5)
        deadline = time.monotonic() + 5
        while "populated 1" in (root / "cgroup.events").read_text() and time.monotonic() < deadline:
            time.sleep(.01)
        if "populated 1" in (root / "cgroup.events").read_text():
            raise RuntimeError("测试子树仍有进程，诊断目录保留：" + str(root))
        for path in sorted(root.rglob("*"), key=lambda path: len(path.parts), reverse=True):
            if path.is_dir():
                path.rmdir()
        root.rmdir()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print("错误：真实 cgroup 测试失败：" + str(error), file=sys.stderr)
        sys.exit(1)
