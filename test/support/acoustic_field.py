"""BTL1 场布局与并行求解数值一致性；与原核对照共用 1e-3 dB 验收边界。"""

import math
import struct


def decode_field(body):
    assert 12 <= len(body) <= 32 * 1024 * 1024, "BTL1 正文长度越界"
    magic, nrz, nrr = struct.unpack_from("<4sII", body)
    assert magic == b"BTL1", "BTL1 标识错误"
    assert nrz > 0 and nrr > 0 and nrz * nrr <= 4000000, "BTL1 网格维度非法"
    assert len(body) == 12 + nrz * nrr * 8, "BTL1 正文不完整或有多余字节"
    values = struct.unpack(f"<{nrz * nrr}d", memoryview(body)[12:])
    assert all(math.isfinite(value) for value in values), "BTL1 含非有限值"
    return {"NRz": nrz, "NRr": nrr, "TLout": values}


def assert_same_field(actual_bytes, expected_bytes):
    """头、维度、完整性严格相等；并行浮点累加不承诺位级复现。"""
    actual, expected = decode_field(actual_bytes), decode_field(expected_bytes)
    assert actual_bytes[:12] == expected_bytes[:12], "BTL1 网格不一致"
    for index, (actual_value, expected_value) in enumerate(zip(actual["TLout"], expected["TLout"])):
        assert abs(actual_value - expected_value) <= 1e-3, (
            f"BTL1 第 {index} 个值超出 1e-3 dB 边界：{actual_value} / {expected_value}")
