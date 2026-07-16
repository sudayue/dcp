#!/usr/bin/env bash
#
# 真实 HTTP 端到端测试：
# 1. 启动 master
# 2. 启动 worker 并加载插件
# 3. 校验 algorithms / calculate / status / cleanup
#

set -euo pipefail

MODE="debug"
BUILD_DIR=""
MASTER_PORT="8710"
WORKER_CONTROL_PORT="8711"
WORKER_PORT="8720"
TIMEOUT=120

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

MASTER_PID=""
WORKER_PID=""
RUNTIME_ROOT=""
JOB_ID=""
RUNTIME_BASE_DIR="${ROOT_DIR}/build/runtime/test-http-e2e"

usage() {
    cat <<'EOF'
用法:
  ./test/scripts/test_http_e2e.sh --mode debug
  ./test/scripts/test_http_e2e.sh --build-dir /abs/path/to/build/debug

选项:
  --mode <debug|release>     构建模式，默认 debug
  --build-dir <dir>          直接指定构建目录，优先级高于 --mode
  --master-port <port>       Master 端口，默认 8710
  --worker-control-port <port> Worker 控制端口，默认 8711
  --worker-port <port>       Worker 端口，默认 8720
  --timeout <seconds>        总超时，默认 120
  --help                     显示帮助
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --mode)
            MODE="$2"
            shift 2
            ;;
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
        --help|-h)
            usage
            exit 0
            ;;
        *)
            echo "未知参数: $1" >&2
            exit 1
            ;;
    esac
done

if [[ -z "${BUILD_DIR}" ]]; then
    BUILD_DIR="${ROOT_DIR}/build/${MODE}"
fi

MASTER_BIN="${BUILD_DIR}/src/master/dcp_master"
WORKER_BIN="${BUILD_DIR}/src/worker/dcp_worker"
PLUGIN_DIR="${BUILD_DIR}/plugins"
PLUGIN_HOST="${BUILD_DIR}/plugin_host/dcp_plugin_host"

# ==================== 辅助函数 ====================

require_tool() {
    if ! command -v "$1" >/dev/null 2>&1; then
        echo "缺少依赖工具: $1" >&2
        exit 1
    fi
}

require_file() {
    if [[ ! -e "$1" ]]; then
        echo "缺少文件: $1" >&2
        exit 1
    fi
}

# JSON 解析辅助函数（使用 python3，无需 jq）
json_value() {
    # 用法: echo "$json" | json_value "field" [default]
    local _default="${2:-}"
    python3 -c "
import json, sys
obj = json.load(sys.stdin)
keys = '$1'.split('.')
v = obj
for k in keys:
    if isinstance(v, dict) and k in v:
        v = v[k]
    else:
        v = None
        break
if v is None:
    sys.stdout.write('$_default')
elif isinstance(v, (dict, list)):
    sys.stdout.write(json.dumps(v))
else:
    sys.stdout.write(str(v))
" "$@"
}

json_has_field() {
    # 用法: echo "$json" | json_has_field "field"
    python3 -c "
import json, sys
obj = json.load(sys.stdin)
keys = '$1'.split('.')
v = obj
for k in keys:
    if isinstance(v, dict) and k in v:
        v = v[k]
    else:
        sys.exit(1)
sys.exit(0 if v else 1)
"
}

json_contains_value() {
    # 用法: echo "$json" | json_contains_value "field" "target"
    # 支持字符串列表和对象列表（检查 name 字段）
    python3 -c "
import json, sys
obj = json.load(sys.stdin)
keys = '$1'.split('.')
v = obj
for k in keys:
    if isinstance(v, dict) and k in v:
        v = v[k]
    else:
        sys.exit(1)
if isinstance(v, list):
    for item in v:
        if isinstance(item, dict):
            if item.get('name') == '$2':
                sys.exit(0)
        elif isinstance(item, str) and item == '$2':
            sys.exit(0)
    sys.exit(1)
elif isinstance(v, str):
    sys.exit(0 if '$2' in v else 1)
sys.exit(1)
"
}

