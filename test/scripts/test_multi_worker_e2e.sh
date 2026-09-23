#!/usr/bin/env bash

# 真实多 Worker 进程链路：Master + 两个 Worker（各带不同插件）。
# 覆盖 R12 §14.4 故障 E2E 清单中的 multi Worker route 与 capacity exhaustion：
#   1. /plugins 聚合两个 Worker 上报的插件集合；
#   2. 按 route_key 路由到持有对应插件的正确 Worker；
#   3. 打满 Worker 并发上限后，新任务得到 HTTP 503 / code=2002。

set -euo pipefail

# 测试只访问本机回环端点，不允许继承开发环境的 HTTP 代理。
export NO_PROXY="127.0.0.1,localhost"
export no_proxy="127.0.0.1,localhost"

BUILD_DIR=""
# 端口由 allocate_free_ports 动态分配，消除固定区间的并行冲突与残留占用 flaky
MASTER_PORT=""
WORKER_CONTROL_PORT=""
WORKER1_PORT=""
PLUGIN1_PORT=""
WORKER2_PORT=""
MODEL2_PORT=""
SLOW_MODEL2_PORT=""
TIMEOUT=60

allocate_free_ports() {
    local count="$1"
    shift
    python3 - "$count" "$@" <<'PY'
import socket
import sys

count = int(sys.argv[1])
excluded = {int(value) for value in sys.argv[2:] if value}
listeners = []
ports = []
try:
    while len(ports) < count:
        listener = socket.socket()
        listener.bind(("127.0.0.1", 0))
        port = listener.getsockname()[1]
        if port in ports or port in excluded:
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

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"
RUNTIME_ROOT=""
MASTER_PID=""
WORKER1_PID=""
WORKER2_PID=""
PLUGIN_PIDS=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir)
            BUILD_DIR="$2"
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

read -r MASTER_PORT WORKER_CONTROL_PORT WORKER1_PORT PLUGIN1_PORT WORKER2_PORT MODEL2_PORT SLOW_MODEL2_PORT \
    <<< "$(allocate_free_ports 7)"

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
    for worker_pid in "${WORKER1_PID}" "${WORKER2_PID}"; do
        if [[ -n "${worker_pid}" ]] && kill -0 "${worker_pid}" >/dev/null 2>&1; then
            kill "${worker_pid}" >/dev/null 2>&1 || true
            wait "${worker_pid}" >/dev/null 2>&1 || true
        fi
    done
    if [[ -n "${MASTER_PID}" ]] && kill -0 "${MASTER_PID}" >/dev/null 2>&1; then
        kill "${MASTER_PID}" >/dev/null 2>&1 || true
        wait "${MASTER_PID}" >/dev/null 2>&1 || true
    fi
    if [[ -n "${RUNTIME_ROOT}" && "${RUNTIME_ROOT}" == "${ROOT_DIR}/build/runtime/test-multi-worker-e2e/"* ]]; then
        if [[ "${exit_code}" -eq 0 ]]; then
            rm -rf "${RUNTIME_ROOT}"
        else
            echo "多 Worker 真实进程测试失败，运行日志保留在 ${RUNTIME_ROOT}" >&2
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

wait_plugin_state() {
    local expected="$1"
    local plugin_name="$2"
    local deadline=$((SECONDS + TIMEOUT))
    local response=""
    while ((SECONDS < deadline)); do
        if ! response="$(curl -fsS "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/plugins" 2>/dev/null)"; then
            sleep 0.2
            continue
        fi
        if grep -q "\"name\":\"${plugin_name}\"" <<<"${response}"; then
            if [[ "${expected}" == "present" ]]; then
                return 0
            fi
        elif [[ "${expected}" == "absent" ]]; then
            return 0
        fi
        sleep 0.2
    done
    echo "等待插件状态 ${expected} ${plugin_name} 超时，最后响应: ${response}" >&2
    return 1
}

