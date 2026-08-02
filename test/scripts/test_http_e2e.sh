#!/usr/bin/env bash

# 真实分布式进程链路：Master + Worker + 两个同 route Plugin 实例。
# F12 验收确认：本测试在最终验收中通过。

set -euo pipefail

# 测试只访问本机回环端点，不允许继承开发环境的 HTTP 代理。
export NO_PROXY="127.0.0.1,localhost"
export no_proxy="127.0.0.1,localhost"

BUILD_DIR=""
MASTER_PORT=18710
WORKER_CONTROL_PORT=18711
WORKER_PORT=18720
PLUGIN_PORT_A=18721
PLUGIN_PORT_B=18722
MODEL_PORT=18723
TIMEOUT=60

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"
RUNTIME_ROOT=""
MASTER_PID=""
WORKER_PID=""
PLUGIN_PIDS=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir)
            BUILD_DIR="$2"
            shift 2
            ;;
        --master-port)
            MASTER_PORT="$2"
            shift 2
            ;;
        --worker-control-port)
            WORKER_CONTROL_PORT="$2"
            shift 2
            ;;
        --worker-port)
            WORKER_PORT="$2"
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
MASTER_BIN="${BUILD_DIR}/src/master/dcp_master"
WORKER_BIN="${BUILD_DIR}/src/worker/dcp_worker"
PLUGIN_HOST_BIN="${BUILD_DIR}/plugin_host/dcp_plugin_host"
PLUGIN_DIR="${BUILD_DIR}/plugins/demo_model"
PLUGIN_LIBRARY="${PLUGIN_DIR}/lib/libdcp_demo_model_plugin.so"
MODEL_HOST_BIN="${BUILD_DIR}/bin/dcp_model_host"
TEST_ALGO_LIBRARY="${BUILD_DIR}/test/plugins/libtest_algo.so"

