"""独立CBOR TL夹具与数值比较，沿用并行求解1e-3 dB边界。"""
from pathlib import Path
import json
import struct
import sys

import cbor2

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "examples/FastAcoustic"))
from AcousticResult import decode_result, tl_field


def decode_field(body):
    try:
        return tl_field(decode_result(body))
    except (ValueError, UnicodeError, cbor2.CBORDecodeError) as error:
        raise AssertionError(str(error)) from error


def assert_same_field(actual_bytes, expected_bytes):
    actual, expected = decode_field(actual_bytes), decode_field(expected_bytes)
    assert (actual["NRz"], actual["NRr"]) == (expected["NRz"], expected["NRr"]), "TL网格不一致"
    assert len(actual["TLout"]) == len(expected["TLout"])
    for index, (a, b) in enumerate(zip(actual["TLout"], expected["TLout"])):
        assert abs(a - b) <= 1e-3, f"TL第{index}个值超出1e-3 dB边界：{a} / {b}"


def read_associated(path):
    path = Path(path)
    body = path.read_bytes()
    metadata = json.loads(path.with_suffix(path.suffix + ".request.json").read_bytes())
    assert metadata["profile"] == "acoustic_cbor_v1" and metadata["operation"] == "calculate"
    assert json.loads(metadata["rawRequest"]) == metadata["request"]
    return body, metadata["request"]


def make_field(nrz, nrr, values=None):
    if values is None:
        payload = struct.pack("<d", 42.5) * (nrz * nrr)
    else:
        payload = struct.pack("<" + "d" * len(values), *values)
    return cbor2.dumps({"format": "acoustic_cbor_v1", "runType": "Coherent", "parts": {
        "tl": {"status": "available", "shape": [nrz, nrr], "values": cbor2.CBORTag(86, payload)}}})
