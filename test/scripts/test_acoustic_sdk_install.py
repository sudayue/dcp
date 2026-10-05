#!/usr/bin/env python3
"""在仓库外安装 SDK、独立构建消费者，通过正式进程计算并检查正常退出。"""

import argparse
from contextlib import closing
import json
import os
from pathlib import Path
import shlex
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
import traceback

from test_standalone_e2e import allocate_ports, request, wait_until

ROOT = Path(__file__).resolve().parents[2]


def checked(command, directory, environment):
    arguments = [str(item) for item in command]
    log = directory / f"command-{len(list(directory.glob('command-*.log'))) + 1:03d}.log"
    with log.open("w", encoding="utf-8") as stream:
        stream.write(shlex.join(arguments) + "\n")
        stream.flush()
        try:
            result = subprocess.run(arguments, cwd=directory, env=environment,
                                    capture_output=True, text=True, timeout=60, check=False)
        except subprocess.TimeoutExpired as error:
            for text in (error.stdout, error.stderr):
                if text:
                    stream.write(text.decode(errors="replace") if isinstance(text, bytes) else text)
            stream.write("\n命令超时\n")
            raise
        stream.write(result.stdout)
        stream.write(result.stderr)
        stream.write(f"\n退出码：{result.returncode}\n")
    result.check_returncode()
    return result


def stop_processes(processes, names):
    records = []
    for process, stream in reversed(processes):
        record = {"name": names[process.pid], "pid": process.pid, "forcedKill": False}
        try:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    record["forcedKill"] = True
                    process.kill()
                    process.wait(timeout=5)
            record["exitCode"] = process.returncode
        except (OSError, subprocess.SubprocessError) as error:
            record["error"] = str(error)
            record["exitCode"] = process.poll()
        finally:
            stream.close()
        records.append(record)
        print("进程退出：" + json.dumps(record, ensure_ascii=False), flush=True)
    return records


