#!/usr/bin/env python3
"""独立标准CBOR夹具验证科学值、结构坏包，并交叉C++消费者。"""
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
import cbor2


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--decoder", type=Path, required=True)
    args = parser.parse_args()
    directory = ROOT / "test/FastAcoustic/reference/cbor"
    good = [source.read_bytes() for source in sorted(directory.glob("*.cbor"))]
    assert len(good) == 7
    with tempfile.TemporaryDirectory(prefix="dcp-cbor-consumer-") as temp:
        packet = Path(temp) / "result.cbor"
        for body in good:
            actual = decode_result(body)
            packet.write_bytes(body)
            decoded = subprocess.run([args.decoder, packet], capture_output=True, text=True, check=False)
            assert decoded.returncode == 0, decoded.stderr
            assert json.loads(decoded.stdout) == summarize(actual), (decoded.stdout, summarize(actual))
            for length in range(len(body)):
                try:
                    decode_result(body[:length])
                    raise AssertionError(("截断未拒绝", length))
                except ValueError:
                    pass
            try:
                decode_result(body + b"x")
                raise AssertionError("尾随字节未拒绝")
            except ValueError:
                pass

        baseline = cbor2.loads((directory / "tl-3x5.cbor").read_bytes())
        def tl_packet(**changes):
            value = {**baseline, "parts": {"tl": {**baseline["parts"]["tl"], **changes}}}
            return cbor2.dumps(value)
        bad = [cbor2.dumps({**baseline, "format": "acoustic_raw_v1"}),
               tl_packet(shape=[3, 6]), tl_packet(values=cbor2.CBORTag(85, bytes(120))),
               tl_packet(status="unknown"),
               tl_packet(values=cbor2.CBORTag(86, struct.pack("<d", math.nan) * 15))]
        events = cbor2.loads((directory / "tl-events.cbor").read_bytes())
        events["parts"]["events"]["blocks"][0]["frequencyIndex"] = cbor2.CBORTag(78, b"")
        bad.append(cbor2.dumps(events))
        collisions = cbor2.loads((directory / "collisions.cbor").read_bytes())
        collisions["parts"]["collisions"]["groupEnds"] = [cbor2.CBORTag(70, struct.pack("<2I", 2, 1))]
        bad.append(cbor2.dumps(collisions))
        for body in bad:
            try:
                decode_result(body)
                raise AssertionError("非法CBOR正文未拒绝")
            except ValueError:
                pass
            packet.write_bytes(body)
            assert subprocess.run([args.decoder, packet], capture_output=True).returncode != 0
        special = decode_result((directory / "fields-special.cbor").read_bytes())
        assert math.isnan(special["parts"]["source_fields"]["values"][2])
    print(f"Python/C++ CBOR消费者：{len(good)}组独立夹具、全截断边界、非法profile/标签/状态/形状/列长/分组通过")


if __name__ == "__main__":
    main()