cleanup() {
    local exit_code=$?
    if [[ -n "${WORKER_PID}" ]] && kill -0 "${WORKER_PID}" >/dev/null 2>&1; then
        kill "${WORKER_PID}" >/dev/null 2>&1 || true
        wait "${WORKER_PID}" >/dev/null 2>&1 || true
    fi
    if [[ -n "${MASTER_PID}" ]] && kill -0 "${MASTER_PID}" >/dev/null 2>&1; then
        kill "${MASTER_PID}" >/dev/null 2>&1 || true
        wait "${MASTER_PID}" >/dev/null 2>&1 || true
    fi
    if [[ -n "${RUNTIME_ROOT}" ]] && [[ -d "${RUNTIME_ROOT}" ]]; then
        rm -rf "${RUNTIME_ROOT}"
    fi
    exit "${exit_code}"
}
trap cleanup EXIT

setup_library_path() {
    # Conan 模式：二进制 RPATH（DT_RPATH，可传递给传递依赖）已内嵌全部 Conan cache
    # libdir，无需注入 LD_LIBRARY_PATH。仅 source conanrun.sh 兜底（部分环境 RPATH
    # 解析受限时仍可解析 Conan cache 依赖）。
    if [[ -f "${BUILD_DIR}/conanrun.sh" ]]; then
        # shellcheck disable=SC1091
        source "${BUILD_DIR}/conanrun.sh"
    fi
}

allocate_runtime_root() {
    mkdir -p "${RUNTIME_BASE_DIR}"
    RUNTIME_ROOT="${RUNTIME_BASE_DIR}/run-${MASTER_PORT}-${WORKER_PORT}-$$"
    rm -rf "${RUNTIME_ROOT}"
    mkdir -p "${RUNTIME_ROOT}/logs"
    mkdir -p "${RUNTIME_ROOT}/libexec"
    ln -sf "${PLUGIN_HOST}" "${RUNTIME_ROOT}/libexec/dcp_plugin_host"
    ln -sfn "${PLUGIN_DIR}" "${RUNTIME_ROOT}/plugins"
}

wait_http_ready() {
    local url="$1"
    local retries="$2"
    for _ in $(seq 1 "${retries}"); do
        if curl -s -o /dev/null "${url}" 2>/dev/null; then
            return 0
        fi
        sleep 0.1
    done
    return 1
}

generate_test_config() {
    local config_file="${RUNTIME_ROOT}/dcp.yaml"

    cat > "${config_file}" <<YAML
# DCP 端到端测试配置（自动生成）
# 路径类配置（plugin_dir 等）由安装结构固定，不在此配置。
master:
  port: ${MASTER_PORT}
  worker_control_port: ${WORKER_CONTROL_PORT}
  channel:
    connect_timeout_ms: 3000
    timeout_ms: 120000
    max_retry: 3
  calculate_timeout_ms: 120000
  max_completed_jobs: 100

worker:
  master_control_address: "127.0.0.1:${WORKER_CONTROL_PORT}"
  endpoint: "127.0.0.1:${WORKER_PORT}"
  max_concurrency: 4

standalone:
  port: ${MASTER_PORT}
  max_completed_jobs: 100

logging:
  level: "INFO"
  dir: "${RUNTIME_ROOT}/logs"
YAML
}

start_master() {
    local master_log="${RUNTIME_ROOT}/master.log"

    (
        cd "${RUNTIME_ROOT}"
        "${MASTER_BIN}" \
            --config="dcp.yaml"
    ) > "${master_log}" 2>&1 &
    MASTER_PID=$!

    if ! wait_http_ready "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/algorithms" 100; then
        echo "Master 启动超时" >&2
        sed -n '1,120p' "${master_log}" >&2 || true
        exit 1
    fi
}

start_worker() {
    local worker_log="${RUNTIME_ROOT}/worker.log"

    (
        cd "${RUNTIME_ROOT}"
        "${WORKER_BIN}" \
            --config="dcp.yaml"
    ) > "${worker_log}" 2>&1 &
    WORKER_PID=$!

    for _ in $(seq 1 100); do
        local resp
        resp="$(curl -s "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/algorithms" 2>/dev/null || true)"
        if echo "${resp}" | grep -q '"bellhop-tl"'; then
            return 0
        fi
        sleep 0.1
    done

    echo "Worker 注册插件超时" >&2
    sed -n '1,160p' "${worker_log}" >&2 || true
    exit 1
}

assert_http_ok() {
    local response="$1"
    local http_code
    http_code="$(echo "${response}" | tail -1)"
    if [[ "${http_code}" != "200" ]]; then
        echo "HTTP 请求失败: ${http_code}" >&2
        echo "${response}" | sed '$d' >&2
        exit 1
    fi
}

