#!/bin/bash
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
# DCP 状态对账工具
# 检查 SQLite 数据库中 Job/Worker 状态一致性（单 Job 模型）

set -e

# 默认数据库路径
DB_PATH="${DCP_DB_PATH:-/var/lib/dcp/dcp.db}"
NOW_MS=$(date +%s)000
HEARTBEAT_TIMEOUT_MS="${DCP_HEARTBEAT_TIMEOUT_MS:-180000}"

# 颜色定义
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

# 错误计数
ERRORS=0
WARNINGS=0

# 打印标题
print_header() {
    echo ""
    echo "=== DCP 状态对账报告 ==="
    echo "时间: $(date '+%Y-%m-%d %H:%M:%S')"
    echo "数据库: $DB_PATH"
    echo ""
}

# 检查数据库是否存在
check_db() {
    if [ ! -f "$DB_PATH" ]; then
        echo -e "${RED}错误: 数据库文件不存在: $DB_PATH${NC}"
        echo "提示: 请设置环境变量 DCP_DB_PATH 或使用 -d 参数指定数据库路径"
        exit 1
    fi
    
    if ! command -v sqlite3 &> /dev/null; then
        echo -e "${RED}错误: 未找到 sqlite3 命令${NC}"
        exit 1
    fi
}

# 执行SQL查询
query_db() {
    sqlite3 "$DB_PATH" "$1"
}

# 检查项1: Job状态一致性
check_job_status() {
    echo "[检查项1] Job状态一致性"
    
    local total_jobs=$(query_db "SELECT COUNT(*) FROM jobs;")
    echo "  总Job数: $total_jobs"
    
    if [ "$total_jobs" -eq 0 ]; then
        echo "  无Job记录，跳过检查"
        echo ""
        return
    fi
    
    local inconsistent=$(query_db "
        SELECT j.job_id, j.status,
               CASE
                   WHEN j.status IN ('SUCCESS', 'FAILED') THEN j.status
                   WHEN COALESCE(j.result_ref, '') != '' THEN 'SUCCESS'
                   WHEN j.status = 'RUNNING' THEN 'RUNNING'
                   ELSE 'UNKNOWN'
               END as computed_status
        FROM jobs j
        WHERE j.status != computed_status
        LIMIT 20;
    ")
    
    if [ -z "$inconsistent" ]; then
        echo -e "  一致: ${GREEN}$total_jobs${NC}"
        echo "  不一致: 0"
    else
        local count=$(echo "$inconsistent" | wc -l)
        echo -e "  一致: ${GREEN}$((total_jobs - count))${NC}"
        echo -e "  不一致: ${RED}$count${NC}"
        echo "  不一致的Job:"
        echo "$inconsistent" | while read line; do
            echo "    $line"
        done
        ERRORS=$((ERRORS + count))
    fi
    echo ""
}

# 检查项2: Worker状态
check_worker_status() {
    echo "[检查项2] Worker状态"
    
    local total_workers=$(query_db "SELECT COUNT(*) FROM workers;")
    echo "  总Worker数: $total_workers"
    
    if [ "$total_workers" -eq 0 ]; then
        echo "  无Worker记录，跳过检查"
        echo ""
        return
    fi
    
    # 按状态统计
    local online=$(query_db "SELECT COUNT(*) FROM workers WHERE online = 1;")
    local offline=$(query_db "SELECT COUNT(*) FROM workers WHERE online = 0;")
    
    echo -e "  在线: ${GREEN}$online${NC}"
    echo -e "  离线: ${YELLOW}$offline${NC}"
    
    # 检查心跳超时但状态仍为ONLINE的Worker
    local zombie_workers=$(query_db "
        SELECT worker_id, endpoint, ($NOW_MS - last_heartbeat_ms) as silent_ms
        FROM workers
        WHERE status = 'ONLINE'
        AND last_heartbeat_ms > 0
        AND last_heartbeat_ms < ($NOW_MS - $HEARTBEAT_TIMEOUT_MS)
        LIMIT 20;
    ")
    
    if [ -n "$zombie_workers" ]; then
        local count=$(echo "$zombie_workers" | wc -l)
        echo -e "  僵尸Worker(心跳超时但状态为ONLINE): ${RED}$count${NC}"
        echo "  Worker列表:"
        echo "$zombie_workers" | while read line; do
            echo "    $line"
        done
        ERRORS=$((ERRORS + count))
    else
        echo "  僵尸Worker: 0"
    fi
    
    echo ""
}

# 检查项3: 数据完整性
check_data_integrity() {
    echo "[检查项3] 数据完整性"

    local missing_result_ref=$(query_db "
        SELECT job_id, status
        FROM jobs
        WHERE status = 'SUCCESS'
        AND COALESCE(result_ref, '') = ''
        LIMIT 20;
    ")

    if [ -n "$missing_result_ref" ]; then
        local count=$(echo "$missing_result_ref" | wc -l)
        echo -e "  SUCCESS 但缺少 result_ref 的 Job: ${RED}$count${NC}"
        echo "$missing_result_ref" | while read line; do
            echo "    $line"
        done
        ERRORS=$((ERRORS + count))
    else
        echo "  SUCCESS 但缺少 result_ref 的 Job: 0"
    fi

    local invalid_running_result=$(query_db "
        SELECT job_id, status, result_ref
        FROM jobs
        WHERE status = 'RUNNING'
        AND COALESCE(result_ref, '') != ''
        LIMIT 20;
    ")

    if [ -n "$invalid_running_result" ]; then
        local count=$(echo "$invalid_running_result" | wc -l)
        echo -e "  非终态却提前落结果的 Job: ${YELLOW}$count${NC}"
        echo "$invalid_running_result" | while read line; do
            echo "    $line"
        done
        WARNINGS=$((WARNINGS + count))
    else
        echo "  非终态却提前落结果的 Job: 0"
    fi

    echo ""
}

# 打印总结
print_summary() {
    echo "=== 总结 ==="
    echo -e "错误: ${RED}$ERRORS${NC}"
    echo -e "警告: ${YELLOW}$WARNINGS${NC}"
    echo ""
    
    if [ $ERRORS -gt 0 ]; then
        echo -e "${RED}结论: 发现 $ERRORS 个错误，建议修复${NC}"
        exit 1
    elif [ $WARNINGS -gt 0 ]; then
        echo -e "${YELLOW}结论: 发现 $WARNINGS 个警告，建议检查${NC}"
        exit 0
    else
        echo -e "${GREEN}结论: 一致性检查通过${NC}"
        exit 0
    fi
}

# 使用帮助
usage() {
    echo "用法: $0 [选项]"
    echo ""
    echo "选项:"
    echo "  -d, --db PATH      数据库路径 (默认: /var/lib/dcp/dcp.db)"
    echo "  -h, --help         显示帮助信息"
    echo ""
    echo "环境变量:"
    echo "  DCP_DB_PATH        数据库路径"
    echo "  DCP_HEARTBEAT_TIMEOUT_MS  Worker 心跳超时(ms)"
    echo "示例:"
    echo "  $0 -d /var/lib/dcp/dcp.db"
    echo "  DCP_DB_PATH=./.runtime/check-consistency/test.db $0"
}

# 解析参数
parse_args() {
    while [[ $# -gt 0 ]]; do
        case $1 in
            -d|--db)
                DB_PATH="$2"
                shift 2
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            *)
                echo "未知参数: $1"
                usage
                exit 1
                ;;
        esac
    done
}

# 主函数
main() {
    parse_args "$@"
    print_header
    check_db
    check_job_status
    check_worker_status
    check_data_integrity
    print_summary
}

main "$@"
