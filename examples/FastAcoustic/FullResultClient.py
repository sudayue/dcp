#!/usr/bin/env python3
"""使用共享 HTTP 期限/容量和原子保存，请求显式选择的紧凑二进制或 JSON 结果。"""
import argparse
import json
from pathlib import Path
import sys
import time
from urllib.parse import urlsplit

from AcousticResult import KINDS, decode_result, summarize, supported_parts
from HttpClientMain import CALCULATE_PATH, HttpSession, read_request, remaining_seconds, save_result, save_associated_result, decode_json_result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--endpoint", default="http://127.0.0.1:8710")
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=120)
    parser.add_argument("--format", choices=("binary", "json"), default="binary")
    parser.add_argument("--max-bytes", type=int, default=256 * 1024 * 1024)
    args = parser.parse_args()
    endpoint = urlsplit(args.endpoint)
    if (endpoint.scheme != "http" or not endpoint.hostname or endpoint.username is not None or
            endpoint.password is not None or endpoint.path not in ("", "/") or endpoint.query or endpoint.fragment or
            not 0 < args.timeout < float("inf") or not 1 <= args.max_bytes <= 256 * 1024 * 1024):
        raise ValueError("HTTP 地址、期限或结果上限无效")
    endpoint.port  # 在发送前校验端口。
    deadline = time.monotonic() + args.timeout
    raw, physical = read_request(args.input)
    if "ResultParts" not in physical:
        physical["ResultParts"] = supported_parts(physical)
    request_body = json.dumps(physical, allow_nan=False).encode()
    media = "application/json" if args.format == "json" else "application/octet-stream"
    status, headers, data = HttpSession(endpoint, deadline, media).call(
        "POST", CALCULATE_PATH, request_body, args.max_bytes)
    if status != 200 or headers.get_all("Content-Type", []) != [media]:
        raise ValueError("完整结果 HTTP 状态或媒体类型无效")
    if args.format == "json":
        result = decode_json_result(data, physical)
        remaining_seconds(deadline)
        save_result(args.output, data, deadline)
        print(json.dumps({"format": "json", "RunType": result["RunType"], "parts": [name for name in result if name != "RunType"]}, ensure_ascii=False))
    else:
        result = decode_result(data, physical, deadline)
        remaining_seconds(deadline)
        save_associated_result(args.output, data, request_body, deadline)
        print(json.dumps(summarize(result), ensure_ascii=False))



if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print(str(error), file=sys.stderr)
        sys.exit(1)
