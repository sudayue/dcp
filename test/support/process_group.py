"""真实子进程测试的独立 POSIX 会话所有权，无特权运行并清理同组派生进程。"""

from pathlib import Path
import subprocess
import sys
import time

kRoot = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(kRoot / "scripts/deploy"))

from process_groups import ProcessGroup



class ProcessBoundaries:
    """拥有 Popen 和独立进程组；清理不依赖主进程是否仍然存活。"""

    def __init__(self):
        self.groups = []

    def start(self, command, **options):
        group = ProcessGroup("native-test")
        process = subprocess.Popen(command, start_new_session=True, **options)
        self.groups.append((group, process))
        group.bind(process.pid)
        return process

    def kill(self):
        for group, _ in self.groups:
            group.kill()

    def close(self):
        self.kill()
        deadline = time.monotonic() + 5
        while any(group.populated() for group, _ in self.groups) and time.monotonic() < deadline:
            time.sleep(.01)
        for group, process in self.groups:
            process.wait(timeout=5)
            for stream in (process.stdout, process.stderr):
                if stream is not None:
                    stream.close()
            group.remove()
        self.groups.clear()

    def __enter__(self):
        return self

    def __exit__(self, kind, value, trace):
        self.close()


def run_bounded(command, **options):
    timeout = options.pop("timeout", None)
    check = options.pop("check", False)
    if options.pop("capture_output", False):
        options.update(stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    with ProcessBoundaries() as boundaries:
        with boundaries.start(command, **options) as process:
            try:
                output, error = process.communicate(timeout=timeout)
            except BaseException:
                boundaries.kill()
                process.communicate()
                raise
            result = subprocess.CompletedProcess(command, process.returncode, output, error)
            if check:
                result.check_returncode()
            return result