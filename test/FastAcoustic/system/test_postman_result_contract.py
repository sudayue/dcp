#!/usr/bin/env python3
"""在 Node vm 中执行两个集合的主链路/短连接脚本，校验真实数值展示和坏包拒绝。"""

import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]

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
    {key:'Content-Type', value:'application/cbor'},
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
    require: name => {assert.equal(name, 'npm:cbor-x@1.6.9'); return require('cbor-x');},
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
                    assert headers["Accept"] == "application/cbor", (path, current)
                    found.append((path.name + ":" + "/".join(current), text))
                elif item["name"].endswith("→ 406"):
                    assert headers["Accept"] == "application/json", (path, current)
                    rejected.append((path.name + ":" + "/".join(current), text))
        visit(json.loads(path.read_text())["item"])
    assert len({text for _, text in found}) == 1, "两个集合的主链路和短连接共用相同声学脚本"
    assert all("pm.require(\'npm:cbor-x@1.6.9\')" in text for _, text in found)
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


FIXTURES = r"""
const {Encoder} = require('cbor-x');
const encoder = new Encoder({useRecords:false, mapsAsObjects:true});
const result = (rows=2, columns=3, values=Float64Array.from([10,11,12,13,14,15])) => ({
  format:'acoustic_cbor_v1', runType:'Coherent',
  parts:{tl:{status:'available',shape:[rows,columns],values}}
});
const packet = value => Buffer.from(encoder.encode(value)).toString('hex');
const valid = result(), packets = {valid:packet(valid), sample:packet(result(3,5,Float64Array.from({length:15},(_,i)=>i)))};
const all = result();
Object.assign(all.parts, {
  source_fields:{status:'available',shape:[1,1,2,3,2],values:new Float32Array(12),phaseAvailable:false},
  array_field:{status:'not_computed'},
  broadband_intensity:{status:'available',shape:[2,3],values:new Float32Array(6)},
  rays:{status:'available',sourceCount:1,
    descriptorBlocks:[{sourceIndex:new Int32Array([0,0]),angleIndex:new Int32Array([0,1]),launchAngleDeg:new Float64Array([0,1])}],
    pointBlocks:[{rangeM:new Float64Array(4096)},{rangeM:new Float64Array(1)}],groupEnds:[new Uint32Array([0,4097])]},
  eigen_rays:{status:'available',descriptorBlocks:[],pointBlocks:[],groupEnds:[]},
  arrivals:{status:'available',shape:[1,1,2],blocks:[{travelTimeS:new Float64Array([1])}],groupEnds:[new Uint32Array([0,1])]},
  events:{status:'available',blocks:[{rangeM:new Float64Array(4095),frequencyIndex:new Int32Array(4095)}],groupEnds:[new Uint32Array([4095])]},
  array_weights:{status:'not_retained'},
  collisions:{status:'available',blocks:[],groupEnds:[]},
  coordinates:{status:'available',sourceDepths:new Float64Array([50]),receiverDepths:new Float64Array([10,20]),
    receiverRanges:new Float64Array([100,200,300]),launchAngles:new Float64Array([-1,0,1]),
    frequencies:new Float64Array([1000]),weights:new Float64Array([1])}
});
packets.all = packet(all);
packets.large = packet(result(41,42,Float64Array.from({length:41*42},(_,i)=>i/4)));
const bad = {};
let value = result(); value.format='acoustic_raw_v1'; bad.profile=packet(value);
value = result(); value.parts.tl.values=new Float32Array(6); bad.tag=packet(value);
value = result(); value.parts.tl.shape=[3,3]; bad.shape=packet(value);
value = result(); value.parts.tl.values.fill(NaN); bad.nan=packet(value);
value = result(); value.parts.array_weights={status:'not_retained',blocks:[]}; bad.status=packet(value);
value = result(); value.parts.events={status:'available',blocks:[{rangeM:new Float64Array(2),depthM:new Float64Array(1)}],groupEnds:[new Uint32Array([2])]};
bad.columns=packet(value);
value = result(); value.parts.events={status:'available',blocks:[{rangeM:new Float64Array(4097)}],groupEnds:[new Uint32Array([4097])]};
bad.block=packet(value);
value = result(); value.parts.events={status:'available',blocks:[{rangeM:new Float64Array(2)}],groupEnds:[new Uint32Array([2,1])]};
bad.groups=packet(value);
value = result(); value.parts.rays={status:'available',sourceCount:1,descriptorBlocks:[{launchAngleDeg:new Float64Array(1)}],pointBlocks:[],groupEnds:[]};
bad.rays=packet(value);
process.stdout.write(JSON.stringify({packets,bad}));
"""


