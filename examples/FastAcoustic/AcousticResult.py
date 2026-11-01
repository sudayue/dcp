"""BAC1 独立消费者；标准库解码，保留浮点位值及原有效记录顺序。"""
from array import array
import json
import struct
import sys
import time


class Reader:
    def __init__(self, data, deadline=None):
        self.deadline = deadline
        self.data = memoryview(data)
        self.offset = 0

    def take(self, size):
        if self.deadline is not None and time.monotonic() >= self.deadline:
            raise TimeoutError("完整结果解码超过总期限")
        if size < 0 or size > len(self.data) - self.offset:
            raise ValueError("BAC1 正文截断")
        result = self.data[self.offset:self.offset + size]
        self.offset += size
        return result

    def integer(self, code):
        return struct.unpack("<" + code, self.take(struct.calcsize("<" + code)))[0]

    def remaining(self):
        return len(self.data) - self.offset


def decode_result(data, deadline=None):
    reader = Reader(data, deadline)
    if bytes(reader.take(4)) != b"BAC1":
        raise ValueError("BAC1 魔数不匹配")
    count = reader.integer("I")
    if count == 0 or count > reader.remaining() // 16:
        raise ValueError("BAC1 块目录无效")
    directory = []
    for index in range(count):
        kind, version, size = reader.integer("I"), reader.integer("I"), reader.integer("Q")
        if kind not in range(1, 10) or version != 1 or (kind != 1 if index == 0 else kind == 1):
            raise ValueError("BAC1 未知块或版本")
        directory.append((kind, size))
    blocks = []
    scalar_types = {1: ("i", 4), 2: ("Q", 8), 3: ("f", 4), 4: ("d", 8), 5: ("B", 1)}
    for kind, size in directory:
        block = Reader(reader.take(size), deadline)
        metadata = json.loads(bytes(block.take(block.integer("Q"))).decode("utf-8"))
        if not isinstance(metadata, dict):
            raise ValueError("BAC1 元数据必须是对象")
        columns = {}
        column_count = block.integer("I")
        if column_count > block.remaining() // 20:
            raise ValueError("BAC1 列数超出正文")
        for _ in range(column_count):
            name = bytes(block.take(block.integer("I"))).decode("utf-8")
            scalar, rank = block.integer("I"), block.integer("I")
            if not name or name in columns or scalar not in scalar_types or rank > block.remaining() // 8:
                raise ValueError("BAC1 列目录无效")
            shape = [block.integer("Q") for _ in range(rank)]
            elements = block.integer("Q")
            expected = 1
            for dimension in shape:
                expected *= dimension
                if expected > 2**64 - 1:
                    raise ValueError("BAC1 维度溢出")
            code, width = scalar_types[scalar]
            if elements != expected or elements > block.remaining() // width:
                raise ValueError("BAC1 列长度无效")
            values = array(code)
            if values.itemsize != width:
                raise ValueError("本机标量宽度不匹配")
            encoded = block.take(elements * width)
            # 分段复制允许在大型列解码期间复核总期限，不额外建立整列bytes副本。
            for offset in range(0, len(encoded), 1024 * 1024):
                if deadline is not None and time.monotonic() >= deadline:
                    raise TimeoutError("完整结果解码超过总期限")
                values.frombytes(encoded[offset:offset + 1024 * 1024])
            if sys.byteorder != "little":
                values.byteswap()
            columns[name] = {"scalar_type": scalar, "shape": shape, "values": values}
        if block.remaining():
            raise ValueError("BAC1 块尾随字节")
        blocks.append({"type": kind, "metadata": metadata, "columns": columns})
    if reader.remaining():
        raise ValueError("BAC1 正文尾随字节")
    return {"format": "BAC1", "blocks": blocks}


def summarize(result):
    return {"format": "BAC1", "blocks": [
        {"type": block["type"], "metadata": block["metadata"],
         "columns": {name: {"scalar_type": col["scalar_type"], "shape": col["shape"],
                             "count": len(col["values"])} for name, col in block["columns"].items()}}
        for block in result["blocks"]]}
