#!/usr/bin/env python3
"""六种真实None单位的独立原值消费者验收；不经完整task的默认Thorp入口。"""
import argparse
import copy
import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import time
import uuid
ROOT=Path(__file__).resolve().parent
SPEC=importlib.util.spec_from_file_location("scenario_verify",ROOT/"VerifyScenarios.py")
VERIFY=importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VERIFY)
def write(path,value):
    path.write_text(json.dumps(value,ensure_ascii=False,indent=2)+chr(10),encoding="utf-8")
def compare(actual,original):
    physical=copy.deepcopy(original["physical"])
    physical.pop("Title")
    physical.pop("Reverb")
    VERIFY.exact(actual["wirePhysical"],physical,original["name"]+".wirePhysical")
    effective=copy.deepcopy(physical)
    effective["Angles"]["Start"]=VERIFY.float32(physical["Angles"]["Start"])
    effective["Angles"]["End"]=VERIFY.float32(physical["Angles"]["End"])
    effective["Box"]["r"]=VERIFY.float32(physical["Box"]["r"])
    effective["Box"]["z"]=VERIFY.float32(physical["Box"]["z"])
    effective["deltas"]=VERIFY.float32(physical["deltas"])
    if abs(effective["deltas"])<1e-6:
        receiver=physical["RecvDepth"]
        last_depth=receiver["Start"] if receiver["NRz"]==1 else receiver["End"]
        effective["deltas"]=last_depth/10.0
    VERIFY.exact(actual["effectivePhysical"],effective,original["name"]+".effectivePhysical")
    VERIFY.exact(actual["ignoredNonTlMetadata"],["Title","Reverb"],"不参与TL的原metadata")
    columns,rows=original["rangeCount"],original["depthCount"]
    VERIFY.exact(actual["rangeCount"],columns,"真实None水平点数")
    VERIFY.exact(actual["depthCount"],rows,"真实None深度点数")
    VERIFY.require(columns*rows==len(original["tl"]),"原真实None矩阵形状无效")
    r,z=physical["RecvRange"],physical["RecvDepth"]
    expected={"range":VERIFY.linspace(r["Start"],r["End"],r["NRr"]),
              "depth":VERIFY.linspace(z["Start"],z["End"],z["NRz"]),
              "tlDbDepthRange":[original["tl"][i*columns:(i+1)*columns] for i in range(rows)],
              "displayThreshold":original["displayThreshold"]}
    error=VERIFY.compare_field(actual,expected,original["name"]+".field")
    VERIFY.require(abs(actual["minimum"]-original["minimum"])<=0.01,"真实None minimum与原统计不符")
    return error

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executable",type=Path,required=True)
    parser.add_argument("--expected",type=Path,default=ROOT/"DirectNoneExpected.json")
    parser.add_argument("--output",type=Path,required=True)
    parser.add_argument("--name",action="append",default=[])
    args=parser.parse_args()
    source=json.loads(args.expected.read_text())
    VERIFY.require(source["schema"]=="original-direct-none/v1","真实None预期schema错误")
    selected=VERIFY.select_cases(source["cases"],args.name)
    executable=args.executable.resolve(strict=True)
    executable_sha=hashlib.sha256(executable.read_bytes()).hexdigest()
    output=args.output.resolve()/("run-"+uuid.uuid4().hex)
    output.mkdir(parents=True,exist_ok=False)
    records=[]
    for original in selected:
        directory=output/original["name"]
        directory.mkdir()
        physical,actual=directory/"Physical.json",directory/"Actual.json"
        write(physical,original["physical"])
        command=[str(executable),str(physical),str(actual)]
        start=time.monotonic()
        record={"name":original["name"],"command":command,"passed":False}
        try:
            run=subprocess.run(command,capture_output=True,text=True,timeout=120)
            (directory/"Execution.log").write_text(run.stdout+run.stderr,encoding="utf-8")
            record["exitCode"]=run.returncode
            if run.returncode==0:
                record["maxTlError"]=compare(json.loads(actual.read_text()),original)
                record["passed"]=True
                record["actualSha256"]=hashlib.sha256(actual.read_bytes()).hexdigest()
        except (ValueError,KeyError,TypeError,IndexError,subprocess.TimeoutExpired) as error:
            record["comparisonError"]=str(error)
            if isinstance(error,subprocess.TimeoutExpired):
                record["exitCode"]=None
                record["runtimeTimeoutSeconds"]=120
        record["elapsedSeconds"]=time.monotonic()-start
        records.append(record)
        write(directory/"Comparison.json",record)
        write(output/"Report.json",{"selectedCount":len(selected),"completedCount":len(records),
              "passedCount":sum(item["passed"] for item in records),"cases":records,
              "expectedSha256":hashlib.sha256(args.expected.read_bytes()).hexdigest(),
              "executableSha256":executable_sha,"executableUnchanged":hashlib.sha256(executable.read_bytes()).hexdigest()==executable_sha,
              "boundary":"真实v1roundtrip/fullTL/axes/minimum/display；不公开或伪造原内部median/std。"})
        print(original["name"],record["passed"],record.get("comparisonError",record.get("maxTlError")),flush=True)
    VERIFY.require(hashlib.sha256(executable.read_bytes()).hexdigest()==executable_sha,"实际消费者执行中变更")
    print("报告",output/"Report.json",flush=True)
    raise SystemExit(0 if all(item["passed"] for item in records) else 1)
if __name__=="__main__":
    main()
