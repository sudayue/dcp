#!/usr/bin/env python3
'在仓库外安装 SDK、独立构建消费者，并通过正式进程完成实际计算。'
import argparse
from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import tempfile
import time
from test_standalone_e2e import allocate_ports, request, wait_until
ROOT = Path(__file__).resolve().parents[2]


def checked(command, directory, environment):
    return subprocess.run([str(item) for item in command], cwd=directory, env=environment,
                          capture_output=True, text=True, timeout=60, check=True)


def run(build, data, root):
    environment = dict(os.environ, LD_LIBRARY_PATH="")
    prefix = root / "sdk"
    checked(["cmake", "--install", build, "--prefix", prefix, "--component", "acoustic_sdk"], root, environment)
    consumer = root / "consumer"
    checked(["cmake", "-S", prefix / "examples", "-B", consumer, f"-DCMAKE_PREFIX_PATH={prefix}"], root, environment)
    checked(["cmake", "--build", consumer], root, environment)
    linked = checked(["ldd", prefix / "lib/libdcp_acoustic.so"], root, environment)
    assert "not found" not in linked.stdout and ".offline-env" not in linked.stdout, linked.stdout
    for file in (prefix / "lib/cmake/DcpAcoustic").glob("*.cmake"):
        assert str(ROOT) not in file.read_text(), file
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
  job_registry:
    result_retention_ms: 60000
  result_store:
    directory: "{root}/results"
    min_free_bytes: 0
standalone:
  port: {http}
  worker_control_port: {control}
  worker_endpoint: "{endpoint}"
  runtime_db:
    path: "{root}/runtime.db"
logging:
  console: false
''', encoding="utf-8")
    processes = []
    def start(name, command):
        stream = (root / f"{name}.log").open("wb")
        process = subprocess.Popen([str(item) for item in command], cwd=root, env=environment,
                                   stdout=stream, stderr=subprocess.STDOUT)
        processes.append((process, stream))
    try:
        start("standalone", [build / "src/platform/standalone/dcp_standalone", f"--config={config}"])
        deadline = time.monotonic() + 30
        wait_until(lambda: request(base, "/status")[0] == 200, deadline, processes)
        start("acoustic", [acoustic, f"--plugin_db={database}", f"--listen_endpoint=127.0.0.1:{plugin}",
                           f"--advertise_endpoint=127.0.0.1:{plugin}", f"--worker_endpoint={endpoint}",
                           "--instance_name=installed-sdk-test"])
        wait_until(lambda: request(base, "/api/dcp/v2/plugins/dcp.acoustic_tl")[0] == 200, deadline, processes)
        result = checked([consumer / "acoustic_example", base, data / "sp_1.nc", data / "GEBCO_2026.nc"], root,
                         environment)
        assert "完成：" in result.stdout, result.stdout
        print(result.stdout.strip())
        print("安装 SDK 独立消费通过：公开头、CMake 导出、私有依赖、正式 Job 计算")
    except Exception:
        for file in root.glob("*.log"):
            print(file.name, file.read_text(errors="replace")[-2500:])
        raise
    finally:
        for process, stream in reversed(processes):
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
            stream.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--data-dir", type=Path, help="可选真实数据目录；默认使用共享合成夹具")
    args = parser.parse_args()
    try:
        with tempfile.TemporaryDirectory(prefix="dcp-installed-sdk-") as directory:
            root = Path(directory)
            build = args.build_dir.resolve()
            data = args.data_dir.resolve() if args.data_dir else root / "environment"
            if args.data_dir is None:
                generator = build / "test/environment/dcp_environment_fixture_tool"
                # 非法参数必须失败；失败路径也不能依赖数据包是否存在。
                invalid = subprocess.run([str(generator)], capture_output=True)
                assert invalid.returncode != 0, "合成夹具工具不得接受缺失的输出目录"
                checked([generator, data], root, dict(os.environ))
            run(build, data, root)
    except subprocess.CalledProcessError as error:
        print(error.stdout, error.stderr)
        raise
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