def fixtures(node):
    loaded = subprocess.run([node, "-e", "require('node:assert/strict').equal(require('cbor-x/package.json').version, '1.6.9')"], capture_output=True, text=True, check=False)
    if loaded.returncode:
        print("缺少 cbor-x==1.6.9；按 examples/Postman/README.md 安装并设置 NODE_PATH", file=sys.stderr)
        return None
    generated = subprocess.run([node, "-e", FIXTURES], capture_output=True, text=True, timeout=10, check=True)
    return json.loads(generated.stdout)


def main():
    node = shutil.which("node") or shutil.which("node.exe")
    if node is None:
        print("缺少 Node，未执行 Postman 数值脚本合同", file=sys.stderr)
        return 77
    data = fixtures(node)
    if data is None:
        return 77
    request = {"RecvDepth": {"NRz": 2, "Start": 10, "End": 20},
               "RecvRange": {"NRr": 3, "Start": 100, "End": 300}}
    valid = bytes.fromhex(data["packets"]["valid"])
    bad = [valid[:3], valid[:-1], valid + b"x", valid + valid]
    bad += [bytes.fromhex(value) for value in data["bad"].values()]
    references = ROOT / "test/FastAcoustic/reference/cbor"
    manifest = json.loads((references / "Manifest.json").read_text())
    scientific = {}
    for filename, digest in manifest["files"].items():
        body = (references / filename).read_bytes()
        assert hashlib.sha256(body).hexdigest() == digest, filename
        scientific[filename] = body
    count = 0
    success_scripts, rejected_scripts = scripts()
    for name, script in success_scripts:
        for kind, hex_body in data["packets"].items():
            body = bytes.fromhex(hex_body)
            # 故意使用与正文不同的请求网格，数值解释必须只依赖正文shape。
            result = execute(node, script, body, request)
            assert not result["failures"], (name, kind, result)
            shown = result["displayed"]
            expected_shape = {"valid": (2, 3), "sample": (3, 5), "all": (2, 3), "large": (41, 42)}[kind]
            assert (shown["NRz"], shown["NRr"]) == expected_shape, (name, kind, shown)
            assert shown["resultBytes"] == len(body)
            if kind == "valid":
                rows = shown["rows"]
                assert [[float(cell["fullValue"]) for cell in row["cells"]] for row in rows] == [[10, 11, 12], [13, 14, 15]]
            if kind == "large":
                assert shown["rowsShown"] == shown["columnsShown"] == 40 and shown["truncated"]
            count += 1
        for filename, body in scientific.items():
            result = execute(node, script, body, request)
            if filename in ("tl-3x5.cbor", "tl-events.cbor", "fields-special.cbor"):
                assert not result["failures"], (name, filename, result)
                expected = {"tl-3x5.cbor": 10, "tl-events.cbor": 91, "fields-special.cbor": 81}[filename]
                assert float(result["displayed"]["rows"][0]["cells"][0]["fullValue"]) == expected
            else:
                assert len(result["failures"]) == 1 and "所选结果没有可用TL" in result["failures"][0], (name, filename, result)
            count += 1
        json_body = json.dumps({"format": "acoustic_cbor_v1", "parts": {}}).encode()
        json_headers = [{"key": "Content-Type", "value": "application/json"}, {"key": "Content-Length", "value": str(len(json_body))}]
        result = execute(node, script, json_body, request, {"headers": json_headers})
        assert result["failures"] and "NRz" not in result["displayed"], (name, result)
        count += 1
        headers = [{"key": "Content-Type", "value": "application/cbor"},
                   {"key": "Transfer-Encoding", "value": "chunked"}]
        assert not execute(node, script, valid, request, {"headers": headers})["failures"]
        count += 1
        for packet in bad:
            result = execute(node, script, packet, request)
            assert result["failures"] and "NRz" not in result["displayed"], (name, result)
            count += 1
        headers += [{"key": "Content-Length", "value": str(len(valid))}]
        assert execute(node, script, valid, request, {"headers": headers})["failures"]
        count += 1
    for name, script in rejected_scripts:
        error_body = json.dumps({"error_code": 106, "error_message": "此操作不支持请求的输出编码"}).encode()
        headers = [{"key": "Content-Type", "value": "application/json"}]
        assert not execute(node, script, error_body, request, {"headers": headers, "status": 406})["failures"], name
        assert execute(node, script, error_body, request, {"headers": headers})["failures"], name
    print("两个 Postman 集合主链路/短连接共4脚本、" + str(count) + "个 CBOR 数值/结构/分帧场景，及2个 JSON 输出406脚本通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
