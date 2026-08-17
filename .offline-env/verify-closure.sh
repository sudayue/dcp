#!/usr/bin/env bash
# DCP 离线依赖闭包验收。
#
# 静态入口检查（verify.sh）只能证明 conanfile.py 的 direct dependency 有归档，
# 无法覆盖 transitive / build context / 完整 host/test graph。
# 本脚本从受控 bundle 重建 fresh conan-home，禁用全部 remote，
# 由 Conan 自己离线解析完整依赖图，并确认图中每个包都有对应 source 归档。
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ENV_DIR="${ROOT_DIR}/.offline-env"
CONAN_COMMAND="${ENV_DIR}/bin/conan"
SOURCE_CACHE_DIR="${ENV_DIR}/cache/sources"

# 先跑静态校验，bundle 不完整时直接失败
"${ENV_DIR}/verify.sh" >/dev/null

CLOSURE_HOME="$(mktemp -d "${TMPDIR:-/tmp}/dcp-closure-conan-home.XXXXXX")"
trap 'rm -rf "${CLOSURE_HOME}"' EXIT

export CONAN_HOME="${CLOSURE_HOME}"

shopt -s nullglob
SOURCE_ARCHIVES=("${SOURCE_CACHE_DIR}"/*.tgz)
shopt -u nullglob
if [[ ${#SOURCE_ARCHIVES[@]} -eq 0 ]]; then
    echo "错误: 未找到 Conan source cache 归档。" >&2
    exit 1
fi
for sourceArchive in "${SOURCE_ARCHIVES[@]}"; do
    "${CONAN_COMMAND}" cache restore "${sourceArchive}" >/dev/null
done

"${CONAN_COMMAND}" profile detect --force --name=default >/dev/null
# brpc recipe 由项目源码导出（与 bootstrap.sh 一致）
"${CONAN_COMMAND}" export "${ROOT_DIR}/conan/recipes/brpc/all" --version=1.17.0 >/dev/null
# 禁用全部 remote：缺失的 recipe 必须直接失败，不允许静默联网兜底
"${CONAN_COMMAND}" remote disable '*' >/dev/null

GRAPH_JSON="${CLOSURE_HOME}/graph.json"
if ! "${CONAN_COMMAND}" graph info "${ROOT_DIR}" --no-remote -s build_type=Release -f json --out-file "${GRAPH_JSON}" >/dev/null; then
    echo "错误: fresh conan-home 下 Conan 无法离线解析完整依赖图。" >&2
    exit 1
fi

# 图解析只依赖 recipe；再确认图中每个包的 source 归档都在受控 bundle 中
python3 - "${GRAPH_JSON}" "${SOURCE_CACHE_DIR}" <<'PY'
import json
import os
import sys

graph = json.load(open(sys.argv[1], encoding="utf-8"))
source_dir = sys.argv[2]
missing = []
for node in graph.get("graph", {}).get("nodes", {}).values():
    ref = node.get("ref")
    if not ref or node.get("recipe") in ("Consumer", "Virtual"):
        continue
    name, _, version_part = ref.partition("/")
    version = version_part.split("#")[0]
    if not os.path.isfile(os.path.join(source_dir, f"{name}-{version}.tgz")):
        missing.append(ref)
if missing:
    print("错误: 以下依赖缺少 source 归档: " + ", ".join(sorted(set(missing))), file=sys.stderr)
    sys.exit(1)
print(f"依赖图节点 source 归档齐全（共校验 {len(graph.get('graph', {}).get('nodes', {}))} 个节点）。")
PY

echo "离线依赖闭包验收通过（fresh conan-home + --no-remote）。"