# 模型夹具：known_model（快速回显）与 slow_model（按 sleep_ms 休眠后回显，用于打满并发）。
prepare_model_fixture() {
    local model_dir="${RUNTIME_ROOT}/models/known_model"
    mkdir -p "${model_dir}/lib"
    cp "${TEST_ALGO_LIBRARY}" "${model_dir}/lib/libtest_algo.so"
    cat >"${model_dir}/model_info.json" <<'JSON'
{
  "name":"known_model", "model_version":"V1.5", "version":"V1.1", "function_type":"PROPOGATION",
  "theory":["RAYS"], "institution":"研究所", "operating_system":"KYLIN",
  "dynamic_link_lib_name":"libtest_algo.so", "calc_function_name":"SolveTestStringRef",
  "calc_func_signature":"string_ref", "function":["PROPOGATION_TL"]
}
JSON
    local slow_model_dir="${RUNTIME_ROOT}/models/slow_model"
    mkdir -p "${slow_model_dir}/lib"
    cp "${TEST_ALGO_LIBRARY}" "${slow_model_dir}/lib/libtest_algo.so"
    cat >"${slow_model_dir}/model_info.json" <<'JSON'
{
  "name":"slow_model", "model_version":"V1.0", "version":"V1.0", "function_type":"PROPOGATION",
  "theory":["RAYS"], "institution":"研究所", "operating_system":"KYLIN",
  "dynamic_link_lib_name":"libtest_algo.so", "calc_function_name":"SolveSleepStringRef",
  "calc_func_signature":"string_ref", "function":["PROPOGATION_TL"]
}
JSON
    python3 - "${RUNTIME_ROOT}/data/plugin.db" <<'PY'
import sqlite3
import sys
database = sqlite3.connect(sys.argv[1])
database.executescript("""CREATE TABLE plugin(
    type TEXT,subtype TEXT,id INTEGER,name TEXT,
    package_version TEXT,enabled INTEGER,PRIMARY KEY(type,subtype,id));
PRAGMA user_version=5;
INSERT INTO plugin VALUES('host','',1001,'demo_model','1.0',1);
INSERT INTO plugin VALUES('model','',7,'known_model','1.5',1);
INSERT INTO plugin VALUES('model','',8,'slow_model','1.0',1);""")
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
  endpoint: "127.0.0.1:${WORKER1_PORT}"
  max_concurrency: 4
  allowed_plugin_endpoint_hosts: []
  # 测试专用：500ms 心跳 + 2000ms 超时，满足 timeout >= 3 * interval。
  plugin_heartbeat_timeout_ms: 2000
standalone:
  # PluginHost 通过该字段确定注册端点；分布式夹具将其指向 Worker1。
  port: ${WORKER1_PORT}
plugin:
  worker_endpoint: "127.0.0.1:${WORKER1_PORT}"
  heartbeat_interval_ms: 500
logging:
  level: "INFO"
  console: false
YAML
    # Worker2 独立配置：并发上限 1，供 capacity exhaustion 场景打满。
    cat >"${RUNTIME_ROOT}/Config/dcp-worker2.yaml" <<YAML
worker:
  master_control_address: "127.0.0.1:${WORKER_CONTROL_PORT}"
  endpoint: "127.0.0.1:${WORKER2_PORT}"
  max_concurrency: 1
  allowed_plugin_endpoint_hosts: []
  # 测试专用：与 Worker1 保持相同的 500ms / 2000ms 生命周期配置。
  plugin_heartbeat_timeout_ms: 2000
plugin:
  worker_endpoint: "127.0.0.1:${WORKER2_PORT}"
  heartbeat_interval_ms: 500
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

start_worker1() {
    (cd "${RUNTIME_ROOT}" && "${WORKER_BIN}" --config=Config/dcp.yaml) >"${RUNTIME_ROOT}/worker1.log" 2>&1 &
    WORKER1_PID=$!
    wait_http "http://127.0.0.1:${WORKER1_PORT}/status"
}

# Worker2 使用独立 cwd，避免与 Worker1 的 ./logs/worker.log 相互覆盖。
start_worker2() {
    mkdir -p "${RUNTIME_ROOT}/worker2/logs"
    (cd "${RUNTIME_ROOT}/worker2" && "${WORKER_BIN}" --config="${RUNTIME_ROOT}/Config/dcp-worker2.yaml") \
        >"${RUNTIME_ROOT}/worker2.log" 2>&1 &
    WORKER2_PID=$!
    wait_http "http://127.0.0.1:${WORKER2_PORT}/status"
}

start_plugin() {
    (cd "${RUNTIME_ROOT}" && "${PLUGIN_HOST_BIN}" "127.0.0.1:${PLUGIN1_PORT}" -1 "${PLUGIN_DIR}" \
        "${PLUGIN_LIBRARY}" --plugin_db="${RUNTIME_ROOT}/data/plugin.db" \
        --config=Config/dcp.yaml) >"${RUNTIME_ROOT}/plugin1.log" 2>&1 &
    PLUGIN_PIDS+=("$!")
}

start_model() {
    local model_name="$1"
    local model_port="$2"
    local log_name="$3"
    (cd "${RUNTIME_ROOT}/worker2" && "${MODEL_HOST_BIN}" --model_dir="${RUNTIME_ROOT}/models/${model_name}" \
        --plugin_db="${RUNTIME_ROOT}/data/plugin.db" --rpc="127.0.0.1:${model_port}" \
        --register_to="127.0.0.1:${WORKER2_PORT}" --config="${RUNTIME_ROOT}/Config/dcp-worker2.yaml") \
        >"${RUNTIME_ROOT}/${log_name}.log" 2>&1 &
    PLUGIN_PIDS+=("$!")
}

post_json() {
    local path="$1"
    local payload="${2:-{\"value\":7\}}"
    curl -fsS -X POST "http://127.0.0.1:${MASTER_PORT}${path}" \
        -H 'Content-Type: application/json' -d "${payload}"
}

assert_sync_success() {
    local path="$1"
    local marker="$2"
    local response=""
    if ! response="$(post_json "${path}")"; then
        echo "同步计算请求失败: ${path}: ${response}" >&2
        exit 1
    fi
    # 新契约：成功=HTTP 200（curl -f）+ body 为结果本身，无 status 字段
    if ! grep -q "${marker}" <<<"${response}"; then
        echo "同步计算失败: ${path}: ${response}" >&2
        exit 1
    fi
}

# /plugins 聚合断言：两个 Worker 上报的插件集合按 PluginKey 去重后恰好 3 条。
assert_plugins_aggregation() {
    local response
    response="$(curl -fsS "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/plugins")"
    printf '%s' "${response}" | python3 -c '
import json
import sys

entries = json.load(sys.stdin).get("plugins", [])

def matching(type_, id_, name):
    return [e for e in entries
            if e.get("type") == type_ and e.get("id") == id_ and e.get("name") == name]

def require(condition, message):
    if not condition:
        print("/plugins 聚合断言失败: " + message, file=sys.stderr)
        sys.exit(1)

require(len(matching("HOST", "1001", "demo_model")) == 1,
        "Worker1 的 demo_model 应出现在聚合目录: " + json.dumps(entries, ensure_ascii=False))
require(len(matching("MODEL", "7", "known_model")) == 1,
        "Worker2 的 known_model 应出现在聚合目录: " + json.dumps(entries, ensure_ascii=False))
require(len(matching("MODEL", "8", "slow_model")) == 1,
        "Worker2 的 slow_model 应出现在聚合目录: " + json.dumps(entries, ensure_ascii=False))
require(len(entries) == 3,
        "/plugins 聚合后应恰好 3 条记录: " + json.dumps(entries, ensure_ascii=False))
'
}

# capacity exhaustion：Worker2 max_concurrency=1，后台慢任务占住唯一并发槽位期间，
# 新的同 route 请求必须得到 HTTP 503 + code=2002；慢任务结束后 route 恢复可算。
assert_capacity_exhaustion() {
    local path='/api/dcp/v1/plugins/model/8/calculate'
    local attempt
    for attempt in 1 2 3 4 5; do
        curl -sS -X POST "http://127.0.0.1:${MASTER_PORT}${path}" \
            -H 'Content-Type: application/json' -d '{"sleep_ms":1000}' \
            >"${RUNTIME_ROOT}/slow-response.json" 2>/dev/null &
        local slow_pid=$!
        # 等待慢请求抵达 Worker 并占住并发槽位。
        sleep 0.3
        local probe_code=""
        local probe_body=""
        probe_body="$(curl -sS -X POST "http://127.0.0.1:${MASTER_PORT}${path}" \
            -H 'Content-Type: application/json' -d '{"sleep_ms":50}' \
            -w '\n%{http_code}' 2>/dev/null || true)"
        probe_code="${probe_body##*$'\n'}"
        probe_body="${probe_body%$'\n'*}"
        if [[ "${probe_code}" == "503" ]]; then
            if ! grep -q '"code":2002' <<<"${probe_body}"; then
                echo "容量打满响应缺少 code=2002: ${probe_body}" >&2
                exit 1
            fi
            wait "${slow_pid}" || true
            # 新契约：同步成功 body 为结果本身（无 status），以结果 marker 判定成功
            if ! grep -q '"echo"' "${RUNTIME_ROOT}/slow-response.json"; then
                echo "后台慢任务未按预期成功: $(cat "${RUNTIME_ROOT}/slow-response.json")" >&2
                exit 1
            fi
            # 槽位释放后 route 恢复可算。
            assert_sync_success "${path}" '"echo"'
            return 0
        fi
        wait "${slow_pid}" || true
    done
    echo "容量打满场景重试 5 次均未得到 503，最后探测: code=${probe_code} body=${probe_body}" >&2
    return 1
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

    mkdir -p "${ROOT_DIR}/build/runtime/test-multi-worker-e2e"
    RUNTIME_ROOT="$(mktemp -d "${ROOT_DIR}/build/runtime/test-multi-worker-e2e/run-XXXXXX")"
    write_config
    prepare_model_fixture
    start_master
    start_worker1
    start_worker2
    start_plugin
    start_model known_model "${MODEL2_PORT}" model2
    start_model slow_model "${SLOW_MODEL2_PORT}" slow-model2

    wait_plugin_state present demo_model
    wait_plugin_state present known_model
    wait_plugin_state present slow_model
    echo "[OK] 两个 Worker 已分别注册各自插件"
    assert_plugins_aggregation
    echo "[OK] /plugins 已聚合两个 Worker 的插件集合"

    # 按 route_key 路由：host/1001 只在 Worker1，model/7 只在 Worker2。
    assert_sync_success '/api/dcp/v1/plugins/host/1001/calculate' 'DemoModel v1.0'
    grep -q '\[Demo Algo\] called' "${RUNTIME_ROOT}/plugin1.log"
    assert_sync_success '/api/dcp/v1/plugins/model/7/calculate' '"echo"'
    echo "[OK] 不同 route_key 分别路由到持有插件的正确 Worker"

    assert_capacity_exhaustion
    echo "[OK] Worker 并发上限打满后新任务得到 503/code=2002，释放后恢复"

    echo "真实多 Worker 进程链路通过"
}

main "$@"
