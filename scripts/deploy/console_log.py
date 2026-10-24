"""单写入者的有界 console 文件；字节流不依赖换行，轮转不丢弃 UTF-8 或二进制片段。"""

import io
import os
from pathlib import Path
import stat
import threading


class ConsoleLog(io.TextIOBase):
    """每个文件只由所属监督器写入，单文件 50 MiB，另保留五份归档。"""

    def __init__(self, path, *, max_bytes=50 * 1024 * 1024, backups=5):
        super().__init__()
        if max_bytes <= 0 or backups < 1:
            raise ValueError("console 日志容量和归档份数必须为正")
        self.path = Path(path)
        self.max_bytes = max_bytes
        self.backups = backups
        self._lock = threading.Lock()
        self.path.parent.mkdir(parents=True, exist_ok=True)
        # 父路径也不得通过链接把固定日志写到安装根之外。
        if self.path.parent.resolve() != self.path.parent.absolute():
            raise ValueError("console 日志目录不能包含符号链接")

    @property
    def encoding(self):
        return "utf-8"

    def writable(self):
        return True

    def write(self, text):
        self.write_bytes(text.encode("utf-8", errors="backslashreplace"))
        return len(text)

    def _check_file(self, path):
        if path.is_symlink() or (path.exists() and not path.is_file()):
            raise ValueError("console 日志和归档必须是普通文件：" + str(path))

    def _rotate(self):
        paths = [self.path, *(Path(str(self.path) + "." + str(index))
                                for index in range(1, self.backups + 1))]
        for path in paths:
            self._check_file(path)
        for index in range(self.backups, 0, -1):
            previous, target = paths[index - 1], paths[index]
            if previous.exists():
                previous.replace(target)

    def write_bytes(self, data):
        with self._lock:
            remaining = memoryview(data)
            while remaining:
                self._check_file(self.path)
                size = self.path.stat().st_size if self.path.exists() else 0
                if size >= self.max_bytes:
                    self._rotate()
                    size = 0
                descriptor = os.open(self.path, os.O_WRONLY | os.O_APPEND | os.O_CREAT | os.O_NOFOLLOW, 0o640)
                try:
                    if not stat.S_ISREG(os.fstat(descriptor).st_mode):
                        raise ValueError("console 日志必须是普通文件")
                    block = remaining[:self.max_bytes - size]
                    written = os.write(descriptor, block)
                    if written == 0:
                        raise OSError("console 日志写入没有进展")
                    remaining = remaining[written:]
                finally:
                    os.close(descriptor)
