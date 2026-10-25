#!/usr/bin/env python3
"""用原物理 JSON 请求完整 Bellhop 结果，严格解码后保存 BAC1。"""
import argparse
import json
from pathlib import Path
import sys
import urllib.request
from AcousticResult import decode_result, summarize


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--endpoint", default="http://127.0.0.1:8710")
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=120)
    parser.add_argument("--max-bytes", type=int, default=256 * 1024 * 1024)
    args = parser.parse_args()
    physical = json.loads(args.input.read_text(encoding="utf-8"))
    physical["ResultFormat"] = "full"
    request = urllib.request.Request(args.endpoint.rstrip("/") + "/api/dcp/v4/plugins/dcp.acoustic/calculate",
        data=json.dumps(physical).encode("utf-8"), headers={"Content-Type": "application/json"})
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with opener.open(request, timeout=args.timeout) as response:
        length = int(response.headers["Content-Length"])
        if length < 8 or length > args.max_bytes:
            raise ValueError("完整结果长度超过消费额度")
        data = response.read(length + 1)
        if len(data) != length:
            raise ValueError("完整结果长度不一致")
    result = decode_result(data)
    args.output.write_bytes(data)
    print(json.dumps(summarize(result), ensure_ascii=False))


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print(str(error), file=sys.stderr)
        sys.exit(1)
