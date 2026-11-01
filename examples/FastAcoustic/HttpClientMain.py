#!/usr/bin/env python3
"""仅用 Python 标准库同步提交原物理 JSON，校验 HTTP v4 的完整 BTL1 响应。"""

import argparse
import http.client
import json
import math
import os
from pathlib import Path
import socket
import struct
import sys
import tempfile
import threading
import time
from urllib.parse import urlsplit

METADATA_BYTES = 64 * 1024
INPUT_BYTES = 60 * 1024 * 1024
RESULT_BYTES = 32 * 1024 * 1024
FIELD_HEADER = struct.Struct("<4sII")
MAX_CELLS = 4000000
CALCULATE_PATH = "/api/dcp/v4/plugins/dcp.acoustic/calculate"


def remaining_seconds(deadline):
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError("等待远端求解超时")
    return remaining


class HttpSession:
    """每次请求独占连接；看门狗关闭借用的 socket，限制慢速正文的总接收时间。"""

    def __init__(self, endpoint, deadline):
        self.endpoint = endpoint
        self.deadline = deadline

    def call(self, method, path, body, maximum):
        connection = http.client.HTTPConnection(
            self.endpoint.hostname, self.endpoint.port, timeout=remaining_seconds(self.deadline)
        )
        response = None
        watchdog = None
        expired = threading.Event()
        try:
            connection.connect()
            # HTTP/1.0 响应可把连接上的 socket 移交 response；保留同一 socket 供看门狗中断读取。
            active_socket = connection.sock

            def expire():
                expired.set()
                try:
                    active_socket.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass

            watchdog = threading.Timer(remaining_seconds(self.deadline), expire)
            watchdog.daemon = True
            watchdog.start()
            headers = {"Content-Type": "application/json"} if method == "POST" else {}
            connection.request(method, path, body=body, headers=headers)
            response = connection.getresponse()
            maximum = maximum if response.status == 200 else METADATA_BYTES
            lengths = response.headers.get_all("Content-Length", [])
            transfers = response.headers.get_all("Transfer-Encoding", [])
            if response.status == 200:
                chunked = len(transfers) == 1 and transfers[0].strip().lower() == "chunked"
                if not ((len(lengths) == 1 and not transfers) or (chunked and not lengths)):
                    raise ValueError("成功响应必须使用唯一 Content-Length 或 chunked，不能同时存在")
            if len(lengths) > 1 or (lengths and transfers):
                raise ValueError("HTTP 响应分帧头冲突")
            advertised = lengths[0] if len(lengths) == 1 else None
            if advertised is not None and (not advertised.isdecimal() or int(advertised) > maximum):
                raise ValueError("HTTP 响应超过读取额度或长度无效")
            data = bytearray()
            while True:
                remaining_seconds(self.deadline)
                chunk = response.read(min(64 * 1024, maximum + 1 - len(data)))
                if expired.is_set():
                    raise TimeoutError("等待远端求解超时")
                if not chunk:
                    break
                data.extend(chunk)
                if len(data) > maximum:
                    raise ValueError("HTTP 响应超过读取额度")
            remaining_seconds(self.deadline)
            if advertised is not None and len(data) != int(advertised):
                raise ValueError("HTTP 响应正文不完整")
            return response.status, response.headers, bytes(data)
        except (OSError, http.client.HTTPException) as error:
            if expired.is_set() or time.monotonic() >= self.deadline:
                raise TimeoutError("等待远端求解超时") from error
            raise
        finally:
            if watchdog is not None:
                watchdog.cancel()
                watchdog.join()
            if response is not None:
                response.close()
            connection.close()


def reject_constant(value):
    raise ValueError("JSON 包含非有限数值：" + value)


def finite_float(value):
    parsed = float(value)
    if not math.isfinite(parsed):
        raise ValueError("JSON 包含非有限数值：" + value)
    return parsed


def parse_json(body):
    return json.loads(body, parse_constant=reject_constant, parse_float=finite_float)


