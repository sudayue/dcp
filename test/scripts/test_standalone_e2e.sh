#!/usr/bin/env bash

# 真实 Standalone + Plugin Process 同步和异步链路。

set -euo pipefail

# 测试只访问本机回环端点，不允许继承开发环境的 HTTP 代理。
export NO_PROXY="127.0.0.1,localhost"
export no_proxy="127.0.0.1,localhost"

BUILD_DIR=""
STANDALONE_PORT=18810
PLUGIN_PORT=18821
TIMEOUT=30

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"
RUNTIME_ROOT=""
STANDALONE_PID=""
PLUGIN_PID=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir)
            BUILD_DIR="$2"
            shift 2
            ;;
        --port)
            STANDALONE_PORT="$2"
            shift 2
            ;;
        --timeout)
            TIMEOUT="$2"
            shift 2
            ;;
        *)
            echo "未知参数: $1" >&2
            exit 2
            ;;
    esac
done

BUILD_DIR="${BUILD_DIR:-${ROOT_DIR}/build/debug}"
STANDALONE_BIN="${BUILD_DIR}/src/standalone/dcp_standalone"
PLUGIN_HOST_BIN="${BUILD_DIR}/plugin_host/dcp_plugin_host"
PLUGIN_DIR="${BUILD_DIR}/plugins/demo_model"
PLUGIN_LIBRARY="${PLUGIN_DIR}/lib/libdcp_demo_model_plugin.so"

cleanup() {
    local exit_code=$?
    if [[ -n "${PLUGIN_PID}" ]] && kill -0 "${PLUGIN_PID}" >/dev/null 2>&1; then
        kill "${PLUGIN_PID}" >/dev/null 2>&1 || true
        wait "${PLUGIN_PID}" >/dev/null 2>&1 || true
    fi
    if [[ -n "${STANDALONE_PID}" ]] && kill -0 "${STANDALONE_PID}" >/dev/null 2>&1; then
        kill "${STANDALONE_PID}" >/dev/null 2>&1 || true
        wait "${STANDALONE_PID}" >/dev/null 2>&1 || true
    fi
    if [[ -n "${RUNTIME_ROOT}" && "${RUNTIME_ROOT}" == "${ROOT_DIR}/build/runtime/test-standalone-e2e/"* ]]; then
        rm -rf "${RUNTIME_ROOT}"
    fi
    exit "${exit_code}"
}
trap cleanup EXIT

json_value() {
    python3 -c "import json,sys; value=json.load(sys.stdin); print(value.get('$1', ''))"
}

wait_for_algorithm() {
    local deadline=$((SECONDS + TIMEOUT))
    while ((SECONDS < deadline)); do
        local response
        response="$(curl -fsS "http://127.0.0.1:${STANDALONE_PORT}/api/dcp/v1/algorithms" 2>/dev/null || true)"
        if grep -q 'demo_model-tl' <<<"${response}"; then
            return 0
        fi
        sleep 0.1
    done
    return 1
}

post_json() {
    local path="$1"
    curl -fsS -X POST "http://127.0.0.1:${STANDALONE_PORT}${path}" \
        -H 'Content-Type: application/json' -d '{"value":9}'
}

main() {
    command -v curl >/dev/null
    command -v python3 >/dev/null
    for required_file in "${STANDALONE_BIN}" "${PLUGIN_HOST_BIN}" "${PLUGIN_DIR}/plugin.yaml" "${PLUGIN_LIBRARY}"; do
        if [[ ! -f "${required_file}" ]]; then
            echo "缺少真实进程测试文件: ${required_file}" >&2
            exit 1
        fi
    done

    mkdir -p "${ROOT_DIR}/build/runtime/test-standalone-e2e"
    RUNTIME_ROOT="$(mktemp -d "${ROOT_DIR}/build/runtime/test-standalone-e2e/run-XXXXXX")"
    mkdir -p "${RUNTIME_ROOT}/Config" "${RUNTIME_ROOT}/logs" "${RUNTIME_ROOT}/data"
    cat >"${RUNTIME_ROOT}/Config/dcp.yaml" <<YAML
standalone:
  port: ${STANDALONE_PORT}
  plugin_runtime_database_path: "data/plugin_runtime.db"
  allowed_plugin_endpoint_hosts: []
plugin:
  worker_endpoint: "127.0.0.1:${STANDALONE_PORT}"
logging:
  level: "INFO"
  console: false
YAML

    (cd "${RUNTIME_ROOT}" && "${STANDALONE_BIN}" --config=Config/dcp.yaml) \
        >"${RUNTIME_ROOT}/standalone.log" 2>&1 &
    STANDALONE_PID=$!

    local deadline=$((SECONDS + TIMEOUT))
    while ((SECONDS < deadline)); do
        if curl -fsS -o /dev/null "http://127.0.0.1:${STANDALONE_PORT}/status" 2>/dev/null; then
            break
        fi
        sleep 0.1
    done

    (cd "${RUNTIME_ROOT}" && "${PLUGIN_HOST_BIN}" "127.0.0.1:${PLUGIN_PORT}" -1 "${PLUGIN_DIR}" \
        "${PLUGIN_LIBRARY}" --config=Config/dcp.yaml) >"${RUNTIME_ROOT}/plugin.log" 2>&1 &
    PLUGIN_PID=$!
    wait_for_algorithm

    local response
    response="$(post_json '/api/dcp/v1/plugins/demo_model/calculate')"
    if [[ "$(printf '%s' "${response}" | json_value status)" != "SUCCESS" ]] ||
        ! grep -q 'DemoModel v1.0' <<<"${response}"; then
        echo "Standalone 同步计算失败: ${response}" >&2
        exit 1
    fi

    response="$(post_json '/api/dcp/v1/plugins/demo_model/jobs')"
    local job_id
    job_id="$(printf '%s' "${response}" | json_value job_id)"
    if [[ -z "${job_id}" ]]; then
        echo "Standalone 异步创建失败: ${response}" >&2
        exit 1
    fi

    deadline=$((SECONDS + TIMEOUT))
    while ((SECONDS < deadline)); do
        response="$(curl -fsS "http://127.0.0.1:${STANDALONE_PORT}/api/dcp/v1/jobs/${job_id}")"
        local status
        status="$(printf '%s' "${response}" | json_value status)"
        if [[ "${status}" == "SUCCESS" ]]; then
            grep -q 'DemoModel v1.0' <<<"${response}"
            echo "真实 Standalone 进程链路通过"
            return 0
        fi
        if [[ "${status}" == "FAILED" ]]; then
            echo "Standalone 异步任务失败: ${response}" >&2
            exit 1
        fi
        sleep 0.1
    done

    echo "Standalone 异步任务查询超时: ${job_id}" >&2
    exit 1
}

main "$@"
