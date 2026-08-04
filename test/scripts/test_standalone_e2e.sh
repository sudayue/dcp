#!/usr/bin/env bash

# 真实 Standalone + Plugin Process 同步和异步链路。
# C06 覆盖 Standalone 正式 Master -> WorkerTaskClient -> TaskRpc localhost 路径。

set -euo pipefail

# 测试只访问本机回环端点，不允许继承开发环境的 HTTP 代理。
export NO_PROXY="127.0.0.1,localhost"
export no_proxy="127.0.0.1,localhost"

BUILD_DIR=""
STANDALONE_PORT=""
CONTROL_PORT=""
WORKER_PORT=""
PLUGIN_PORT=""
MODEL_PORT=""
TIMEOUT=30

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"
RUNTIME_ROOT=""
STANDALONE_PID=""
PLUGIN_PID=""
MODEL_PID=""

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
MODEL_HOST_BIN="${BUILD_DIR}/bin/dcp_model_host"
TEST_ALGO_LIBRARY="${BUILD_DIR}/test/plugins/libtest_algo.so"

cleanup() {
    local exit_code=$?
    if [[ -n "${MODEL_PID}" ]] && kill -0 "${MODEL_PID}" >/dev/null 2>&1; then
        kill "${MODEL_PID}" >/dev/null 2>&1 || true
        wait "${MODEL_PID}" >/dev/null 2>&1 || true
    fi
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

find_free_port() {
    python3 - <<'PY'
import socket
with socket.socket() as listener:
    listener.bind(("127.0.0.1", 0))
    print(listener.getsockname()[1])
PY
}

allocate_free_ports() {
    python3 - "$1" <<'PY'
import socket
import sys

excluded = int(sys.argv[1]) if sys.argv[1] else 0
listeners = []
ports = []
try:
    while len(ports) < 5:
        listener = socket.socket()
        listener.bind(("127.0.0.1", 0))
        port = listener.getsockname()[1]
        if port == excluded:
            listener.close()
            continue
        listeners.append(listener)
        ports.append(port)
    print(*ports)
finally:
    for listener in listeners:
        listener.close()
PY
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

wait_for_model() {
    local deadline=$((SECONDS + TIMEOUT))
    while ((SECONDS < deadline)); do
        local response
        response="$(curl -fsS "http://127.0.0.1:${STANDALONE_PORT}/api/dcp/v1/models" 2>/dev/null || true)"
        if grep -q 'model/7' <<<"${response}" && grep -q 'plugin_id' <<<"${response}"; then
            return 0
        fi
        sleep 0.1
    done
    return 1
}

main() {
    command -v curl >/dev/null
    command -v python3 >/dev/null
    local port1 port2 port3 port4 port5
    read -r port1 port2 port3 port4 port5 < <(allocate_free_ports "${STANDALONE_PORT}")
    if [[ -z "${STANDALONE_PORT}" ]]; then
        STANDALONE_PORT="${port1}"
        CONTROL_PORT="${port2}"
        WORKER_PORT="${port3}"
        PLUGIN_PORT="${port4}"
        MODEL_PORT="${port5}"
    else
        CONTROL_PORT="${port1}"
        WORKER_PORT="${port2}"
        PLUGIN_PORT="${port3}"
        MODEL_PORT="${port4}"
    fi
    for required_file in "${STANDALONE_BIN}" "${PLUGIN_HOST_BIN}" "${PLUGIN_DIR}/plugin.yaml" "${PLUGIN_LIBRARY}" \
        "${MODEL_HOST_BIN}" "${TEST_ALGO_LIBRARY}"; do
        if [[ ! -f "${required_file}" ]]; then
            echo "缺少真实进程测试文件: ${required_file}" >&2
            exit 1
        fi
    done

    mkdir -p "${ROOT_DIR}/build/runtime/test-standalone-e2e"
    RUNTIME_ROOT="$(mktemp -d "${ROOT_DIR}/build/runtime/test-standalone-e2e/run-XXXXXX")"
    mkdir -p "${RUNTIME_ROOT}/Config" "${RUNTIME_ROOT}/logs" "${RUNTIME_ROOT}/data"
    prepare_model_fixture
    cat >"${RUNTIME_ROOT}/Config/dcp.yaml" <<YAML
standalone:
  port: ${STANDALONE_PORT}
  worker_control_port: ${CONTROL_PORT}
  worker_endpoint: "127.0.0.1:${WORKER_PORT}"
  worker_max_concurrency: 4
  runtime_db:
    path: "data/plugin_runtime.db"
  allowed_plugin_endpoint_hosts: []
plugin:
  worker_endpoint: "127.0.0.1:${WORKER_PORT}"
  db_path: "data/plugin.db"
  protocol_version: 3
  worker_threads: 4
  lease_ttl_ms: 30000
  renew_interval_ms: 10000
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

    python3 - "${RUNTIME_ROOT}/data/plugin_runtime.db" "127.0.0.1:${WORKER_PORT}" <<'PY'
import sqlite3, sys, time
path, endpoint = sys.argv[1:3]
for _ in range(100):
    try:
        with sqlite3.connect(f"file:{path}?mode=ro", uri=True) as db:
            row = db.execute("SELECT worker_endpoint FROM worker_runtime WHERE worker_endpoint=?", (endpoint,)).fetchone()
            ready = db.execute("SELECT ready FROM runtime_meta WHERE singleton=1").fetchone()
            if row and ready and ready[0] == 1:
                break
    except sqlite3.Error:
        pass
    time.sleep(0.05)
else:
    raise SystemExit(f"Standalone 未完成 Worker 正式投影或 ready 发布: {endpoint}")
PY

    (cd "${RUNTIME_ROOT}" && "${PLUGIN_HOST_BIN}" "127.0.0.1:${PLUGIN_PORT}" -1 "${PLUGIN_DIR}" \
        --plugin_db="${RUNTIME_ROOT}/data/plugin.db" \
        --worker_endpoint="127.0.0.1:${WORKER_PORT}" --advertise="127.0.0.1:${PLUGIN_PORT}" \
        --config=Config/dcp.yaml) >"${RUNTIME_ROOT}/plugin.log" 2>&1 &
    PLUGIN_PID=$!
    wait_for_algorithm

    (cd "${RUNTIME_ROOT}" && "${MODEL_HOST_BIN}" --model_dir="${RUNTIME_ROOT}/models/known_model" \
        --plugin_db="${RUNTIME_ROOT}/data/plugin.db" --rpc="127.0.0.1:${MODEL_PORT}" \
        --register_to="127.0.0.1:${WORKER_PORT}" --advertise="127.0.0.1:${MODEL_PORT}") >"${RUNTIME_ROOT}/model.log" 2>&1 &
    MODEL_PID=$!
    wait_for_model

    local unknown_model_dir="${RUNTIME_ROOT}/models/unknown_model"
    cp -a "${RUNTIME_ROOT}/models/known_model" "${unknown_model_dir}"
    sed -i 's/known_model/unknown_model/' "${unknown_model_dir}/model_info.json"
    local unknown_model_port
    unknown_model_port="$(find_free_port)"
    "${MODEL_HOST_BIN}" --model_dir="${unknown_model_dir}" --plugin_db="${RUNTIME_ROOT}/data/plugin.db" \
        --rpc="127.0.0.1:${unknown_model_port}" --register_to="127.0.0.1:${WORKER_PORT}" \
        --advertise="127.0.0.1:${unknown_model_port}" \
        >"${RUNTIME_ROOT}/unknown-model.log" 2>&1 &
    local unknown_model_pid=$!
    local unknown_deadline=$((SECONDS + 5))
    while kill -0 "${unknown_model_pid}" 2>/dev/null && ((SECONDS < unknown_deadline)); do
        sleep 0.1
    done
    if kill -0 "${unknown_model_pid}" 2>/dev/null; then
        kill "${unknown_model_pid}" 2>/dev/null || true
        echo "未知模型未按预期退出" >&2
        exit 1
    fi
    wait "${unknown_model_pid}" || true
    curl -fsS -o /dev/null "http://127.0.0.1:${STANDALONE_PORT}/status"

    local response
    response="$(post_json '/api/dcp/v1/plugins/host/1001/calculate')"
    if [[ "$(printf '%s' "${response}" | json_value status)" != "SUCCESS" ]] ||
        ! grep -q 'DemoModel v1.0' <<<"${response}"; then
        echo "Standalone 同步计算失败: ${response}" >&2
        exit 1
    fi

    response="$(post_json '/api/dcp/v1/plugins/host/1001/jobs')"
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