def read_input(path):
    with path.open("rb") as stream:
        body = stream.read(INPUT_BYTES + 1)
    if not body or len(body) > INPUT_BYTES:
        raise ValueError("输入 JSON 文件为空或超过 60 MiB")
    physical = parse_json(body)
    if not isinstance(physical, dict):
        raise ValueError("物理 JSON 根节点必须为对象")
    counts = []
    for axis, count_name in (("RecvDepth", "NRz"), ("RecvRange", "NRr")):
        values = physical.get(axis)
        if isinstance(values, list):
            count = len(values)
        elif isinstance(values, dict):
            count = values.get(count_name)
        else:
            raise ValueError(f"{axis} 必须为接收坐标数组或网格对象")
        if type(count) is not int or not 1 <= count <= MAX_CELLS:
            raise ValueError(f"{axis} 网格数量必须在 1 至 {MAX_CELLS} 范围内")
        counts.append(count)
    if counts[0] * counts[1] > MAX_CELLS:
        raise ValueError("请求 TL 网格超过 4000000 个值")
    return body, tuple(counts)


def decode_field(body, deadline, expected_grid):
    if len(body) < FIELD_HEADER.size:
        raise ValueError("BTL1 头不完整")
    if len(body) > RESULT_BYTES:
        raise ValueError("BTL1 正文超过结果额度")
    magic, nrz, nrr = FIELD_HEADER.unpack_from(body)
    if magic != b"BTL1":
        raise ValueError("BTL1 格式标识无效")
    cells = nrz * nrr
    if not nrz or not nrr:
        raise ValueError("BTL1 网格维度必须为正")
    if cells > MAX_CELLS:
        raise ValueError("BTL1 网格超过 4000000 个值")
    if len(body) != FIELD_HEADER.size + cells * 8:
        raise ValueError("BTL1 正文长度与网格不一致")
    if (nrz, nrr) != expected_grid:
        raise ValueError("BTL1 返回网格与请求不一致")
    for index, (value,) in enumerate(struct.iter_unpack("<d", memoryview(body)[FIELD_HEADER.size:])):
        if not math.isfinite(value):
            raise ValueError("BTL1 场含非有限数值")
        if index % 4096 == 0:
            remaining_seconds(deadline)
    remaining_seconds(deadline)
    return {"NRz": nrz, "NRr": nrr}


def save_result(path, body, deadline=None):
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=".dcp-result-", delete=False) as stream:
            temporary = Path(stream.name)
            contents = memoryview(body)
            for offset in range(0, len(contents), 1024 * 1024):
                if deadline is not None:
                    remaining_seconds(deadline)
                stream.write(contents[offset:offset + 1024 * 1024])
        if deadline is not None:
            remaining_seconds(deadline)
        os.replace(temporary, path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def solve(options):
    started = time.monotonic()
    deadline = started + options.timeout_ms / 1000
    body, expected_grid = read_input(options.input)
    input_ready = time.monotonic()
    client = HttpSession(options.endpoint, deadline)
    code, headers, result = client.call("POST", CALCULATE_PATH, body, RESULT_BYTES)
    if code != 200:
        raise ValueError(f"DCP 求解失败：HTTP {code} {result.decode('utf-8', errors='replace')}")
    received = time.monotonic()
    if headers.get_all("Content-Type", []) != ["application/octet-stream"]:
        raise ValueError("结果媒体类型无效")
    field = decode_field(result, deadline, expected_grid)
    decoded = time.monotonic()
    save_result(options.output, result, deadline)
    return {**field,
            "input_bytes": len(body), "result_bytes": len(result),
            "input_read_ms": (input_ready - started) * 1000, "call_ms": (received - input_ready) * 1000,
            "decode_ms": (decoded - received) * 1000, "total_ms": (decoded - started) * 1000}


class ArgumentParser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError("参数无效：" + message)


def parse_options():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--endpoint", required=True)
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--timeout-ms", default=120000, type=int)
    options = parser.parse_args()
    endpoint = urlsplit(options.endpoint)
    if (endpoint.scheme != "http" or not endpoint.hostname or endpoint.username is not None or
            endpoint.password is not None or endpoint.path not in ("", "/") or endpoint.query or endpoint.fragment or
            options.timeout_ms <= 0):
        raise ValueError("需要 --endpoint http://HOST:PORT；总期限必须为正")
    endpoint.port  # 提前校验端口，避免发送请求后才发现 endpoint 无效。
    options.endpoint = endpoint
    return options


def main():
    try:
        print(json.dumps(solve(parse_options()), ensure_ascii=False, allow_nan=False))
        return 0
    except Exception as error:
        print(json.dumps({"error": str(error)}, ensure_ascii=False), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
