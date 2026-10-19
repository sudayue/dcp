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
HEADER_BYTES = 32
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
            if response.status == 200 and (len(lengths) != 1 or response.getheader("Transfer-Encoding") is not None):
                raise ValueError("成功响应必须提供唯一 Content-Length 和完整正文")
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
    parse_json(body)
    return body


def decode_field(body, deadline):
    if not HEADER_BYTES <= len(body) <= RESULT_BYTES:
        raise ValueError("BTL1 头不完整或容量无效")
    magic, version, header_bytes, nrz, nrr, threads, scalar_type, flags, payload_bytes = struct.unpack_from(
        "<4sHHIIIHHQ", body
    )
    if (magic, version, header_bytes, scalar_type, flags) != (b"BTL1", 1, HEADER_BYTES, 1, 0):
        raise ValueError("BTL1 头不支持")
    cells = nrz * nrr
    if not nrz or not nrr or not 1 <= threads <= 8 or cells > MAX_CELLS:
        raise ValueError("BTL1 网格、线程数或完整场长度无效")
    expected_payload_bytes = cells * 8
    if payload_bytes != expected_payload_bytes or len(body) != header_bytes + payload_bytes:
        raise ValueError("BTL1 网格、线程数或完整场长度无效")
    for index, (value,) in enumerate(struct.iter_unpack("<d", memoryview(body)[HEADER_BYTES:])):
        if not math.isfinite(value):
            raise ValueError("BTL1 场含非有限数值")
        if index % 4096 == 0:
            remaining_seconds(deadline)
    remaining_seconds(deadline)
    return {"NRz": nrz, "NRr": nrr, "NumThreads": threads}


def save_result(path, body):
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=".dcp-result-", delete=False) as stream:
            temporary = Path(stream.name)
            stream.write(body)
        os.replace(temporary, path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def solve(options):
    started = time.monotonic()
    deadline = started + options.timeout_ms / 1000
    body = read_input(options.input)
    input_ready = time.monotonic()
    client = HttpSession(options.endpoint, deadline)
    code, headers, result = client.call("POST", CALCULATE_PATH, body, RESULT_BYTES)
    if code != 200:
        raise ValueError(f"DCP 求解失败：HTTP {code} {result.decode('utf-8', errors='replace')}")
    received = time.monotonic()
    if headers.get_all("Content-Type", []) != ["application/octet-stream"]:
        raise ValueError("结果媒体类型无效")
    field = decode_field(result, deadline)
    decoded = time.monotonic()
    save_result(options.output, result)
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
