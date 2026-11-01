#!/usr/bin/env python3
"""以原普通UID、独立网络空间及受限DAC能力执行正式测试，不支持权限降级。"""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = Path(__file__).resolve()
DAC_CAPABILITIES = (1 << 1) | (1 << 2)


def require_non_root(expected=None):
    uid = os.getuid()
    if uid == 0 or (expected is not None and uid != expected):
        raise ValueError("CI测试必须保留启动者的普通UID，禁止root或root映射")
    return uid


def verify_identity(options):
    require_non_root(options.uid)
    if os.readlink("/proc/self/ns/net") == options.parent_network:
        raise ValueError("CI测试没有进入独立网络命名空间")
    temporary = os.environ.get("TMPDIR", "")
    if not temporary or not Path(temporary).is_dir() or Path(temporary).stat().st_uid != options.uid:
        raise ValueError("CI测试缺少本次普通UID拥有的临时根")


def verify_capabilities(status):
    fields = dict(line.split(":", 1) for line in status.splitlines() if ":" in line)
    for name in ("CapEff", "CapBnd", "CapInh", "CapAmb"):
        if name not in fields:
            raise ValueError("无法确认CI测试能力边界：" + name)
        value = int(fields[name].strip(), 16)
        if (name in ("CapEff", "CapBnd") and value & DAC_CAPABILITIES) or (
                name in ("CapInh", "CapAmb") and value):
            raise ValueError("CI测试仍携带可绕过权限断言的能力：" + name)


def phase_command(options, phase):
    command = [sys.executable, "-B", str(SCRIPT), "--phase", phase, "--uid", str(options.uid),
               "--parent-network", options.parent_network]
    if options.probe:
        command.append("--probe")
    return [*command, options.mode, *options.test_arguments]


def execute(options):
    if options.phase == "launch":
        options.uid = require_non_root()
        for name in ("unshare", "ip", "setpriv"):
            if shutil.which(name) is None:
                raise ValueError("CI隔离缺少系统工具：" + name)
        if not (ROOT / "scripts/run_tests.py").is_file():
            raise ValueError("正式测试入口不存在")
        options.parent_network = os.readlink("/proc/self/ns/net")
        with tempfile.TemporaryDirectory(prefix="dcp-ci-tests-") as temporary:
            environment = dict(os.environ, TMPDIR=temporary)
            subprocess.run(["unshare", "--map-current-user", "--net", "--keep-caps",
                            *phase_command(options, "network")], cwd=ROOT, env=environment, check=True)
        return 0
    verify_identity(options)
    if options.phase == "network":
        subprocess.run(["ip", "link", "set", "lo", "up"], check=True)
        subprocess.run(["setpriv", "--ambient-caps=-all", "--inh-caps=-all",
                        "--bounding-set=-dac_override,-dac_read_search",
                        *phase_command(options, "execute")], cwd=ROOT, check=True)
        return 0
    verify_capabilities(Path("/proc/self/status").read_text())
    print(f"CI隔离已确认：普通UID={options.uid}，独立网络空间，临时根={os.environ['TMPDIR']}，DAC能力已移除。",
          flush=True)
    if options.probe:
        return 0
    return subprocess.call([sys.executable, "-B", str(ROOT / "scripts/run_tests.py"),
                            options.mode, *options.test_arguments], cwd=ROOT)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", action="store_true", help="只验证真实隔离前提，不运行测试")
    parser.add_argument("--phase", choices=("launch", "network", "execute"), default="launch", help=argparse.SUPPRESS)
    parser.add_argument("--uid", type=int, help=argparse.SUPPRESS)
    parser.add_argument("--parent-network", help=argparse.SUPPRESS)
    parser.add_argument("mode", choices=("debug", "release"))
    parser.add_argument("test_arguments", nargs=argparse.REMAINDER)
    try:
        return execute(parser.parse_args())
    except (OSError, ValueError) as error:
        print(f"错误：CI测试隔离前提失败：{error}", file=sys.stderr)
        return 2
    except subprocess.CalledProcessError as error:
        print(f"错误：CI隔离或测试入口失败，退出码 {error.returncode}；不降级root或取消隔离。", file=sys.stderr)
        return error.returncode if error.returncode > 0 else 128 - error.returncode


if __name__ == "__main__":
    sys.exit(main())
