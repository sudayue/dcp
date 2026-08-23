#!/usr/bin/env bash

# 真实分布式进程链路：Master + Worker + 两个同 route Plugin 实例。

set -euo pipefail

# 测试只访问本机回环端点，不允许继承开发环境的 HTTP 代理。
export NO_PROXY="127.0.0.1,localhost"
export no_proxy="127.0.0.1,localhost"

BUILD_DIR=""
# 端口留空表示由 allocate_free_ports 动态分配；可用 --master-port 等显式覆盖
MASTER_PORT=""
WORKER_CONTROL_PORT=""
WORKER_PORT=""
PLUGIN_PORT_A=""
PLUGIN_PORT_B=""
MODEL_PORT=""
PLUGIN_PORT_C=""
MODEL_PORT_B=""
MODEL_PORT_C=""
TIMEOUT=60

# 批量分配互不相同且不在 excluded 内的空闲回环端口（socket 保持绑定直至输出，避免竞态）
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

if [[ -z "$MASTER_PORT" || -z "$WORKER_CONTROL_PORT" || -z "$WORKER_PORT" || -z "$PLUGIN_PORT_A" \
      || -z "$PLUGIN_PORT_B" || -z "$MODEL_PORT" || -z "$PLUGIN_PORT_C" || -z "$MODEL_PORT_B" \
      || -z "$MODEL_PORT_C" ]]; then
    read -r MASTER_PORT WORKER_CONTROL_PORT WORKER_PORT PLUGIN_PORT_A PLUGIN_PORT_B MODEL_PORT \
        PLUGIN_PORT_C MODEL_PORT_B MODEL_PORT_C \
        <<< "$(allocate_free_ports 9 "$MASTER_PORT" "$WORKER_CONTROL_PORT" "$WORKER_PORT" \
              "$PLUGIN_PORT_A" "$PLUGIN_PORT_B" "$MODEL_PORT" "$PLUGIN_PORT_C" "$MODEL_PORT_B" "$MODEL_PORT_C")"
fi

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

