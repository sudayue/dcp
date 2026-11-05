#!/usr/bin/env python3
"""在 Node vm 中执行两个集合的主链路/短连接脚本，校验真实数值展示和坏包拒绝。"""

import json
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "test/support"))
from acoustic_field import make_field

RUNNER = r"""
const assert = require('node:assert/strict');
const vm = require('node:vm');
let input = '';
process.stdin.setEncoding('utf8');
process.stdin.on('data', chunk => input += chunk);
process.stdin.on('end', () => {
  const fixture = JSON.parse(input);
  const bytes = Uint8Array.from(Buffer.from(fixture.body, 'hex'));
  const failures = [];
  let displayed = null;
  const headers = fixture.headers || [
    {key:'Content-Type', value:'application/octet-stream'},
    {key:'Content-Length', value:String(bytes.byteLength)}
  ];
  function expect(actual) {
    let proxy;
    const checks = {
      equal: expected => assert.deepEqual(actual, expected),
      include: expected => assert.ok(actual.includes(expected)),
      above: expected => assert.ok(actual > expected),
      least: expected => assert.ok(actual >= expected),
      most: expected => assert.ok(actual <= expected)
    };
    proxy = new Proxy(checks, {get: (target, key) => key in target ? target[key] : proxy});
    return proxy;
  }
  const pm = {
    test: (name, callback) => {try {callback();} catch (error) {failures.push(name+': '+error.message);}},
    expect,
    response: {code:fixture.status, stream:bytes, json:()=>JSON.parse(Buffer.from(bytes).toString("utf8")),
      headers:{all:()=>headers, get:key=>headers.find(h=>h.key.toLowerCase()===key.toLowerCase())?.value}},
    request:{body:{raw:JSON.stringify(fixture.request)}},
    variables:{replaceIn:value=>value},
    visualizer:{set:(_template, data)=>{displayed=data;}}
  };
  vm.runInNewContext(fixture.script, {pm, console:{log:()=>{}}, ArrayBuffer, Uint8Array, DataView,
                                    TextDecoder, BigInt, Number, Math, JSON, Error});
  process.stdout.write(JSON.stringify({failures, displayed}));
});
"""


def scripts():
    found = []
    rejected = []
    for path in sorted((ROOT / "examples/Postman").glob("*.postman_collection.json")):
        def visit(items, names=()):
            for item in items:
                current = names + (item["name"],)
                if "item" in item:
                    visit(item["item"], current)
                    continue
                text = "\n".join("\n".join(event.get("script", {}).get("exec", []))
                                 for event in item.get("event", []))
                headers = {header["key"]: header["value"] for header in item.get("request", {}).get("header", [])}
                if "acousticResultForDisplay" in text:
                    assert headers["Accept"] == "application/octet-stream", (path, current)
                    found.append((path.name + ":" + "/".join(current), text))
                elif item["name"].endswith("→ 406"):
                    assert headers["Accept"] == "application/json", (path, current)
                    rejected.append((path.name + ":" + "/".join(current), text))
        visit(json.loads(path.read_text())["item"])
    assert len(found) == 4, "两个集合的主链路及显式短连接均须覆盖"
    assert len(rejected) == 2, "两个集合均须明确验证 JSON 声学结果不受支持"
    return found, rejected


def execute(node, script, body, request, response=None):
    fixture = {"script": script, "body": body.hex(), "request": request, "status": 200}
    if response is not None:
        fixture.update(response)
    result = subprocess.run([node, "-e", RUNNER], input=json.dumps(fixture),
                            capture_output=True, text=True, timeout=10, check=False)
    assert result.returncode == 0, result.stderr
    return json.loads(result.stdout)


def main():
    node = shutil.which("node") or shutil.which("node.exe")
    if node is None:
        print("缺少 Node，未执行 Postman 数值脚本合同", file=sys.stderr)
        return 77
    request = {"RecvDepth": {"NRz": 2, "Start": 10, "End": 20},
               "RecvRange": {"NRr": 3, "Start": 100, "End": 300}}
    valid = make_field(2, 3, list(range(10, 16)))
    bad = [valid[:3], valid[:-1], valid + b"x", b"BTL1" + valid, b"BAC1" + valid,
           make_field(2, 3, [float("nan")] * 6), make_field(1, 1)]
    count = 0
    success_scripts, rejected_scripts = scripts()
    for name, script in success_scripts:
        for packet in [valid]:
            result = execute(node, script, packet, request)
            assert not result["failures"], (name, result)
            assert result["displayed"]["NRz"] == 2 and result["displayed"]["NRr"] == 3, (name, result)
            if packet is valid:
                rows = result["displayed"]["rows"]
                assert [[float(cell["fullValue"]) for cell in row["cells"]] for row in rows] == [[10, 11, 12], [13, 14, 15]]
            count += 1
        json_body = json.dumps({"RunType": "Coherent", "tl": {"NRz": 2, "NRr": 3, "selection": "first_source", "TLout": list(range(10, 16))}}).encode()
        json_headers = [{"key": "Content-Type", "value": "application/json"}, {"key": "Content-Length", "value": str(len(json_body))}]
        result = execute(node, script, json_body, request, {"headers": json_headers})
        assert result["failures"] and "NRz" not in result["displayed"], (name, result)
        count += 1
        sample = make_field(3, 5)
        assert len(sample) == 120
        sample_request = {"RecvDepth": {"NRz": 3, "Start": 20, "End": 80},
                          "RecvRange": {"NRr": 5, "Start": 100, "End": 900}}
        assert not execute(node, script, sample, sample_request)["failures"]
        count += 1
        headers = [{"key": "Content-Type", "value": "application/octet-stream"},
                   {"key": "Transfer-Encoding", "value": "chunked"}]
        assert not execute(node, script, valid, request, {"headers": headers})["failures"]
        for packet in bad:
            result = execute(node, script, packet, request)
            assert result["failures"] and "NRz" not in result["displayed"], (name, result)
            count += 1
        headers += [{"key": "Content-Length", "value": str(len(valid))}]
        assert execute(node, script, valid, request, {"headers": headers})["failures"]
    for name, script in rejected_scripts:
        error_body = json.dumps({"error_code": 106, "error_message": "此操作不支持请求的输出编码"}).encode()
        headers = [{"key": "Content-Type", "value": "application/json"}]
        assert not execute(node, script, error_body, request, {"headers": headers, "status": 406})["failures"], name
        assert execute(node, script, error_body, request, {"headers": headers})["failures"], name
    print("两个 Postman 集合主链路/短连接共4脚本、" + str(count) + "个紧凑二进制数值与拒绝场景，及2个 JSON 输出406脚本通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
