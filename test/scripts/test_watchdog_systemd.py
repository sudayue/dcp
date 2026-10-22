#!/usr/bin/env python3
"""在独占 Ubuntu 26.04 容器内消费完整包，验收真实 systemd 与 cgroup 收尾。"""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
import uuid

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parent.parent.parent
UNIT = "dcp-watchdog.service"


def execute(arguments, timeout=30, check=True, cwd=None):
    result = subprocess.run(list(map(str, arguments)), text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=timeout, cwd=cwd)
    if check and result.returncode:
        raise RuntimeError(f"命令失败：{arguments}\n{result.stdout[-8000:]}")
    return result


def wait_until(predicate, seconds=150):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.1)
    raise RuntimeError("真实 systemd 状态等待超时")


def properties():
    result = execute(["systemctl", "show", UNIT]).stdout
    return dict(line.split("=", 1) for line in result.splitlines() if "=" in line)


def process_identity(pid):
    """PID 和 Linux 启动 tick 共同表示一次进程，避免 PID 复用造成假阳性。"""
    try:
        fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
        return int(fields[19])
    except (FileNotFoundError, ProcessLookupError):
        return None


def cgroup_processes(group):
    folder = Path("/sys/fs/cgroup") / group.lstrip("/")
    values = {}
    if folder.is_dir():
        for path in folder.rglob("cgroup.procs"):
            try:
                for pid in map(int, path.read_text().split()):
                    identity = process_identity(pid)
                    if identity is not None:
                        values[pid] = identity
            except FileNotFoundError:
                pass
    return values


def gone(identities):
    return all(process_identity(pid) != identity for pid, identity in identities.items())


def root_process(pid):
    fields = dict(line.split(":", 1) for line in Path(f"/proc/{pid}/status").read_text().splitlines()
                  if ":" in line)
    return fields["Uid"].split() == ["0"] * 4


def acoustic_calculate(prefix, request):
    """使用随包输入做真实计算，核对标准 HTTP 正文和完整 BTL1 浮点场。"""
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    message = urllib.request.Request("http://127.0.0.1:8710/api/dcp/v4/plugins/dcp.acoustic/calculate",
                                     data=request.read_bytes(), headers={"Content-Type": "application/json"})
    with opener.open(message, timeout=30) as response:
        body = response.read(32 * 1024 * 1024 + 1)
        assert response.status == 200, response.status
        assert response.headers.get_all("Content-Length") == [str(len(body))], response.headers
        assert response.headers["Content-Type"] == "application/octet-stream", response.headers
        assert not any(name.lower().startswith("dcp-") for name in response.headers), response.headers
    assert 12 <= len(body) <= 32 * 1024 * 1024, len(body)
    magic, nrz, nrr = struct.unpack_from("<4sII", body)
    assert magic == b"BTL1", magic
    physical = json.loads(request.read_bytes())
    assert (nrz, nrr) == (physical["RecvDepth"]["NRz"], physical["RecvRange"]["NRr"])
    assert nrz > 0 and nrr > 0 and nrz * nrr <= 4000000
    assert len(body) == 12 + nrz * nrr * 8
    assert all(math.isfinite(value) for (value,) in struct.iter_unpack("<d", memoryview(body)[12:]))
    output = prefix / "systemd-consumer.btl"
    output.write_bytes(body)
    return {"bytes": len(body), "nrz": nrz, "nrr": nrr, "sha256": hashlib.sha256(body).hexdigest()}


