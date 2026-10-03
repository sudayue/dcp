"""进程记录的共享值语义：存活身份与允许发送信号的程序身份分别判断。"""

from dataclasses import dataclass
import json
from pathlib import Path


def process_stat(pid):
    try:
        if int(pid) <= 0:
            return None
        value = Path(f"/proc/{int(pid)}/stat").read_text()
        fields = value[value.rfind(")") + 2:].split()
        if fields[0] == "Z":
            return None
        return fields[19]
    except (OSError, ValueError, TypeError, IndexError):
        return None


@dataclass(frozen=True)
class ProcessRecord:
    pid: int
    start_ticks: str
    executable: str
    name: str = ""

    @classmethod
    def read(cls, path):
        try:
            value = json.loads(path.read_text())
            pid = int(value["pid"])
            ticks = str(value["start_ticks"])
            executable = value["executable"]
            if pid <= 0 or not ticks.isdecimal() or not isinstance(executable, str) or not executable:
                return None
            return cls(pid, ticks, executable, value.get("name", ""))
        except (OSError, ValueError, TypeError, KeyError):
            return None

    def is_same_process(self):
        """安装阻止覆盖同一存活实例登记的资产，不要求 exe 仍与安装路径相同。"""
        return process_stat(self.pid) == self.start_ticks

    def is_managed(self):
        """只有同一次存活进程且程序路径一致，才可作为控制目标。"""
        try:
            return self.is_same_process() and Path(f"/proc/{self.pid}/exe").resolve() == Path(self.executable).resolve()
        except (OSError, ValueError):
            return False

    def as_dict(self):
        return {"pid": self.pid, "start_ticks": self.start_ticks,
                "executable": self.executable, "name": self.name}
