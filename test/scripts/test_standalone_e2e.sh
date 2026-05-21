#!/usr/bin/env bash
#
# Standalone 模式 HTTP 端到端测试：
# 1. 启动 dcp_standalone 单进程
# 2. 校验 algorithms / calculate / status / cleanup
#
# 与分布式 test_http_e2e.sh 的区别：
# - 仅需启动一个 dcp_standalone 进程（无需 master + worker + plugin）
# - 算法通过静态链接在进程内执行，无 RPC 开销

set -euo pipefail

MODE="debug"
BUILD_DIR=""
STANDALONE_PORT="18710"
TIMEOUT=120

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

STANDALONE_PID=""
RUNTIME_ROOT=""
JOB_ID=""
RUNTIME_BASE_DIR="${ROOT_DIR}/.runtime/test-standalone-e2e"

usage() {
    cat <<'EOF'
用法:
  ./test/scripts/test_standalone_e2e.sh --mode debug
  ./test/scripts/test_standalone_e2e.sh --build-dir /abs/path/to/build/debug

选项:
  --mode <debug|release>     构建模式，默认 debug
  --build-dir <dir>          直接指定构建目录，优先级高于 --mode
  --port <port>              Standalone 端口，默认 18710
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
        --port)
            STANDALONE_PORT="$2"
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

STANDALONE_BIN="${BUILD_DIR}/src/standalone/dcp_standalone"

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

json_value() {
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
    if [[ -n "${STANDALONE_PID}" ]] && kill -0 "${STANDALONE_PID}" >/dev/null 2>&1; then
        kill "${STANDALONE_PID}" >/dev/null 2>&1 || true
        wait "${STANDALONE_PID}" >/dev/null 2>&1 || true
    fi
    if [[ -n "${RUNTIME_ROOT}" ]] && [[ -d "${RUNTIME_ROOT}" ]]; then
        rm -rf "${RUNTIME_ROOT}"
    fi
    exit "${exit_code}"
}
trap cleanup EXIT

allocate_runtime_root() {
    mkdir -p "${RUNTIME_BASE_DIR}"
    RUNTIME_ROOT="${RUNTIME_BASE_DIR}/run-${STANDALONE_PORT}-$$"
    rm -rf "${RUNTIME_ROOT}"
    mkdir -p "${RUNTIME_ROOT}/logs"
    mkdir -p "${RUNTIME_ROOT}/outputs"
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

setup_library_path() {
    local tp_arch
    tp_arch="$(uname -m)"
    local tp_libs="${ROOT_DIR}/third_party/libs/${tp_arch}"
    local lib_dirs=()
    if [[ -d "${tp_libs}" ]]; then
        for d in "${tp_libs}"/*/; do
            [[ -d "${d}" ]] && lib_dirs+=("${d%/}")
        done
    fi
    if [[ ${#lib_dirs[@]} -gt 0 ]]; then
        local joined
        joined="$(IFS=:; echo "${lib_dirs[*]}")"
        export LD_LIBRARY_PATH="${joined}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
    fi
}

start_standalone() {
    local standalone_log="${RUNTIME_ROOT}/standalone.log"

    (
        cd "${ROOT_DIR}"
        "${STANDALONE_BIN}" \
            --flagfile="${ROOT_DIR}/config/standalone.conf" \
            --port="${STANDALONE_PORT}" \
            --output_dir="${RUNTIME_ROOT}/outputs" \
            --logging_dir="${RUNTIME_ROOT}/logs"
    ) > "${standalone_log}" 2>&1 &
    STANDALONE_PID=$!

    if ! wait_http_ready "http://127.0.0.1:${STANDALONE_PORT}/api/v1/algorithms" 100; then
        echo "Standalone 启动超时" >&2
        sed -n '1,120p' "${standalone_log}" >&2 || true
        exit 1
    fi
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
    local base_url="http://127.0.0.1:${STANDALONE_PORT}"

    # 1. 校验 algorithms 列表包含 bellhop-tl
    local algorithms_resp
    algorithms_resp="$(curl -s -w '\n%{http_code}' "${base_url}/api/v1/algorithms")"
    assert_http_ok "${algorithms_resp}"
    local algorithms_body
    algorithms_body="$(echo "${algorithms_resp}" | sed '$d')"
    if ! echo "${algorithms_body}" | json_contains_value "algorithms" "bellhop-tl"; then
        echo "algorithms 列表中未找到 bellhop-tl" >&2
        echo "${algorithms_body}" >&2
        exit 1
    fi
    echo "[OK] algorithms 列表包含 bellhop-tl"

    # 2. 提交计算作业（使用简化的 bellhop 参数）
    local payload='{"freq":100,"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]},"interpType":"cLinear","AttnUnit":"dB/lambda","Thorp":false,"Dim2":{"C2D":[],"Distance":[]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]},"is_outpres":false}'
    local request_body
    request_body="$(python3 -c "
import json, sys
print(json.dumps({'algorithm': 'bellhop-tl', 'input_payload': sys.argv[1]}))
" "${payload}")"

    local calculate_resp
    calculate_resp="$(curl -s -w '\n%{http_code}' \
        -X POST "${base_url}/api/v1/jobs/calculate" \
        -H 'Content-Type: application/json' \
        -d "${request_body}")"
    assert_http_ok "${calculate_resp}"

    # 3. 解析 job_id
    local calculate_body
    calculate_body="$(echo "${calculate_resp}" | sed '$d')"
    JOB_ID="$(echo "${calculate_body}" | json_value "job_id")"
    if [[ -z "${JOB_ID}" ]]; then
        echo "无法从 calculate 响应解析 job_id" >&2
        echo "${calculate_body}" >&2
        exit 1
    fi
    echo "[OK] 作业已提交: ${JOB_ID}"

    # 4. 轮询作业状态
    local deadline=$((SECONDS + TIMEOUT))
    local final_status="UNKNOWN"
    while (( SECONDS < deadline )); do
        local status_resp
        status_resp="$(curl -s -w '\n%{http_code}' "${base_url}/api/v1/jobs/status?job_id=${JOB_ID}")"
        assert_http_ok "${status_resp}"
        local status_body
        status_body="$(echo "${status_resp}" | sed '$d')"
        final_status="$(echo "${status_body}" | json_value "status" "UNKNOWN")"
        if [[ "${final_status}" == "SUCCESS" ]]; then
            if ! echo "${status_body}" | json_has_field "result"; then
                echo "作业成功但缺少 result" >&2
                echo "${status_body}" >&2
                exit 1
            fi
            break
        fi
        if [[ "${final_status}" == "FAILED" || "${final_status}" == "REJECTED" ]]; then
            echo "作业失败" >&2
            echo "${status_body}" >&2
            exit 1
        fi
        sleep 0.2
    done
    if [[ "${final_status}" != "SUCCESS" ]]; then
        echo "作业状态轮询超时，最终状态: ${final_status}" >&2
        exit 1
    fi
    echo "[OK] 作业执行成功: ${JOB_ID}"

    # 5. 清理
    local cleanup_resp
    cleanup_resp="$(curl -s -w '\n%{http_code}' \
        -X POST "${base_url}/api/v1/maintenance/cleanup" \
        -H 'Content-Type: application/json' \
        -d '{}')"
    assert_http_ok "${cleanup_resp}"
    echo "[OK] 清理完成"
}

main() {
    require_tool curl
    require_tool python3
    require_file "${STANDALONE_BIN}"

    setup_library_path
    allocate_runtime_root

    start_standalone
    run_http_checks
}

main "$@"