def inside(args):
    """本入口只在 fixture 容器中运行；禁止对宿主 systemd 执行安装或信号操作。"""
    assert os.geteuid() == 0, "隔离 fixture 必须以 root 运行"
    assert Path("/run/.dcp-systemd-fixture").is_file(), "缺少隔离容器标识，拒绝操作服务"
    assert Path("/proc/1/comm").read_text().strip() == "systemd", "容器 PID 1 必须是真实 systemd"
    assert Path("/.dockerenv").is_file(), "拒绝在 Docker 以外的服务管理器中执行 fixture"
    virtualization = execute(["systemd-detect-virt", "--container"]).stdout.strip()
    assert 'VERSION_ID="26.04"' in Path("/etc/os-release").read_text()
    assert Path("/sys/fs/cgroup/cgroup.controllers").exists(), "验收要求隔离 cgroup v2"
    prefix = Path("/opt/dcp")
    events = []
    # WSL 内的 Docker 可能把外层内核标识报告为 wsl；Docker 归属由外层 inspect 与 .dockerenv 确认。
    report = {"passed": False, "events": events, "detected_virtualization": virtualization}
    temporary = tempfile.TemporaryDirectory(prefix="dcp-bundle-consumer-")
    manual_root = Path("/sys/fs/cgroup") / ("dcp-manual-test-" + uuid.uuid4().hex)
    try:
        package_root = Path(temporary.name)
        with tarfile.open(args.package) as archive:
            archive.extractall(package_root, filter="data")
        packages = list(package_root.iterdir())
        assert len(packages) == 1 and packages[0].is_dir(), "发布包必须只有一个包根"
        package = packages[0]
        index = json.loads((package / "package.json").read_text())
        assert index["format_version"] == 4 and index["build"]["version"] == "1.6.1", index
        assert {entry["component"] for entry in index["components"]} == {"platform", "acoustic", "model"}
        report["package_build"] = index["build"]
        report["package_index_sha256"] = hashlib.sha256((package / "package.json").read_bytes()).hexdigest()
        installation = execute(["bash", package / "install.sh", "--prefix", prefix.parent], timeout=180)
        Path("/evidence/install.log").write_text(installation.stdout)
        control = prefix / "bin/dcpctl"
        sys.path.insert(0, str(prefix / "tools"))
        from watchdog import request as watchdog_request

        def ready():
            state = properties()
            if state.get("ActiveState") != "active" or state.get("SubState") != "running":
                return None
            try:
                status = watchdog_request(prefix, "status", timeout=2)
                return state if status["phase"] == "running" and all(
                    child["phase"] == "ready" for child in status["children"] if child["desired_running"]) else None
            except (OSError, ValueError):
                return None

        state = wait_until(ready)
        assert execute(["systemctl", "is-enabled", UNIT]).stdout.strip() == "enabled"
        assert state["Type"] == "notify" and state["KillMode"] == "mixed" and state["User"] == "root"
        assert "DCP 看门狗" in (prefix / "log/watchdog.console.log").read_text()
        assert (prefix / "log/platform.console.log").is_file()
        assert (prefix / "log/plugin-acoustic_node01.console.log").is_file()
        assert state["Restart"] == "on-failure" and state["StartLimitBurst"] == "3"
        fragment = Path(state["FragmentPath"]).read_text()
        for setting in ("TimeoutStartSec=150", "TimeoutStopSec=90", "RestartSec=3", "StartLimitIntervalSec=300"):
            assert setting in fragment, setting
        units = execute(["systemctl", "list-unit-files", "dcp*", "--no-legend"]).stdout.splitlines()
        assert [line.split()[0] for line in units] == [UNIT], units
        installation = json.loads((prefix / ".dcp-installation.json").read_text())
        assert installation["service_manager"] == "systemd" and installation["enabled_instances"] == ["acoustic_node01"]
        assert {path.stem for path in (prefix / "manifests").glob("*.json")} == {"platform", "acoustic", "model"}
        initial = cgroup_processes(state["ControlGroup"])
        assert len(initial) >= 3 and all(root_process(pid) for pid in initial), initial
        status = watchdog_request(prefix, "status", timeout=5)
        assert status["role"] == "combined"
        assert {child["instance_name"] for child in status["children"]} == {"platform", "acoustic_node01"}
        for command in (("status", "all", "--format=json"), ("role", "show", "--format=json"),
                        ("plugin", "list", "--format=json")):
            value = execute([control, *command], timeout=10).stdout
            json.loads(value)
            events.append({"cli": list(command), "output": value})
        human = execute([control, "status"]).stdout
        assert "插件 ID" in human and "dcp.acoustic" in human and "监督器：在线" in human, human
        permission = subprocess.run([str(control), "status"], user=65534, group=65534,
                                    cwd="/", capture_output=True, text=True, timeout=10)
        assert permission.returncode == 1 and not permission.stdout, permission
        assert "权限不足" in permission.stderr and "sudo /opt/dcp/bin/dcpctl status" in permission.stderr, permission
        Path("/evidence/permission.txt").write_text(permission.stderr)
        events.append({"human_status": human, "permission_error": permission.stderr})
        events.append({"default_calculation": acoustic_calculate(prefix, args.request)})
        report["unit_properties"] = state
        report["initial_cgroup_processes"] = initial

        # 以真实 SIGKILL 结束主进程，观察 systemd 收敛旧子进程再建立新代。
        for attempt in range(2):
            state = properties()
            main = int(state["MainPID"])
            old = cgroup_processes(state["ControlGroup"])
            assert main in old, (main, old)
            started = time.monotonic()
            execute(["systemctl", "kill", "--kill-whom=main", "--signal=SIGKILL", UNIT])

            def restarted():
                candidate = ready()
                if candidate and (int(candidate["MainPID"]) != main or process_identity(main) != old[main]):
                    return candidate
                return None

            next_state = wait_until(restarted, seconds=150)
            assert time.monotonic() - started >= 2.8, "systemd 重启未保持 3 秒间隔"
            wait_until(lambda: gone(old), seconds=10)
            events.append({"watchdog_crash": attempt + 1, "old_processes": old,
                           "new_main_pid": int(next_state["MainPID"]), "elapsed": time.monotonic() - started})
        state = properties()
        old = cgroup_processes(state["ControlGroup"])
        execute(["systemctl", "kill", "--kill-whom=main", "--signal=SIGKILL", UNIT])

        def budget_exhausted():
            candidate = properties()
            return candidate if (candidate.get("ActiveState") == "failed" and candidate.get("MainPID") == "0"
                                 and int(candidate.get("NRestarts", "0")) == 3) else None

        failed = wait_until(budget_exhausted, seconds=150)
        assert failed["ActiveState"] == "failed" and int(failed["MainPID"]) == 0, failed
        journal = execute(["journalctl", "-u", UNIT, "--no-pager"]).stdout
        assert "Start request repeated too quickly" in journal, "必须有真实 systemd 启动额度拒绝证据"
        wait_until(lambda: gone(old) and not cgroup_processes(state["ControlGroup"]), seconds=10)
        events.append({"bounded_systemd_restarts": failed["Result"], "n_restarts": failed["NRestarts"]})
        # 正常的显式管理命令必须恢复耗尽的服务启动额度。
        execute([control, "watchdog", "restart"], timeout=180)
        recovered = wait_until(ready)
        events.append({"calculation_after_recovery": acoustic_calculate(prefix, args.request)})
        old = cgroup_processes(recovered["ControlGroup"])
        assert len(old) >= 3, old
        execute(["systemctl", "stop", UNIT], timeout=100)
        stopped = properties()
        assert stopped["ActiveState"] == "inactive" and int(stopped["MainPID"]) == 0, stopped
        assert gone(old) and not cgroup_processes(recovered["ControlGroup"]), old
        assert not (prefix / "run/watchdog.sock").exists(), "停止后 socket 必须实际释放"
        events.append({"systemctl_stop": "全部受管进程及 cgroup 实际退出", "processes": old})

        # 同一实际全量包迁移为 manual，随后不带参数升级必须保持管理员已选模式。
        from deployment_state import ProcessRecord

        def manual_generation():
            status = watchdog_request(prefix, "status", timeout=5)
            assert status["phase"] == "running" and status["role"] == "combined", status
            record = ProcessRecord.read(prefix / "run/watchdog.pid")
            assert record is not None and record.is_managed(), record
            identifiers = {record.pid: process_identity(record.pid)}
            for child in status["children"]:
                if child["desired_running"]:
                    assert child["phase"] == "ready" and child["pid"] is not None, child
                    identifiers[child["pid"]] = process_identity(child["pid"])
            assert len(identifiers) == 3 and all(value is not None for value in identifiers.values()), identifiers
            assert all(root_process(pid) for pid in identifiers)
            state = json.loads((prefix / ".dcp-installation.json").read_text())
            assert state["service_manager"] == "manual" and state["enabled_instances"] == ["acoustic_node01"]
            assert execute(["systemctl", "is-enabled", UNIT], check=False).stdout.strip() == "disabled"
            assert properties()["ActiveState"] == "inactive" and properties()["MainPID"] == "0"
            return identifiers

        manual_root.mkdir()
        installed = execute(["bash", package / "install.sh", "--prefix", prefix.parent,
                             "--service-manager", "manual", "--cgroup-root", manual_root], timeout=180)
        Path("/evidence/manual-migration.log").write_text(installed.stdout)
        manual = manual_generation()
        events.append({"systemd_to_manual": "服务已停用，独立看门狗及默认实例已就绪",
                       "processes": manual, "calculation": acoustic_calculate(prefix, args.request)})
        upgraded = execute(["bash", package / "install.sh", "--prefix", prefix.parent], timeout=180)
        Path("/evidence/manual-upgrade.log").write_text(upgraded.stdout)
        retained = manual_generation()
        assert gone(manual), "升级必须先收敛旧 manual 代次"
        events.append({"upgrade_retains_manual": "无 flag 升级保留管理模式和启用意图",
                       "processes": retained, "calculation": acoustic_calculate(prefix, args.request)})
        execute([control, "watchdog", "stop"], timeout=100)
        assert gone(retained) and not (prefix / "run/watchdog.sock").exists(), retained
        events.append({"manual_stop": "manual 看门狗及全部受管子进程实际退出"})
        # 在 fixture 内恢复正式服务，再验证整套卸载收敛 cgroup 并移除系统入口。
        execute(["bash", package / "install.sh", "--prefix", prefix.parent,
                 "--service-manager", "systemd"], timeout=180)
        installed = wait_until(ready)
        old = cgroup_processes(installed["ControlGroup"])
        assert len(old) >= 3, old
        command_link = Path("/usr/local/bin/dcpctl")
        assert command_link.is_symlink() and command_link.resolve() == control
        preserved = {path: path.read_bytes() for path in (prefix / "conf/platform.yaml",
                     prefix / "plugins/acoustic/conf/acoustic_node01.yaml", prefix / "db/plugin.db")}
        uninstalled = execute(["dcpctl", "uninstall"], timeout=180, cwd="/")
        Path("/evidence/uninstall.log").write_text(uninstalled.stdout)
        assert gone(old) and not cgroup_processes(installed["ControlGroup"]), old
        for path in (Path("/etc/systemd/system/dcp-watchdog.service"),
                     Path("/etc/systemd/system/multi-user.target.wants/dcp-watchdog.service"), command_link):
            assert not path.exists() and not path.is_symlink(), path
        assert execute(["systemctl", "show", UNIT, "--property=LoadState", "--value"],
                       check=False).stdout.strip() == "not-found"
        for name in ("bin/dcpctl", "bin/dcp_platform", "lib", "tools", "manifests", ".dcp-installation.json"):
            assert not (prefix / name).exists(), name
        assert not (prefix / "run/watchdog.sock").exists()
        for path, content in preserved.items():
            assert path.read_bytes() == content, path
        events.append({"systemd_uninstall": "全部进程实际退出，服务、开机链接及命令入口移除，配置和数据库保留",
                       "processes": old})
        report["passed"] = True
        print("真实 systemd 验收通过：唯一服务、root、默认声学计算、有限重启、cgroup 收尾、manual 迁移/升级保留及整套卸载")
    except BaseException as error:
        report["error"] = str(error)
        raise
    finally:
        Path("/evidence/journal.log").write_text(execute(
            ["journalctl", "-u", UNIT, "--no-pager", "--output=short-monotonic"], check=False).stdout)
        Path("/evidence/final-unit.txt").write_text(execute(["systemctl", "show", UNIT], check=False).stdout)
        Path("/evidence/report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
        if manual_root.exists():
            (manual_root / "cgroup.kill").write_text("1")
            wait_until(lambda: not cgroup_processes(str(manual_root.relative_to("/sys/fs/cgroup"))), seconds=5)
            for path in sorted(manual_root.rglob("*"), key=lambda path: len(path.parts), reverse=True):
                if path.is_dir():
                    path.rmdir()
            manual_root.rmdir()
        temporary.cleanup()


def outside(args):
    # 容器内只复制本脚本；源码仓库的已有摘要入口仅由宿主准备阶段使用。
    sys.path.insert(0, str(ROOT / "scripts/deploy"))
    from component_manager import hash_file

    archive = args.package.resolve()
    assert archive.is_file() and archive.name.endswith(".tar.gz"), "必须提供实际完整包 .tar.gz"
    checksum = archive.with_name(archive.name + ".sha256")
    expected = checksum.read_text().split()[0]
    actual = hash_file(archive)
    assert expected == actual, "归档 SHA-256 校验失败"
    assert execute(["docker", "info", "--format", "{{.CgroupVersion}}"]).stdout.strip() == "2"
    if args.build_image:
        execute(["docker", "build", "--build-arg", "BASE_IMAGE=" + args.base_image,
                 "--tag", args.image, "--file", ROOT / "test/scripts/systemd/Dockerfile",
                 ROOT / "test/scripts/systemd"], timeout=600)
    image = execute(["docker", "image", "inspect", args.image]).stdout
    evidence = args.evidence_dir.resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    (evidence / "image.json").write_text(image)
    request = ROOT / "examples/FastAcoustic/Request.json"
    name = "dcp-systemd-test-" + uuid.uuid4().hex[:12]
    command = ["docker", "run", "--detach", "--name", name, "--privileged", "--cgroupns=private",
               "--network=none", "--tmpfs", "/run", "--tmpfs", "/run/lock", "--tmpfs", "/tmp",
               "--mount", f"type=bind,src={archive},dst=/fixture/package.tar.gz,readonly",
               "--mount", f"type=bind,src={Path(__file__).resolve()},dst=/fixture/test.py,readonly",
               "--mount", f"type=bind,src={request},dst=/fixture/request.json,readonly",
               "--mount", f"type=bind,src={evidence},dst=/evidence", args.image]
    try:
        execute(command)
        inspection = execute(["docker", "inspect", name]).stdout
        (evidence / "container.json").write_text(inspection)
        host_configuration = json.loads(inspection)[0]["HostConfig"]
        assert host_configuration["CgroupnsMode"] == "private" and host_configuration["NetworkMode"] == "none"
        execute(["docker", "exec", name, "touch", "/run/.dcp-systemd-fixture"])
        execute(["docker", "exec", name, "systemctl", "is-system-running", "--wait"], timeout=60, check=False)
        result = execute(["docker", "exec", name, "python3", "/fixture/test.py", "--inside",
                          "--package", "/fixture/package.tar.gz", "--request", "/fixture/request.json"],
                         timeout=1000, check=False)
        (evidence / "consumer.log").write_text(result.stdout)
        print(result.stdout, end="")
        if result.returncode:
            raise RuntimeError(f"真实 systemd 验收失败，证据：{evidence}")
        assert json.loads((evidence / "report.json").read_text())["passed"]
        print(f"隔离镜像和真实验收证据：{evidence}")
    finally:
        (evidence / "container.log").write_text(execute(["docker", "logs", name], check=False).stdout)
        # 只回收本次随机命名的独占容器；不操作宿主服务或用户安装根。
        execute(["docker", "rm", "--force", name], timeout=30, check=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--image", default="dcp-watchdog-systemd:26.04")
    parser.add_argument("--build-image", action="store_true")
    parser.add_argument("--base-image", default="ubuntu:26.04")
    parser.add_argument("--evidence-dir", type=Path, default=ROOT / "build/verification/watchdog-systemd")
    parser.add_argument("--inside", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--request", type=Path, help=argparse.SUPPRESS)
    args = parser.parse_args()
    inside(args) if args.inside else outside(args)


if __name__ == "__main__":
    main()
