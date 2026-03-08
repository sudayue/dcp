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
# 检查 SQLite 数据库中 Job/Task/Worker 状态一致性

set -e

# 默认数据库路径
DB_PATH="${DCP_DB_PATH:-/var/lib/dcp/dcp.db}"
LEASE_TIMEOUT_MS="${DCP_LEASE_TIMEOUT_MS:-60000}"
NOW_MS=$(date +%s)000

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
    
    # 检查Job状态与Task聚合状态是否一致
    local inconsistent=$(query_db "
        SELECT j.job_id, j.status, 
               CASE 
                   WHEN j.task_total = 0 THEN 'PENDING'
                   WHEN j.task_canceled > 0 AND j.task_success + j.task_failed + j.task_canceled = j.task_total THEN 'CANCELED'
                   WHEN j.task_failed > 0 AND j.task_success + j.task_failed = j.task_total THEN 'FAILED'
                   WHEN j.task_success = j.task_total THEN 'SUCCESS'
                   WHEN j.task_success + j.task_failed < j.task_total THEN 'RUNNING'
                   ELSE 'UNKNOWN'
               END as computed_status
        FROM jobs j
        WHERE j.status != computed_status
        AND j.status NOT IN ('CANCELING')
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

# 检查项2: Task状态一致性
check_task_status() {
    echo "[检查项2] Task状态一致性"
    
    local total_tasks=$(query_db "SELECT COUNT(*) FROM tasks;")
    echo "  总Task数: $total_tasks"
    
    if [ "$total_tasks" -eq 0 ]; then
        echo "  无Task记录，跳过检查"
        echo ""
        return
    fi
    
    # 检查孤立Task（job_id不存在）
    local orphan_tasks=$(query_db "
        SELECT t.task_id, t.job_id
        FROM tasks t
        LEFT JOIN jobs j ON t.job_id = j.job_id
        WHERE j.job_id IS NULL
        LIMIT 20;
    ")
    
    if [ -n "$orphan_tasks" ]; then
        local count=$(echo "$orphan_tasks" | wc -l)
        echo -e "  孤立Task数: ${RED}$count${NC}"
        echo "  孤立Task列表:"
        echo "$orphan_tasks" | while read line; do
            echo "    $line"
        done
        ERRORS=$((ERRORS + count))
    else
        echo "  孤立Task数: 0"
    fi
    
    # 统计各状态Task数量
    local status_counts=$(query_db "
        SELECT status, COUNT(*) as cnt
        FROM tasks
        GROUP BY status
        ORDER BY status;
    ")
    echo "  Task状态分布:"
    echo "$status_counts" | while read line; do
        echo "    $line"
    done
    
    echo ""
}

# 检查项3: 悬挂任务检查
check_orphaned_tasks() {
    echo "[检查项3] 悬挂任务检查"
    
    # LEASED超时任务
    local leased_timeout=$(query_db "
        SELECT task_id, lease_deadline_ms, ($NOW_MS - lease_deadline_ms) as overdue_ms
        FROM tasks
        WHERE status = 'LEASED'
        AND lease_deadline_ms > 0
        AND lease_deadline_ms < $NOW_MS
        LIMIT 20;
    ")
    
    if [ -n "$leased_timeout" ]; then
        local count=$(echo "$leased_timeout" | wc -l)
        echo -e "  超时LEASED: ${YELLOW}$count${NC}"
        echo "  任务列表:"
        echo "$leased_timeout" | while read line; do
            echo "    $line"
        done
        WARNINGS=$((WARNINGS + count))
    else
        echo "  超时LEASED: 0"
    fi
    
    # RUNNING超时任务（基于next_retry_time或lease_deadline）
    local running_timeout=$(query_db "
        SELECT task_id, lease_deadline_ms, ($NOW_MS - lease_deadline_ms) as overdue_ms
        FROM tasks
        WHERE status = 'RUNNING'
        AND lease_deadline_ms > 0
        AND lease_deadline_ms < $NOW_MS
        LIMIT 20;
    ")
    
    if [ -n "$running_timeout" ]; then
        local count=$(echo "$running_timeout" | wc -l)
        echo -e "  超时RUNNING: ${YELLOW}$count${NC}"
        echo "  任务列表:"
        echo "$running_timeout" | while read line; do
            echo "    $line"
        done
        WARNINGS=$((WARNINGS + count))
    else
        echo "  超时RUNNING: 0"
    fi
    
    echo ""
}

# 检查项4: Worker状态
check_worker_status() {
    echo "[检查项4] Worker状态"
    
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
    local heartbeat_timeout_ms=$((LEASE_TIMEOUT_MS * 3))
    local zombie_workers=$(query_db "
        SELECT worker_id, endpoint, ($NOW_MS - last_heartbeat_ms) as silent_ms
        FROM workers
        WHERE status = 'ONLINE'
        AND last_heartbeat_ms > 0
        AND last_heartbeat_ms < ($NOW_MS - $heartbeat_timeout_ms)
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

# 检查项5: 数据完整性
check_data_integrity() {
    echo "[检查项5] 数据完整性"
    
    # 检查Job的task计数是否正确
    local wrong_task_count=$(query_db "
        SELECT j.job_id, j.task_total, COALESCE(t.actual_count, 0) as actual_count
        FROM jobs j
        LEFT JOIN (
            SELECT job_id, COUNT(*) as actual_count
            FROM tasks
            GROUP BY job_id
        ) t ON j.job_id = t.job_id
        WHERE j.task_total != COALESCE(t.actual_count, 0)
        LIMIT 20;
    ")
    
    if [ -n "$wrong_task_count" ]; then
        local count=$(echo "$wrong_task_count" | wc -l)
        echo -e "  Task计数不一致的Job: ${RED}$count${NC}"
        echo "  Job列表:"
        echo "$wrong_task_count" | while read line; do
            echo "    $line"
        done
        ERRORS=$((ERRORS + count))
    else
        echo "  Task计数不一致的Job: 0"
    fi
    
    # 检查是否有负数的attempt
    local negative_attempt=$(query_db "
        SELECT task_id, attempt
        FROM tasks
        WHERE attempt < 0
        LIMIT 20;
    ")
    
    if [ -n "$negative_attempt" ]; then
        local count=$(echo "$negative_attempt" | wc -l)
        echo -e "  负数attempt的Task: ${RED}$count${NC}"
        ERRORS=$((ERRORS + count))
    else
        echo "  负数attempt的Task: 0"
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
    echo "  -t, --timeout MS   租约超时时间(ms) (默认: 60000)"
    echo "  -h, --help         显示帮助信息"
    echo ""
    echo "环境变量:"
    echo "  DCP_DB_PATH        数据库路径"
    echo "  DCP_LEASE_TIMEOUT_MS  租约超时时间(ms)"
    echo ""
    echo "示例:"
    echo "  $0 -d /var/lib/dcp/dcp.db"
    echo "  DCP_DB_PATH=/tmp/test.db $0"
}

# 解析参数
parse_args() {
    while [[ $# -gt 0 ]]; do
        case $1 in
            -d|--db)
                DB_PATH="$2"
                shift 2
                ;;
            -t|--timeout)
                LEASE_TIMEOUT_MS="$2"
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
    check_task_status
    check_orphaned_tasks
    check_worker_status
    check_data_integrity
    print_summary
}

main "$@"
