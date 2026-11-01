"""Conan 缓存的使用期读租约；恢复发布者使用同一个外部锁文件。"""
import contextlib
import fcntl
import json
import os
from pathlib import Path
import re


def cache_home(build_dir):
    metadata = Path(build_dir) / "dcp-cache-home.json"
    if metadata.is_file():
        home = json.loads(metadata.read_text(encoding="utf-8")).get("conan_home")
        if not isinstance(home, str) or not home.strip():
            raise ValueError("构建缓存元数据缺少有效的 Conan home")
        return Path(home).resolve()
    # 兼容已经配置的构建：Conan 生成文件中的包路径才是实际使用的缓存。
    toolchain = Path(build_dir) / "conan_toolchain.cmake"
    if toolchain.is_file():
        matches = re.findall(r'[";]([^";\n]+?)/p/(?:b/)?[A-Za-z0-9]+(?:/[^";]*)?', toolchain.read_text())
        # 恢复者可能暂时移走home；不能以此时数据库存在与否决定是否需要租约。
        homes = {Path(value).resolve() for value in matches if Path(value).is_absolute()}
        if len(homes) == 1:
            return homes.pop()
        if len(homes) > 1:
            raise ValueError("构建引用多个 Conan home，不能确定缓存使用租约")
    return None


@contextlib.contextmanager
def conan_cache_lease(home):
    if home is None:
        yield
        return
    home = Path(home).resolve()
    inherited = os.environ.get("DCP_CONAN_LEASE_FD", "")
    inherited_valid = False
    if inherited.isdecimal() and os.environ.get("DCP_CONAN_LEASE_HOME") == str(home):
        try:
            inherited_valid = (
                Path(os.readlink(f"/proc/self/fd/{inherited}")).resolve() == home.with_name(home.name + ".dcp-lease"))
        except OSError:
            pass
    if inherited_valid:
        # 消费者异常必须原样传播；不能被上面的FD探测容错捕获后重新领取租约。
        yield
        return
    lock_path = home.with_name(home.name + ".dcp-lease")
    with lock_path.open("a+b") as lock:
        fcntl.flock(lock, fcntl.LOCK_SH)
        try:
            if not home.is_dir():
                raise ValueError("构建依赖的 Conan home 已不存在：" + str(home))
            yield
        finally:
            fcntl.flock(lock, fcntl.LOCK_UN)


@contextlib.contextmanager
def build_cache_lease(build_dir):
    with conan_cache_lease(cache_home(build_dir)):
        yield


def record(build_dir):
    home = os.environ.get("CONAN_HOME")
    if not home:
        import subprocess
        home = subprocess.check_output(["conan", "config", "home"], text=True).strip()
    if not home.strip():
        raise ValueError("Conan 未报告有效的缓存目录")
    destination = Path(build_dir) / "dcp-cache-home.json"
    destination.write_text(json.dumps({"conan_home": str(Path(home).resolve())}) + "\n", encoding="utf-8")


def main(arguments):
    import subprocess
    if not arguments:
        raise ValueError("需要构建目录；执行命令用 --run <构建目录> -- <命令>")
    if arguments[0] == "--run":
        if len(arguments) < 4 or arguments[2] != "--":
            raise ValueError("--run 需要 <构建目录> -- <命令>")
        with build_cache_lease(arguments[1]):
            return subprocess.call(arguments[3:])
    if len(arguments) != 1 or arguments[0].startswith("-"):
        raise ValueError("记录缓存关联时只接受一个构建目录")
    record(arguments[0])
    return 0


if __name__ == "__main__":
    import sys
    try:
        raise SystemExit(main(sys.argv[1:]))
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f"错误：缓存使用租约失败：{error}", file=sys.stderr)
        raise SystemExit(2)
