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
# DCP 集群状态查看脚本

set -e

# 脚本目录
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
DEPLOY_DIR="$PROJECT_ROOT/deploy"

# PID 文件目录
PID_DIR="$DEPLOY_DIR/pids"
LOG_DIR="$DEPLOY_DIR/logs"

# 颜色定义
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

# 获取进程状态
get_process_status() {
    local pid=$1
    
    if ! kill -0 $pid 2>/dev/null; then
        echo "STOPPED"
        return
    fi
    
    # 获取进程信息
    local cpu=$(ps -p $pid -o %cpu --no-headers 2>/dev/null | tr -d ' ')
    local mem=$(ps -p $pid -o %mem --no-headers 2>/dev/null | tr -d ' ')
    local time=$(ps -p $pid -o etime --no-headers 2>/dev/null | tr -d ' ')
    
    echo "RUNNING (CPU: ${cpu}%, MEM: ${mem}%, Uptime: ${time})"
}

# 获取端口监听状态
get_port_status() {
    local port=$1
    
    if lsof -i :$port > /dev/null 2>&1; then
        echo -e "${GREEN}LISTENING${NC}"
    else
        echo -e "${RED}NOT LISTENING${NC}"
    fi
}

# 显示进程状态
show_status() {
    local name=$1
    local pid_file="$PID_DIR/$name.pid"
    
    echo -e "${BLUE}[$name]${NC}"
    
    if [ ! -f "$pid_file" ]; then
        echo -e "  状态: ${RED}未启动${NC}"
        return
    fi
    
    local pid=$(cat "$pid_file")
    local status=$(get_process_status $pid)
    
    if [ "$status" = "STOPPED" ]; then
        echo -e "  状态: ${RED}$status${NC}"
        rm -f "$pid_file"
    else
        echo -e "  状态: ${GREEN}$status${NC}"
        echo "  PID: $pid"
        
        # 显示日志文件
        if [ -f "$LOG_DIR/$name.log" ]; then
            echo "  日志: $LOG_DIR/$name.log"
            local log_size=$(du -h "$LOG_DIR/$name.log" | cut -f1)
            echo "  日志大小: $log_size"
        fi
    fi
    
    echo ""
}

# 显示集群概览
show_overview() {
    echo -e "${BLUE}=== 集群概览 ===${NC}"
    echo ""
    
    local manager_running=false
    local worker_count=0
    local worker_running=0
    
    # 检查 Manager
    if [ -f "$PID_DIR/manager.pid" ]; then
        local pid=$(cat "$PID_DIR/manager.pid")
        if kill -0 $pid 2>/dev/null; then
            manager_running=true
        fi
    fi
    
    # 检查 Worker
    for pid_file in "$PID_DIR"/worker-*.pid 2>/dev/null; do
        if [ -f "$pid_file" ]; then
            worker_count=$((worker_count + 1))
            local pid=$(cat "$pid_file")
            if kill -0 $pid 2>/dev/null; then
                worker_running=$((worker_running + 1))
            fi
        fi
    done
    
    echo -e "Manager: $([ "$manager_running" = true ] && echo -e "${GREEN}运行中${NC}" || echo -e "${RED}未运行${NC}")"
    echo -e "Worker:  ${worker_running}/${worker_count} 运行中"
    echo ""
}

# 显示 Manager API 状态
show_api_status() {
    local manager_host=${DCP_MANAGER_HOST:-127.0.0.1}
    local manager_port=${DCP_MANAGER_HTTP_PORT:-8710}
    
    echo -e "${BLUE}=== API 状态 ===${NC}"
    echo ""
    
    # 检查健康检查接口
    if command -v curl &> /dev/null; then
        local response=$(curl -s -o /dev/null -w "%{http_code}" "http://$manager_host:$manager_port/api/v1/health" 2>/dev/null || echo "000")
        
        if [ "$response" = "200" ]; then
            echo -e "健康检查: ${GREEN}OK (HTTP $response)${NC}"
        else
            echo -e "健康检查: ${RED}FAILED (HTTP $response)${NC}"
        fi
    else
        echo "健康检查: (curl 不可用)"
    fi
    
    echo ""
}

# 查看最近日志
show_recent_logs() {
    local name=$1
    local lines=${2:-20}
    local log_file="$LOG_DIR/$name.log"
    
    if [ ! -f "$log_file" ]; then
        echo -e "${YELLOW}日志文件不存在: $log_file${NC}"
        return
    fi
    
    echo -e "${BLUE}=== $name 最近 $lines 行日志 ===${NC}"
    tail -n $lines "$log_file"
    echo ""
}

# 使用帮助
usage() {
    echo "用法: $0 [选项]"
    echo ""
    echo "选项:"
    echo "  -a, --all        显示所有状态（默认）"
    echo "  -l, --logs NAME  显示指定进程的最近日志"
    echo "  -n, --lines N    显示最近 N 行日志（默认 20）"
    echo "  -h, --help       显示帮助信息"
    echo ""
    echo "示例:"
    echo "  $0               # 显示集群状态"
    echo "  $0 -l manager    # 查看 Manager 日志"
    echo "  $0 -l worker-1   # 查看 worker-1 日志"
}

# 主函数
main() {
    local show_logs_name=""
    local log_lines=20
    
    while [[ $# -gt 0 ]]; do
        case $1 in
            -a|--all)
                shift
                ;;
            -l|--logs)
                show_logs_name="$2"
                shift 2
                ;;
            -n|--lines)
                log_lines="$2"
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
    
    echo ""
    echo "=== DCP 集群状态 ==="
    echo "时间: $(date '+%Y-%m-%d %H:%M:%S')"
    echo ""
    
    if [ -n "$show_logs_name" ]; then
        show_recent_logs "$show_logs_name" "$log_lines"
    else
        show_overview
        show_status "manager"
        
        for pid_file in "$PID_DIR"/worker-*.pid 2>/dev/null; do
            if [ -f "$pid_file" ]; then
                local name=$(basename "$pid_file" .pid)
                show_status "$name"
            fi
        done
        
        show_api_status
    fi
}

main "$@"
