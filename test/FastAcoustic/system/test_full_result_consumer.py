#!/usr/bin/env python3
"""独立字节验证请求关联布局、空值/特殊浮点/坏包，并交叉C++消费者。"""
import argparse
import copy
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


def request(parts, mode="Coherent", depths=1, ranges=1, **extra):
    return {"RunType": mode, "RecvDepth": {"NRz": depths}, "RecvRange": {"NRr": ranges},
            "ResultParts": parts, **extra}


def fixtures():
    point = struct.pack("<ii13d", 1, 2, *range(13))
    arrival = struct.pack("<ii6f2d", 1, 2, 3, float("nan"), 4, float("nan"), 5, 6, 7, -0.0)
    return [
        (request(["tl"], depths=3, ranges=5), struct.pack("<15d", *range(15))),
        (request(["tl"], ranges=6), struct.pack("<6d", -0.0, -42.5, sys.float_info.max,
                                              sys.float_info.min, float.fromhex("0x0.0000000000001p-1022"), 1/3)),
        (request(["tl", "source_fields", "array_field", "array_weights", "collisions"]),
         struct.pack("<dBIIffBffBIIddddddIIidddd", -0.0, 0, 1, 1, float("nan"), 2.5,
                     0, -1.25, 2.5, 0, 1, 1, 50, 1, .5, 1500, 1, -0.0, 1, 1, 2, -0.0,
                     float("nan"), float("inf"), 1.0)),
        (request(["rays"], "Ray"), struct.pack("<IIiidI", 2, 1, 1, 0, 45.0, 1) + point),
        (request(["rays"], "LightRay"), struct.pack("<II", 1, 0)),
        (request(["eigen_rays"], "EigenRay"), struct.pack("<IdI", 1, -45, 1) + point),
        (request(["arrivals", "eigen_rays"], "EigenArrivals"),
         struct.pack("<I", 0) + struct.pack("<III", 2, 0, 1) + arrival),
        (request(["events"], "ReverbRay"), struct.pack("<III", 2, 0, 0)),
        (request(["array_field"]), b"\x01"),
        (request(["source_fields"], freq=[100, 200]), b"\x02"),
        (request(["coordinates"]), struct.pack("<5I7d", 2, 1, 1, 1, 1, 30, 70, 50, 100, 45, 100, 1)),
        (request(["broadband_intensity", "array_weights"], freq=[100, 200]),
         struct.pack("<fBIII6d", 2.5, 0, 2, 0, 1, 50, 1, .5, 1500, 1, -0.0)),
    ]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--decoder", type=Path, required=True)
    args = parser.parse_args()
    good = fixtures()
    for source in sorted((ROOT / "test/FastAcoustic/reference/compact").glob("*.request.json")):
        good.append((json.loads(source.read_text()), source.with_name(source.name.replace(".request.json", ".bin")).read_bytes()))
    with tempfile.TemporaryDirectory(prefix="dcp-raw-consumer-") as directory:
        root = Path(directory)
        source, packet = root / "request.json", root / "result.bin"
        for physical, body in good:
            actual = decode_result(body, physical)
            source.write_text(json.dumps(physical))
            packet.write_bytes(body)
            decoded = subprocess.run([args.decoder, packet, source], capture_output=True, text=True, check=False)
            assert decoded.returncode == 0, (physical, decoded.stderr)
            assert json.loads(decoded.stdout) == summarize(actual), (decoded.stdout, summarize(actual))
            for length in range(len(body)):
                try:
                    decode_result(body[:length], physical)
                    raise AssertionError(("截断未拒绝", physical, length))
                except ValueError:
                    pass
            try:
                decode_result(body + b"x", physical)
                raise AssertionError("尾随字节未拒绝")
            except ValueError:
                pass
        assert len(good[0][1]) == 120
        assert math.copysign(1, decode_result(good[1][1], good[1][0])["parts"][0]["values"][0]) == -1
        special = decode_result(good[2][1], good[2][0])
        assert math.isnan(special["parts"][1]["values"][0])
        assert len(decode_result(good[4][1], good[4][0])["parts"][0]["records"]) == 0
        bad = [(request(["array_field"]), b"\x03"),
               (request(["tl"]), struct.pack("<d", float("nan"))),
               (request(["rays"], "Ray"), struct.pack("<IIiidI", 1, 1, 1, 0, 0, 0)),
               (request(["events"], "ReverbRay"), struct.pack("<III", 2, 1, 0)),
               (request(["arrivals"], "Arrivals"), struct.pack("<I", 0xffffffff)),
               (request(["coordinates"]), struct.pack("<5I", 1, 2, 1, 1, 1))]
        for physical, body in bad:
            try:
                decode_result(body, physical)
                raise AssertionError("非法正文未拒绝")
            except ValueError:
                pass
            source.write_text(json.dumps(physical)); packet.write_bytes(body)
            assert subprocess.run([args.decoder, packet, source], capture_output=True).returncode != 0
        for selected in ([], ["tl", "tl"], ["unknown"], "tl", None):
            try:
                decode_result(b"", request(selected))
                raise AssertionError("非法选择未拒绝")
            except ValueError:
                pass
    print(f"Python/C++紧凑结果消费者：{len(good)}类独立字节、全截断边界、非法状态/索引/形状通过")


if __name__ == "__main__":
    main()
