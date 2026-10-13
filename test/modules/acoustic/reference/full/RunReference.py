#!/usr/bin/env python3
"""构建/运行独立完整原声学链路，保留实际命令、退出码、输入身份和原输出。"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time

ROOT = Path(__file__).resolve().parent


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify_sources(output):
    manifest = json.loads((output / "SourceManifest.json").read_text())
    global_dir = Path(manifest["globalDirectory"])
    for item in manifest["sources"]:
        original = global_dir / item["path"]
        staged = output / "source" / item["path"]
        if digest(original) != item["sha256"] or digest(staged) != item["adaptedSha256"]:
            raise ValueError(f"原参考源码或隔离适配摘要变化：{item['path']}")
    return manifest


def verify_driver(output):
    driver = json.loads((output / "DriverManifest.json").read_text())
    if digest(output / "SourceManifest.json") != driver["sourceManifestSha256"]:
        raise ValueError("编译后的原参考源码清单已变化，须重新构建")
    for item in driver["adapters"] + driver["executables"] + driver["privateIncludes"]:
        if digest(Path(item["path"])) != item["sha256"]:
            raise ValueError(f"编译输入或参考程序已变化：{item['path']}")


def data_identity(data):
    manifest = json.loads((data / "Manifest.json").read_text())
    files = manifest["generatedFiles"]
    if not files:
        raise ValueError("原参考数据清单为空")
    identity = []
    for item in files:
        path = data / item["relativePath"]
        status = path.stat()
        actual = {"path": str(path), "device": status.st_dev, "inode": status.st_ino,
                  "size": status.st_size, "mtimeNs": status.st_mtime_ns, "ctimeNs": status.st_ctime_ns,
                  "sha256": digest(path)}
        if actual != item["identity"]:
            raise ValueError(f"原参考数据与冻结文件身份不同：{path}")
        identity.append(actual)
    return identity


def execute(command, log, cwd=None, environment=None):
    original_log = log
    index = 1
    while log.exists():
        log = original_log.with_name(f"{original_log.stem}-attempt-{index}{original_log.suffix}")
        index += 1
    start = time.monotonic()
    with log.open("w") as output:
        result = subprocess.run(list(map(str, command)), cwd=cwd, env=environment,
                                stdout=output, stderr=subprocess.STDOUT, check=False)
    record = {"command": list(map(str, command)), "cwd": str(cwd) if cwd else None,
              "exitCode": result.returncode, "elapsedSeconds": round(time.monotonic() - start, 3)}
    log.with_suffix(".json").write_text(json.dumps(record, ensure_ascii=False, indent=2) + "\n")
    print(f"原参考 {log.stem}：退出 {result.returncode}，{record['elapsedSeconds']} 秒", flush=True)
    if result.returncode:
        raise RuntimeError(f"原参考执行失败，证据 {log}")
    return record


def build(args):
    output = args.output.resolve()
    source = output / "source"
    if not source.exists() or args.refresh:
        output.parent.mkdir(parents=True, exist_ok=True)
        command = ["python3", ROOT / "PrepareReference.py", "--global-dir", args.global_dir,
                   "--output", output, "--baseline", "legacy"]
        if args.refresh:
            command.append("--resume")
        execute(command, output.parent / "s4-original-prepare.log")
    command = ["cmake", "-S", ROOT, "-B", output / "build", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
               "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG", f"-DDCP_ORIGINAL_SOURCE={source}",
               f"-DDCP_GLOBAL_DIR={args.global_dir.resolve()}", f"-DDCP_NETCDF_ROOT={args.netcdf_root.resolve()}"]
    execute(command, output / "s4-original-configure.log")
    execute(["cmake", "--build", output / "build", "--parallel", "2", "--target",
             "original_acoustic_full", "original_reader_probe"], output / "s4-original-build.log")
    verify_sources(output)
    dependencies = subprocess.check_output(["ninja", "-C", str(output / "build"), "-t", "deps"], text=True)
    includes = sorted({line.strip() for line in dependencies.splitlines()
                       if line.strip().startswith(str(args.global_dir.resolve()) + "/")})
    driver = {"sourceManifestSha256": digest(output / "SourceManifest.json"),
              "compiler": subprocess.check_output(["c++", "--version"], text=True).splitlines()[0],
              "cmake": subprocess.check_output(["cmake", "--version"], text=True).splitlines()[0],
              "privateIncludes": [{"path": path, "sha256": digest(Path(path))} for path in includes],
              "executables": [{"path": str(output / "build" / name), "sha256": digest(output / "build" / name)}
                              for name in ("original_acoustic_full", "original_reader_probe")],
              "adapters": [{"path": str(path), "sha256": digest(path)} for path in sorted(ROOT.iterdir())
                           if path.suffix in (".cpp", ".h", ".py") or path.name == "CMakeLists.txt"]}
    (output / "DriverManifest.json").write_text(json.dumps(driver, ensure_ascii=False, indent=2) + "\n")


def run(args):
    output = args.output.resolve()
    data = args.data_root.resolve()
    verify_sources(output)
    verify_driver(output)
    frozen_data = data_identity(data)
    case = json.loads(args.case.read_text())
    task = args.task_id or case["taskId"]
    if not task or Path(task).name != task or task in (".", ".."):
        raise ValueError("任务标识必须是单个正常路径分量")
    run_root = args.run_root.resolve()
    directory = run_root / task
    directory.mkdir(parents=True, exist_ok=False)
    task_json = directory / "parameters.json"
    task_json.write_text(json.dumps(case["parameters"], ensure_ascii=False, indent=2) + "\n")
    trace = directory / "trace.jsonl"
    environment = os.environ.copy()
    environment.update({"DCP_ORIGINAL_TASK_JSON": str(task_json), "DCP_ORIGINAL_DATA_ROOT": str(data),
                        "DCP_ORIGINAL_OUTPUT_ROOT": str(run_root), "DCP_ORIGINAL_CONFIG_ROOT": str(directory / "config"),
                        "DCP_ORIGINAL_TRACE": str(trace), "OMP_NUM_THREADS": str(args.threads)})
    # 旧入口通过 hardware_concurrency 再分配内外线程；执行适配只覆盖线程预算，保留数值表达式。
    environment["DCP_ORIGINAL_THREADS"] = str(args.threads)
    values = list(case["argv"])
    if len(values) != 21:
        raise ValueError("原 ScjsExeNew 必须接收完整 21 个位置参数")
    values[15] = task
    if args.format:
        values[19] = "1" if args.format == "bin" else "0"
    record = execute([output / "build/original_acoustic_full", *values], directory / "s4-original-run.log",
                     cwd=data, environment=environment)
    events = [json.loads(line) for line in trace.read_text().splitlines()]
    if data_identity(data) != frozen_data:
        raise ValueError("原参考运行中数据文件身份变化")
    verify_sources(output)
    configs = [{"path": str(path), "sha256": digest(path), "physicalInput": json.loads(path.read_text())}
               for path in sorted((directory / "config").glob("*.json"))]
    results = [event for event in events if event["kind"] == "roleResult"]
    if not results or any(not event["directions"] or any(row["depthCount"] <= 0 for row in event["directions"])
                          for event in results):
        raise ValueError("参考未形成实际非空角色场，不能写作成功")
    files = [{"path": str(path), "bytes": path.stat().st_size, "sha256": digest(path)}
             for path in sorted(directory.glob(f"{task}_Res*"))]
    physical_inputs = [event for event in events if event["kind"] == "physicalInput"]
    if not files or not configs or len(physical_inputs) != len(results) * len(results[0]["directions"]):
        raise ValueError("原参考配置或文件输出为空")
    report = {"taskId": task, "caseSource": str(args.case.resolve()), "caseSha256": digest(args.case),
              "sourceManifestSha256": digest(output / "SourceManifest.json"), "execution": record,
              "driverManifestSha256": digest(output / "DriverManifest.json"),
              "threads": args.threads, "argv": values, "parameters": case["parameters"],
              "trace": str(trace), "traceSha256": digest(trace), "roles": [event["role"] for event in results],
              "physicalConfigurations": configs, "physicalInputs": physical_inputs, "files": files,
              "dataManifest": str(data / "Manifest.json"), "dataManifestSha256": digest(data / "Manifest.json"),
              "dataIdentity": frozen_data}
    (directory / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print(f"完整原参考成功：{task}，{len(results)} 个角色、{len(physical_inputs)} 次物理输入、{len(files)} 个原文件", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("step", choices=("build", "run"))
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--global-dir", type=Path, default=Path("/home/ss/workspace/Global"))
    parser.add_argument("--netcdf-root", type=Path)
    parser.add_argument("--data-root", type=Path)
    parser.add_argument("--run-root", type=Path)
    parser.add_argument("--case", type=Path)
    parser.add_argument("--threads", type=int, choices=(1, 2, 4, 8), default=1)
    parser.add_argument("--task-id", help="执行适配使用的独立结果任务标识")
    parser.add_argument("--format", choices=("bin", "txt"), help="原第20位置参数选择的文件格式")
    parser.add_argument("--refresh", action="store_true", help="重生成本工具的原源隔离副本，旧摘要/日志保留")
    args = parser.parse_args()
    if args.step == "build":
        if not args.netcdf_root:
            parser.error("build 需要 --netcdf-root")
        build(args)
    else:
        if not args.data_root or not args.run_root or not args.case:
            parser.error("run 需要 --data-root、--run-root 和 --case")
        run(args)
