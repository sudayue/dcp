#!/usr/bin/env bash
# 统一测试入口。
# 默认运行对应构建目录下的全部 CTest。
# 支持按 suite / regex 选择测试，按需导出 gtest XML。
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="debug"
GENERATE_XML=false
LIST_ONLY=false
CUSTOM_REGEX=""
declare -a SUITES=()
declare -a CTEST_ARGS=()

usage() {
    cat <<'EOF'
用法:
  ./scripts/run_tests.sh [debug|release]
  ./scripts/run_tests.sh --mode debug --suite plugin
  ./scripts/run_tests.sh debug --regex '^dcp_bellhop_.*' --xml
  ./scripts/run_tests.sh debug --list --suite unit
  ./scripts/run_tests.sh debug -- --repeat until-fail:3

选项:
  --mode <debug|release>  指定构建模式，默认 debug
  --suite <name>          选择预定义测试集合，可重复
  --regex <pattern>       额外追加 CTest 正则过滤
  --xml                   为选中的 gtest 生成 XML 到 test_reports/<mode>/
  --list                  仅列出命中的测试，不执行
  --help                  显示帮助

内置 suites:
  all
  smoke
  common
  master
  worker
  bellhop
  plugin
  standalone
  scripts
  http-e2e
  unit
  integration
  system

其余参数会原样透传给 ctest; 如需避免歧义, 使用 -- 分隔。
EOF
}

append_regex() {
    local pattern="$1"
    if [[ -z "${pattern}" ]]; then
        return
    fi
    if [[ -z "${CUSTOM_REGEX}" ]]; then
        CUSTOM_REGEX="${pattern}"
    else
        CUSTOM_REGEX="(${CUSTOM_REGEX})|(${pattern})"
    fi
}

suite_regex() {
    case "$1" in
        all) echo "" ;;
        smoke) echo '^dcp_smoke_test$' ;;
        common) echo '^dcp_common_.*' ;;
        master) echo '^dcp_master_.*' ;;
        worker) echo '^dcp_worker_.*' ;;
        bellhop) echo '^dcp_bellhop_.*' ;;
        plugin) echo '^dcp_(model_(loader|registry|registration_helper|host_cli|host_worker_registration)|plugin_registration_session|plugin_host_(service|config)|plugin_execution_store)_test$' ;;
        standalone) echo '^dcp_standalone_.*' ;;
        scripts) echo '^dcp_scripts_.*' ;;
        http-e2e) echo '^dcp_http_e2e_test$' ;;
        unit) echo '^(dcp_smoke_test|dcp_common_(protocol_validation|operation_status|yaml_reader|callback)_test|dcp_master_(config|channel_manager|worker_client|worker_directory|job_registry|worker_router|job_manager|worker_control_gateway|ha_config)_test|dcp_worker_(config|scheduler_client|execution_service|component|plugin_registry|task_coordinator|plugin_metadata_store)_test|dcp_(model_(loader|registry|registration_helper)|plugin_host_(service|config)|plugin_execution_store)_test|dcp_standalone_(config|worker_execution)_test|dcp_bellhop_(interface|params)_test)$' ;;
        integration) echo '^(dcp_master_(http_service|http_payload_migration|worker_instance_routing)_test|dcp_(model_host_(cli|worker_registration)|plugin_registration_session)_test|dcp_bellhop_calculation_test)$' ;;
        system) echo '^(dcp_master_(end_to_end|ha_e2e)_test|dcp_bellhop_e2e_test|dcp_http_e2e_test|dcp_standalone_e2e_test)$' ;;
        *)
            echo "Unknown suite: $1" >&2
            exit 1
            ;;
    esac
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        debug|release)
            MODE="$1"
            shift
            ;;
        --mode)
            MODE="$2"
            shift 2
            ;;
        --suite)
            SUITES+=("$2")
            shift 2
            ;;
        --regex)
            append_regex "$2"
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

MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"
case "${MODE}" in
    debug|release) ;;
    *)
        echo "Invalid mode: ${MODE}" >&2
        exit 1
        ;;
esac

BUILD_DIR="${ROOT_DIR}/build/${MODE}"
REPORT_DIR="${ROOT_DIR}/test_reports/${MODE}"

if [[ ! -d "${BUILD_DIR}" ]]; then
    echo "Build directory not found: ${BUILD_DIR}" >&2
    echo "Run scripts/build.sh ${MODE} first." >&2
    exit 1
fi

# 共享库搜索路径：测试二进制的 RPATH（DcpDependencies.cmake 经 --disable-new-dtags
# 生成 DT_RPATH，可传递给传递依赖）已内嵌全部 Conan cache libdir（含 openssl），
# 无需也不应注入 LD_LIBRARY_PATH——Conan 的 openssl 3.0.14 低于系统 libcurl 所需的
# ≥3.2.0 符号，注入会打坏 ctest 进程自身加载。直接靠 RPATH 运行，无需额外设置。

if [[ ${#SUITES[@]} -gt 0 ]]; then
    for suite in "${SUITES[@]}"; do
        append_regex "$(suite_regex "${suite}")"
    done
fi

declare -a QUERY_ARGS=()
QUERY_ARGS+=("--test-dir" "${BUILD_DIR}" "-N")
if [[ -n "${CUSTOM_REGEX}" ]]; then
    QUERY_ARGS+=("-R" "${CUSTOM_REGEX}")
fi
QUERY_ARGS+=("${CTEST_ARGS[@]}")

mapfile -t SELECTED_TESTS < <(ctest "${QUERY_ARGS[@]}" | sed -n 's/.*Test *#[0-9]\+: //p')

if [[ ${#SELECTED_TESTS[@]} -eq 0 ]]; then
    echo "No tests matched the current selection." >&2
    exit 1
fi

if [[ "${LIST_ONLY}" == "true" ]]; then
    printf '%s\n' "${SELECTED_TESTS[@]}"
    exit 0
fi

declare -a RUN_ARGS=()
RUN_ARGS+=("--test-dir" "${BUILD_DIR}" "--output-on-failure")
if [[ -n "${CUSTOM_REGEX}" ]]; then
    RUN_ARGS+=("-R" "${CUSTOM_REGEX}")
fi
RUN_ARGS+=("${CTEST_ARGS[@]}")

ctest "${RUN_ARGS[@]}"

if [[ "${GENERATE_XML}" != "true" ]]; then
    exit 0
fi

mkdir -p "${REPORT_DIR}"
for test_name in "${SELECTED_TESTS[@]}"; do
    binary_path="$(find "${BUILD_DIR}" -type f -perm -u+x -name "${test_name}" | head -n 1 || true)"
    if [[ -z "${binary_path}" ]]; then
        echo "skip xml: ${test_name} binary not found"
        continue
    fi
    "${binary_path}" --gtest_output="xml:${REPORT_DIR}/${test_name}.xml"
    echo "gtest report: ${REPORT_DIR}/${test_name}.xml"
done
