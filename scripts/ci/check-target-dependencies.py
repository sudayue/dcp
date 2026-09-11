#!/usr/bin/env python3
"""从配置后的 CMake 依赖图检查生产目标的直接及传递禁链。"""

import argparse
from collections import deque
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
MASTER = {"dcp_master", "dcp_master_core"}
WORKER = {"dcp_worker", "dcp_worker_core"}
PLUGIN = {"dcp_plugin_runtime", "dcp_model_host", "dcp_plugin_host"}
REQUIRED = MASTER | WORKER | PLUGIN | {"dcp_standalone", "dcp_standalone_core"}
NODE = re.compile(r'"([^"\n]+)"\s*\[\s*label\s*=\s*"((?:\\.|[^"\\])*)"')
EDGE = re.compile(r'"([^"\n]+)"\s*->\s*"([^"\n]+)"')


def parse_graph(content):
    """读取 CMake Graphviz 输出，保留完整依赖边并展开目标别名。"""
    if not content.lstrip().startswith("digraph "):
        raise ValueError("不是有效的 CMake 有向依赖图")
    labels = {}
    for node_id, label in NODE.findall(content):
        name = label.split(r"\n", 1)[0]
        if node_id in labels:
            raise ValueError(f"依赖图重复节点：{node_id}")
        labels[node_id] = name
    if not labels:
        raise ValueError("依赖图未包含目标")
    graph = {name: set() for name in labels.values()}
    for source, target in EDGE.findall(content):
        if source not in labels or target not in labels:
            raise ValueError(f"依赖边引用未知节点：{source} -> {target}")
        graph[labels[source]].add(labels[target])
    return graph


def is_sqlite(target):
    """识别 Conan/CMake SQLite 目标及直接库链接，不把业务目标名称当依赖。"""
    return (
        target in {"SQLite::SQLite3", "sqlite3", "sqlite3::sqlite3"}
        or target.startswith("CONAN_LIB::sqlite3_")
        or re.fullmatch(r"libsqlite3\.(?:a|so(?:\.\d+)*)", Path(target).name) is not None
    )


def forbidden(source, target):
    if source in MASTER:
        return target in WORKER
    if source in WORKER:
        return target in MASTER or is_sqlite(target)
    if source in PLUGIN:
        return target in MASTER | WORKER
    return False


def check_graph(graph):
    """按生产目标身份检查；Standalone 和跨模块测试组合本身不受禁链约束。"""
    errors = [f"缺少必需生产目标：{name}" for name in sorted(REQUIRED - graph.keys())]
    for source in sorted((MASTER | WORKER | PLUGIN) & graph.keys()):
        pending = deque([(source, [source])])
        visited = {source}
        while pending:
            current, path = pending.popleft()
            for target in sorted(graph[current]):
                if target not in graph:
                    errors.append(f"依赖图缺少目标定义：{target}")
                    continue
                if target in visited:
                    continue
                visited.add(target)
                target_path = path + [target]
                if forbidden(source, target):
                    errors.append("禁止的依赖链：" + " -> ".join(target_path))
                pending.append((target, target_path))
    return errors


def load_configured_graph(build_dir):
    """由现有构建配置生成图；生成或读取失败时不回退到源码文本猜测。"""
    build_dir = build_dir.resolve()
    if not (build_dir / "CMakeCache.txt").is_file():
        raise ValueError(f"构建目录尚未配置：{build_dir}")
    with tempfile.TemporaryDirectory(prefix="dcp-dependencies-", dir=build_dir) as temporary:
        graph_path = Path(temporary) / "targets.dot"
        result = subprocess.run(
            ["cmake", f"--graphviz={graph_path}", str(build_dir)],
            cwd=build_dir, capture_output=True, text=True, timeout=120,
        )
        if result.returncode:
            raise ValueError("CMake 依赖图生成失败：\n" + result.stdout + result.stderr)
        return parse_graph(graph_path.read_text(encoding="utf-8"))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build" / "debug", help="已配置的 CMake 构建目录")
    arguments = parser.parse_args(argv)
    try:
        errors = check_graph(load_configured_graph(arguments.build_dir))
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        errors = [str(error)]
    if errors:
        for error in errors:
            print(f"[失败] {error}", file=sys.stderr)
        return 1
    print(f"[通过] 生产目标直接及传递依赖检查：{arguments.build_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
