#!/usr/bin/env python3
"""两个独立BAC1消费者验证标量位值及损坏包拒绝，无求解器依赖。"""
import argparse
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "examples/FastAcoustic"))
from AcousticResult import decode_result, summarize


def column(name, scalar, shape, raw, count=None):
    name = name.encode()
    elements = math.prod(shape) if count is None else count
    return (struct.pack("<I", len(name)) + name + struct.pack("<II", scalar, len(shape))
            + b"".join(struct.pack("<Q", d) for d in shape) + struct.pack("<Q", elements) + raw)


def packet(columns, metadata=None):
    meta = json.dumps({"num_threads": 1} if metadata is None else metadata).encode()
    body = struct.pack("<Q", len(meta)) + meta + struct.pack("<I", len(columns)) + b"".join(columns)
    return b"BAC1" + struct.pack("<IIIQ", 1, 1, 1, len(body)) + body


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--decoder", type=Path, required=True)
    args = parser.parse_args()
    nan_bits = 0x7ff8000000001234
    columns = [column("i", 1, [2], struct.pack("<ii", -7, 8)),
               column("u", 2, [1], struct.pack("<Q", 2**64 - 1)),
               column("f", 3, [1], struct.pack("<f", -1.25)),
               column("d", 4, [3], struct.pack("<QQd", nan_bits, 0x8000000000000000, float("inf"))),
               column("b", 5, [2], bytes([0, 255])), column("empty", 4, [0], b""),
               column("scalar", 4, [], struct.pack("<d", 2))]
    good = packet(columns)
    decoded = decode_result(good)
    assert struct.unpack("<Q", struct.pack("<d", decoded["blocks"][0]["columns"]["d"]["values"][0]))[0] == nan_bits
    bad = [good[:size] for size in range(len(good))]
    bad += [good + b"x", b"XXXX" + good[4:], packet([columns[0], columns[0]]),
            packet([column("x", 99, [0], b"")]), packet([column("x", 4, [1], b"", 0)]),
            packet([column("x", 4, [2**63, 3], b"", 0)]), packet([], [])]
    for offset, value in ((8, 99), (12, 99)):
        changed = bytearray(good)
        struct.pack_into("<I", changed, offset, value)
        bad.append(bytes(changed))
    for data in bad:
        try:
            decode_result(data)
        except (ValueError, OverflowError):
            pass
        else:
            raise AssertionError("Python接受损坏包")
    with tempfile.TemporaryDirectory(prefix="dcp-bac1-consumer-") as temp:
        path = Path(temp) / "result.bac"
        path.write_bytes(good)
        actual = subprocess.run([str(args.decoder.resolve()), str(path)], capture_output=True, text=True, check=True)
        assert json.loads(actual.stdout) == summarize(decoded)
        # C++已在单元测试遍历所有截断；这里覆盖头/目录/列及正文各处，连同独立构造的恶意列。
        for data in bad[::max(1, len(good) // 12)] + bad[-9:]:
            path.write_bytes(data)
            result = subprocess.run([str(args.decoder.resolve()), str(path)], capture_output=True, text=True)
            assert result.returncode != 0 and not result.stdout, result
    print(json.dumps({"python_rejected": len(bad), "cross_language": True}))


if __name__ == "__main__":
    main()
