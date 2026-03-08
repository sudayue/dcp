#!/usr/bin/env bash
# Manager HTTP 联调脚本。
# 功能：
# 1) 启动本地 manager
# 2) 调用 submit 接口提交任务
# 3) 从响应中提取 jobId
# 4) 调用 query 接口查询任务
# 5) 打印结果并清理 manager 进程
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="${1:-debug}"
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"
LISTEN_ADDR="${DCP_MANAGER_HTTP_ADDR:-127.0.0.1:8710}"

usage() {
    cat <<'USAGE'
Usage:
  bin/http_smoke.sh [debug|release]

Environment:
  DCP_MANAGER_HTTP_ADDR   Manager 监听地址，默认 127.0.0.1:8710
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
MANAGER_BIN=""
if [[ -x "${BUILD_DIR}/src/manager/dcp_manager" ]]; then
    MANAGER_BIN="${BUILD_DIR}/src/manager/dcp_manager"
elif [[ -x "${BUILD_DIR}/dcp_manager" ]]; then
    MANAGER_BIN="${BUILD_DIR}/dcp_manager"
else
    echo "manager binary not found in ${BUILD_DIR}" >&2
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

# 确保脚本退出时停止 manager 进程，避免残留后台进程。
MANAGER_PID=""
cleanup() {
    if [[ -n "${MANAGER_PID}" ]] && kill -0 "${MANAGER_PID}" >/dev/null 2>&1; then
        kill "${MANAGER_PID}" >/dev/null 2>&1 || true
        wait "${MANAGER_PID}" >/dev/null 2>&1 || true
    fi
}
trap cleanup EXIT

echo "[1/5] Starting manager: ${MANAGER_BIN}"
DCP_MANAGER_HTTP_ADDR="${LISTEN_ADDR}" "${MANAGER_BIN}" >/tmp/dcp_manager_http_smoke.log 2>&1 &
MANAGER_PID="$!"

# 最多等待 5 秒直到 HTTP 端口可访问。
READY="0"
for _ in $(seq 1 50); do
    if curl -s -o /dev/null "${BASE_URL}/status"; then
        READY="1"
        break
    fi
    sleep 0.1
done

if [[ "${READY}" != "1" ]]; then
    echo "manager did not become ready: ${BASE_URL}" >&2
    echo "manager log:" >&2
    sed -n '1,120p' /tmp/dcp_manager_http_smoke.log >&2 || true
    exit 1
fi

echo "[2/5] Submit bellhop-tl job"
SUBMIT_BODY="$(cat <<'JSON'
{
  "jobName": "http-smoke-case",
  "priority": 1,
  "mode": "C",
  "inputType": "json",
  "inputPayload": {
    "jobName": "http-smoke-case"
  },
  "shardCount": 1
}
JSON
)"
SUBMIT_RESP="$(curl -sS -X POST "${BASE_URL}/api/v1/jobs/bellhop-tl" \
    -H 'Content-Type: application/json' \
    -H 'X-Request-Id: req-http-smoke-submit' \
    -d "${SUBMIT_BODY}")"

echo "submit response: ${SUBMIT_RESP}"

JOB_ID="$(echo "${SUBMIT_RESP}" | sed -n 's/.*"jobId":"\([^"]*\)".*/\1/p')"
if [[ -z "${JOB_ID}" ]]; then
    echo "failed to parse jobId from submit response" >&2
    exit 1
fi

echo "[3/5] Parsed jobId=${JOB_ID}"

echo "[4/5] Query job"
QUERY_RESP="$(curl -sS -X GET "${BASE_URL}/api/v1/jobs/${JOB_ID}" \
    -H 'X-Request-Id: req-http-smoke-query')"

echo "query response: ${QUERY_RESP}"

if ! echo "${QUERY_RESP}" | grep -q '"jobId":"'"${JOB_ID}"'"'; then
    echo "query response does not contain expected jobId" >&2
    exit 1
fi

echo "[5/5] HTTP smoke passed"
