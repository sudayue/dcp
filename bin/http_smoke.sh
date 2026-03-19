#!/usr/bin/env bash
# Master HTTP 端到端冒烟脚本。
# 覆盖全部 DCP HTTP 接口：
# 1) 启动本地 master
# 2) 就绪检查（/status 或 /health）
# 3) ListAlgorithms - GET /api/v1/algorithms
# 4) SubmitJob - POST /api/v1/jobs/submit
# 5) QueryJob - GET /api/v1/jobs/status?job_id=xxx
# 6) CancelJob - POST /api/v1/jobs/cancel（提交第二作业后取消）
# 7) CleanupResults - POST /api/v1/maintenance/cleanup
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="${1:-debug}"
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"
LISTEN_ADDR="${DCP_MASTER_HTTP_ADDR:-127.0.0.1:8710}"

usage() {
    cat <<'USAGE'
Usage:
  bin/http_smoke.sh [debug|release]

Environment:
  DCP_MASTER_HTTP_ADDR   Master 监听地址，默认 127.0.0.1:8710
USAGE
}

case "${MODE}" in
    debug|release)
        ;;
    *)
        usage
        exit 1
        ;;
esac

BUILD_DIR="${ROOT_DIR}/build/${MODE}"
MASTER_BIN=""
if [[ -x "${BUILD_DIR}/src/master/dcp_master" ]]; then
    MASTER_BIN="${BUILD_DIR}/src/master/dcp_master"
elif [[ -x "${BUILD_DIR}/dcp_master" ]]; then
    MASTER_BIN="${BUILD_DIR}/dcp_master"
else
    echo "master binary not found in ${BUILD_DIR}" >&2
    echo "Run: bin/build.sh ${MODE}" >&2
    exit 1
fi

HOST="${LISTEN_ADDR%%:*}"
PORT="${LISTEN_ADDR##*:}"
BASE_URL="http://${HOST}:${PORT}"

if ! command -v curl >/dev/null 2>&1; then
    echo "curl is required" >&2
    exit 1
fi

# 确保脚本退出时停止 master 进程，避免残留后台进程。
MASTER_PID=""
cleanup() {
    if [[ -n "${MASTER_PID}" ]] && kill -0 "${MASTER_PID}" >/dev/null 2>&1; then
        kill "${MASTER_PID}" >/dev/null 2>&1 || true
        wait "${MASTER_PID}" >/dev/null 2>&1 || true
    fi
}
trap cleanup EXIT

echo "[1/8] Starting master: ${MASTER_BIN}"
DCP_MASTER_HTTP_ADDR="${LISTEN_ADDR}" "${MASTER_BIN}" >/tmp/dcp_master_http_smoke.log 2>&1 &
MASTER_PID="$!"

# 最多等待 5 秒直到 HTTP 端口可访问。优先 /status，回退到 /health 或 /api/v1/algorithms
READY="0"
for _ in $(seq 1 50); do
    if curl -s -o /dev/null "${BASE_URL}/status" 2>/dev/null || \
       curl -s -o /dev/null "${BASE_URL}/health" 2>/dev/null || \
       curl -s -o /dev/null "${BASE_URL}/api/v1/algorithms" 2>/dev/null; then
        READY="1"
        break
    fi
    sleep 0.1
done

if [[ "${READY}" != "1" ]]; then
    echo "master did not become ready: ${BASE_URL}" >&2
    echo "master log:" >&2
    sed -n '1,120p' /tmp/dcp_master_http_smoke.log >&2 || true
    exit 1
fi

echo "[2/8] ListAlgorithms"
ALG_RESP="$(curl -sS -X GET "${BASE_URL}/api/v1/algorithms" -H 'X-Request-Id: req-http-smoke-algorithms')"
echo "algorithms response: ${ALG_RESP}"
# 有 Worker 时含 algorithms/bellhop-tl；无 Worker 或空列表时为 {"message":"ok"}
if ! echo "${ALG_RESP}" | grep -qE 'bellhop-tl|algorithms|"message"'; then
    echo "ListAlgorithms response unexpected" >&2
    exit 1
fi

echo "[3/8] Submit bellhop-tl job"
# algorithm 与 input_payload 必填（与 test_bellhop_tl.sh 一致）
SUBMIT_BODY='{"algorithm":"bellhop-tl","input_payload":"{\"freq\":100,\"NumThreads\":2,\"is_Velocity\":false,\"Box\":{\"r\":5.0,\"z\":500.0},\"deltas\":0.0,\"BeamType\":\"B\",\"BeamWidth\":\"Fill\",\"CurvatureType\":\"Zero\",\"BeamShift\":\"None\",\"GridType\":\"Rectangular\",\"SourceType\":\"Point\",\"RunType\":\"Coherent\",\"Angles\":{\"Start\":-15.0,\"End\":15.0,\"NumRays\":21},\"RecvRange\":{\"Start\":0.0,\"End\":1000.0,\"NRr\":11},\"RecvDepth\":{\"Start\":0.0,\"End\":200.0,\"NRz\":11},\"SrcDepth\":[50.0],\"SSP\":{\"Dim1\":{\"Depth\":[0.0,250.0,500.0],\"C\":[1500.0,1500.0,1500.0],\"AlphaI\":[0.0,0.0,0.0],\"BetaR\":[0.0,0.0,0.0],\"BetaI\":[0.0,0.0,0.0],\"Density\":[1.0,1.0,1.0]}},\"Boundary\":{\"Surface\":{\"type\":\"vacuum\",\"InputType\":\"None\",\"Shape\":{\"Distance\":[],\"Depth\":[]}},\"Bottom\":{\"type\":\"halfspace\",\"InputType\":\"None\",\"halfspace\":{\"Depth\":500.0,\"AlphaR\":1600.0,\"AlphaI\":0.2,\"BetaR\":0.0,\"BetaI\":0.0,\"Density\":1.8},\"Shape\":{\"Distance\":[],\"Depth\":[]}}},\"ReflCoef\":{\"Surface\":{\"R\":[],\"theta\":[],\"phi\":[]},\"Bottom\":{\"R\":[],\"theta\":[],\"phi\":[]}},\"SBP\":{\"theta\":[0.0],\"pat\":[1.0]}}"}'
SUBMIT_RESP="$(curl -sS -X POST "${BASE_URL}/api/v1/jobs/submit" \
    -H 'Content-Type: application/json' \
    -H 'X-Request-Id: req-http-smoke-submit' \
    -d "${SUBMIT_BODY}")"

