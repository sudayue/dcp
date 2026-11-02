"""独立紧凑TL夹具与数值比较，沿用并行求解1e-3 dB边界。"""
from pathlib import Path
import json
import struct
import sys
import tarfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "examples/FastAcoustic"))
from AcousticResult import decode_result, tl_field


def decode_field(body, physical):
    try:
        return tl_field(decode_result(body, physical))
    except (ValueError, UnicodeError) as error:
        raise AssertionError(str(error)) from error


def assert_same_field(actual_bytes, expected_bytes, physical):
    actual, expected = decode_field(actual_bytes, physical), decode_field(expected_bytes, physical)
    assert (actual["NRz"], actual["NRr"]) == (expected["NRz"], expected["NRr"]), "TL网格不一致"
    assert len(actual["TLout"]) == len(expected["TLout"])
    for index, (a, b) in enumerate(zip(actual["TLout"], expected["TLout"])):
        assert abs(a - b) <= 1e-3, f"TL第{index}个值超出1e-3 dB边界：{a} / {b}"


def read_associated(path):
    with tarfile.open(path, "r:") as archive:
        assert archive.getnames() == ["result.bin", "request.json"]
        body = archive.extractfile("result.bin").read()
        metadata = json.load(archive.extractfile("request.json"))
    assert metadata["profile"] == "acoustic_raw_v1" and metadata["operation"] == "calculate"
    assert json.loads(metadata["rawRequest"]) == metadata["request"]
    return body, metadata["request"]


def make_field(nrz, nrr, values=None):
    if values is None:
        return struct.pack("<d", 42.5) * (nrz * nrr)
    return struct.pack("<" + "d" * len(values), *values)
