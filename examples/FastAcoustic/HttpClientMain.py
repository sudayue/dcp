#!/usr/bin/env python3
"""仅用 Python 标准库提交原物理 JSON，下载并校验 HTTP v4 的完整 BTL1 结果。"""

import argparse
import http.client
import json
import math
import os
from pathlib import Path
import re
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
OPERATION = "solve_prepared_field"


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
            advertised = response.getheader("Content-Length")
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


def parse_json(body):
    return json.loads(body, parse_constant=reject_constant)


def read_input(path):
    with path.open("rb") as stream:
        body = stream.read(INPUT_BYTES + 1)
    if not body or len(body) > INPUT_BYTES:
        raise ValueError("输入 JSON 文件为空或超过 60 MiB")
    parse_json(body)
    return body


def check_identity(body, accepted):
    for key in ("job_id", "request_id", "plugin_id", "version", "package_digest", "operation"):
        if body[key] != accepted[key]:
            raise ValueError("Job 状态与接纳回执关联不一致")


def decode_field(body, deadline):
    if not HEADER_BYTES <= len(body) <= RESULT_BYTES:
        raise ValueError("BTL1 头不完整或容量无效")
    magic, version, size, nrz, nrr, threads, scalar, flags, payload = struct.unpack_from("<4sHHIIIHHQ", body)
    if (magic, version, size, scalar, flags) != (b"BTL1", 1, HEADER_BYTES, 1, 0):
        raise ValueError("BTL1 头不支持")
    cells = nrz * nrr
    if not nrz or not nrr or not threads or cells > MAX_CELLS or payload != cells * 8 or len(body) != size + payload:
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
    job_path = None
    try:
        code, _, reply = client.call("POST", "/api/dcp/v4/plugins/dcp.acoustic/" + OPERATION, body, METADATA_BYTES)
        if code != 202:
            raise ValueError(f"DCP 未接纳断面：HTTP {code} {reply.decode('utf-8', errors='replace')}")
        submitted = time.monotonic()
        accepted = parse_json(reply)
        job_id = accepted["job_id"]
        if not isinstance(job_id, str) or re.fullmatch(r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}", job_id) is None:
            raise ValueError("接纳回执的 Job ID 无效；不会重复提交")
        # 只由已验证 UUID 派生本 endpoint 的路径；后续身份失败仍能尽力取消这个已知 Job。
        job_path = "/api/dcp/v4/jobs/" + job_id
        if accepted["plugin_id"] != "dcp.acoustic" or accepted["operation"] != OPERATION:
            raise ValueError("接纳回执的执行身份无效；不会重复提交")
        if accepted["status_url"] != job_path or accepted["result_url"] != job_path + "/result":
            raise ValueError("接纳回执的结果地址无效")
        while True:
            code, _, reply = client.call("GET", job_path, None, METADATA_BYTES)
            if code != 200:
                raise ValueError(f"查询 Job 失败：HTTP {code}")
            status = parse_json(reply)
            check_identity(status, accepted)
            if status["state"] == "succeeded":
                break
            if status["state"] not in ("queued", "running"):
                raise ValueError("远端求解未成功：" + json.dumps(status, ensure_ascii=False))
            time.sleep(min(options.poll_ms / 1000, remaining_seconds(deadline)))
        ready = time.monotonic()
        result_size = status["result_size"]
        if (type(result_size) is not int or not HEADER_BYTES <= result_size <= RESULT_BYTES or
                status["result_encoding"] != "binary" or status["result_expired"] is not False):
            raise ValueError("成功结果的编码、容量或有效期无效")
        receipt = status["execution_receipt"]
        for key in ("plugin_id", "version", "package_digest", "operation"):
            if receipt[key] != accepted[key]:
                raise ValueError("成功结果的执行回执与接纳发布不一致")
        code, headers, result = client.call("GET", job_path + "/result", None, result_size)
        expected_headers = {
            "Content-Type": "application/octet-stream", "DCP-Result-Encoding": "binary",
            "DCP-Result-Size": str(result_size), "DCP-Request-Id": accepted["request_id"],
            "DCP-Plugin-Id": accepted["plugin_id"], "DCP-Plugin-Version": accepted["version"],
            "DCP-Package-Digest": accepted["package_digest"], "DCP-Operation": OPERATION,
            "DCP-Plugin-Instance-Id": receipt["plugin_instance_id"],
        }
        if (code != 200 or len(result) != result_size or
                any(headers.get(key) != value for key, value in expected_headers.items())):
            raise ValueError("结果长度或执行回执与成功状态不一致")
        downloaded = time.monotonic()
        field = decode_field(result, deadline)
        decoded = time.monotonic()
        save_result(options.output, result)
        return {"job_id": job_id, "request_id": accepted["request_id"], **field,
                "input_bytes": len(body), "result_bytes": result_size,
                "input_read_ms": (input_ready - started) * 1000, "submit_ms": (submitted - input_ready) * 1000,
                "wait_ms": (ready - submitted) * 1000, "download_ms": (downloaded - ready) * 1000,
                "decode_ms": (decoded - downloaded) * 1000, "total_ms": (decoded - started) * 1000}
    except Exception:
        if job_path is not None:
            # 取消使用独立的一秒期限；返回不代表算法退出，提交丢失回执时绝不盲目重提。
            try:
                cancellation = HttpSession(options.endpoint, time.monotonic() + 1)
                cancellation.call("POST", job_path + "/cancel", b"", METADATA_BYTES)
            except Exception:
                pass
        raise


class ArgumentParser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError("参数无效：" + message)


def parse_options():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--endpoint", required=True)
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--timeout-ms", default=120000, type=int)
    parser.add_argument("--poll-ms", default=100, type=int)
    options = parser.parse_args()
    endpoint = urlsplit(options.endpoint)
    if (endpoint.scheme != "http" or not endpoint.hostname or endpoint.username is not None or
            endpoint.password is not None or endpoint.path not in ("", "/") or endpoint.query or endpoint.fragment or
            options.timeout_ms <= 0 or options.poll_ms <= 0):
        raise ValueError("需要 --endpoint http://HOST:PORT；期限与轮询间隔必须为正")
    endpoint.port  # 提前校验端口，避免在已接纳 Job 后才发现 endpoint 无效。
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