echo "submit response: ${SUBMIT_RESP}"

JOB_ID="$(echo "${SUBMIT_RESP}" | sed -n 's/.*"job_id":"\([^"]*\)".*/\1/p')"
if [[ -z "${JOB_ID}" ]]; then
    JOB_ID="$(echo "${SUBMIT_RESP}" | sed -n 's/.*"jobId":"\([^"]*\)".*/\1/p')"
fi
if [[ -z "${JOB_ID}" ]]; then
    echo "failed to parse jobId from submit response" >&2
    exit 1
fi

echo "[4/8] Parsed jobId=${JOB_ID}"

echo "[5/8] Query job"
QUERY_RESP="$(curl -sS -X GET "${BASE_URL}/api/v1/jobs/status?job_id=${JOB_ID}" \
    -H 'X-Request-Id: req-http-smoke-query')"

echo "query response: ${QUERY_RESP}"

if ! echo "${QUERY_RESP}" | grep -qE '"job_id":"'"${JOB_ID}"'"|"jobId":"'"${JOB_ID}"'"'; then
    echo "query response does not contain expected jobId" >&2
    exit 1
fi

echo "[6/8] CancelJob (submit second job then cancel)"
SUBMIT2_BODY='{"algorithm":"bellhop-tl","input_payload":"{\"freq\":200,\"NumThreads\":2,\"is_Velocity\":false,\"Box\":{\"r\":5.0,\"z\":500.0},\"deltas\":0.0,\"BeamType\":\"B\",\"BeamWidth\":\"Fill\",\"CurvatureType\":\"Zero\",\"BeamShift\":\"None\",\"GridType\":\"Rectangular\",\"SourceType\":\"Point\",\"RunType\":\"Coherent\",\"Angles\":{\"Start\":-15.0,\"End\":15.0,\"NumRays\":21},\"RecvRange\":{\"Start\":0.0,\"End\":1000.0,\"NRr\":11},\"RecvDepth\":{\"Start\":0.0,\"End\":200.0,\"NRz\":11},\"SrcDepth\":[30.0],\"SSP\":{\"Dim1\":{\"Depth\":[0.0,250.0,500.0],\"C\":[1500.0,1500.0,1500.0],\"AlphaI\":[0.0,0.0,0.0],\"BetaR\":[0.0,0.0,0.0],\"BetaI\":[0.0,0.0,0.0],\"Density\":[1.0,1.0,1.0]}},\"Boundary\":{\"Surface\":{\"type\":\"vacuum\",\"InputType\":\"None\",\"Shape\":{\"Distance\":[],\"Depth\":[]}},\"Bottom\":{\"type\":\"halfspace\",\"InputType\":\"None\",\"halfspace\":{\"Depth\":500.0,\"AlphaR\":1600.0,\"AlphaI\":0.2,\"BetaR\":0.0,\"BetaI\":0.0,\"Density\":1.8},\"Shape\":{\"Distance\":[],\"Depth\":[]}}},\"ReflCoef\":{\"Surface\":{\"R\":[],\"theta\":[],\"phi\":[]},\"Bottom\":{\"R\":[],\"theta\":[],\"phi\":[]}},\"SBP\":{\"theta\":[0.0],\"pat\":[1.0]}}"}'
SUBMIT2_RESP="$(curl -sS -X POST "${BASE_URL}/api/v1/jobs/submit" \
    -H 'Content-Type: application/json' -d "${SUBMIT2_BODY}")"
JOB2_ID="$(echo "${SUBMIT2_RESP}" | sed -n 's/.*"job_id":"\([^"]*\)".*/\1/p')"
if [[ -z "${JOB2_ID}" ]]; then
    JOB2_ID="$(echo "${SUBMIT2_RESP}" | sed -n 's/.*"jobId":"\([^"]*\)".*/\1/p')"
fi
if [[ -n "${JOB2_ID}" ]]; then
    CANCEL_RESP="$(curl -sS -X POST "${BASE_URL}/api/v1/jobs/cancel" \
        -H 'Content-Type: application/json' \
        -d "{\"job_id\":\"${JOB2_ID}\"}")"
    echo "cancel response: ${CANCEL_RESP}"
fi

echo "[7/8] CleanupResults"
CLEANUP_RESP="$(curl -sS -X POST "${BASE_URL}/api/v1/maintenance/cleanup" \
    -H 'Content-Type: application/json' -d '{}')"
echo "cleanup response: ${CLEANUP_RESP}"

echo "[8/8] HTTP smoke passed (all APIs covered)"