cleanup() {
    local exit_code=$?
    for plugin_pid in "${PLUGIN_PIDS[@]}"; do
        if kill -0 "${plugin_pid}" >/dev/null 2>&1; then
            kill "${plugin_pid}" >/dev/null 2>&1 || true
            wait "${plugin_pid}" >/dev/null 2>&1 || true
        fi
    done
    if [[ -n "${WORKER_PID}" ]] && kill -0 "${WORKER_PID}" >/dev/null 2>&1; then
        kill "${WORKER_PID}" >/dev/null 2>&1 || true
        wait "${WORKER_PID}" >/dev/null 2>&1 || true
    fi
    if [[ -n "${MASTER_PID}" ]] && kill -0 "${MASTER_PID}" >/dev/null 2>&1; then
        kill "${MASTER_PID}" >/dev/null 2>&1 || true
        wait "${MASTER_PID}" >/dev/null 2>&1 || true
    fi
    if [[ -n "${RUNTIME_ROOT}" && "${RUNTIME_ROOT}" == "${ROOT_DIR}/build/runtime/test-http-e2e/"* ]]; then
        if [[ "${exit_code}" -eq 0 ]]; then
            rm -rf "${RUNTIME_ROOT}"
        else
            echo "真实进程测试失败，运行日志保留在 ${RUNTIME_ROOT}" >&2
            for log_file in "${RUNTIME_ROOT}"/*.log; do
                [[ -f "${log_file}" ]] || continue
                echo "===== ${log_file} =====" >&2
                tail -n 120 "${log_file}" >&2 || true
            done
        fi
    fi
    exit "${exit_code}"
}
trap cleanup EXIT

require_file() {
    if [[ ! -f "$1" ]]; then
        echo "缺少真实进程测试文件: $1" >&2
        exit 1
    fi
}

json_value() {
    python3 -c "import json,sys; value=json.load(sys.stdin); print(value.get('$1', ''))"
}

wait_http() {
    local url="$1"
    local deadline=$((SECONDS + TIMEOUT))
    while ((SECONDS < deadline)); do
        if curl -fsS -o /dev/null "${url}" 2>/dev/null; then
            return 0
        fi
        sleep 0.1
    done
    return 1
}

wait_algorithm_state() {
    local expected="$1"
    local deadline=$((SECONDS + TIMEOUT))
    local response=""
    while ((SECONDS < deadline)); do
        if ! response="$(curl -fsS "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/algorithms" 2>/dev/null)"; then
            sleep 0.2
            continue
        fi
        if [[ "${expected}" == "present" ]] && grep -q 'demo_model-tl' <<<"${response}"; then
            return 0
        fi
        if [[ "${expected}" == "absent" ]] && ! grep -q 'demo_model-tl' <<<"${response}"; then
            return 0
        fi
        sleep 0.2
    done
    echo "等待算法状态 ${expected} 超时，最后响应: ${response}" >&2
    return 1
}

wait_model_state() {
    local expected="$1"
    local deadline=$((SECONDS + TIMEOUT))
    local response=""
    while ((SECONDS < deadline)); do
        response="$(curl -fsS "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/models" 2>/dev/null || true)"
        if [[ "${expected}" == "present" ]] && grep -q 'model/7' <<<"${response}" &&
            grep -q 'plugin_id' <<<"${response}"; then
            return 0
        fi
        if [[ "${expected}" == "absent" ]] && ! grep -q 'model/7' <<<"${response}"; then
            return 0
        fi
        sleep 0.2
    done
    echo "等待模型状态 ${expected} 超时，最后响应: ${response}" >&2
    return 1
}

prepare_model_fixture() {
    local model_dir="${RUNTIME_ROOT}/models/known_model"
    mkdir -p "${model_dir}/lib"
    cp "${TEST_ALGO_LIBRARY}" "${model_dir}/lib/libtest_algo.so"
    cat >"${model_dir}/model_info.json" <<'JSON'
{
  "name":"known_model", "model_version":"V1.5", "version":"V1.1", "function_type":"PROPOGATION",
  "theory":["RAYS"], "institution":"研究所", "operating_system":"KYLIN",
  "dynamic_link_lib_name":"libtest_algo.so", "calc_function_name":"DcpGetModelApiV1",
  "calc_func_signature":"dcp_model_api_v1", "function":["PROPOGATION_TL"]
}
JSON
    python3 - "${RUNTIME_ROOT}/data/plugin.db" <<'PY'
import sqlite3
import sys
database = sqlite3.connect(sys.argv[1])
database.executescript("""CREATE TABLE plugin_info(
    plugin_id INTEGER PRIMARY KEY,type TEXT,name TEXT,version TEXT,enabled INTEGER);
CREATE TABLE model_info(
    plugin_id INTEGER PRIMARY KEY,function_type TEXT,theory TEXT,institution TEXT,operating_system TEXT);
PRAGMA user_version=3;
INSERT INTO plugin_info VALUES(7,'model','known_model','1.5',1);
INSERT INTO plugin_info VALUES(1001,'host','demo_model','1.0',1);
INSERT INTO model_info VALUES(7,'PROPOGATION','RAYS','研究所','KYLIN');""")
database.close()
PY
}

write_config() {
    mkdir -p "${RUNTIME_ROOT}/Config" "${RUNTIME_ROOT}/logs" "${RUNTIME_ROOT}/data"
    cat >"${RUNTIME_ROOT}/Config/dcp.yaml" <<YAML
master:
  port: ${MASTER_PORT}
  worker_control_port: ${WORKER_CONTROL_PORT}
  channel:
    connect_timeout_ms: 1000
    timeout_ms: 10000
    max_retry: 1
worker:
  master_control_address: "127.0.0.1:${WORKER_CONTROL_PORT}"
  endpoint: "127.0.0.1:${WORKER_PORT}"
  max_concurrency: 4
  plugin_runtime_database_path: "data/plugin_runtime.db"
  allowed_plugin_endpoint_hosts: []
  # 测试专用：缩短租约 TTL 与健康探测周期，使 kill -KILL 后失效插件在 ~2s 内被驱逐，
  # 避免 30s 默认值拖慢 wait_algorithm_state absent 轮询。生产默认 30s。
  plugin_lease_ttl_ms: 2000
  health_probe_interval_ms: 2000
standalone:
  # PluginHost 通过该字段确定注册端点；分布式夹具将其指向 Worker。
  port: ${WORKER_PORT}
plugin:
  worker_endpoint: "127.0.0.1:${WORKER_PORT}"
logging:
  level: "INFO"
  console: false
YAML
}

start_master() {
    (cd "${RUNTIME_ROOT}" && "${MASTER_BIN}" --config=Config/dcp.yaml) >"${RUNTIME_ROOT}/master.log" 2>&1 &
    MASTER_PID=$!
    wait_http "http://127.0.0.1:${MASTER_PORT}/status"
}

start_worker() {
    (cd "${RUNTIME_ROOT}" && "${WORKER_BIN}" --config=Config/dcp.yaml) >"${RUNTIME_ROOT}/worker.log" 2>&1 &
    WORKER_PID=$!
    wait_http "http://127.0.0.1:${WORKER_PORT}/status"
}

start_plugin() {
    local plugin_port="$1"
    local plugin_name="$2"
    (cd "${RUNTIME_ROOT}" && "${PLUGIN_HOST_BIN}" "127.0.0.1:${plugin_port}" -1 "${PLUGIN_DIR}" \
        "${PLUGIN_LIBRARY}" --plugin_db="${RUNTIME_ROOT}/data/plugin.db" \
        --config=Config/dcp.yaml) >"${RUNTIME_ROOT}/${plugin_name}.log" 2>&1 &
    PLUGIN_PIDS+=("$!")
}

start_model() {
    (cd "${RUNTIME_ROOT}" && "${MODEL_HOST_BIN}" --model_dir="${RUNTIME_ROOT}/models/known_model" \
        --plugin_db="${RUNTIME_ROOT}/data/plugin.db" --rpc="127.0.0.1:${MODEL_PORT}" \
        --register_to="127.0.0.1:${WORKER_PORT}") >"${RUNTIME_ROOT}/model.log" 2>&1 &
    PLUGIN_PIDS+=("$!")
}

post_json() {
    local path="$1"
    curl -sS -X POST "http://127.0.0.1:${MASTER_PORT}${path}" \
        -H 'Content-Type: application/json' -d '{"value":7}'
}

assert_sync_success() {
    local path="$1"
    local response=""
    if ! response="$(post_json "${path}")"; then
        echo "同步计算请求失败: ${path}: ${response}" >&2
        exit 1
    fi
    if [[ "$(printf '%s' "${response}" | json_value status)" != "SUCCESS" ]] ||
        ! grep -q 'DemoModel v1.0' <<<"${response}"; then
        echo "同步计算失败: ${path}: ${response}" >&2
        exit 1
    fi
}

assert_async_success() {
    local response
    response="$(post_json '/api/dcp/v1/plugins/host/1001/jobs')"
    local job_id
    job_id="$(printf '%s' "${response}" | json_value job_id)"
    if [[ -z "${job_id}" ]]; then
        echo "异步创建未返回 job_id: ${response}" >&2
        exit 1
    fi

    local deadline=$((SECONDS + TIMEOUT))
    while ((SECONDS < deadline)); do
        response="$(curl -fsS "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/jobs/${job_id}")"
        local status
        status="$(printf '%s' "${response}" | json_value status)"
        if [[ "${status}" == "SUCCESS" ]]; then
            grep -q 'DemoModel v1.0' <<<"${response}"
            return
        fi
        if [[ "${status}" == "FAILED" ]]; then
            echo "异步任务失败: ${response}" >&2
            exit 1
        fi
        sleep 0.1
    done
    echo "异步任务查询超时: ${job_id}" >&2
    exit 1
}

main() {
    command -v curl >/dev/null
    command -v python3 >/dev/null
    require_file "${MASTER_BIN}"
    require_file "${WORKER_BIN}"
    require_file "${PLUGIN_HOST_BIN}"
    require_file "${PLUGIN_DIR}/plugin.yaml"
    require_file "${PLUGIN_LIBRARY}"
    require_file "${MODEL_HOST_BIN}"
    require_file "${TEST_ALGO_LIBRARY}"

    mkdir -p "${ROOT_DIR}/build/runtime/test-http-e2e"
    RUNTIME_ROOT="$(mktemp -d "${ROOT_DIR}/build/runtime/test-http-e2e/run-XXXXXX")"
    write_config
    prepare_model_fixture
    start_master
    start_worker
    start_plugin "${PLUGIN_PORT_A}" plugin-a
    start_plugin "${PLUGIN_PORT_B}" plugin-b
    start_model

    wait_algorithm_state present
    wait_model_state present
    echo "[OK] 两个同 route Plugin 已注册"
    assert_sync_success '/api/dcp/v1/plugins/host/1001/calculate'
    assert_sync_success '/api/dcp/v1/plugins/host/1001/calculate'
    assert_async_success
    echo "[OK] 同步 HTTP 与异步 HTTP 已通过"

    grep -q '\[Demo Algo\] called' "${RUNTIME_ROOT}/plugin-a.log"
    grep -q '\[Demo Algo\] called' "${RUNTIME_ROOT}/plugin-b.log"

    # Worker 重启后，两个 Plugin 的主动续租失败并触发完整重注册。
    kill "${WORKER_PID}"
    wait "${WORKER_PID}" || true
    WORKER_PID=""
    wait_model_state absent
    start_worker
    wait_algorithm_state present
    wait_model_state present
    assert_sync_success '/api/dcp/v1/plugins/host/1001/calculate'
    echo "[OK] Worker 重启后 Plugin 与 ModelHost 已完成重新注册"

    # 模拟崩溃，跳过正常 Unregister；租约 TTL 到期应从 Worker 快照和 Master 目录消失。
    for plugin_pid in "${PLUGIN_PIDS[@]}"; do
        kill -KILL "${plugin_pid}" >/dev/null 2>&1 || true
        wait "${plugin_pid}" >/dev/null 2>&1 || true
    done
    PLUGIN_PIDS=()
    wait_algorithm_state absent

    echo "真实分布式进程链路通过"
}

main "$@"
