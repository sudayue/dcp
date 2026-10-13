#!/usr/bin/env python3
"""用实际安装依赖和真实消费者运行新场景；不依赖Global/旧build/data。"""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import time
import uuid

ROOT = Path(__file__).resolve().parent


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


PREPARE = load("scenario_data", ROOT / "PrepareScenarios.py")
VERIFY = load("scenario_verify", ROOT / "VerifyScenarios.py")


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + chr(10))


def library(executable):
    text = subprocess.check_output(["ldd", str(executable)], text=True)
    paths = [Path(line.split("=>", 1)[1].split()[0]).resolve(strict=True)
             for line in text.splitlines() if "libnetcdf.so" in line and "=>" in line]
    if len(paths) != 1:
        raise ValueError("实际消费者未链接唯一NetCDF库")
    return paths[0]


def prepare_data(output, executable, kinds):
    base = output / "base"
    base.mkdir()
    nc = PREPARE.DATA.Netcdf(library(executable))
    generated = PREPARE.DATA.generate(nc, base)
    manifest = {"generatedFiles": generated, "netcdfLibrary": nc.library_path}
    write(base / "Manifest.json", manifest)
    data = output / "data"
    data.mkdir()
    for kind in sorted(kinds):
        if kind == "original":
            (data / kind).symlink_to(base, target_is_directory=True)
        else:
            PREPARE.prepare_data(base, data / kind, kind, nc, manifest)
    return data


def plan_and_config(case, data):
    values = case["argv"]
    sound_name = Path(values[1]).name
    sound_layout = "GlobalSoundSpeed"
    sound = data / "sp_1.nc"
    if "SVEL" in sound_name:
        sound_layout = "RegionalSoundSpeed"
        sound = data / "regional" / sound_name
    plan = {"sourceFiles": {"bathymetryFilePath": values[0], "soundSpeedFilePath": values[1],
                            "sedimentFilePath": values[2]},
        "propagation": {"acType": int(values[7]), "calMonth": int(values[9]),
            "directions": [float(value) for value in values[4].split(",")], "calRange": float(values[10]),
            "rangeResolution": float(values[5]), "depthResolution": float(values[18])},
        "cases": [{"longitude": float(values[13]), "latitude": float(values[14]), "frequency": float(values[6]),
            "sonarDepth": float(values[11]), "targetDepth": float(values[12]), "calType": int(values[8])}]}
    # JSON是YAML合法子集；参数单位保持原入口，不从timeIndex冒充月份。
    config = {"datasets": [
        {"dataset_id": "sound", "path": str(sound), "layout": sound_layout, "source_path": values[1],
         "resource_root": str(data), "calendar_month": int(sound_name[4:6]) if "SVEL" in sound_name else int(sound_name.split("_")[1].split(".")[0])},
        {"dataset_id": "bathymetry", "path": str(data / "GEBCO_2022.nc"), "layout": "GebcoElevation", "source_path": values[0]}]}
    return plan, config


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument("--expected", type=Path, default=ROOT / "Expected.json")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--name", action="append", default=[])
    parser.add_argument("--solve", action="store_true")
    parser.add_argument("--threads", type=int, choices=(1,2,4,8), default=1)
    args = parser.parse_args()
    choices = json.loads(args.expected.read_text())["cases"]
    selected = VERIFY.select_cases(choices, args.name)
    output = args.output.resolve() / ("run-" + uuid.uuid4().hex)
    output.mkdir(parents=True, exist_ok=False)
    executable = args.executable.resolve(strict=True)
    data = prepare_data(output, executable, {value["case"]["dataKind"] for value in selected})
    evidence=[]
    try:
        for value in selected:
            name=value["name"]
            directory=output/name
            directory.mkdir()
            case=value["case"]
            plan,config=plan_and_config(case,data/case["dataKind"])
            write(directory/"Plan.json",plan)
            write(directory/"Task.json",case["parameters"])
            write(directory/"Config.yaml",config)
            actual=directory/"Actual.json"
            cmd=[str(executable),"--plan",str(directory/"Plan.json"),"--task",str(directory/"Task.json"),
                 "--config",str(directory/"Config.yaml"),"--output",str(actual),"--threads",str(args.threads)]
            if args.solve:cmd.append("--solve")
            start=time.monotonic()
            run=subprocess.run(cmd,capture_output=True,text=True,timeout=120)
            (directory/"Execution.log").write_text(run.stdout+run.stderr)
            record={"name":name,"command":cmd,"exitCode":run.returncode,"elapsedSeconds":time.monotonic()-start,
                    "passed":False,"comparisonError":None}
            if run.returncode == 0:
                try:
                    payload=json.loads(actual.read_text())
                    record["maxTlError"]=VERIFY.compare_case(VERIFY.actual_case(payload),value,args.solve)
                    record["passed"]=True
                except (ValueError,KeyError,TypeError,IndexError) as error:
                    record["comparisonError"]=str(error)
            evidence.append(record)
            write(directory/"Comparison.json",record)
            print(name,record["passed"],record["comparisonError"] or run.stderr.strip(),flush=True)
    finally:
        summary={"selectedCount":len(selected),"completedCount":len(evidence),"passedCount":sum(v["passed"] for v in evidence),
            "cases":evidence,"expectedSha256":hashlib.sha256(args.expected.read_bytes()).hexdigest(),
            "executableSha256":hashlib.sha256(executable.read_bytes()).hexdigest(),"solve":args.solve,"threads":args.threads,
            "sourceBoundary":"实际DTO/编码解码/effective输入逐字段；计算矩阵仅--solve进入，不重录原值"}
        write(output/"Report.json",summary)
        print("报告",output/"Report.json",flush=True)
    if len(evidence)!=len(selected) or not all(v["passed"] for v in evidence):raise SystemExit(1)


if __name__ == "__main__":
    main()
