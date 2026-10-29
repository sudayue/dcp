#!/usr/bin/env python3
"""独立 POSIX 进程组的启动、观测和退出清理。"""

import argparse
import os
from pathlib import Path
import signal
import subprocess
import sys
import threading
import time

def _process(pid):
    try:
        fields = Path("/proc", str(pid), "stat").read_bytes().rsplit(b")", 1)[1].split()
        return fields[0].decode("ascii"), int(fields[2]), int(fields[3]), int(fields[19]), int(fields[21])
    except (FileNotFoundError, ProcessLookupError):
        return None


class ProcessGroup:
    """一次独立会话的进程组；只清理本代成员，确认退出后不再次使用旧组号。"""

    def __init__(self, name):
        self.name = name
        self.pid = None
        self._leader_start = None
        self._drained = False
        self._removed = False
        self._lock = threading.Lock()
        self._managed_run = None

    def bind(self, pid):
        """Popen/start_new_session 成功后立刻交付所有权，包括已经快速退出的进程。"""
        with self._lock:
            if self.pid is not None or pid <= 0 or pid == os.getpgrp():
                raise ValueError("进程组只能绑定一次独立启动的进程")
            self.pid = pid
            leader = _process(pid)
            if leader is not None:
                if leader[1] != pid or leader[2] != pid:
                    raise ValueError("业务进程未建立独立 POSIX 会话")
                self._leader_start = leader[3]

    def _members(self):
        if self.pid is None or self._drained:
            return []
        leader = _process(self.pid)
        if leader is not None and self._leader_start is not None and leader[3] != self._leader_start:
            self._drained = True
            return []
        members = []
        scope = self._managed_run.scope_members() if self._managed_run and self._managed_run.scope else None
        if scope is not None:
            for pid in scope:
                state = _process(pid)
                if state is not None and state[0] != 'Z':
                    members.append((pid, state[4]))
            if not members:
                self._drained = True
            return members
        for entry in Path("/proc").iterdir():
            if not entry.name.isdecimal():
                continue
            state = _process(int(entry.name))
            if state is not None and state[0] != "Z" and state[2] == self.pid:
                members.append((int(entry.name), state[4]))
        if not members:
            self._drained = True
        return members

    def populated(self):
        with self._lock:
            return bool(self._members())

    def snapshot(self):
        with self._lock:
            members = self._members()
            return {"process_group_id": self.pid,
                    "memory_current_bytes": sum(pages for _, pages in members) * os.sysconf("SC_PAGE_SIZE"),
                    "populated": bool(members), "processes": [pid for pid, _ in members]}

    def kill(self):
        with self._lock:
            members = self._members()
            if self._managed_run is not None:
                if self._managed_run.scope and members:
                    self._managed_run.kill_group([])
                    return
                identities = []
                for pid, _ in members:
                    state = _process(pid)
                    if state is not None and state[2] == self.pid:
                        identities.append({'pid': pid, 'start_ticks': str(state[3])})
                if identities:
                    self._managed_run.kill_group(identities)
            elif members:
                try:
                    os.killpg(self.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass

    def remove(self):
        if self.populated():
            raise ValueError("本代进程组仍有成员，拒绝宣布清理完成：" + self.name)
        self._removed = True


class ProcessGroups:
    """拥有本次监督中的进程组，失败时保留尚未实际退出的成员。"""

    def __init__(self):
        self._groups = []

    def create(self, name):
        group = ProcessGroup(name)
        self._groups = [owned for owned in self._groups if not owned._removed]
        self._groups.append(group)
        return group

    def close(self):
        if any(group.populated() for group in self._groups):
            raise ValueError("监督器退出时仍有本代进程未清理")
        self._groups.clear()

    def snapshots(self):
        """单次状态查询只扫描一次 /proc；快照仅供观测，退出和强杀仍各自复核实际成员。"""
        processes = {}
        members = {}
        selected = {group.pid for group in self._groups if group.pid is not None}
        for entry in Path('/proc').iterdir():
            if not entry.name.isdecimal():
                continue
            pid = int(entry.name)
            try:
                state = _process(pid)
            except PermissionError:
                continue
            if state is not None:
                processes[pid] = state
                if state[0] != 'Z' and state[2] in selected:
                    members.setdefault(state[2], []).append((pid, state[4]))
        result = {}
        for group in self._groups:
            with group._lock:
                leader = processes.get(group.pid)
                stale = leader is not None and group._leader_start is not None and leader[3] != group._leader_start
                current = [] if stale or group._drained else members.get(group.pid, [])
                result[group] = {'process_group_id': group.pid, 'populated': bool(current),
                                 'memory_current_bytes': sum(pages for _, pages in current) * os.sysconf('SC_PAGE_SIZE'),
                                 'processes': [pid for pid, _ in current]}
        return result


def _finish(process, group):
    group.kill()
    if process is not None:
        process.wait()
    deadline = time.monotonic() + 5
    while group.populated() and time.monotonic() < deadline:
        time.sleep(.01)
    group.remove()


def verify_process(command, *, cwd, timeout=10):
    """校验在独立会话运行，成功、异常或超时均清理仍存活的同组派生进程。"""
    group = ProcessGroup("verify")
    process = None
    try:
        process = subprocess.Popen([*command, "--verify"], cwd=cwd, start_new_session=True,
                                   stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        group.bind(process.pid)
        code = process.wait(timeout=timeout)
        if code != 0:
            raise subprocess.CalledProcessError(code, command)
    finally:
        _finish(process, group)


def run_configured(command):
    """源码和容器入口在独立会话运行正式程序，转发信号并完成同组派生进程清理。"""
    if not command:
        raise ValueError("必须指定正式程序")
    if any(value in {"--inspect", "--describe_config", "--check_config"} for value in command[1:]):
        os.execvpe(command[0], command, os.environ)
    group = ProcessGroup("foreground")
    process = None
    previous_handlers = {}
    try:
        process = subprocess.Popen(command, start_new_session=True)
        group.bind(process.pid)
        def forward(signum, frame):
            if process.poll() is None:
                try:
                    process.send_signal(signum)
                except ProcessLookupError:
                    pass
        for signum in (signal.SIGTERM, signal.SIGINT):
            previous_handlers[signum] = signal.signal(signum, forward)
        code = process.wait()
        return code if code >= 0 else 128 - code
    finally:
        for signum, handler in previous_handlers.items():
            signal.signal(signum, handler)
        _finish(process, group)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run-configured", action="store_true", required=True)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    arguments = parser.parse_args()
    command = arguments.command[1:] if arguments.command[:1] == ["--"] else arguments.command
    try:
        return run_configured(command)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print("错误：独立进程组启动失败：" + str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