def run(build, data, root, mode):
    environment = dict(os.environ, LD_LIBRARY_PATH="", PYTHONDONTWRITEBYTECODE="1")
    required = [build / "bin/dcp_acoustic_tl"]
    if mode == "standalone":
        required.append(build / "src/platform/standalone/dcp_standalone")
    else:
        required.extend([build / "src/platform/master/dcp_master", build / "src/platform/worker/dcp_worker"])
    for path in required:
        if not path.is_file():
            raise RuntimeError(f"缺少正式进程文件：{path}")
    prefix = root / "sdk"
    checked(["cmake", "--install", build, "--prefix", prefix, "--component", "acoustic_sdk"], root, environment)
    consumer = root / "consumer"
    checked(["cmake", "-S", prefix / "examples", "-B", consumer, f"-DCMAKE_PREFIX_PATH={prefix}"], root, environment)
    checked(["cmake", "--build", consumer], root, environment)
    if not (prefix / "lib/libdcp_acoustic.so.3").is_file():
        raise RuntimeError("SDK 3 的共享库主版本缺失")
    symbols = checked(["nm", "-D", "--defined-only", prefix / "lib/libdcp_acoustic.so.3"], root, environment).stdout
    if "DCP_ACOUSTIC_3" not in symbols or "DCP_ACOUSTIC_2" in symbols:
        raise RuntimeError("SDK 符号版本不是 DCP_ACOUSTIC_3")
    legacy = root / "legacy-consumer"
    legacy.mkdir()
    (legacy / "CMakeLists.txt").write_text(
        "cmake_minimum_required(VERSION 3.16)\nproject(legacy LANGUAGES CXX)\n"
        "find_package(DcpAcoustic 2 REQUIRED)\n")
    try:
        checked(["cmake", "-S", legacy, "-B", legacy / "build", f"-DCMAKE_PREFIX_PATH={prefix}"], root, environment)
    except subprocess.CalledProcessError as error:
        if "not compatible" not in error.stderr:
            raise RuntimeError("SDK 2 查找失败的原因不是版本不兼容") from error
    else:
        raise RuntimeError("SDK 3 错误兼容了版本 2 消费者")
    headers = sorted((prefix / "include").rglob("*.h"))
    allowed = {prefix / "include/dcp/environment/DatasetSelection.h"}
    if any("environment" in header.parts and header not in allowed for header in headers):
        raise RuntimeError("SDK 安装泄露了环境读取内部接口")
    for header in headers:
        standalone_header = root / "public-header.cpp"
        standalone_header.write_text(f'#include <{header.relative_to(prefix / "include")}>\n')
        checked(["c++", "-std=c++17", "-fsyntax-only", f"-I{prefix / 'include'}", standalone_header], root, environment)
    linked = checked(["ldd", prefix / "lib/libdcp_acoustic.so"], root, environment)
    if "not found" in linked.stdout or ".offline-env" in linked.stdout:
        raise RuntimeError("安装 SDK 仍依赖未安装或仓库内的运行库：" + linked.stdout)
    for file in (prefix / "lib/cmake/DcpAcoustic").glob("*.cmake"):
        if str(ROOT) in file.read_text():
            raise RuntimeError(f"安装 CMake 导出泄露源码路径：{file}")
    http, control, worker, plugin = allocate_ports(4)
    endpoint = f"127.0.0.1:{worker}"
    base = f"http://127.0.0.1:{http}"
    acoustic = build / "bin/dcp_acoustic_tl"
    descriptor = json.loads(checked([acoustic, "--inspect"], root, environment).stdout)
    database = root / "plugin.db"
    with closing(sqlite3.connect(database)) as connection, connection:
        connection.executescript((ROOT / "resources/db/plugin_schema.sql").read_text())
    path = root / "descriptor.json"
    path.write_text(json.dumps(descriptor), encoding="utf-8")
    checked(["python3", ROOT / "scripts/deploy/register-plugin.py", "--database", database,
             "--descriptor", path], root, environment)
    config = root / "dcp.yaml"
    config.write_text(f'''master:
  port: {http}
  worker_control_port: {control}
  runtime_db:
    path: "{root}/runtime.db"
  job_registry:
    result_retention_ms: 60000
  result_store:
    directory: "{root}/results"
    min_free_bytes: 0
standalone:
  port: {http}
  worker_control_port: {control}
  worker_endpoint: "{endpoint}"
  worker_max_concurrency: 4
  runtime_db:
    path: "{root}/runtime.db"
logging:
  console: false
''', encoding="utf-8")
    processes = []
    names = {}

    def start(name, command):
        stream = (root / f"{name}.log").open("wb")
        try:
            process = subprocess.Popen([str(item) for item in command], cwd=root, env=environment,
                                       stdout=stream, stderr=subprocess.STDOUT)
        except BaseException:
            stream.close()
            raise
        processes.append((process, stream))
        names[process.pid] = name
        print(f"启动 {name}：pid={process.pid}", flush=True)

    def worker_ready():
        if request(base, "/status")[0] != 200:
            return False
        # 这里只观察运维投影证明测试进程已就绪，生产选择仍由正式 HTTP/RPC 链路完成。
        with closing(sqlite3.connect((root / "runtime.db").as_uri() + "?mode=ro", uri=True)) as connection:
            worker_row = connection.execute("SELECT worker_endpoint FROM worker_runtime WHERE worker_endpoint=?",
                                            (endpoint,)).fetchone()
            ready_row = connection.execute("SELECT ready FROM runtime_meta WHERE singleton=1").fetchone()
            return bool(worker_row and ready_row and ready_row[0] == 1)

    failure = None
    result = None
    try:
        if mode == "standalone":
            start("standalone", [build / "src/platform/standalone/dcp_standalone", f"--config={config}"])
        else:
            start("master", [build / "src/platform/master/dcp_master", f"--config={config}"])
            wait_until(lambda: request(base, "/status")[0] == 200, time.monotonic() + 30, processes)
            worker_config = root / "worker.yaml"
            worker_config.write_text(f'worker:\n  endpoint: "{endpoint}"\n'
                                     f'  master_control_address: "127.0.0.1:{control}"\n'
                                     '  max_concurrency: 4\n', encoding="utf-8")
            start("worker", [build / "src/platform/worker/dcp_worker", f"--config={worker_config}"])
        wait_until(worker_ready, time.monotonic() + 30, processes)
        start("acoustic", [acoustic, f"--plugin_db={database}", f"--listen_endpoint=127.0.0.1:{plugin}",
                           f"--advertise_endpoint=127.0.0.1:{plugin}", f"--worker_endpoint={endpoint}",
                           "--instance_name=installed-sdk-test"])
        wait_until(lambda: request(base, "/api/dcp/v2/plugins/dcp.acoustic_tl")[0] == 200,
                   time.monotonic() + 30, processes)
        result = checked([consumer / "acoustic_example", base, data / "sp_1.nc", data / "GEBCO_2026.nc"], root,
                         environment)
        if "完成：" not in result.stdout:
            raise RuntimeError("消费者没有返回完成结果：" + result.stdout)
        for process, _ in processes:
            if process.poll() is not None:
                raise RuntimeError(f"正式进程在计算完成前退出：{names[process.pid]}，退出码 {process.returncode}")
    except BaseException as error:
        failure = error
    finally:
        # 启动顺序的逆序即 acoustic -> worker -> master，Standalone 模式为 acoustic -> standalone。
        records = stop_processes(processes, names)
        (root / "process-exits.json").write_text(json.dumps(records, ensure_ascii=False, indent=2) + "\n",
                                                 encoding="utf-8")
    bad_exits = [record for record in records
                 if record.get("forcedKill") or record.get("exitCode") != 0 or "error" in record]
    if failure is not None:
        if bad_exits:
            print("失败后的退出异常：" + json.dumps(bad_exits, ensure_ascii=False), file=sys.stderr)
        raise failure
    if bad_exits:
        raise RuntimeError("正式进程没有全部正常退出：" + json.dumps(bad_exits, ensure_ascii=False))
    print(result.stdout.strip())
    print(f"安装 SDK {mode} 消费通过：公开头、CMake 导出、私有依赖、正式 Job 计算及正常退出")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--mode", choices=("standalone", "distributed"), default="standalone")
    parser.add_argument("--data-dir", type=Path, help="可选真实数据目录；显式指定后文件缺失即失败，默认合成夹具")
    args = parser.parse_args()
    root = Path(tempfile.mkdtemp(prefix="dcp-installed-sdk-"))
    success = False
    try:
        build = args.build_dir.resolve()
        data = args.data_dir.resolve() if args.data_dir else root / "environment"
        if args.data_dir is None:
            generator = build / "test/environment/dcp_environment_fixture_tool"
            invalid = subprocess.run([str(generator)], capture_output=True, text=True, check=False, timeout=10)
            (root / "fixture-invalid.log").write_text(invalid.stdout + invalid.stderr, encoding="utf-8")
            if invalid.returncode == 0:
                raise RuntimeError("合成夹具工具不得接受缺失的输出目录")
            checked([generator, data], root, dict(os.environ, PYTHONDONTWRITEBYTECODE="1"))
        for filename in ("sp_1.nc", "GEBCO_2026.nc"):
            if not (data / filename).is_file():
                raise RuntimeError(f"声场环境数据缺失：{data / filename}")
        print(f"验收模式：{args.mode}；数据：{'真实指定' if args.data_dir else '合成夹具'}", flush=True)
        run(build, data, root, args.mode)
        success = True
    except BaseException:
        (root / "failure.txt").write_text(traceback.format_exc(), encoding="utf-8")
        for file in sorted(root.glob("*.log")):
            print(file.name + ":\n" + file.read_text(errors="replace")[-2500:], file=sys.stderr)
        print(f"失败证据已保留：{root}", file=sys.stderr, flush=True)
        raise
    finally:
        if success:
            temporary = Path(tempfile.gettempdir()).resolve()
            resolved = root.resolve()
            if resolved.parent != temporary or not resolved.name.startswith("dcp-installed-sdk-"):
                raise RuntimeError("拒绝清理意外的安装消费者临时目录")
            shutil.rmtree(resolved)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
