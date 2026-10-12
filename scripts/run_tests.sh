#!/usr/bin/env bash
# 统一测试入口：从当前 CTest 目录动态读取测试与标签，不维护测试名清单。
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="debug"
GENERATE_XML=false
LIST_ONLY=false
CUSTOM_REGEX=""
declare -a SUITES=()
declare -a CTEST_ARGS=()

usage() {
    cat <<'USAGE'
用法:
  ./scripts/run_tests.sh [debug|release]
  ./scripts/run_tests.sh --mode debug --suite plugin_framework
  ./scripts/run_tests.sh debug --suite platform --regex 'task' --xml
  ./scripts/run_tests.sh debug --list --suite unit
  ./scripts/run_tests.sh debug -- --repeat until-fail:3

选项:
  --mode <debug|release>  指定构建模式，默认 debug
  --suite <name>          选择测试集合，可重复；多个 suite 取并集
  --regex <pattern>       用测试名正则进一步缩小 suite 结果
  --xml                   为选中的 gtest 生成 XML 到 test_reports/<mode>/
  --list                  仅列出命中的测试，不执行
  --help                  显示帮助

内置 suites:
  all contracts infra data payload transport platform plugin_framework model acoustic environment tools scripts http-e2e
  unit integration system

suite 完全基于 CTest 的 module:/layer: 标签。
执行测试前仅增量构建命中的测试及其依赖；--list 不构建。
其余参数原样透传给 ctest；如需避免歧义，使用 -- 分隔。
USAGE
}

require_value() {
    local option="$1" value="${2:-}"
    [[ -n "${value}" ]] || {
        echo "Missing value for ${option}" >&2
        exit 2
    }
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        debug|release)
            MODE="$1"
            shift
            ;;
        --mode)
            require_value "$1" "${2:-}"
            MODE="$2"
            shift 2
            ;;
        --suite)
            require_value "$1" "${2:-}"
            SUITES+=("$2")
            shift 2
            ;;
        --regex)
            require_value "$1" "${2:-}"
            CUSTOM_REGEX="$2"
            shift 2
            ;;
        --xml)
            GENERATE_XML=true
            shift
            ;;
        --list)
            LIST_ONLY=true
            shift
            ;;
        --help|-h)
            usage
            exit 0
            ;;
        --)
            shift
            CTEST_ARGS+=("$@")
            break
            ;;
        *)
            CTEST_ARGS+=("$1")
            shift
            ;;
    esac
done

MODE="$(printf '%s' "${MODE}" | tr '[:upper:]' '[:lower:]')"
case "${MODE}" in
    debug|release) ;;
    *)
        echo "Invalid mode: ${MODE}" >&2
        exit 2
        ;;
esac

BUILD_DIR="${ROOT_DIR}/build/${MODE}"
REPORT_DIR="${ROOT_DIR}/test_reports/${MODE}"

if [[ ! -d "${BUILD_DIR}" ]]; then
    echo "Build directory not found: ${BUILD_DIR}" >&2
    echo "Run scripts/build.sh ${MODE} first." >&2
    exit 1
fi

# 不注入 LD_LIBRARY_PATH。测试目标的 DT_RPATH 已包含 Conan 依赖；注入旧版
# OpenSSL 可能反而破坏 ctest 进程及系统 libcurl 的动态加载。

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "${TMP_DIR}"' EXIT
CATALOG_JSON="${TMP_DIR}/ctest.json"
SELECTED_FILE="${TMP_DIR}/selected.txt"
BUILD_TARGETS_FILE="${TMP_DIR}/build-targets.txt"

ctest "${CTEST_ARGS[@]}" --test-dir "${BUILD_DIR}" --show-only=json-v1 >"${CATALOG_JSON}"

if ! python3 - "${CATALOG_JSON}" "${SELECTED_FILE}" "${BUILD_TARGETS_FILE}" "${CUSTOM_REGEX}" "${SUITES[@]}" <<'PY'
import json
import re
import sys
from pathlib import Path

catalog_path = Path(sys.argv[1])
selected_path = Path(sys.argv[2])
build_targets_path = Path(sys.argv[3])
name_pattern = sys.argv[4]
suites = sys.argv[5:]

