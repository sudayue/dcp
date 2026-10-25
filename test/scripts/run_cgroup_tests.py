#!/usr/bin/env python3
"""在自动识别的 cgroup v1/v2 独占委派子树内运行测试，只回收本次资源。"""

import argparse
import os
from pathlib import Path
import pwd
import signal
import subprocess
import sys
import uuid

kRoot = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(kRoot / "scripts/deploy"))

from cgroup_layout import detect_hierarchy
from resource_control import prepare_watchdog_root


def run_test_command(command, user=None):
    """拥有测试 UUID 子树；原始执行失败保留，清理失败不得把成功命令记作通过。"""
    hierarchy = detect_hierarchy()
    root = hierarchy.mount / ("dcp-integration-test-" + uuid.uuid4().hex)
    root.mkdir()
    controller = None
    process = None
    handlers = {}
    failure = None
    code = None
    try:
        # observer 避免占用受测 watchdog 的叶；控制器记录迁移前的两套归属以供最终回迁。
        controller = prepare_watchdog_root(
            {"service_manager": "manual", "cgroup_root": str(root)}, observer_name="test-runner")
        if user:
            account = pwd.getpwnam(user)
            roots = [root]
            if controller.version == 1:
                roots.append(controller.freezer_root)
            for delegated in roots:
                os.chown(delegated, account.pw_uid, account.pw_gid)
            for control in controller.delegation_files:
                os.chown(control, account.pw_uid, account.pw_gid)
            command = ["runuser", "-u", user, "--", "env", "DCP_TEST_CGROUP_ROOT=" + str(root),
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
    except BaseException as error:
        failure = error
        raise
    finally:
        for signum, handler in handlers.items():
            signal.signal(signum, handler)
        try:
            if controller is None:
                # bootstrap 失败负责回滚自身迁移；这里只删除本调用创建的空根。
                root.rmdir()
            else:
                # 回到原 memory/freezer 归属后才杀树，避免清理者被所属 UUID 根一起终止。
                controller.restore_current_process()
                controller.remove_root()
            if process is not None and process.poll() is None:
                process.wait(timeout=5)
        except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
            print("测试子树清理失败，诊断目录保留：" + str(root) + "；" + str(error), file=sys.stderr, flush=True)
            if failure is None and (code is None or code == 0):
                raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--user", help="以指定非 root 用户执行，避免在构建目录生成 root 资产")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    arguments = parser.parse_args()
    command = arguments.command[1:] if arguments.command[:1] == ["--"] else arguments.command
    if not command or os.geteuid() != 0:
        parser.error("需要 root 创建独占测试委派子树，并在 -- 后指定测试命令")
    return run_test_command(command, arguments.user)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print("错误：真实 cgroup 测试失败：" + str(error), file=sys.stderr)
        sys.exit(1)