run_http_checks() {
    # 1. 校验 algorithms 列表包含 bellhop-tl
    local algorithms_resp
    algorithms_resp="$(curl -s -w '\n%{http_code}' "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/algorithms")"
    assert_http_ok "${algorithms_resp}"
    local algorithms_body
    algorithms_body="$(echo "${algorithms_resp}" | sed '$d')"
    if ! echo "${algorithms_body}" | json_contains_value "algorithms" "bellhop-tl"; then
        echo "algorithms 列表中未找到 bellhop-tl" >&2
        echo "${algorithms_body}" >&2
        exit 1
    fi

    # 2. 提交计算作业（Calculate 是同步接口，响应中直接包含结果）
    local payload='{"freq":100,"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]},"interpType":"cLinear","AttnUnit":"dB/lambda","Thorp":false,"Dim2":{"C2D":[],"Distance":[]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]},"is_outpres":false}'
    local request_body
    request_body="$(python3 -c "
import json, sys
print(json.dumps({'algorithm': 'bellhop-tl', 'input_payload': sys.argv[1]}))
" "${payload}")"

    local calculate_resp
    calculate_resp="$(curl -s -w '\n%{http_code}' \
        -X POST "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/jobs/calculate" \
        -H 'Content-Type: application/json' \
        -d "${request_body}")"
    assert_http_ok "${calculate_resp}"

    # 3. 校验 Calculate 同步响应：status 必须为 SUCCESS 且包含 result
    local calculate_body
    calculate_body="$(echo "${calculate_resp}" | sed '$d')"
    local calc_status
    calc_status="$(echo "${calculate_body}" | json_value "status" "UNKNOWN")"
    if [[ "${calc_status}" != "SUCCESS" ]]; then
        echo "Calculate 返回失败: status=${calc_status}" >&2
        echo "${calculate_body}" >&2
        exit 1
    fi
    if ! echo "${calculate_body}" | json_has_field "result"; then
        echo "Calculate 成功但缺少 result 字段" >&2
        echo "${calculate_body}" >&2
        exit 1
    fi

    # 4. 校验异步 SubmitJob 流程：提交 → 轮询状态
    local submit_resp
    submit_resp="$(curl -s -w '\n%{http_code}' \
        -X POST "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/jobs/submit" \
        -H 'Content-Type: application/json' \
        -d "${request_body}")"
    assert_http_ok "${submit_resp}"
    local submit_body
    submit_body="$(echo "${submit_resp}" | sed '$d')"
    JOB_ID="$(echo "${submit_body}" | json_value "job_id")"
    if [[ -z "${JOB_ID}" ]]; then
        echo "无法从 SubmitJob 响应解析 job_id" >&2
        echo "${submit_body}" >&2
        exit 1
    fi

    local deadline=$((SECONDS + TIMEOUT))
    while (( SECONDS < deadline )); do
        local status_resp
        status_resp="$(curl -s -w '\n%{http_code}' "http://127.0.0.1:${MASTER_PORT}/api/dcp/v1/jobs/status?job_id=${JOB_ID}")"
        assert_http_ok "${status_resp}"
        local status_body
        status_body="$(echo "${status_resp}" | sed '$d')"
        local status
        status="$(echo "${status_body}" | json_value "status" "UNKNOWN")"
        if [[ "${status}" == "SUCCESS" ]]; then
            if ! echo "${status_body}" | json_has_field "result"; then
                echo "作业成功但缺少 result" >&2
                echo "${status_body}" >&2
                exit 1
            fi
            break
        fi
        if [[ "${status}" == "FAILED" || "${status}" == "REJECTED" ]]; then
            echo "作业失败" >&2
            echo "${status_body}" >&2
            exit 1
        fi
        sleep 0.2
    done
}

main() {
    require_tool curl
    require_tool python3
    require_file "${MASTER_BIN}"
    require_file "${WORKER_BIN}"
    require_file "${PLUGIN_HOST}"

    # bellhop 插件需要 Rust 编译或预编译库，当不可用时跳过测试
    if [[ ! -e "${PLUGIN_DIR}/bellhop/plugin.yaml" ]]; then
        echo "SKIPPED: bellhop 插件未构建（${PLUGIN_DIR}/bellhop/plugin.yaml 不存在）" >&2
        echo "  使用 DCP_PLUGIN_DIRECTORIES=\"plugins/demo_model;plugins/bellhop\" ./scripts/build.sh debug 构建" >&2
        exit 0
    fi

    setup_library_path
    allocate_runtime_root
    generate_test_config

    start_master
    start_worker
    run_http_checks
}

main "$@"