modules = {"contracts", "infra", "data", "payload", "transport", "platform", "plugin_framework", "model", "scripts", "acoustic", "environment", "tools"}
layers = {"unit", "integration", "system"}
known_suites = {"all", "http-e2e", *modules, *layers}
unknown = sorted(set(suites) - known_suites)
if unknown:
    replacements = {"common": "infra", "master": "platform", "worker": "platform", "standalone": "platform", "plugin": "plugin_framework 或 model"}
    suggestions = [f"{name} 请改用 {replacements[name]}" for name in unknown if name in replacements]
    raise SystemExit(f"Unknown suite: {', '.join(unknown)}" + ("；" + "；".join(suggestions) if suggestions else ""))

try:
    compiled_name = re.compile(name_pattern) if name_pattern else None
except re.error as error:
    raise SystemExit(f"Invalid test regex: {error}") from error

def labels(test):
    result = []
    for prop in test.get("properties", []):
        if prop.get("name") == "LABELS":
            value = prop.get("value", [])
            result.extend(value if isinstance(value, list) else [value])
    return result


def classify(test):
    name = test["name"]
    current = labels(test)
    module_values = [item[len("module:"):] for item in current if item.startswith("module:")]
    layer_values = [item[len("layer:"):] for item in current if item.startswith("layer:")]
    if len(module_values) != 1 or len(layer_values) != 1:
        raise SystemExit(f"CTest test must have exactly one module and layer label: {name}")
    module = module_values[0]
    layer = layer_values[0]
    if module not in modules or layer not in layers:
        raise SystemExit(f"Invalid CTest classification: {name} (module={module}, layer={layer})")
    return module, layer, current


def suite_matches(module, layer, current):
    if not suites or "all" in suites:
        return True
    for suite in suites:
        if suite == module or suite == layer or f"suite:{suite}" in current:
            return True
    return False

catalog = json.loads(catalog_path.read_text(encoding="utf-8"))
selected_tests = []
build_targets = set()
for test in catalog.get("tests", []):
    name = test["name"]
    if re.fullmatch(r"[A-Za-z0-9_]+", name) is None:
        raise SystemExit(f"Unsupported CTest test name: {name}")
    module, layer, current = classify(test)
    if suite_matches(module, layer, current) and (compiled_name is None or compiled_name.search(name)):
        selected_tests.append(name)
        for prop in test.get("properties", []):
            if prop.get("name") == "DCP_BUILD_TARGETS":
                build_targets.update(prop["value"].split(";"))

selected_path.write_text("".join(f"{name}\n" for name in selected_tests), encoding="utf-8")
build_targets_path.write_text("".join(f"{target}\n" for target in sorted(build_targets)), encoding="utf-8")
PY
then
    exit 2
fi

mapfile -t SELECTED_TESTS <"${SELECTED_FILE}"
if [[ ${#SELECTED_TESTS[@]} -eq 0 ]]; then
    echo "No tests matched the current selection." >&2
    exit 1
fi

if [[ "${LIST_ONLY}" == "true" ]]; then
    printf '%s\n' "${SELECTED_TESTS[@]}"
    exit 0
fi

mapfile -t BUILD_TARGETS <"${BUILD_TARGETS_FILE}"
if [[ ${#BUILD_TARGETS[@]} -gt 0 ]]; then
    cmake --build "${BUILD_DIR}" --parallel "$(nproc)" --target "${BUILD_TARGETS[@]}"
fi

# CTest 测试名由项目统一限制为字母、数字和下划线，可安全构造成精确正则。
TEST_REGEX="^($(IFS='|'; printf '%s' "${SELECTED_TESTS[*]}"))$"

if [[ "${GENERATE_XML}" == "true" ]]; then
    mkdir -p "${REPORT_DIR}"
    for test_name in "${SELECTED_TESTS[@]}"; do
        rm -f "${REPORT_DIR}/${test_name}.xml"
    done
    GTEST_OUTPUT="xml:${REPORT_DIR}/" \
        ctest "${CTEST_ARGS[@]}" --test-dir "${BUILD_DIR}" --output-on-failure -R "${TEST_REGEX}"
    for test_name in "${SELECTED_TESTS[@]}"; do
        if [[ -f "${REPORT_DIR}/${test_name}.xml" ]]; then
            echo "gtest report: ${REPORT_DIR}/${test_name}.xml"
        else
            echo "skip xml: ${test_name} is not a gtest binary"
        fi
    done
else
    ctest "${CTEST_ARGS[@]}" --test-dir "${BUILD_DIR}" --output-on-failure -R "${TEST_REGEX}"
fi
