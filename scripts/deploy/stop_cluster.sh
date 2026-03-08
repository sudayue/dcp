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
# DCP 集群停止脚本
# 停止所有 Manager 和 Worker 进程

set -e

# 脚本目录
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
DEPLOY_DIR="$PROJECT_ROOT/deploy"

# PID 文件目录
PID_DIR="$DEPLOY_DIR/pids"

# 颜色定义
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

# 停止进程
stop_process() {
    local name=$1
    local pid_file="$PID_DIR/$name.pid"
    
    if [ ! -f "$pid_file" ]; then
        echo -e "${YELLOW}[$name] PID 文件不存在，跳过${NC}"
        return
    fi
    
    local pid=$(cat "$pid_file")
    
    if ! kill -0 $pid 2>/dev/null; then
        echo -e "${YELLOW}[$name] 进程已不存在 (PID: $pid)${NC}"
        rm -f "$pid_file"
        return
    fi
    
    echo -e "${GREEN}[$name] 正在停止 (PID: $pid)...${NC}"
    
    # 发送 SIGTERM
    kill $pid 2>/dev/null || true
    
    # 等待进程退出
    local count=0
    while kill -0 $pid 2>/dev/null && [ $count -lt 10 ]; do
        sleep 1
        count=$((count + 1))
    done
    
    if kill -0 $pid 2>/dev/null; then
        echo -e "${YELLOW}[$name] 强制终止...${NC}"
        kill -9 $pid 2>/dev/null || true
    fi
    
    rm -f "$pid_file"
    echo -e "${GREEN}[$name] 已停止${NC}"
}

# 停止所有进程
stop_all() {
    echo "=== DCP 集群停止 ==="
    echo ""
    
    # 停止 Worker
    for pid_file in "$PID_DIR"/worker-*.pid 2>/dev/null; do
        if [ -f "$pid_file" ]; then
            local name=$(basename "$pid_file" .pid)
            stop_process "$name"
        fi
    done
    
    # 停止 Manager
    if [ -f "$PID_DIR/manager.pid" ]; then
        stop_process "manager"
    fi
    
    echo ""
    echo "=== 停止完成 ==="
}

# 使用帮助
usage() {
    echo "用法: $0 [选项]"
    echo ""
    echo "选项:"
    echo "  -a, --all       停止所有进程（默认）"
    echo "  -m, --manager   仅停止 Manager"
    echo "  -w, --worker N  仅停止指定 Worker (如: worker-1)"
    echo "  -h, --help      显示帮助信息"
    echo ""
    echo "示例:"
    echo "  $0              # 停止所有进程"
    echo "  $0 -m           # 仅停止 Manager"
    echo "  $0 -w worker-1  # 仅停止 worker-1"
}

# 主函数
main() {
    local stop_all_flag=true
    local stop_manager_only=false
    local stop_worker_name=""
    
    while [[ $# -gt 0 ]]; do
        case $1 in
            -a|--all)
                stop_all_flag=true
                shift
                ;;
            -m|--manager)
                stop_all_flag=false
                stop_manager_only=true
                shift
                ;;
            -w|--worker)
                stop_all_flag=false
                stop_worker_name="$2"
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
    
    if [ "$stop_manager_only" = true ]; then
        stop_process "manager"
    elif [ -n "$stop_worker_name" ]; then
        stop_process "$stop_worker_name"
    else
        stop_all
    fi
}

main "$@"
