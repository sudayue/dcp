#!/usr/bin/env bash
#
# Licensed to the Apache Software Foundation (ASF) under one
# or more contributor license agreements.  See the NOTICE file
# distributed with this work for additional information
# regarding copyright ownership.  The ASF licenses this file
# to you under the Apache License, Version 2.0 (the
# "License"); you may not use this file except in compliance
# with the License.  You may obtain a copy of the License at
#
#   http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing,
# software distributed under the License is distributed on an
# "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
# KIND, either express or implied.  See the License for the
# specific language governing permissions and limitations
# under the License.
#
# DCP 运行状态检查（对账）
#
# 当前 Master 使用内存态 Job/Worker 元数据，无 SQLite 持久化；本脚本通过
# Master HTTP API 做可达性与算法列表校验（算法列表反映已注册 Worker 侧能力）。
#

set -euo pipefail

MASTER_URL="${DCP_MASTER_URL:-http://127.0.0.1:8710}"
MASTER_URL="${MASTER_URL%/}"
# 逗号分隔的期望算法名；留空则仅检查 Master 返回 code=0，不校验算法名。
# 例: DCP_EXPECT_ALGORITHMS=bellhop-tl 或 DCP_EXPECT_ALGORITHMS=
EXPECT_ALGORITHMS="${DCP_EXPECT_ALGORITHMS-bellhop-tl}"
# 为 1 时：期望算法未全部出现时退出码为 1（默认仅告警，退出 0）
STRICT="${DCP_STRICT:-0}"

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

ERRORS=0
WARNINGS=0

usage() {
    echo "用法: $0 [选项]"
    echo ""
    echo "选项:"
    echo "  -u, --url URL      Master 基址 (默认: http://127.0.0.1:8710)"
    echo "  -h, --help         显示帮助"
    echo ""
    echo "环境变量:"
    echo "  DCP_MASTER_URL          同 --url"
    echo "  DCP_EXPECT_ALGORITHMS   期望出现的算法名，逗号分隔；设为空字符串则跳过"
    echo "  DCP_STRICT              设为 1 时，缺少期望算法则非零退出"
    echo ""
    echo "示例:"
    echo "  $0"
    echo "  DCP_MASTER_URL=http://127.0.0.1:8080 $0"
    echo "  DCP_EXPECT_ALGORITHMS=bellhop-tl DCP_STRICT=1 $0"
}

response_code_ok() {
    local body="$1"
    if command -v python3 &>/dev/null; then
        echo "${body}" | python3 -c "import json,sys
try:
    d=json.load(sys.stdin)
except Exception:
    sys.exit(1)
sys.exit(0 if d.get('code')==0 else 1)"
        return $?
    fi
    echo "${body}" | grep -qE '"code"[[:space:]]*:[[:space:]]*0'
}

print_header() {
    echo ""
    echo "=== DCP 运行状态检查（HTTP） ==="
    echo "时间: $(date '+%Y-%m-%d %H:%M:%S')"
    echo "Master: ${MASTER_URL}"
    echo ""
}

check_curl() {
    if ! command -v curl &>/dev/null; then
        echo -e "${RED}错误: 未找到 curl${NC}" >&2
        exit 1
    fi
}

check_master_api() {
    echo "[检查项] Master /api/dcp/v1/algorithms"
    local url="${MASTER_URL}/api/dcp/v1/algorithms"
    local body
    local http_code
    local tmp
    tmp="$(mktemp)"
    http_code="$(curl -sS -o "${tmp}" -w '%{http_code}' \
        --connect-timeout 5 --max-time 30 "${url}" 2>/dev/null || echo "000")"
    body="$(cat "${tmp}" 2>/dev/null || true)"
    rm -f "${tmp}"

    if [[ "${http_code}" != "200" ]]; then
        echo -e "  HTTP: ${RED}${http_code}${NC} (期望 200)"
        echo -e "  ${RED}无法从 Master 获取算法列表${NC}"
        ERRORS=$((ERRORS + 1))
        echo ""
        return
    fi

    if [[ -z "${body}" ]]; then
        echo -e "  ${RED}响应体为空${NC}"
        ERRORS=$((ERRORS + 1))
        echo ""
        return
    fi

    if ! response_code_ok "${body}"; then
        echo -e "  ${RED}业务 code 非 0 或 JSON 无效${NC}"
        echo "  响应片段: $(echo "${body}" | head -c 200)"
        ERRORS=$((ERRORS + 1))
        echo ""
        return
    fi

    echo -e "  Master API: ${GREEN}ok${NC}"
    echo "  响应: $(echo "${body}" | tr -d '\n' | head -c 200)$([ ${#body} -gt 200 ] && echo ...)"
    echo ""

    if [[ -z "${EXPECT_ALGORITHMS}" ]]; then
        echo "  未设置期望算法 (DCP_EXPECT_ALGORITHMS 为空)，跳过算法名检查"
        echo ""
        return
    fi

    local missing=0
    IFS=',' read -ra _algos <<< "${EXPECT_ALGORITHMS}"
    for raw in "${_algos[@]}"; do
        local name
        name="$(echo "${raw}" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
        [[ -z "${name}" ]] && continue
        if ! echo "${body}" | grep -qF "${name}"; then
            echo -e "  期望算法未出现在列表中: ${YELLOW}${name}${NC}"
            missing=$((missing + 1))
        fi
    done

    if [[ "${missing}" -gt 0 ]]; then
        WARNINGS=$((WARNINGS + missing))
        echo -e "  ${YELLOW}提示: Worker 未注册或尚未就绪时，算法列表可能为空；集群脚本就绪前属正常现象。${NC}"
        if [[ "${STRICT}" == "1" ]]; then
            ERRORS=$((ERRORS + missing))
        fi
    else
        echo -e "  期望算法: ${GREEN}均已出现${NC}"
    fi
    echo ""
}

print_summary() {
    echo "=== 总结 ==="
    echo -e "错误: ${RED}${ERRORS}${NC}"
    echo -e "警告: ${YELLOW}${WARNINGS}${NC}"
    echo ""
    if [[ ${ERRORS} -gt 0 ]]; then
        echo -e "${RED}结论: 检查失败${NC}"
        exit 1
    fi
    if [[ ${WARNINGS} -gt 0 ]]; then
        echo -e "${YELLOW}结论: 有告警，请确认 Worker/Master 是否已按预期启动${NC}"
        exit 0
    fi
    echo -e "${GREEN}结论: 检查通过${NC}"
    exit 0
}

parse_args() {
    while [[ $# -gt 0 ]]; do
        case $1 in
            -u|--url)
                MASTER_URL="$2"
                MASTER_URL="${MASTER_URL%/}"
                shift 2
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            *)
                echo "未知参数: $1" >&2
                usage
                exit 1
                ;;
        esac
    done
}

main() {
    parse_args "$@"
    print_header
    check_curl
    check_master_api
    print_summary
}

main "$@"