assert_endpoint_gone() {
    local path="$1"
    if curl -fsS "http://127.0.0.1:${MASTER_PORT}${path}" 2>/dev/null; then
        echo "旧发现接口仍可访问: ${path}" >&2
        exit 1
    fi
}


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
    # 复合身份夹具：与 (host,'',1001) 同 id 的 model 型插件。
    local model_dir_b="${RUNTIME_ROOT}/models/known_model_1001"
    mkdir -p "${model_dir_b}/lib"
    cp "${TEST_ALGO_LIBRARY}" "${model_dir_b}/lib/libtest_algo.so"
    cat >"${model_dir_b}/model_info.json" <<'JSON'
{
  "name":"known_model_1001", "model_version":"V1.0", "version":"V1.0", "function_type":"PROPOGATION",
  "theory":["RAYS"], "institution":"研究所", "operating_system":"KYLIN",
  "dynamic_link_lib_name":"libtest_algo.so", "calc_function_name":"SolveTestStringRef",
  "calc_func_signature":"string_ref", "function":["PROPOGATION_TL"]
}
JSON
    # 复合身份夹具：与 (model,'',1001) 同 id 不同 subtype 的 model 型插件；
    # 同时使旧同步入口按 id=1001 解析出两个 model route key，覆盖 409 歧义场景。
    local model_dir_c="${RUNTIME_ROOT}/models/known_model_acoustic"
    mkdir -p "${model_dir_c}/lib"
    cp "${TEST_ALGO_LIBRARY}" "${model_dir_c}/lib/libtest_algo.so"
    cat >"${model_dir_c}/model_info.json" <<'JSON'
{
  "name":"known_model_acoustic", "model_version":"V1.0", "version":"V1.0", "function_type":"PROPOGATION",
  "theory":["RAYS"], "institution":"研究所", "operating_system":"KYLIN",
  "dynamic_link_lib_name":"libtest_algo.so", "calc_function_name":"SolveTestStringRef",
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
INSERT INTO plugin VALUES('model','',7,'known_model','1.5',1);
INSERT INTO plugin VALUES('host','',1001,'demo_model','1.0',1);
INSERT INTO plugin VALUES('host','acoustic',1001,'demo_model_acoustic','1.0',1);
INSERT INTO plugin VALUES('model','',1001,'known_model_1001','1.0',1);
INSERT INTO plugin VALUES('model','acoustic',1001,'known_model_acoustic','1.0',1);""")
database.close()
PY
}

# 复合身份夹具：复用 demo_model 二进制，以独立 plugin.yaml（name=demo_model_acoustic）
# 解析到 (host,'acoustic',1001)。HostExecutor 从 packageDir/plugin.yaml 的 library 字段
# 加载动态库，因此夹具目录需自包含 .so 副本。
prepare_acoustic_plugin_fixture() {
    local acoustic_dir="${RUNTIME_ROOT}/plugins_acoustic"
    mkdir -p "${acoustic_dir}/lib"
    cp "${PLUGIN_LIBRARY}" "${acoustic_dir}/lib/libdcp_demo_model_plugin.so"
    sed 's/^name: demo_model$/name: demo_model_acoustic/' "${PLUGIN_DIR}/plugin.yaml" \
        >"${acoustic_dir}/plugin.yaml"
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
  # 测试专用：缩短 Plugin 生命周期检测，但仍保持 timeout >= 3 * interval。
  # 500ms 心跳 + 2000ms 超时可在约 2s 内驱逐 kill -KILL 实例；生产默认 5000ms / 15000ms。
  plugin_heartbeat_timeout_ms: 2000
  # 测试专用：缩短 Worker→Master 心跳间隔，使 Master 重启后 Worker 在约 4s 内
  # （8 倍退避上限）完成重注册。生产默认 5000ms。
  master_session:
    heartbeat_interval_ms: 500
standalone:
  # PluginHost 通过该字段确定注册端点；分布式夹具将其指向 Worker。
  port: ${WORKER_PORT}
plugin:
  worker_endpoint: "127.0.0.1:${WORKER_PORT}"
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

start_worker() {
    (cd "${RUNTIME_ROOT}" && "${WORKER_BIN}" --config=Config/dcp.yaml) >"${RUNTIME_ROOT}/worker.log" 2>&1 &
    WORKER_PID=$!
    wait_http "http://127.0.0.1:${WORKER_PORT}/status"
}

start_plugin() {
    local plugin_port="$1"
    local plugin_name="$2"
    local plugin_dir="${3:-${PLUGIN_DIR}}"
    local plugin_library="${4:-${PLUGIN_LIBRARY}}"
    (cd "${RUNTIME_ROOT}" && "${PLUGIN_HOST_BIN}" "127.0.0.1:${plugin_port}" -1 "${plugin_dir}" \
        "${plugin_library}" --plugin_db="${RUNTIME_ROOT}/data/plugin.db" \
        --config=Config/dcp.yaml) >"${RUNTIME_ROOT}/${plugin_name}.log" 2>&1 &
    PLUGIN_PIDS+=("$!")
}

start_model() {
    local model_name="${1:-known_model}"
    local model_port="${2:-${MODEL_PORT}}"
    local log_name="${3:-model}"
    (cd "${RUNTIME_ROOT}" && "${MODEL_HOST_BIN}" --model_dir="${RUNTIME_ROOT}/models/${model_name}" \
        --plugin_db="${RUNTIME_ROOT}/data/plugin.db" --rpc="127.0.0.1:${model_port}" \
        --register_to="127.0.0.1:${WORKER_PORT}" --config=Config/dcp.yaml) \
        >"${RUNTIME_ROOT}/${log_name}.log" 2>&1 &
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

# /plugins 目录断言：复合身份记录按 PluginKey 去重输出，空 subtype 省略。
assert_plugins_catalog() {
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
        print("/plugins 断言失败: " + message, file=sys.stderr)
        sys.exit(1)

# 同 id 不同 subtype：空 subtype 省略、非空 subtype 如实输出
plain = matching("HOST", "1001", "demo_model")
require(len(plain) == 1 and "subtype" not in plain[0],
        "(host,,1001) 应输出一条无 subtype 记录: " + json.dumps(entries, ensure_ascii=False))
acoustic = matching("HOST", "1001", "demo_model_acoustic")
require(len(acoustic) == 1 and acoustic[0].get("subtype") == "acoustic",
        "(host,acoustic,1001) 应输出 subtype=acoustic: " + json.dumps(entries, ensure_ascii=False))
# 同 id 不同 type
model = matching("MODEL", "1001", "known_model_1001")
require(len(model) == 1 and "subtype" not in model[0],
        "(model,,1001) 应输出一条无 subtype 记录: " + json.dumps(entries, ensure_ascii=False))
model_acoustic = matching("MODEL", "1001", "known_model_acoustic")
require(len(model_acoustic) == 1 and model_acoustic[0].get("subtype") == "acoustic",
        "(model,acoustic,1001) 应输出 subtype=acoustic: " + json.dumps(entries, ensure_ascii=False))
legacy = matching("MODEL", "7", "known_model")
require(len(legacy) == 1 and "subtype" not in legacy[0],
        "(model,,7) 应保持原有输出: " + json.dumps(entries, ensure_ascii=False))
require(len(entries) == 5,
        "/plugins 按 PluginKey 去重后应恰好 5 条记录: " + json.dumps(entries, ensure_ascii=False))
'
}

# model 型 route 同步计算：test_algo 的 string_ref 回显输入。
assert_model_sync_success() {
    local path="$1"
    local response=""
    if ! response="$(post_json "${path}")"; then
        echo "模型同步计算请求失败: ${path}: ${response}" >&2
        exit 1
    fi
    if [[ "$(printf '%s' "${response}" | json_value status)" != "SUCCESS" ]] ||
        ! grep -q '"echo"' <<<"${response}"; then
        echo "模型同步计算失败: ${path}: ${response}" >&2
        exit 1
    fi
}

# 旧同步入口：id=1001 对应两个 model 型 PluginKey（subtype 空/非空），按 id 解析歧义应 409。
assert_legacy_conflict() {
    local http_code
    http_code="$(curl -sS -o /dev/null -w '%{http_code}' -X POST \
        "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/jobs/calculate" \
        -H 'Content-Type: application/json' -d '{"id":1001,"input_payload":{"value":7}}')"
    if [[ "${http_code}" != "409" ]]; then
        echo "旧同步入口应对歧义 id=1001 返回 409，实际: ${http_code}" >&2
        exit 1
    fi
}

# 旧同步入口：id 唯一映射单个 PluginKey 时保持兼容可用。
assert_legacy_model_success() {
    local response
    response="$(curl -fsS -X POST "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/jobs/calculate" \
        -H 'Content-Type: application/json' -d '{"id":7,"input_payload":{"value":7}}')"
    if [[ "$(printf '%s' "${response}" | json_value status)" != "SUCCESS" ]] ||
        ! grep -q '"echo"' <<<"${response}"; then
        echo "旧同步入口 id=7 计算失败: ${response}" >&2
        exit 1
    fi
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
    prepare_acoustic_plugin_fixture
    start_master
    start_worker
    start_plugin "${PLUGIN_PORT_A}" plugin-a
    start_plugin "${PLUGIN_PORT_B}" plugin-b
    start_plugin "${PLUGIN_PORT_C}" plugin-c "${RUNTIME_ROOT}/plugins_acoustic" \
        "${RUNTIME_ROOT}/plugins_acoustic/lib/libdcp_demo_model_plugin.so"
    start_model
    start_model known_model_1001 "${MODEL_PORT_B}" model-b
    start_model known_model_acoustic "${MODEL_PORT_C}" model-c

    wait_plugin_state present demo_model
    wait_plugin_state present known_model
    wait_plugin_state present demo_model_acoustic
    wait_plugin_state present known_model_1001
    wait_plugin_state present known_model_acoustic
    assert_endpoint_gone /api/dcp/v1/algorithms
    assert_endpoint_gone /api/dcp/v1/models
    echo "[OK] 两个同 route Plugin 已注册"
    assert_plugins_catalog
    echo "[OK] 复合身份 /plugins 目录断言通过"

    # 同 id 不同 subtype：双 route 均可计算；acoustic route 必须落到 plugin-c 实例。
    assert_sync_success '/api/dcp/v1/plugins/host/acoustic/1001/calculate'
    grep -q '\[Demo Algo\] called' "${RUNTIME_ROOT}/plugin-c.log"
    # 同 id 不同 type：model/1001 与 host/1001 双 route 各自正确；
    # 顺带覆盖 model 侧三段 route（subtype 非空）。
    assert_model_sync_success '/api/dcp/v1/plugins/model/1001/calculate'
    assert_model_sync_success '/api/dcp/v1/plugins/model/acoustic/1001/calculate'
    echo "[OK] 复合身份双 route 分流断言通过"

    assert_sync_success '/api/dcp/v1/plugins/host/1001/calculate'
    assert_sync_success '/api/dcp/v1/plugins/host/1001/calculate'
    assert_async_success
    echo "[OK] 同步 HTTP 与异步 HTTP 已通过"

    # 旧同步入口：id=1001 对应多个 PluginKey 必须 409；id=7 唯一映射保持兼容。
    assert_legacy_conflict
    assert_legacy_model_success
    echo "[OK] 旧同步入口歧义 409 与唯一 id 兼容断言通过"

    grep -q '\[Demo Algo\] called' "${RUNTIME_ROOT}/plugin-a.log"
    grep -q '\[Demo Algo\] called' "${RUNTIME_ROOT}/plugin-b.log"

    # Worker 重启后，两个 Plugin 的心跳失败并触发完整重注册。
    kill "${WORKER_PID}"
    wait "${WORKER_PID}" || true
    WORKER_PID=""
    wait_plugin_state absent demo_model
    start_worker
    wait_plugin_state present demo_model
    wait_plugin_state present known_model
    wait_plugin_state present demo_model_acoustic
    wait_plugin_state present known_model_1001
    wait_plugin_state present known_model_acoustic
    assert_sync_success '/api/dcp/v1/plugins/host/1001/calculate'
    assert_sync_success '/api/dcp/v1/plugins/host/acoustic/1001/calculate'
    echo "[OK] Worker 重启后 Plugin 与 ModelHost 已完成重新注册"

    # 模拟崩溃；心跳超时后实例应从 Worker 快照和 Master 目录消失。
    for plugin_pid in "${PLUGIN_PIDS[@]}"; do
        kill -KILL "${plugin_pid}" >/dev/null 2>&1 || true
        wait "${plugin_pid}" >/dev/null 2>&1 || true
    done
    PLUGIN_PIDS=()
    wait_plugin_state absent demo_model
    wait_plugin_state absent known_model
    echo "[OK] Plugin 崩溃后已被心跳超时驱逐"

    # Plugin 重启：同端点（同端口）重新拉起插件进程，重新注册后 route 恢复可算。
    start_plugin "${PLUGIN_PORT_A}" plugin-a-restarted
    start_model known_model "${MODEL_PORT}" model-restarted
    wait_plugin_state present demo_model
    wait_plugin_state present known_model
    assert_sync_success '/api/dcp/v1/plugins/host/1001/calculate'
    assert_model_sync_success '/api/dcp/v1/plugins/model/7/calculate'
    grep -q '\[Demo Algo\] called' "${RUNTIME_ROOT}/plugin-a-restarted.log"
    echo "[OK] Plugin 同端重启后重新注册，route 恢复可算"

    # Master 重启：Worker 心跳失败触发重注册并重新上报插件集合，
    # /plugins 目录恢复、任务可继续执行（RuntimeDb 投影随每次启动重建）。
    kill "${MASTER_PID}"
    wait "${MASTER_PID}" || true
    MASTER_PID=""
    start_master
    wait_plugin_state present demo_model
    wait_plugin_state present known_model
    assert_sync_success '/api/dcp/v1/plugins/host/1001/calculate'
    assert_async_success
    echo "[OK] Master 重启后 Worker 已自动重注册，目录与任务执行恢复"

    echo "真实分布式进程链路通过"
}

main "$@"
